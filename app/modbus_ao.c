/**
 * @file modbus_ao.c
 * @brief Modbus RTU 从站活动对象：镜像、地址合成与写事务。
 *
 * 本 AO 拥有 Modbus 数据空间的类型化镜像、保持寄存器写事务和协议路由；
 * modbus 核心在本 AO 的执行上下文中直接调用数据空间回调。reg_map 是它
 * 调用的纯线上映射。写事务遵循项目的原子性纪律——校验、带回读验证的同步
 * 固化、然后才更新镜像——固化成功的通道配置以 CONFIG_SET_SIG 发布。参数
 * 持久化由 param_store 拥有。线上从站地址由已固化基址与组合根上电采样并
 * 注入的拨码码合成，运行期不访问 GPIO。
 */

#include "modbus_ao.h"

#include <stdbool.h>
#include <string.h>

#include "channel_rules.h"
#include "elog.h"
#include "float_util.h"
#include "param_store.h"
#include "reg_map.h"

Q_DEFINE_THIS_MODULE("modbus_ao")

/* 由 ISR 事件端口投递的静态事件（QEVT_INITIALIZER，ROM）。 */
static QEvt const frameEvt     = QEVT_INITIALIZER(FRAME_SIG);
static QEvt const txDoneEvt    = QEVT_INITIALIZER(TX_DONE_SIG);
static QEvt const txTimeoutEvt = QEVT_INITIALIZER(TX_TIMEOUT_SIG);

static void publish_cfg(modbus_ao_t* me, uint8_t ch, const ch_config_t* cfg);
static QState modbus_ao_initial(modbus_ao_t* const me, void const* const par);
static QState modbus_ao_serving(modbus_ao_t* const me, QEvt const* const e);

/*----------------------------------------------------------------------------*/
/* 位掩码与故障辅助                                                           */
/*----------------------------------------------------------------------------*/

/** @brief 返回通道号对应的位掩码。 */
static uint8_t channel_bit(uint8_t ch)
{
    return (uint8_t)(1U << ch);
}

/** @brief 锁存写失败故障位并返回从站设备故障异常码（EX 04）。 */
static modbus_slave_exception_t store_failure(modbus_ao_t* me)
{
    me->store.commit_failed = 1U;
    return MODBUS_SLAVE_EX_SLAVE_DEVICE_FAILURE;
}

/*----------------------------------------------------------------------------*/
/* 故障字                                                                     */
/*----------------------------------------------------------------------------*/

/** @brief 合成设备故障字寄存器的值。 */
static uint16_t fault_word(const modbus_ao_t* me)
{
    uint16_t latched     = 0U;
    uint8_t channel_mask = (uint8_t)((1U << BOARD_CHANNEL_COUNT) - 1U);

    if ( me->store.commit_failed != 0U ) {
        latched |= REG_MAP_FAULT_PARAM_WRITE;
    }
    /* b2 仅在存储可用时存在：存储失效时只报 b3。 */
    if ( me->store.db_ok != 0U ) {
        bool load_failed = (me->config.addr_ok == 0U)
                           || ((me->config.cfg_ok_mask & me->config.cal_ok_mask & channel_mask)
                               != channel_mask);

        if ( load_failed ) {
            latched |= REG_MAP_FAULT_PARAM_LOAD;
        }
    }
    if ( me->store.db_ok == 0U ) {
        latched |= REG_MAP_FAULT_FDB_INIT;
    }
    return reg_map_fault_word(me->telemetry.cjc_valid, latched);
}

/*----------------------------------------------------------------------------*/
/* 启动加载                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 把所有键加载进镜像与变化检查基准。
 *
 * 配置键缺失/损坏时通道保持未配置；地址失败回默认 1 并保留加载故障。
 * 校准 KV 值即 32 B ch_cal_t；缺键、不可读或损坏均回恒等并清 cal_ok_mask 位，
 * 不阻断合法配置下发，故障字 b2 随之置位。
 * active_cal 与 config.cal 同时初始化，供本次启动及后续普通改配使用。
 * 空存储首启由默认表物化 cfg/addr/cal，cal 为 identity；加载失败也按 identity 兜底。
 */
static void load_all(modbus_ao_t* me)
{
    uint8_t ch;
    uint16_t addr;

    if ( me->store.db_ok == 0U ) {
        return;
    }

    me->config.cfg_ok_mask = 0U;
    me->config.cal_ok_mask = 0U;
    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        uint8_t bit = channel_bit(ch);

        if ( param_store_load_cfg(ch, &me->config.cfg[ch]) ) {
            me->config.cfg_ok_mask |= bit;
        }
        if ( param_store_load_cal(ch, &me->config.cal[ch]) ) {
            me->config.cal_ok_mask |= bit;
        }
        me->active_cal[ch] = me->config.cal[ch];
    }

    me->config.addr_ok = 0U;
    if ( param_store_load_addr(&addr) ) {
        me->config.addr    = addr;
        me->config.addr_ok = 1U;
    } else {
        me->config.addr = REG_MAP_DEFAULT_DEV_ADDR;
    }
}

/*----------------------------------------------------------------------------*/
/* 校准解锁                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 出厂校准解锁序列的第一魔数（产线内部约定）。 */
#define CAL_UNLOCK_MAGIC_FIRST 0x4341U

/** @brief 出厂校准解锁序列的第二魔数（产线内部约定）。 */
#define CAL_UNLOCK_MAGIC_SECOND 0x4C31U

/** @brief 固定的解锁魔数表；不进入 KV，解锁状态只存在于本 AO 的 RAM。 */
static const uint16_t unlock_words[2] = {
    CAL_UNLOCK_MAGIC_FIRST,
    CAL_UNLOCK_MAGIC_SECOND,
};

#ifdef APP_TEST
uint16_t modbus_ao_cal_unlock_word(uint8_t step)
{
    if ( step > 1U ) {
        return 0U;
    }
    return unlock_words[step];
}
#endif

/*----------------------------------------------------------------------------*/
/* 保持寄存器写事务                                                           */
/*----------------------------------------------------------------------------*/

/** @brief 写入从站地址基址寄存器（保持寄存器 80）。 */
static modbus_slave_exception_t write_dev(modbus_ao_t* me,
                                          const uint8_t* buffer)
{
    uint16_t addr_base = modbus_slave_get_u16(buffer);
    param_store_commit_t st;

    /* 寄存器 80 与 KV 只保存基址；注入的拨码码在 address() 合成线上地址。 */
    if ( !channel_cfg_addr_valid(addr_base) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE;
    }

    st = param_store_save_addr(addr_base, me->config.addr, me->config.addr_ok != 0U);
    if ( st == PARAM_STORE_COMMIT_ERR ) {
        return store_failure(me);
    }
    if ( st == PARAM_STORE_COMMIT_OK ) {
        me->config.addr         = addr_base;
        me->config.addr_ok      = 1U;
        me->store.commit_failed = 0U;
    }
    /* PARAM_STORE_COMMIT_NO_CHANGE：有效镜像已持有请求的值。 */
    return MODBUS_SLAVE_EX_NONE;
}

/** @brief 写入工厂校准解锁控制寄存器（保持寄存器 81）。 */
static modbus_slave_exception_t write_unlock(modbus_ao_t* me,
                                             const uint8_t* buffer)
{
    uint16_t word = modbus_slave_get_u16(buffer);

    if ( me->cal_unlocked == 0U ) {
        if ( word == unlock_words[0] ) {
            me->unlock_step = 1U;
        } else if ( (word == unlock_words[1]) && (me->unlock_step == 1U) ) {
            me->cal_unlocked = 1U;
            me->unlock_step  = 0U;
        } else {
            me->unlock_step = 0U;
        }
    }
    return MODBUS_SLAVE_EX_NONE;
}

/** @brief 写入单通道工厂校准块子区间：合并、校验、固化，仅更新维护镜像。 */
static modbus_slave_exception_t write_cal(modbus_ao_t* me,
                                          uint8_t ch,
                                          uint16_t offset,
                                          uint16_t count,
                                          const uint8_t* buffer)
{
    ch_cal_t cand;
    param_store_commit_t st;

    reg_map_cal_merge(&me->config.cal[ch], offset, buffer, count, &cand);
    if ( !channel_cal_validate(&cand) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE;
    }

    st = param_store_save_cal(ch, &cand, &me->config.cal[ch],
                              (me->config.cal_ok_mask & channel_bit(ch)) != 0U);
    if ( st == PARAM_STORE_COMMIT_ERR ) {
        return store_failure(me);
    }
    me->store.commit_failed = 0U;
    if ( st == PARAM_STORE_COMMIT_OK ) {
        me->config.cal[ch] = cand;
        me->config.cal_ok_mask |= channel_bit(ch);
    }
    return MODBUS_SLAVE_EX_NONE;
}

/** @brief 写入单通道配置块子区间：合并、校验、固化，再更新镜像并发布配置。 */
static modbus_slave_exception_t write_cfg(modbus_ao_t* me,
                                          uint8_t ch,
                                          uint16_t offset,
                                          uint16_t count,
                                          const uint8_t* buffer)
{
    uint8_t bit = channel_bit(ch);
    ch_config_t cand;
    param_store_commit_t st;

    reg_map_ch_merge(&me->config.cfg[ch], offset, buffer, count, &cand);
    if ( !channel_cfg_validate(&cand) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE;
    }

    st = param_store_save_cfg(ch, &cand, &me->config.cfg[ch],
                              (me->config.cfg_ok_mask & bit) != 0U);
    if ( st == PARAM_STORE_COMMIT_ERR ) {
        return store_failure(me);
    }
    if ( st == PARAM_STORE_COMMIT_OK ) {
        me->config.cfg[ch] = cand;
        me->config.cfg_ok_mask |= bit;
        me->store.commit_failed = 0U;
        me->config.applied_mask &= (uint8_t)~bit;
        publish_cfg(me, ch, &cand);
    } else if ( (me->config.applied_mask & bit) == 0U ) {
        /* 已持久化，但通道尚未接受：同值重写即重试触发。 */
        publish_cfg(me, ch, &cand);
    }
    return MODBUS_SLAVE_EX_NONE;
}

/**
 * @brief 保持寄存器写入流水线：校验、固化、然后更新。
 *
 * 配置写入以帧为单位原子：固化成功且回读一致之前，既不更新镜像也不
 * 上报。校准写可覆盖单通道内任意完整寄存器子区间，仅更新镜像与 KV，
 * 不发布运行期配置事件。
 */
static modbus_slave_exception_t holding_write(modbus_ao_t* me,
                                              uint16_t start,
                                              uint16_t count,
                                              const uint8_t* buffer)
{
    reg_map_write_t target;
    modbus_slave_exception_t ex;

    ex = reg_map_holding_write_locate(start, count, me->cal_unlocked != 0U, &target);
    if ( ex != MODBUS_SLAVE_EX_NONE ) {
        return ex;
    }

    switch ( target.kind ) {
        case REG_MAP_WRITE_DEV:
            return write_dev(me, buffer);
        case REG_MAP_WRITE_UNLOCK:
            return write_unlock(me, buffer);
        case REG_MAP_WRITE_CH_CFG:
            return write_cfg(me, target.channel, target.offset, count, buffer);
        case REG_MAP_WRITE_CH_CAL:
            return write_cal(me, target.channel, target.offset, count, buffer);
        default:
            return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
}

/*----------------------------------------------------------------------------*/
/* 数据空间回调                                                               */
/*----------------------------------------------------------------------------*/

static modbus_slave_exception_t coils(void* ctx,
                                      uint16_t start,
                                      uint16_t count,
                                      uint8_t* buffer,
                                      modbus_slave_register_mode_t mode)
{
    (void)ctx;
    (void)start;
    (void)count;
    (void)buffer;
    (void)mode;

    /* 本产品无线圈：该数据空间本身未映射。 */
    return MODBUS_SLAVE_EX_ILLEGAL_FUNCTION;
}

static modbus_slave_exception_t discrete(void* ctx,
                                         uint16_t start,
                                         uint16_t count,
                                         uint8_t* buffer,
                                         modbus_slave_register_mode_t mode)
{
    (void)ctx;
    (void)start;
    (void)count;
    (void)buffer;
    (void)mode;

    return MODBUS_SLAVE_EX_ILLEGAL_FUNCTION;
}

static modbus_slave_exception_t input(void* ctx,
                                      uint16_t start,
                                      uint16_t count,
                                      uint8_t* buffer,
                                      modbus_slave_register_mode_t mode)
{
    modbus_ao_t* me = (modbus_ao_t*)ctx;

    if ( mode != MODBUS_SLAVE_REG_READ ) {
        return MODBUS_SLAVE_EX_ILLEGAL_FUNCTION;
    }
    {
        reg_map_input_view_t view = {
            me->telemetry.value,
            me->telemetry.frontend,
            me->telemetry.status,
            me->telemetry.cjc_temp,
            fault_word(me),
        };
        return reg_map_input_read(&view, start, count, buffer);
    }
}

static modbus_slave_exception_t holding(void* ctx,
                                        uint16_t start,
                                        uint16_t count,
                                        uint8_t* buffer,
                                        modbus_slave_register_mode_t mode)
{
    modbus_ao_t* me = (modbus_ao_t*)ctx;

    /* 锁定只保护写入；保持寄存器读取可跨配置、设备、解锁与校准区。 */
    if ( mode == MODBUS_SLAVE_REG_WRITE ) {
        return holding_write(me, start, count, buffer);
    } else {
        reg_map_holding_view_t view = {
            me->config.cfg,
            me->config.cal,
            me->config.addr,
            me->cal_unlocked,
        };
        return reg_map_holding_read(&view, start, count, buffer);
    }
}

/**
 * @brief 合成当前 Modbus 线上从站地址。
 *
 * 使用构造时注入的拨码码，运行期不访问 GPIO；基址非法时回退为默认 1。
 */
static uint8_t address(void* ctx)
{
    const modbus_ao_t* me = (const modbus_ao_t*)ctx;
    uint16_t base         = me->config.addr;

    if ( !channel_cfg_addr_valid(base) ) {
        base = REG_MAP_DEFAULT_DEV_ADDR;
    }

    return (uint8_t)(base + (uint16_t)me->dip_code);
}

/*----------------------------------------------------------------------------*/
/* 配置发布                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 发布 CONFIG_SET_SIG；cfg 为新配置，cal 固定取本次启动 active_cal。
 *
 * 启动加载与保持寄存器写流水线都使用它；param_store_save_cal() 不更新
 * active_cal，因此普通改配、同值重试不会让新校准系数提前生效。
 */
static void publish_cfg(modbus_ao_t* me,
                        uint8_t ch,
                        const ch_config_t* cfg)
{
    config_set_evt_t* evt = Q_NEW(config_set_evt_t, CONFIG_SET_SIG);

    evt->ch  = ch;
    evt->cfg = *cfg;
    evt->cal = me->active_cal[ch];
    QACTIVE_PUBLISH(&evt->super, Q_ACTIVE_UPCAST(me));
}

/*----------------------------------------------------------------------------*/
/* ISR 事件端口                                                               */
/*----------------------------------------------------------------------------*/

static void on_frame(void* ctx)
{
    modbus_ao_t* me = (modbus_ao_t*)ctx;

    QACTIVE_POST(Q_ACTIVE_UPCAST(me), &frameEvt, (void*)0);
}

static void on_sent(void* ctx)
{
    modbus_ao_t* me = (modbus_ao_t*)ctx;

    QACTIVE_POST(Q_ACTIVE_UPCAST(me), &txDoneEvt, (void*)0);
}

static void on_timeout(void* ctx)
{
    modbus_ao_t* me = (modbus_ao_t*)ctx;

    QACTIVE_POST(Q_ACTIVE_UPCAST(me), &txTimeoutEvt, (void*)0);
}

/*----------------------------------------------------------------------------*/
/* 诊断                                                                       */
/*----------------------------------------------------------------------------*/

/** @brief 两次队列水位诊断之间的 CJC 心跳数。 */
#define MODBUS_AO_DIAG_PERIOD_HEARTBEATS 60U

/**
 * @brief 上报每个已启动 AO 事件队列的低水位。
 *
 * docs/qp-application-design.md 第 7 节的容量论证依赖调度性质（QV 每次
 * 激活派发一个事件，且 AoModbus 是最高优先级订阅者），而不依赖队列余量；
 * 本诊断把该论证变成实测证据。getQueueMin 报告自启动以来见过的最小空闲
 * 空间——启动突发与 8×100 Hz 长跑都在每个 AO 的一个数字里留下痕迹。
 */
static void report_queue_watermarks(const modbus_ao_t* me)
{
    uint8_t prio;

    elog_debug("modbus_ao", "tx done=%u timeout=%u",
               (unsigned)me->diag.tx_done_cnt, (unsigned)me->diag.tx_timeout_cnt);

    for ( prio = (uint8_t)APP_PRIO_CH_FIRST; prio <= (uint8_t)APP_PRIO_MODBUS; ++prio ) {
        uint16_t const min_free = QActive_getQueueMin(prio);

        if ( min_free != 0xFFFFU ) { /* 未启动的 AO 返回哨兵值 */
            elog_debug("modbus_ao", "qmin prio=%u free=%u",
                       (unsigned)prio, (unsigned)min_free);
        }
    }
}

/*----------------------------------------------------------------------------*/
/* 构造                                                                       */
/*----------------------------------------------------------------------------*/

/** @brief 报告从站 ID 的载荷；无每实例状态。 */
static const uint8_t additional[] = "8CH-AI-RTU";

/** @brief 由功能码 0x11 上报的身份。 */
static const modbus_slave_identity_t identity = {
    0xFFU,                              /**< slave_id */
    1U,                                 /**< is_running */
    additional,                         /**< additional */
    (uint16_t)(sizeof(additional) - 1U) /**< additional_length */
};

void modbus_ao_ctor(modbus_ao_t* me,
                    modbus_slave_t* slave,
                    const modbus_slave_config_t* slave_cfg,
                    uint8_t dip_code)
{
    uint8_t ch;
    modbus_slave_config_t config;
    modbus_slave_port_event_t ev;

    /* 两半都必需：从站核心在本步构建。 */
    Q_ASSERT(slave != NULL);
    Q_ASSERT(slave_cfg != NULL);

    QActive_ctor(&me->super, Q_STATE_CAST(&modbus_ao_initial));

    me->slave               = slave;
    me->dip_code            = dip_code;
    me->cal_unlocked        = 0U;
    me->unlock_step         = 0U;
    me->store.db_ok         = 0U;
    me->store.commit_failed = 0U;
    me->config.cfg_ok_mask  = 0U;
    me->config.cal_ok_mask  = 0U;
    me->config.applied_mask = 0U;
    me->config.addr         = REG_MAP_DEFAULT_DEV_ADDR;
    me->config.addr_ok      = 0U;
    me->telemetry.cjc_temp  = 0.0f;
    me->telemetry.cjc_valid = 0U;
    me->diag.tx_done_cnt    = 0U;
    me->diag.tx_timeout_cnt = 0U;
    me->diag.hb_ctr         = 0U;

    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        /* 在首条 MEASURE_SIG 之前，通道上报“未配置”，值为规范 NaN。 */
        memset(&me->config.cfg[ch], 0, sizeof(me->config.cfg[ch]));
        channel_cal_identity(&me->config.cal[ch]);
        channel_cal_identity(&me->active_cal[ch]);
        me->telemetry.value[ch]    = float_quiet_nan();
        me->telemetry.frontend[ch] = float_quiet_nan();
        me->telemetry.status[ch]   = CH_STATUS_UNCONFIGURED;
    }

    /* 参数数据库在此打开，加载在初始转换中执行；
     * 打开失败由 param_store 记录日志。 */
    me->store.db_ok = param_store_open() ? 1U : 0U;

    /* 本模块拥有配置中的回调与身份半边；核心会复制该表，实例内的副本
     * 才是生效的那份。 */
    config                             = *slave_cfg;
    config.callbacks.ctx               = me;
    config.callbacks.coils             = &coils;
    config.callbacks.discrete_inputs   = &discrete;
    config.callbacks.holding_registers = &holding;
    config.callbacks.input_registers   = &input;
    config.callbacks.address           = &address;
    config.identity                    = identity;
    if ( modbus_slave_ctor(slave, &config) != MODBUS_SLAVE_OK ) {
        /* 缺陷：配置在装配时已核验。 */
        Q_ERROR();
    }

    /* 核心会复制该端口；此时核心仍处于停止态。 */
    ev.ctx               = me;
    ev.on_frame_received = on_frame;
    ev.on_frame_sent     = on_sent;
    ev.on_tx_timeout     = on_timeout;
    (void)modbus_slave_set_event_port(slave, &ev);
}

/*----------------------------------------------------------------------------*/
/* 状态机                                                                     */
/*----------------------------------------------------------------------------*/

/**
 * @brief 顶层初始转换：启动加载，然后进入服务。
 *
 * 在 QActive_start() 内、QF_run() 之前执行：发布已加载的配置时，每个
 * 通道都已启动并完成订阅。
 */
static QState modbus_ao_initial(modbus_ao_t* const me, void const* const par)
{
    uint8_t ch;

    Q_UNUSED_PAR(par);

    /* 订阅在初始转换中完成（QP/C 示例风格）。 */
    QActive_subscribe(Q_ACTIVE_UPCAST(me), MEASURE_SIG);
    QActive_subscribe(Q_ACTIVE_UPCAST(me), CJC_SIG);
    QActive_subscribe(Q_ACTIVE_UPCAST(me), CFG_APPLIED_SIG);

    load_all(me);
    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        if ( (me->config.cfg_ok_mask & channel_bit(ch)) != 0U ) {
            publish_cfg(me, ch, &me->config.cfg[ch]);
        }
    }

    return Q_TRAN(&modbus_ao_serving);
}

/**
 * @brief Serving：核心启动后的常驻服务状态。
 */
static QState modbus_ao_serving(modbus_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            if ( modbus_slave_start(me->slave) != MODBUS_SLAVE_OK ) {
                /* 板级缺陷；端口在构造时已核验。 */
                Q_ERROR();
            }
            status = Q_HANDLED();
            break;
        }
        case FRAME_SIG: {
            (void)modbus_slave_advance(me->slave);
            status = Q_HANDLED();
            break;
        }
        case TX_DONE_SIG: {
            ++me->diag.tx_done_cnt;
            status = Q_HANDLED();
            break;
        }
        case TX_TIMEOUT_SIG: {
            ++me->diag.tx_timeout_cnt;
            status = Q_HANDLED();
            break;
        }
        case MEASURE_SIG: {
            measure_evt_t const* m = Q_EVT_CAST(measure_evt_t);

            me->telemetry.value[m->ch]    = m->value;
            me->telemetry.frontend[m->ch] = m->frontend;
            me->telemetry.status[m->ch]   = m->status;
            status                        = Q_HANDLED();
            break;
        }
        case CFG_APPLIED_SIG: {
            cfg_applied_evt_t const* evt = Q_EVT_CAST(cfg_applied_evt_t);

            if ( evt->ch < BOARD_CHANNEL_COUNT ) {
                if ( evt->applied != 0U ) {
                    me->config.applied_mask |= channel_bit(evt->ch);
                } else {
                    me->config.applied_mask &= (uint8_t)~channel_bit(evt->ch);
                }
            }
            status = Q_HANDLED();
            break;
        }
        case CJC_SIG: {
            cjc_evt_t const* cjc = Q_EVT_CAST(cjc_evt_t);

            me->telemetry.cjc_temp  = cjc->temp_c;
            me->telemetry.cjc_valid = cjc->valid;

            /* 1 Hz 心跳同时充当诊断节拍。 */
            ++me->diag.hb_ctr;
            if ( me->diag.hb_ctr >= MODBUS_AO_DIAG_PERIOD_HEARTBEATS ) {
                me->diag.hb_ctr = 0U;
                report_queue_watermarks(me);
            }
            status = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&QHsm_top);
            break;
        }
    }
    return status;
}
