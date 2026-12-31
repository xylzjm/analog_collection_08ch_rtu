/**
 * @file channel_ao.c
 * @brief 通道采集活动对象状态机（QHsm，手写）。
 *
 * 改配先撤防并缓存 pending，投 APPLY_SIG 后转 Unconfigured，实际 configure()
 * 在下一派发执行；迟到的定时器事件因此落入 Unconfigured 并被忽略。详见
 * docs/ao/channel_ao.md 第 6 节。
 */

#include "channel_ao.h"

#include "analog_input_board.h"
#include "analog_input_convert.h"
#include "channel_rules.h"
#include "elog.h"
#include "float_util.h"

Q_DEFINE_THIS_MODULE("channel_ao")

/*----------------------------------------------------------------------------*/
/* 静态数据与编译期契约                                                       */
/*----------------------------------------------------------------------------*/

/** @brief 改配重入事件；由所有通道实例共享。 */
static QEvt const applyEvt = QEVT_INITIALIZER(APPLY_SIG);

/** @brief 断线检测启动失败后的自投降级事件。 */
static QEvt const detectAbortEvt = QEVT_INITIALIZER(DETECT_ABORT_SIG);

/* 通道类型码必须与 analog_input_type_t 的编码一致。 */
Q_ASSERT_STATIC((int)CH_TYPE_TC == (int)ANALOG_INPUT_TYPE_THERMOCOUPLE);
Q_ASSERT_STATIC((int)CH_TYPE_PT100 == (int)ANALOG_INPUT_TYPE_PT100);
Q_ASSERT_STATIC((int)CH_TYPE_4_20MA == (int)ANALOG_INPUT_TYPE_4_20MA);
Q_ASSERT_STATIC((int)CH_TYPE_0_10V == (int)ANALOG_INPUT_TYPE_0_10V);

/* 分度码须与驱动一致；无哨兵值有意不同（寄存器用 0xFF、驱动用 -1），
 * 由 apply_pending() 的非 TC 分支转换。 */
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

/*----------------------------------------------------------------------------*/
/* 状态机声明                                                                 */
/*----------------------------------------------------------------------------*/

static QState channel_ao_initial(channel_ao_t* const me, void const* const par);
static QState channel_ao_root(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_unconfigured(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_working(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_detecting(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_checking(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_broken(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_settling(channel_ao_t* const me, QEvt const* const e);
static QState channel_ao_measuring(channel_ao_t* const me, QEvt const* const e);

/*----------------------------------------------------------------------------*/
/* 状态码与采样换算                                                           */
/*----------------------------------------------------------------------------*/

/**
 * @brief 判断该输入类型是否走断线检测循环。
 */
static bool detectable(const channel_ao_t* me)
{
    ch_type_t type = (ch_type_t)me->cfg.type;

    return (type == CH_TYPE_TC) || (type == CH_TYPE_PT100);
}

/**
 * @brief 把断线检查结果映射为通道状态码。
 *
 * 断线状态参数使用 analog_input_wire_status_t 编码。
 *
 * @return 正常为 0；TC 开路为 2；PT100 P/N/回流为 3/4/5，泛型激励线断
 *         按 P 相兜底；不可检测类型、未知断线码或前端契约违约返回 7。
 */
static ch_status_t wire_status_code(ch_type_t cfg_type,
                                    analog_input_wire_status_t wire_status)
{
    if ( wire_status == ANALOG_INPUT_WIRE_NORMAL ) {
        return CH_STATUS_OK;
    }

    if ( cfg_type == CH_TYPE_TC ) {
        /* 热电偶回路无法报告是哪根线开路。 */
        return CH_STATUS_TC_BREAK;
    }

    if ( cfg_type == CH_TYPE_PT100 ) {
        if ( wire_status == ANALOG_INPUT_WIRE_BROKEN_LEAD_P ) {
            return CH_STATUS_RTD_LEAD_P_BREAK;
        }
        if ( wire_status == ANALOG_INPUT_WIRE_BROKEN_LEAD_N ) {
            return CH_STATUS_RTD_LEAD_N_BREAK;
        }
        if ( wire_status == ANALOG_INPUT_WIRE_BROKEN_RETURN ) {
            return CH_STATUS_RTD_RETURN_BREAK;
        }
        if ( wire_status == ANALOG_INPUT_WIRE_BROKEN_LEAD ) {
            /* 泛型激励线断（未区分 P/N）按 P 相兜底。 */
            return CH_STATUS_RTD_LEAD_P_BREAK;
        }
    }

    /* PT100 不可分辨断线或不可检测类型：前端契约违约。 */
    return CH_STATUS_HW_ERROR;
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
 * @brief 将速率码转换为 1 ms tick 的采样周期，无效码返回 0。
 *
 * 周期为 ceil(1e6 / rate_millihz)，向上取整以保持实际速率不高于标称值。
 */
static uint32_t rate_ticks(uint16_t code)
{
    uint32_t mhz = rate_millihz(code);

    if ( mhz == 0U ) {
        return 0U;
    }
    return (1000000U + mhz - 1U) / mhz;
}

/** @brief 通道状态码的可读名（仅用于 L1 结果层日志）。 */
static char const* status_label(ch_status_t status)
{
    switch ( status ) {
        case CH_STATUS_OK:               return "ok";
        case CH_STATUS_UNCONFIGURED:     return "unconfigured";
        case CH_STATUS_TC_BREAK:         return "tc_break";
        case CH_STATUS_RTD_LEAD_P_BREAK: return "rtd_lead_p_break";
        case CH_STATUS_RTD_LEAD_N_BREAK: return "rtd_lead_n_break";
        case CH_STATUS_RTD_RETURN_BREAK: return "rtd_return_break";
        case CH_STATUS_NO_CJC:           return "no_cjc";
        case CH_STATUS_HW_ERROR:         return "hw_error";
        case CH_STATUS_OUT_OF_RANGE:     return "out_of_range";
        default:                         return "unknown";
    }
}

/*----------------------------------------------------------------------------*/
/* 状态日志与事件发布                                                         */
/*----------------------------------------------------------------------------*/

/** @brief 仅在通道状态码变化时记录故障进入、清除或切换。 */
static void log_status_transition(channel_ao_t* me, ch_status_t status)
{
    if ( status == me->fault_status ) {
        return;
    }
    if ( status == CH_STATUS_OK ) {
        elog_info("channel_ao", "ch%u: fault cleared: %s", (unsigned)me->ch,
                  status_label(me->fault_status));
    } else if ( me->fault_status == CH_STATUS_OK ) {
        elog_warn("channel_ao", "ch%u: fault entered: %s", (unsigned)me->ch,
                  status_label(status));
    } else {
        elog_warn("channel_ao", "ch%u: fault changed: %s -> %s",
                  (unsigned)me->ch, status_label(me->fault_status),
                  status_label(status));
    }
    me->fault_status = status;
}

/**
 * @brief 发布 MEASURE_SIG；非 OK 时工程值与前端量均填规范 NaN。
 */
static void publish(channel_ao_t* me,
                    float value,
                    float frontend,
                    ch_status_t status)
{
    measure_evt_t* evt;
    bool ok = (status == CH_STATUS_OK);

    log_status_transition(me, status);
    evt = Q_NEW(measure_evt_t, MEASURE_SIG);

    evt->ch       = me->ch;
    evt->value    = ok ? value : float_quiet_nan();
    evt->frontend = ok ? frontend : float_quiet_nan();
    evt->status   = (uint16_t)status;
    QACTIVE_PUBLISH(&evt->super, Q_ACTIVE_UPCAST(me));
}

/** @brief 发布故障事件；publish() 会用规范 NaN 替代两个 0.0f 占位值。 */
static void publish_fault(channel_ao_t* me, ch_status_t status)
{
    publish(me, 0.0f, 0.0f, status);
}

/**
 * @brief 为本通道发布一条 CFG_APPLIED_SIG 记账事件。
 *
 * @param applied 1=配置已接受；0=运行期写失败降级为未应用。
 */
static void publish_applied(channel_ao_t* me, uint8_t applied)
{
    cfg_applied_evt_t* evt = Q_NEW(cfg_applied_evt_t, CFG_APPLIED_SIG);

    evt->ch      = me->ch;
    evt->applied = applied;
    QACTIVE_PUBLISH(&evt->super, Q_ACTIVE_UPCAST(me));
}

/*----------------------------------------------------------------------------*/
/* 断线检测与采样                                                             */
/*----------------------------------------------------------------------------*/

/**
 * @brief 启动断线检测并设置检查期限；失败时上报故障、降级并自投 DETECT_ABORT_SIG。
 */
static void start_detection(channel_ao_t* me)
{
    uint32_t delay = 0U;
    analog_input_status_t st;

    st = analog_input_enable_break_detection(me->input, &delay);
    if ( st != ANALOG_INPUT_OK ) {
        publish_fault(me, CH_STATUS_HW_ERROR);
        publish_applied(me, 0U);
        QACTIVE_POST(Q_ACTIVE_UPCAST(me), &detectAbortEvt,
                     Q_ACTIVE_UPCAST(me));
        return;
    }
    QTimeEvt_armX(&me->te_settle, (delay != 0U) ? delay : 1U, 0U);
}

/**
 * @brief 执行一次测量并发布工程值与未校准前端量 M。
 */
static void do_sample(channel_ao_t* me)
{
    analog_input_conversion_context_t ctx;
    analog_input_status_t st;
    int32_t raw;
    int32_t code;
    float frontend;
    float result;
    float value;
    ch_type_t type;
    ch_type_t cal_slot;

    if ( me->wire != ANALOG_INPUT_WIRE_NORMAL ) {
        /* 断线结论锁存到下一次检查。 */
        publish_fault(me, wire_status_code((ch_type_t)me->cfg.type, me->wire));
        return;
    }

    st = analog_input_read_sample(me->input, &raw);
    if ( st != ANALOG_INPUT_OK ) {
        publish_fault(me, CH_STATUS_HW_ERROR);
        return;
    }

    type = (ch_type_t)me->cfg.type;
    if ( (type == CH_TYPE_TC) && (me->cjc_valid == 0U) ) {
        publish_fault(me, CH_STATUS_NO_CJC);
        return;
    }

    /* 断线/读取/CJC 故障不进窗；换算失败的样点已进窗，以加快超量程恢复。 */
    code = channel_filter_push(&me->filt, raw);

    ctx.cold_junction = me->cjc_temp;
    ctx.linear_min    = me->cfg.linear_min;
    ctx.linear_max    = me->cfg.linear_max;

    cal_slot   = type;
    ctx.gain   = me->cal.k[cal_slot];
    ctx.offset = me->cal.b[cal_slot];
    st         = analog_input_convert(me->input, code, &ctx, &value);
    if ( st != ANALOG_INPUT_OK ) {
        publish_fault(me, CH_STATUS_OUT_OF_RANGE);
        return;
    }

    st = analog_input_convert_frontend((analog_input_type_t)me->cfg.type, code,
                                       &frontend);
    if ( st != ANALOG_INPUT_OK ) {
        publish_fault(me, CH_STATUS_OUT_OF_RANGE);
        return;
    }

    result = (value * me->cfg.gain) + me->cfg.offset;
    if ( !float_is_finite(result) ) {
        publish_fault(me, CH_STATUS_OUT_OF_RANGE);
        return;
    }

    publish(me, result, frontend, CH_STATUS_OK);
}

/*----------------------------------------------------------------------------*/
/* 配置应用与构造                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 缓存配置与工厂系数并投 APPLY_SIG，实际应用留到下一派发。 */
static void stage_config(channel_ao_t* me, config_set_evt_t const* cfg_evt)
{
    me->pending = cfg_evt->cfg;
    me->cal     = cfg_evt->cal;
    QACTIVE_POST(Q_ACTIVE_UPCAST(me), &applyEvt, Q_ACTIVE_UPCAST(me));
}

/** @brief 撤防全部三个定时器；撤防已停止的定时器无副作用。 */
static void disarm_all(channel_ao_t* me)
{
    (void)QTimeEvt_disarm(&me->te_sample);
    (void)QTimeEvt_disarm(&me->te_settle);
    (void)QTimeEvt_disarm(&me->te_break);
}

/**
 * @brief 应用待生效配置：APPLY_SIG 重入步骤。
 *
 * @return 接受配置时返回 true；失败上报硬件错误并保持未配置。
 */
static bool apply_pending(channel_ao_t* me)
{
    analog_input_config_t acfg;
    analog_input_status_t st;
    uint32_t delay = 0U;
    ch_config_t old_cfg;
    ch_type_t type = (ch_type_t)me->pending.type;

    acfg.type                = (analog_input_type_t)type;
    acfg.thermocouple_type   = (type == CH_TYPE_TC)
                                   ? (analog_input_thermocouple_type_t)me->pending.tc_type
                                   : ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE;
    acfg.sample_rate_millihz = rate_millihz(me->pending.rate_code);

    st = analog_input_configure(me->input, &acfg, &delay);
    if ( st != ANALOG_INPUT_OK ) {
        /* 合法异常：上报并保持未配置，直到被重新写入。 */
        elog_error("channel_ao",
                   "ch%u: config apply failed type=%u tc=%u rate=%u (status=%d)",
                   (unsigned)me->ch, (unsigned)me->pending.type,
                   (unsigned)me->pending.tc_type,
                   (unsigned)me->pending.rate_code, (int)st);
        publish_fault(me, CH_STATUS_HW_ERROR);
        return false;
    }

    old_cfg          = me->cfg;
    me->cfg          = me->pending;
    me->settle_ms    = delay;
    me->wire         = ANALOG_INPUT_WIRE_NORMAL;
    me->fault_status = CH_STATUS_OK;
    /* 改配必复位（含换类型/换速率）：防跨量程脏窗口残留，α 随速率重算。 */
    channel_filter_init(&me->filt, rate_millihz(me->cfg.rate_code));
    elog_info("channel_ao",
              "ch%u: config applied type=%u->%u tc=%u->%u rate=%u->%u "
              "linear_min=%.5f->%.5f linear_max=%.5f->%.5f",
              (unsigned)me->ch, (unsigned)old_cfg.type,
              (unsigned)me->cfg.type, (unsigned)old_cfg.tc_type,
              (unsigned)me->cfg.tc_type, (unsigned)old_cfg.rate_code,
              (unsigned)me->cfg.rate_code, old_cfg.linear_min, me->cfg.linear_min,
              old_cfg.linear_max, me->cfg.linear_max);
    publish_applied(me, 1U);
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
    me->cjc_temp     = 0.0f;
    me->settle_ms    = 0U;
    me->cjc_valid    = 0U;
    me->wire         = ANALOG_INPUT_WIRE_NORMAL;
    me->fault_status = CH_STATUS_OK;

    /* 在测量路径被使用之前由 CONFIG_SET_SIG 填充。 */
    me->cfg.type       = (uint8_t)CH_TYPE_TC;
    me->cfg.tc_type    = CH_TC_TYPE_NONE;
    me->cfg.rate_code  = 0U;
    me->cfg.linear_min = 0.0f;
    me->cfg.linear_max = 0.0f;
    me->cfg.offset     = 0.0f;
    me->cfg.gain       = 1.0f;
    channel_cal_identity(&me->cal);
    me->pending = me->cfg;
    /* 窗口与 τ 编译期固定，α 按采样速率现算。 */
    channel_filter_init(&me->filt, rate_millihz(me->cfg.rate_code));
}

/*----------------------------------------------------------------------------*/
/* 状态机                                                                     */
/*----------------------------------------------------------------------------*/

/**
 * @brief 顶层初始转换：订阅配置与冷端事件，再进入 Unconfigured。
 *
 * 不发布状态 1：初始转换先于 AoModbus 启动，此时发布会丢失；未配置镜像已在
 * AoModbus 构造时初始化为状态 1。详见 docs/ao/channel_ao.md。
 */
static QState channel_ao_initial(channel_ao_t* const me, void const* const par)
{
    Q_UNUSED_PAR(par);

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
 * 唯一出边是 APPLY_SIG。此处从不设置定时器，因此迟到的定时器事件必然
 * 落入本状态并被忽略；竞态论证见 docs/ao/channel_ao.md 第 6 节。
 */
static QState channel_ao_unconfigured(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            disarm_all(me);
            status = Q_HANDLED();
            break;
        }
        case CONFIG_SET_SIG: {
            config_set_evt_t const* cfg_evt = Q_EVT_CAST(config_set_evt_t);

            if ( cfg_evt->ch == me->ch ) {
                stage_config(me, cfg_evt);
                status = Q_HANDLED();
            } else {
                status = Q_UNHANDLED();
            }
            /* 新 CONFIG_SET 覆盖 pending，已投递的 APPLY_SIG 不撤消。 */
            break;
        }
        case APPLY_SIG: {
            if ( apply_pending(me) ) {
                /* 成功后经 Working 重入测量路径。 */
                status = Q_TRAN(&channel_ao_working);
            } else {
                /* 失败：上报状态 7（在内部完成）并等待。 */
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
            /* TC/PT100 先检查断线，其余类型直接等待转换稳定。 */
            status = detectable(me)
                         ? Q_TRAN(&channel_ao_detecting)
                         : Q_TRAN(&channel_ao_settling);
            break;
        }
        case CONFIG_SET_SIG: {
            config_set_evt_t const* cfg_evt = Q_EVT_CAST(config_set_evt_t);

            if ( cfg_evt->ch == me->ch ) {
                /* 改配须先撤防，再缓存并投 APPLY_SIG 转 Unconfigured；已入队的迟到期限
                 * 先被 Unconfigured 忽略，不进入新测量状态。见 docs/ao/channel_ao.md 第 6 节。 */
                disarm_all(me);
                stage_config(me, cfg_evt);
                status = Q_TRAN(&channel_ao_unconfigured);
            } else {
                status = Q_UNHANDLED();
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
 * @brief Detecting：断线检测超状态（Checking/Broken）。
 */
static QState channel_ao_detecting(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_INIT_SIG: {
            status = Q_TRAN(&channel_ao_checking);
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->te_settle);
            (void)QTimeEvt_disarm(&me->te_break);
            status = Q_HANDLED();
            break;
        }
        case DETECT_ABORT_SIG: {
            /* 检测启动失败：降级 Unconfigured。 */
            status = Q_TRAN(&channel_ao_unconfigured);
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
 * @brief Checking：一轮断线检查（enable -> PENDING/SETTLE 循环）。
 */
static QState channel_ao_checking(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            start_detection(me);
            status = Q_HANDLED();
            break;
        }
        case SETTLE_SIG: {
            uint32_t wait  = 0U;
            uint32_t delay = 0U;
            analog_input_status_t st;
            analog_input_status_t st2;
            bool leave_detecting = false;

            st = analog_input_check_wire_break(me->input, &me->wire, &wait);
            if ( st == ANALOG_INPUT_PENDING ) {
                /* PENDING：等 wait 后留在本态再查。 */
                QTimeEvt_armX(&me->te_settle, (wait != 0U) ? wait : 1U, 0U);
                status = Q_HANDLED();
            } else if ( st == ANALOG_INPUT_OK ) {
                ch_status_t code;

                code = wire_status_code((ch_type_t)me->cfg.type, me->wire);
                if ( code != CH_STATUS_OK ) {
                    /* 断线锁存：发布 NaN+故障码，转 Broken 等 1 s 重检。 */
                    publish_fault(me, code);
                    status = Q_TRAN(&channel_ao_broken);
                } else {
                    /* 完好：状态 0 随首个测量值一起上报。 */
                    leave_detecting = true;
                }
            } else {
                /* 检查错误不是断线结论：清旧锁存，避免 Settling 采样沿用。 */
                publish_fault(me, CH_STATUS_HW_ERROR);
                me->wire        = ANALOG_INPUT_WIRE_NORMAL;
                leave_detecting = true;
            }

            if ( leave_detecting ) {
                st2 = analog_input_disable_break_detection(me->input, &delay);

                /* 检查错误或关闭检测失败都只发布一次 HW_ERROR。 */
                if ( st2 != ANALOG_INPUT_OK && st == ANALOG_INPUT_OK ) {
                    publish_fault(me, CH_STATUS_HW_ERROR);
                }
                if ( st2 == ANALOG_INPUT_OK ) {
                    me->settle_ms = delay;
                    status        = Q_TRAN(&channel_ao_settling);
                } else {
                    publish_applied(me, 0U);
                    status = Q_TRAN(&channel_ao_unconfigured);
                }
            }
            break;
        }
        default: {
            status = Q_SUPER(&channel_ao_detecting);
            break;
        }
    }
    return status;
}

/**
 * @brief Broken：断线锁存；1 s 到期后回 Checking 启动重检。
 */
static QState channel_ao_broken(channel_ao_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            QTimeEvt_armX(&me->te_break, CHANNEL_AO_BREAK_RETRY_MS, 0U);
            status = Q_HANDLED();
            break;
        }
        case Q_EXIT_SIG: {
            (void)QTimeEvt_disarm(&me->te_break);
            status = Q_HANDLED();
            break;
        }
        case BREAK_WINDOW_SIG: {
            status = Q_TRAN(&channel_ao_checking);
            break;
        }
        default: {
            status = Q_SUPER(&channel_ao_detecting);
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
            /* 进入 Detecting 超状态，经 INIT 到 Checking 启动检查。 */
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
