/**
 * @file param_store.c
 * @brief FlashDB 参数持久化实现。
 */

#include "param_store.h"

#include <stdbool.h>
#include <string.h>

#include "channel_cal.h"
#include "config_validate.h"
#include "elog.h"
#include "flashdb.h"
#include "reg_map.h"

/** @brief 出厂默认通道配置：TC K 型，10 Hz。 */
static const ch_config_t default_ch_cfg = {
    (uint8_t)CH_TYPE_TC,   /**< type */
    (uint8_t)CH_TC_TYPE_K, /**< tc_type */
    2U,                    /**< rate_code：10 Hz */
    0.0f,                  /**< linear_min（TC 不使用） */
    0.0f,                  /**< linear_max（TC 不使用） */
    0.0f,                  /**< offset */
    1.0f,                  /**< gain */
};

/** @brief 出厂默认 Modbus 从站地址基址。 */
static const uint16_t default_dev_addr = REG_MAP_DEFAULT_DEV_ADDR;

/** @brief 出厂默认校准系数：32 B ch_cal_t，四槽 identity，无头字段。 */
static const ch_cal_t default_ch_cal = {
    {1.0f, 1.0f, 1.0f, 1.0f},
    {0.0f, 0.0f, 0.0f, 0.0f},
};

/** @brief FlashDB 数据库名（仅用于诊断）。 */
#define PARAM_DB_NAME "param"

/** @brief 唯一的参数数据库；归本模块所有，在 param_store_open() 中打开。 */
static struct fdb_kvdb param_db;

/** @brief 参数数据库已成功打开；加载与固化的前置条件。 */
static bool param_db_ok;

/** @brief 参数值类别，供内部加载与提交分派使用。 */
typedef enum {
    VALUE_CFG = 0,
    VALUE_CAL,
    VALUE_ADDR
} value_kind_t;

/** @brief 加载单个参数键时使用的对齐缓冲区。 */
typedef union {
    ch_config_t cfg;
    ch_cal_t cal;
    uint16_t addr;
} load_buffer_t;

/**
 * @brief 默认参数表：键与默认内容的单一来源。
 *
 * 行类型为 fdb_default_kv_node，可被 fdb_kvdb_init() 直接使用。键集合
 * 始终是 8 位置的板级布局，即使实际装配通道更少，因此 SKU 变体保持相同
 * 的 KV 布局。行序为 cfg/ch0..7、dev/addr、cal/ch0..7；cal 预写 32 B ch_cal_t identity 默认，
 * 无头字段；加载失败由 param_store_load_cal() 返回 false，调用方回退 identity
 * 并清除 cal_ok_mask 对应位。
 *
 * 厂商类型迫使节点字段非 const；内容本身仍为 const（.rodata）。初始化器
 * 中的强制转换是与厂商边界上的唯一妥协。数组从不会被写入：
 * fdb_kvdb_init() 在数据库生命周期内保留 kvs 指针，这也是数组为 static
 * 的原因。
 */
static struct fdb_default_kv_node param_defaults[] = {
#define X(pos) {(char*)"cfg/ch" #pos, (void*)&default_ch_cfg, sizeof(default_ch_cfg)},
    BOARD_POSITIONS(X)
#undef X
        {(char*)"dev/addr", (void*)&default_dev_addr, sizeof(default_dev_addr)},
#define X(pos) {(char*)"cal/ch" #pos, (void*)&default_ch_cal, sizeof(default_ch_cal)},
    BOARD_POSITIONS(X)
#undef X
};

/* 警戒：删除 dev/addr 行会让 key_addr() 越界。派生值对派生值：表结构行数
 * 无需手工维护。 */
Q_ASSERT_STATIC((sizeof(param_defaults) / sizeof(param_defaults[0]))
                == ((BOARD_POSITION_COUNT * 2U) + 1U));

/** @brief 单条通道配置行的 KV 键。 */
static const char* key_cfg(uint8_t ch)
{
    return param_defaults[ch].key;
}

/** @brief 设备地址基址行的 KV 键。 */
static const char* key_addr(void)
{
    return param_defaults[BOARD_POSITION_COUNT].key;
}

/** @brief 单条通道校准记录的 KV 键；键名来自默认表的 cal 行。 */
static const char* key_cal(uint8_t ch)
{
    return param_defaults[BOARD_POSITION_COUNT + 1U + ch].key;
}

/**
 * @brief 从参数数据库读取一个键的内容。
 *
 * 负责 fdb_blob 生命周期与 saved.len 契约：FlashDB 即使发生截断也会报告
 * 完整存储长度，0 表示键缺失或该键不可查找（含 CRC 校验失败）。
 * blob.saved.len 预先清零，因为 fdb_blob_make() 不触碰 saved 块。
 * 此处从不用默认值替代；param_store_load_cal() 对 false 统一按校准加载失败处理。
 *
 * @param key 以 NUL 结尾的键。
 * @param buf 目标缓冲区。
 * @param cap @p buf 的容量。
 * @param stored_len 接收完整存储长度（缺失或不可读时为 0）。
 * @return 键存在且可读时返回 true，否则返回 false。
 */
static bool param_read(const char* key, void* buf, size_t cap, size_t* stored_len)
{
    struct fdb_blob blob;

    blob.saved.len = 0U;
    (void)fdb_kv_get_blob(&param_db, key, fdb_blob_make(&blob, buf, cap));
    *stored_len = blob.saved.len;
    return blob.saved.len != 0U;
}

/**
 * @brief 同步固化一个内容到参数数据库。
 *
 * 先写入，然后无条件回读；结果由回读比较决定，绝不由库返回码决定（后者
 * 只用于日志）。这里是“固化 = 写入后回读”的唯一实现处。
 *
 * @param key 以 NUL 结尾的键。
 * @param body 要存储的内容。
 * @param len 内容长度，单位字节。
 * @return 仅当存储字节与请求字节相等时返回 true，否则返回 false。
 * @note 内部调用内容只有通道配置、校准系数与地址基址，均不大于 32 B。
 */
static bool param_commit(const char* key, const void* body, size_t len)
{
    uint8_t verify[sizeof(ch_cal_t)];
    struct fdb_blob blob;
    fdb_err_t st;
    size_t stored_len;

    st = fdb_kv_set_blob(&param_db, key, fdb_blob_make(&blob, body, len));
    /* 供下面的日志行使用；只有回读结果决定固化成败。 */
    (void)st;

    if ( !param_read(key, verify, sizeof(verify), &stored_len)
         || (stored_len != len)
         || (memcmp(verify, body, len) != 0) ) {
        elog_error("modbus_ao", "commit failed: %s (fdb %d, read back %u)",
                   key, (int)st, (unsigned)stored_len);
        return false;
    }
    elog_info("modbus_ao", "commit ok: %s (fdb %d)", key, (int)st);
    return true;
}

/**
 * @brief 按有效镜像执行同值免写与写后回读提交。
 *
 * @param key 以 NUL 结尾的键。
 * @param body 已校验的待存储内容。
 * @param current 有效镜像快照。
 * @param kind 参数类别。
 * @param current_ok 非零表示 current 已固化且可用。
 * @return 对应的 OK、NO_CHANGE 或 ERR。
 */
static param_store_commit_t save_value(const char* key,
                                       const void* body,
                                       const void* current,
                                       value_kind_t kind,
                                       bool current_ok)
{
    bool same = false;
    size_t len;

    if ( !param_db_ok ) {
        return PARAM_STORE_COMMIT_ERR;
    }

    if ( kind == VALUE_CFG ) {
        len = sizeof(ch_config_t);
    } else if ( kind == VALUE_CAL ) {
        len = sizeof(ch_cal_t);
    } else {
        len = sizeof(uint16_t);
    }

    if ( current_ok ) {
        if ( kind == VALUE_CFG ) {
            same = memcmp(current, body, sizeof(ch_config_t)) == 0;
        } else if ( kind == VALUE_CAL ) {
            same = memcmp(current, body, sizeof(ch_cal_t)) == 0;
        } else {
            same = *((const uint16_t*)current) == *((const uint16_t*)body);
        }
        if ( same ) {
            return PARAM_STORE_COMMIT_NO_CHANGE;
        }
    }

    if ( !param_commit(key, body, len) ) {
        return PARAM_STORE_COMMIT_ERR;
    }
    return PARAM_STORE_COMMIT_OK;
}

bool param_store_open(void)
{
    struct fdb_default_kv factory;
    fdb_err_t st;

    /* FlashDB 在 _fdb_init_ex 内自行初始化 FAL，故无需显式 fal_init()；
     * factory 包装是栈上临时变量：厂商按值复制，只保留 kvs 指针。 */
    factory.kvs = param_defaults;
    factory.num = sizeof(param_defaults) / sizeof(param_defaults[0]);
    st          = fdb_kvdb_init(&param_db, PARAM_DB_NAME, BOARD_PARAM_PARTITION,
                                &factory, NULL);
    if ( st != FDB_NO_ERR ) {
        elog_error("modbus_ao", "fdb kvdb init failed (fdb %d)", (int)st);
        param_db_ok = false;
        return false;
    }

    param_db_ok = true;
    return true;
}

/**
 * @brief 读取、校验并复制一个参数值，失败不写输出。
 *
 * @param key 以 NUL 结尾的键。
 * @param out 调用方拥有的输出对象。
 * @param kind 参数类别。
 * @return 键存在、长度与语义均有效时返回 true，否则返回 false。
 */
static bool load_value(const char* key, void* out, value_kind_t kind)
{
    load_buffer_t value;
    const char* size_log;
    size_t stored_len;
    size_t len;
    bool valid;

    if ( kind == VALUE_CFG ) {
        len      = sizeof(ch_config_t);
        size_log = "load size: %s (%u != %u)";
    } else if ( kind == VALUE_CAL ) {
        len      = sizeof(ch_cal_t);
        size_log = "load size %s (%u != %u)";
    } else {
        len      = sizeof(uint16_t);
        size_log = "load size: %s (%u != %u)";
    }

    if ( !param_read(key, &value, len, &stored_len) ) {
        elog_warn("modbus_ao", "load missing: %s", key);
        return false;
    }
    if ( stored_len != len ) {
        elog_warn("modbus_ao", size_log, key,
                  (unsigned)stored_len, (unsigned)len);
        return false;
    }

    if ( kind == VALUE_CFG ) {
        valid = config_validate(&value.cfg);
    } else if ( kind == VALUE_CAL ) {
        valid = ch_cal_validate(&value.cal);
    } else {
        valid = config_addr_valid(value.addr);
    }
    if ( !valid ) {
        if ( kind == VALUE_ADDR ) {
            elog_warn("modbus_ao", "load range: %s (%u)", key, (unsigned)value.addr);
        } else {
            elog_warn("modbus_ao", "load invalid: %s", key);
        }
        return false;
    }

    memcpy(out, &value, len);
    return true;
}

bool param_store_load_cfg(uint8_t ch, ch_config_t* cfg)
{
    return load_value(key_cfg(ch), cfg, VALUE_CFG);
}

bool param_store_load_cal(uint8_t ch, ch_cal_t* cal)
{
    return load_value(key_cal(ch), cal, VALUE_CAL);
}

bool param_store_load_addr(uint16_t* addr)
{
    return load_value(key_addr(), addr, VALUE_ADDR);
}

param_store_commit_t param_store_save_cfg(uint8_t ch,
                                          const ch_config_t* cfg,
                                          const ch_config_t* current,
                                          bool current_ok)
{
    return save_value(key_cfg(ch), cfg, current, VALUE_CFG, current_ok);
}

param_store_commit_t param_store_save_cal(uint8_t ch,
                                          const ch_cal_t* cal,
                                          const ch_cal_t* current,
                                          bool current_ok)
{
    return save_value(key_cal(ch), cal, current, VALUE_CAL, current_ok);
}

param_store_commit_t param_store_save_addr(uint16_t addr,
                                           uint16_t current,
                                           bool current_ok)
{
    return save_value(key_addr(), &addr, &current, VALUE_ADDR, current_ok);
}
