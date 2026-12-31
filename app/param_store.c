/**
 * @file param_store.c
 * @brief FlashDB 参数持久化实现（KV 布局与写事务见 docs/ao/modbus_ao.md）。
 */

#include "param_store.h"

#include <stdbool.h>
#include <string.h>

#include "channel_rules.h"
#include "elog.h"
#include "flashdb.h"
#include "reg_map.h"

/*----------------------------------------------------------------------------*/
/* 内部类型、默认值与状态                                                     */
/*----------------------------------------------------------------------------*/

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

/** @brief 出厂默认通道配置：TC K 型，10 Hz。 */
static const ch_config_t default_ch_cfg = {
    (uint8_t)CH_TYPE_TC,     /**< type */
    (uint8_t)CH_TC_TYPE_K,   /**< tc_type */
    (uint16_t)CH_RATE_10_HZ, /**< rate_code：10 Hz */
    0.0f,                    /**< linear_min（TC 不使用） */
    0.0f,                    /**< linear_max（TC 不使用） */
    0.0f,                    /**< offset */
    1.0f,                    /**< gain */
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

/*----------------------------------------------------------------------------*/
/* 默认参数表                                                                 */
/*----------------------------------------------------------------------------*/

/**
 * @brief 默认参数表，按 cfg/ch0..7、dev/addr、cal/ch0..7 排列。
 *
 * 少装配 SKU 也不删行，cal 预写 32 B identity；损坏键语义见 docs/ao/modbus_ao.md。
 * 厂商节点字段非 const、内容只读，强制转换仅用于厂商接口；表为 static，因为 fdb_kvdb_init() 保留 kvs 指针。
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

/* dev/addr 必须位于 BOARD_POSITION_COUNT，否则 key_addr() 会取错键；行数与布局由断言约束。 */
Q_ASSERT_STATIC((sizeof(param_defaults) / sizeof(param_defaults[0]))
                == ((BOARD_POSITION_COUNT * 2U) + 1U));

/*----------------------------------------------------------------------------*/
/* 内部辅助函数                                                               */
/*----------------------------------------------------------------------------*/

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
 * @brief 读取一个键的内容，不用默认值替代缺失或不可读的键。
 *
 * saved.len 表示完整存储长度，即使读取被 cap 截断；0 表示缺失或不可查找（含 CRC 失败）。
 * 读取前清零 saved.len，因为 fdb_blob_make() 不初始化 saved；坏键语义见 docs/ao/modbus_ao.md。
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
 * 先写入并无条件回读，只有长度与字节一致才成功；库返回码仅用于日志。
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
    /* st 只用于日志，不决定提交结果。 */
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

/** @brief 参数类别对应的固定 KV 值长度（字节）。 */
static size_t value_len(value_kind_t kind)
{
    if ( kind == VALUE_CFG ) {
        return sizeof(ch_config_t);
    }
    if ( kind == VALUE_CAL ) {
        return sizeof(ch_cal_t);
    }
    return sizeof(uint16_t);
}

/** @brief 按参数类别调用值校验器，允许归一化加载缓冲区。 */
static bool validate_value(load_buffer_t* value, value_kind_t kind)
{
    if ( kind == VALUE_CFG ) {
        return channel_cfg_validate(&value->cfg);
    }
    if ( kind == VALUE_CAL ) {
        return channel_cal_validate(&value->cal);
    }
    return channel_cfg_addr_valid(value->addr);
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
    size_t len;

    if ( !param_db_ok ) {
        return PARAM_STORE_COMMIT_ERR;
    }

    len = value_len(kind);
    /* 这里比较固定布局、无填充的 KV 值字节，不是通用结构体比较。 */
    if ( current_ok && (memcmp(current, body, len) == 0) ) {
        return PARAM_STORE_COMMIT_NO_CHANGE;
    }

    if ( !param_commit(key, body, len) ) {
        return PARAM_STORE_COMMIT_ERR;
    }
    return PARAM_STORE_COMMIT_OK;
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

    len = value_len(kind);
    if ( kind == VALUE_CFG ) {
        size_log = "load size: %s (%u != %u)";
    } else if ( kind == VALUE_CAL ) {
        size_log = "load size %s (%u != %u)";
    } else {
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

    if ( !validate_value(&value, kind) ) {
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

/*----------------------------------------------------------------------------*/
/* 公开接口                                                                   */
/*----------------------------------------------------------------------------*/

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
