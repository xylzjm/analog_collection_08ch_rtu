/**
 * @file channel_ao.c
 * @brief 通道采集活动对象状态机（QHsm，手写）。
 *
 * 改配在结构上被隔离（docs/ao/channel_ao.md 第 6 节）：CONFIG_SET_SIG 先
 * 撤防定时器、缓存待应用配置、投递 APPLY_SIG 并转入 Unconfigured；真正的
 * configure() 在下一个派发中执行，因此任何迟到的定时器事件都会落入
 * Unconfigured 并在那里被忽略。
 */

#include <string.h>

#include "channel_ao.h"

#include "analog_input_board.h"
#include "elog.h"

Q_DEFINE_THIS_MODULE("channel_ao")

/** @brief 改配重入事件；由全部八个实例共享。 */
static QEvt const applyEvt = QEVT_INITIALIZER(APPLY_SIG);

/* 通道类型码必须与 analog_input_type_t 的编码一致。 */
Q_ASSERT_STATIC((int)CH_TYPE_TC == (int)ANALOG_INPUT_TYPE_THERMOCOUPLE);
Q_ASSERT_STATIC((int)CH_TYPE_PT100 == (int)ANALOG_INPUT_TYPE_PT100);
Q_ASSERT_STATIC((int)CH_TYPE_4_20MA == (int)ANALOG_INPUT_TYPE_4_20MA);
Q_ASSERT_STATIC((int)CH_TYPE_0_10V == (int)ANALOG_INPUT_TYPE_0_10V);

/* 热电偶分度类型码同样必须与驱动编码一致。“无”哨兵值有意不同
 * （CH_TC_TYPE_NONE 是寄存器编码的 0xFF，驱动用 -1），由 apply_pending()
 * 转换。 */
Q_ASSERT_STATIC((int)CH_TC_TYPE_B == (int)ANALOG_INPUT_THERMOCOUPLE_TYPE_B);
Q_ASSERT_STATIC((int)CH_TC_TYPE_E == (int)ANALOG_INPUT_THERMOCOUPLE_TYPE_E);
Q_ASSERT_STATIC((int)CH_TC_TYPE_J == (int)ANALOG_INPUT_THERMOCOUPLE_TYPE_J);
Q_ASSERT_STATIC((int)CH_TC_TYPE_K == (int)ANALOG_INPUT_THERMOCOUPLE_TYPE_K);
Q_ASSERT_STATIC((int)CH_TC_TYPE_N == (int)ANALOG_INPUT_THERMOCOUPLE_TYPE_N);
Q_ASSERT_STATIC((int)CH_TC_TYPE_R == (int)ANALOG_INPUT_THERMOCOUPLE_TYPE_R);
Q_ASSERT_STATIC((int)CH_TC_TYPE_S == (int)ANALOG_INPUT_THERMOCOUPLE_TYPE_S);
Q_ASSERT_STATIC((int)CH_TC_TYPE_T == (int)ANALOG_INPUT_THERMOCOUPLE_TYPE_T);

/** @brief 各速率码对应的采样速率，单位 mHz（板级档位表）。 */
static const uint32_t rate_millihz_table[CH_CONFIG_RATE_CODE_COUNT] = {
#define X(rate_name, millihertz) millihertz,
    APP_RATE_LIST(X)
#undef X
};

static QState channel_ao_initial(channel_ao_t* const me, void const* const par);
static QState channel_ao_root(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_unconfigured(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_working(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_detecting(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_settling(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_measuring(channel_ao_t* const me, QEvt const* const e);

/**
 * @brief 判断该输入类型是否走断线检测循环。
 */
static bool detectable(const channel_ao_t* me)
{
    return (me->cfg.type == (uint8_t)CH_TYPE_TC)
           || (me->cfg.type == (uint8_t)CH_TYPE_PT100);
}

/**
 * @brief 把断线检查结果映射为通道状态码。
 *
 * 断线状态参数使用 analog_input_wire_status_t 编码。
 *
 * @return 正常返回 0；热电偶断线一律返回 2；PT100 可分辨断线返回 3/4；
 *         PT100 不可分辨断线（前端契约违约）、不可检测的类型或未知断线码
 *         返回 6。
 */
static uint16_t wire_status_code(uint8_t cfg_type,
                                 uint8_t wire_status)
{
    if ( wire_status == (uint8_t)ANALOG_INPUT_WIRE_NORMAL ) {
        return (uint16_t)CH_STATUS_OK;
    }

    if ( cfg_type == (uint8_t)CH_TYPE_TC ) {
        /* 热电偶回路无法报告是哪根线开路。 */
        return (uint16_t)CH_STATUS_TC_BREAK;
    }

    if ( cfg_type == (uint8_t)CH_TYPE_PT100 ) {
        if ( wire_status == (uint8_t)ANALOG_INPUT_WIRE_BROKEN_LEAD ) {
            return (uint16_t)CH_STATUS_RTD_LEAD_BREAK;
        }
        if ( wire_status == (uint8_t)ANALOG_INPUT_WIRE_BROKEN_RETURN ) {
            return (uint16_t)CH_STATUS_RTD_RETURN_BREAK;
        }
    }

    /* PT100 不可分辨断线或不可检测类型：前端契约违约。 */
    return (uint16_t)CH_STATUS_HW_ERROR;
}

/** @brief 速率码对应的采样速率，单位毫赫兹（无效码返回 0）。 */
static uint32_t rate_millihz(uint16_t code)
{
    if ( code > CH_CONFIG_RATE_CODE_MAX ) {
        return 0U;
    }
    return rate_millihz_table[code];
}

/**
 * @brief 速率码对应的采样周期，单位 1 ms tick：ceil(1e6 / rate_mhz)。
 *
 * 向上取整使实际速率不高于标称速率。
 */
static uint32_t rate_ticks(uint16_t code)
{
    uint32_t mhz = rate_millihz(code);

    if ( mhz == 0U ) {
        return 0U;
    }
    return (1000000U + mhz - 1U) / mhz;
}

/**
 * @brief 发布一条 MEASURE_SIG 事件（故障码时值为冻结值）。
 */
static void publish(channel_ao_t* me, float value, uint16_t status)
{
    measure_evt_t* evt = Q_NEW(measure_evt_t, MEASURE_SIG);

    evt->ch     = me->ch;
    evt->value  = value;
    evt->status = status;
    QACTIVE_PUBLISH(&evt->super, Q_ACTIVE_UPCAST(me));
}

/**
 * @brief 为本通道发布一条 CFG_APPLIED_SIG 接受事件。
 */
static void publish_applied(channel_ao_t* me)
{
    cfg_applied_evt_t* evt = Q_NEW(cfg_applied_evt_t, CFG_APPLIED_SIG);

    evt->ch = me->ch;
    QACTIVE_PUBLISH(&evt->super, Q_ACTIVE_UPCAST(me));
}

/*----------------------------------------------------------------------------*/
/* 应用层日志                                                                 */
/*----------------------------------------------------------------------------*/

/* 本专区是 channel_ao 全部格式串与日志状态变更的唯一所在地，业务代码只调用
 * log_* 钩子；日志点清单、统计窗字段与 val 读法见 docs/ao/channel_ao.md 第 9 节。 */

/* 节流计数为 uint16_t：N 必须落在 1..65535。 */
Q_ASSERT_STATIC((CHANNEL_AO_LOG_MEAS_N >= 1) && (CHANNEL_AO_LOG_MEAS_N <= 65535));

/* 输入端 LSB 标尺（pV/码）：内部参考 2.5 V、24 位满量程 ±2^23 码；电压/电流
 * 通道经 5:1 输入衰减，PGA 增益 TC 32 / PT100 8 / 4-20 mA 2 / 0-10 V 1：
 * round(2.5e12 × 衰减 / (2^23 × 增益))，按 ch_type_t 编码排列。 */
static const uint32_t lsb_pv_per_cnt[] = {
    9313U,   /* CH_TYPE_TC：衰减 1，增益 32 */
    37253U,  /* CH_TYPE_PT100：衰减 1，增益 8 */
    745058U, /* CH_TYPE_4_20MA：衰减 5，增益 2 */
    1490116U /* CH_TYPE_0_10V：衰减 5，增益 1 */
};

/**
 * @brief 温度 × 1000 向零截断转 mC 整数，int32 饱和钳位。
 *
 * 仅供冷端变更检测量化比较，不参与打印（打印直打 %.5f）。
 */
static int32_t milli(float v)
{
    float m = v * 1000.0f;

    if ( m >= 2147483647.0f ) {
        return INT32_MAX;
    }
    if ( m <= -2147483648.0f ) {
        return INT32_MIN;
    }
    return (int32_t)m;
}

/**
 * @brief 掩码门控：本通道日志是否允许输出与记账（CHANNEL_AO_LOG_MASK）。
 */
static bool log_allowed(const channel_ao_t* me)
{
    return (CHANNEL_AO_LOG_MASK & (1U << me->ch)) != 0U;
}

/**
 * @brief 整体清零日志状态（构造与改配隔离共用）。
 *
 * 冷端变更检测复位为哨兵：首拍（改配后首拍同理）必报一次冷端状态，
 * 堵住“冷端恒坏、温度 0”整条不出行的盲区。
 */
static void log_clear(channel_ao_t* me)
{
    memset(&me->log, 0, sizeof(me->log));
    me->log.cjc_mc = INT32_MIN;
}

/**
 * @brief 记录一次读结果（日志点 8）：失败计 streak 并告警，成功清零。
 */
static void log_read(channel_ao_t* me, analog_input_status_t st)
{
    if ( !log_allowed(me) ) {
        return;
    }

    if ( st == ANALOG_INPUT_OK ) {
        me->log.read_streak = 0U;
        return;
    }

    if ( me->log.read_streak < 0xFFU ) {
        ++me->log.read_streak;
    }
    elog_warn("channel_ao", "ch%u read fail st=%d streak=%u",
              (unsigned)me->ch, (int)st, (unsigned)me->log.read_streak);
}

/**
 * @brief 窗内累计一个样点的滤波前/后码（日志点 2 的数据侧）。
 *
 * 准入与滤波窗一致；win_n 到 CHANNEL_AO_LOG_WIN_MAX 后该样点不入窗，
 * 计数与累加和绝不回绕。
 */
static void log_window_add(channel_ao_t* me, int32_t raw, int32_t filt)
{
#if ( CHANNEL_AO_LOG_MEAS != 0 )
    if ( !log_allowed(me) ) {
        return;
    }
    if ( me->log.win_n >= CHANNEL_AO_LOG_WIN_MAX ) {
        return;
    }

    if ( me->log.win_n == 0U ) {
        /* win_n 归零后的首样点播种窗内极值。 */
        me->log.raw_min  = raw;
        me->log.raw_max  = raw;
        me->log.filt_min = filt;
        me->log.filt_max = filt;
    } else {
        if ( raw < me->log.raw_min ) {
            me->log.raw_min = raw;
        }
        if ( raw > me->log.raw_max ) {
            me->log.raw_max = raw;
        }
        if ( filt < me->log.filt_min ) {
            me->log.filt_min = filt;
        }
        if ( filt > me->log.filt_max ) {
            me->log.filt_max = filt;
        }
    }
    me->log.raw_sum += raw;
    me->log.filt_sum += filt;
    ++me->log.win_n;
#else
    (void)me;
    (void)raw;
    (void)filt;
#endif
}

/**
 * @brief 记录一个完整样点三值（日志点 1）：每 CHANNEL_AO_LOG_MEAS_N 样点一行。
 */
static void log_sample(channel_ao_t* me, int32_t raw, int32_t filt, float value)
{
#if ( CHANNEL_AO_LOG_MEAS != 0 )
    if ( !log_allowed(me) ) {
        return;
    }

    ++me->log.tick_n;
    if ( me->log.tick_n < (uint16_t)CHANNEL_AO_LOG_MEAS_N ) {
        return;
    }
    me->log.tick_n = 0U;
    elog_debug("ch_meas", "ch%u raw=%d filt=%d val=%.5f",
               (unsigned)me->ch, (int)raw, (int)filt, (double)value);
#else
    (void)me;
    (void)raw;
    (void)filt;
    (void)value;
#endif
}

/**
 * @brief 输出并清零 1 Hz 统计窗（日志点 2，挂 CJC 心跳触发）。
 */
static void log_window_flush(channel_ao_t* me)
{
#if ( CHANNEL_AO_LOG_MEAS != 0 )
    if ( !log_allowed(me) ) {
        return;
    }
    if ( me->log.win_n == 0U ) {
        /* 窗空不出行。 */
        return;
    }

    elog_info("ch_meas",
              "ch%u n=%u raw[%d..%d] pp=%d raw_avg=%.5f filt[%d..%d] filt_avg=%.5f",
              (unsigned)me->ch, (unsigned)me->log.win_n,
              (int)me->log.raw_min, (int)me->log.raw_max,
              (int)(me->log.raw_max - me->log.raw_min),
              (double)me->log.raw_sum / (double)me->log.win_n,
              (int)me->log.filt_min, (int)me->log.filt_max,
              (double)me->log.filt_sum / (double)me->log.win_n);

    me->log.win_n    = 0U;
    me->log.raw_min  = 0;
    me->log.raw_max  = 0;
    me->log.raw_sum  = 0;
    me->log.filt_min = 0;
    me->log.filt_max = 0;
    me->log.filt_sum = 0;
#else
    (void)me;
#endif
}

/**
 * @brief 记录配置生效（日志点 3/4：迁移行 + LSB 标尺）。
 */
static void log_config_ok(channel_ao_t* me)
{
    if ( !log_allowed(me) ) {
        return;
    }

    elog_debug("channel_ao", "ch%u configured: type=%u rate=%u",
               (unsigned)me->ch, (unsigned)me->cfg.type,
               (unsigned)me->cfg.rate_code);

    if ( me->cfg.type
         < (uint8_t)(sizeof(lsb_pv_per_cnt) / sizeof(lsb_pv_per_cnt[0])) ) {
        elog_info("channel_ao", "ch%u LSB=%u pV/cnt",
                  (unsigned)me->ch, (unsigned)lsb_pv_per_cnt[me->cfg.type]);
    }
}

/**
 * @brief 记录进入周期采样（日志点 5）。
 */
static void log_measuring(channel_ao_t* me, uint32_t period_ms)
{
    if ( !log_allowed(me) ) {
        return;
    }

    elog_info("channel_ao", "ch%u measuring: period=%u ms",
              (unsigned)me->ch, (unsigned)period_ms);
}

/**
 * @brief 记录改配隔离并整体清零日志状态（日志点 6）。
 */
static void log_reconfig(channel_ao_t* me)
{
    log_clear(me);
    if ( !log_allowed(me) ) {
        return;
    }

    elog_debug("channel_ao", "ch%u reconfig isolated", (unsigned)me->ch);
}

/**
 * @brief 记录冷端状态变化（日志点 7）：与上次记录值比较，变化才输出。
 */
static void log_cjc(channel_ao_t* me, uint8_t valid, float temp_c)
{
    int32_t mc = milli(temp_c);

    if ( !log_allowed(me) ) {
        return;
    }
    if ( (me->log.cjc_valid == valid) && (me->log.cjc_mc == mc) ) {
        return;
    }

    me->log.cjc_valid = valid;
    me->log.cjc_mc    = mc;
    elog_info("channel_ao", "ch%u cjc valid=%u temp=%.5f",
              (unsigned)me->ch, (unsigned)valid, (double)temp_c);
}

/**
 * @brief 记录转换失败（日志点 9）：code 为滤波后码。
 */
static void log_convert_fail(channel_ao_t* me, int32_t code)
{
    if ( !log_allowed(me) ) {
        return;
    }

    elog_warn("channel_ao", "ch%u convert fail code=%d",
              (unsigned)me->ch, (int)code);
}

/**
 * @brief 记录配置失败（日志点 10）。
 */
static void log_config_fail(channel_ao_t* me,
                            analog_input_status_t st,
                            uint8_t type,
                            uint16_t rate_code)
{
    if ( !log_allowed(me) ) {
        return;
    }

    elog_warn("channel_ao", "ch%u config fail st=%d type=%u rate=%u",
              (unsigned)me->ch, (int)st, (unsigned)type, (unsigned)rate_code);
}

/**
 * @brief 记录断线揭示（日志点 11）：迁移自原断线日志行，级别不变。
 */
static void log_wire_break(channel_ao_t* me, uint16_t code)
{
    if ( !log_allowed(me) ) {
        return;
    }

    elog_debug("channel_ao", "ch%u wire break: %u",
               (unsigned)me->ch, (unsigned)code);
}

/**
 * @brief 记录断线检查失败（日志点 12）。
 */
static void log_wire_check_fail(channel_ao_t* me, analog_input_status_t st)
{
    if ( !log_allowed(me) ) {
        return;
    }

    elog_warn("channel_ao", "ch%u wire check fail st=%d",
              (unsigned)me->ch, (int)st);
}

/**
 * @brief 一次采样步骤：读取、滤波、转换、发布。
 */
static void do_sample(channel_ao_t* me)
{
    analog_input_conversion_context_t ctx;
    analog_input_status_t st;
    int32_t code;
    int32_t raw;
    float value;

    if ( me->wire != (uint8_t)ANALOG_INPUT_WIRE_NORMAL ) {
        /* 值冻结，断线判定维持到下一次检查。 */
        publish(me, me->last_value,
                wire_status_code(me->cfg.type, me->wire));
        return;
    }

    st = analog_input_read_sample(me->input, &code);
    log_read(me, st);
    if ( st != ANALOG_INPUT_OK ) {
        publish(me, me->last_value, (uint16_t)CH_STATUS_HW_ERROR);
        return;
    }

    if ( (me->cfg.type == (uint8_t)CH_TYPE_TC) && (me->cjc_valid == 0U) ) {
        publish(me, me->last_value, (uint16_t)CH_STATUS_NO_CJC);
        return;
    }

    /* 三道前置检查全过的样点才进窗；convert 失败的样点已进窗（超量程
     * 恢复更快），故障早退分支与冻结值永不进窗。滤波前码必须在推入之前
     * 捕获（日志点 1 的 raw）。 */
    raw  = code;
    code = channel_filter_push(&me->filt, code);
    log_window_add(me, raw, code);

    ctx.cold_junction = me->cjc_temp;
    ctx.linear_min    = me->cfg.linear_min;
    ctx.linear_max    = me->cfg.linear_max;
    ctx.gain          = me->cfg.gain;
    ctx.offset        = me->cfg.offset;

    if ( analog_input_convert(me->input, code, &ctx, &value) != ANALOG_INPUT_OK ) {
        log_convert_fail(me, code);
        publish(me, me->last_value, (uint16_t)CH_STATUS_OUT_OF_RANGE);
        return;
    }

    me->last_value = value;
    log_sample(me, raw, code, value);
    publish(me, value, (uint16_t)CH_STATUS_OK);
}

/**
 * @brief 应用待生效配置：APPLY_SIG 重入步骤。
 *
 * @return 驱动接受该配置时返回 true。
 */
static bool apply_pending(channel_ao_t* me)
{
    analog_input_config_t acfg;
    analog_input_status_t st;
    uint32_t delay = 0U;

    acfg.type                = (analog_input_type_t)me->pending.type;
    acfg.thermocouple_type   = (me->pending.type == (uint8_t)CH_TYPE_TC)
                                   ? (analog_input_thermocouple_type_t)me->pending.tc_type
                                   : ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE;
    acfg.sample_rate_millihz = rate_millihz(me->pending.rate_code);

    st = analog_input_configure(me->input, &acfg, &delay);
    if ( st != ANALOG_INPUT_OK ) {
        /* 合法异常：上报并保持未配置，直到被重新写入。 */
        log_config_fail(me, st, me->pending.type, me->pending.rate_code);
        publish(me, me->last_value, (uint16_t)CH_STATUS_HW_ERROR);
        return false;
    }

    me->cfg       = me->pending;
    me->settle_ms = delay;
    /* 改配必复位（含换类型/换速率）：防跨量程脏窗口残留，α 随速率重算。 */
    channel_filter_init(&me->filt, rate_millihz(me->cfg.rate_code));
    publish_applied(me);
    log_config_ok(me);
    return true;
}

void channel_ao_ctor(channel_ao_t* me,
                     uint8_t ch,
                     analog_input_t* input)
{
    QActive_ctor(&me->super, Q_STATE_CAST(&channel_ao_initial));
    QTimeEvt_ctorX(&me->te_sample, Q_ACTIVE_UPCAST(me), SAMPLE_SIG, 0U);
    QTimeEvt_ctorX(&me->te_settle, Q_ACTIVE_UPCAST(me), SETTLE_SIG, 0U);
    QTimeEvt_ctorX(&me->te_break, Q_ACTIVE_UPCAST(me), BREAK_WINDOW_SIG, 0U);

    me->input = input;
    Q_ASSERT(me->input != NULL);

    me->ch = ch;
    Q_ASSERT(ch < BOARD_CHANNEL_COUNT);
    me->cjc_temp   = 0.0f;
    me->last_value = 0.0f;
    me->settle_ms  = 0U;
    me->cjc_valid  = 0U;
    me->wire       = (uint8_t)ANALOG_INPUT_WIRE_NORMAL;

    /* 在测量路径被使用之前由 CONFIG_SET_SIG 填充。 */
    me->cfg.type       = (uint8_t)CH_TYPE_TC;
    me->cfg.tc_type    = CH_TC_TYPE_NONE;
    me->cfg.rate_code  = 0U;
    me->cfg.linear_min = 0.0f;
    me->cfg.linear_max = 0.0f;
    me->cfg.offset     = 0.0f;
    me->cfg.gain       = 1.0f;
    me->pending        = me->cfg;
    /* 滤波参数编译期固定；α 按速率现算，apply 成功时还会复位重算。 */
    channel_filter_init(&me->filt, rate_millihz(me->cfg.rate_code));
    log_clear(me);
}

/**
 * @brief 顶层初始转换：订阅并驻留。
 *
 * 这里不发布状态 1：启动加载的发布将早于 AoModbus 的订阅而被丢弃。镜像
 * 初值（status = 1）才是该机制（docs/ao/channel_ao.md）。
 */
static QState channel_ao_initial(channel_ao_t* const me, void const* const par)
{
    Q_UNUSED_PAR(par);

    /* 订阅在初始转换中完成（QP/C 示例风格）。 */
    QActive_subscribe(Q_ACTIVE_UPCAST(me), CONFIG_SET_SIG);
    QActive_subscribe(Q_ACTIVE_UPCAST(me), CJC_SIG);

    return Q_TRAN(&channel_ao_unconfigured);
}

/**
 * @brief 根状态：所有状态共有的处理。
 */
static QState channel_ao_root(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case CJC_SIG: {
            cjc_evt_t const* cjc = Q_EVT_CAST(cjc_evt_t);

            /* 心跳触发统计窗输出（打完清零），再记录冷端状态变化。 */
            log_window_flush(me);
            log_cjc(me, cjc->valid, cjc->temp_c);
            me->cjc_temp  = cjc->temp_c;
            me->cjc_valid = cjc->valid;
            status        = Q_HANDLED();
            break;
        }
        default: {
            status = Q_SUPER(&QHsm_top);
            break;
        }
    }
    return status;
}

/**
 * @brief Unconfigured：无生效配置，改配闸门。
 *
 * 唯一出边是 APPLY_SIG。此处从不 arm 定时器，因此迟到的定时器事件必然
 * 落入本状态并被忽略（channel_ao.md 第 6 节）。
 */
static QState channel_ao_unconfigured(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            /* 无条件撤防；撤防已停止的定时器无副作用。 */
            (void)QTimeEvt_disarm(&me->te_sample);
            (void)QTimeEvt_disarm(&me->te_settle);
            (void)QTimeEvt_disarm(&me->te_break);
            status = Q_HANDLED();
            break;
        }
        case CONFIG_SET_SIG: {
            if ( Q_EVT_CAST(config_set_evt_t)->ch == me->ch ) {
                me->pending = Q_EVT_CAST(config_set_evt_t)->cfg;
                QACTIVE_POST(Q_ACTIVE_UPCAST(me), &applyEvt, Q_ACTIVE_UPCAST(me));
            }
            /* 连续改配合并到最新的待应用配置。 */
            status = Q_HANDLED();
            break;
        }
        case APPLY_SIG: {
            if ( apply_pending(me) ) {
                /* 成功后经 Working 重入测量路径。 */
                status = Q_TRAN(&channel_ao_working);
            } else {
                /* 失败：上报状态 6（在内部完成）并等待。 */
                status = Q_HANDLED();
            }
            break;
        }
        default: {
            status = Q_SUPER(&channel_ao_root);
            break;
        }
    }
    return status;
}

/**
 * @brief Working：配置已生效并运行中；改配的公共入口。
 */
static QState channel_ao_working(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_INIT_SIG: {
            /* 初始目标由已配置的输入类型决定。 */
            status = detectable(me)
                         ? Q_TRAN(&channel_ao_detecting)
                         : Q_TRAN(&channel_ao_settling);
            break;
        }
        case CONFIG_SET_SIG: {
            if ( Q_EVT_CAST(config_set_evt_t)->ch == me->ch ) {
                log_reconfig(me);
                /*
                 * 改配隔离。先撤防再投递 APPLY_SIG：若某个节拍落在投递与
                 * 撤防之间，迟到的 SETTLE 会排在 APPLY_SIG 之后入队并到达
                 * 重入后的叶子状态（channel_ao.md 第 6 节）。
                 */
                (void)QTimeEvt_disarm(&me->te_sample);
                (void)QTimeEvt_disarm(&me->te_settle);
                (void)QTimeEvt_disarm(&me->te_break);
                me->pending = Q_EVT_CAST(config_set_evt_t)->cfg;
                QACTIVE_POST(Q_ACTIVE_UPCAST(me), &applyEvt, Q_ACTIVE_UPCAST(me));
                status = Q_TRAN(&channel_ao_unconfigured);
            } else {
                status = Q_HANDLED();
            }
            break;
        }
        default: {
            status = Q_SUPER(&channel_ao_root);
            break;
        }
    }
    return status;
}

/**
 * @brief Detecting：硬件处于断线检测模式，值冻结。
 */
static QState channel_ao_detecting(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            uint32_t delay = 0U;

            /* 此处不发布：断线在检查完成时才揭示。 */
            (void)analog_input_enable_break_detection(me->input, &delay);
            QTimeEvt_armX(&me->te_settle, (delay != 0U) ? delay : 1U, 0U);
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->te_settle);
            status = Q_HANDLED();
            break;
        }
        case SETTLE_SIG: {
            analog_input_wire_status_t ws = (analog_input_wire_status_t)me->wire;
            uint32_t delay                = 0U;
            analog_input_status_t st;

            st = analog_input_check_wire_break(me->input, &ws);
            if ( st == ANALOG_INPUT_OK ) {
                uint16_t code;

                me->wire = (uint8_t)ws;
                code     = wire_status_code(me->cfg.type, me->wire);
                if ( code != (uint16_t)CH_STATUS_OK ) {
                    /* 断线在检查完成的瞬间揭示。 */
                    publish(me, me->last_value, code);
                    log_wire_break(me, code);
                }
                /* 完好：状态 0 随首个测量值一起上报。 */
            } else {
                /* IO 失败：上报并在后续节拍重试。 */
                log_wire_check_fail(me, st);
                publish(me, me->last_value, (uint16_t)CH_STATUS_HW_ERROR);
            }

            (void)analog_input_disable_break_detection(me->input, &delay);
            me->settle_ms = delay;
            status        = Q_TRAN(&channel_ao_settling);
            break;
        }
        default: {
            status = Q_SUPER(&channel_ao_working);
            break;
        }
    }
    return status;
}

/**
 * @brief Settling：测量模式，等待首个有效转换。
 */
static QState channel_ao_settling(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            QTimeEvt_armX(&me->te_settle,
                          (me->settle_ms != 0U) ? me->settle_ms : 1U, 0U);
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->te_settle);
            status = Q_HANDLED();
            break;
        }
        case SETTLE_SIG: {
            /* 首次采样恰好落在稳定点。 */
            do_sample(me);
            status = Q_TRAN(&channel_ao_measuring);
            break;
        }
        default: {
            status = Q_SUPER(&channel_ao_working);
            break;
        }
    }
    return status;
}

/**
 * @brief Measuring：周期采样，外加 3 s 断线窗口。
 */
static QState channel_ao_measuring(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            uint32_t ticks = rate_ticks(me->cfg.rate_code);

            QTimeEvt_armX(&me->te_sample, ticks, ticks);
            if ( detectable(me) ) {
                QTimeEvt_armX(&me->te_break, CHANNEL_AO_BREAK_WINDOW_MS,
                              CHANNEL_AO_BREAK_WINDOW_MS);
            }
            log_measuring(me, ticks);
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->te_sample);
            (void)QTimeEvt_disarm(&me->te_break);
            status = Q_HANDLED();
            break;
        }
        case SAMPLE_SIG: {
            /* 周期定时器：无需重新 arm。 */
            do_sample(me);
            status = Q_HANDLED();
            break;
        }
        case BREAK_WINDOW_SIG: {
            /* 模式切换在 Detecting 的 entry 动作中完成。 */
            status = Q_TRAN(&channel_ao_detecting);
            break;
        }
        default: {
            status = Q_SUPER(&channel_ao_working);
            break;
        }
    }
    return status;
}
