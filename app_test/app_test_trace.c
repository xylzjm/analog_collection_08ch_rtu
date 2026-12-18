/**
 * @file app_test_trace.c
 * @brief L2 轨迹层：虚表三通分发并打印状态迁移。
 */

#include "app_test_trace.h"

#include "SEGGER_RTT.h"

#include "app.h"

/** @brief 同时可挂接的 AO 数量上限（8 通道 + 冷端 + Modbus）。 */
#define TRACE_HOOK_MAX 10U

static app_test_trace_hook_t* hooks[TRACE_HOOK_MAX];

static char const* signal_name(enum_t sig)
{
    switch ( sig ) {
        case CONFIG_SET_SIG:   return "CONFIG_SET_SIG";
        case APPLY_SIG:        return "APPLY_SIG";
        case CFG_APPLIED_SIG:  return "CFG_APPLIED_SIG";
        case MEASURE_SIG:      return "MEASURE_SIG";
        case CJC_SIG:          return "CJC_SIG";
        case SAMPLE_SIG:       return "SAMPLE_SIG";
        case SETTLE_SIG:       return "SETTLE_SIG";
        case BREAK_WINDOW_SIG: return "BREAK_WINDOW_SIG";
        case TICK_SIG:         return "TICK_SIG";
        case FRAME_SIG:        return "FRAME_SIG";
        case TX_DONE_SIG:      return "TX_DONE_SIG";
        case TX_TIMEOUT_SIG:   return "TX_TIMEOUT_SIG";
        case DETECT_ABORT_SIG: return "DETECT_ABORT_SIG";
        default:               return NULL;
    }
}

static app_test_trace_hook_t* find_hook(QAsm const* const me)
{
    uint8_t i;

    for ( i = 0U; i < TRACE_HOOK_MAX; ++i ) {
        if ( (hooks[i] != NULL) && (hooks[i]->active != 0U)
             && (hooks[i]->target == me) ) {
            return hooks[i];
        }
    }
    return NULL;
}

static char const* state_label(app_test_trace_hook_t const* hook,
                               QStateHandler state)
{
    if ( hook->state_name != NULL ) {
        return hook->state_name(state);
    }
    return hook->default_state;
}

static void trace_dispatch(QAsm* const me,
                           QEvt const* const e,
                           uint_fast8_t const qsId)
{
    app_test_trace_hook_t* hook;
    QStateHandler before;
    QStateHandler after;
    char const* sig;

    hook = find_hook(me);
    if ( hook == NULL ) {
        QHsm_dispatch_(me, e, qsId);
        return;
    }

    before = QASM_GET_STATE_HANDLER(me);
    hook->orig_vtable->dispatch(me, e, qsId);
    after = QASM_GET_STATE_HANDLER(me);

    sig = signal_name((enum_t)e->sig);
    if ( before != after ) {
        (void)SEGGER_RTT_printf(0U, "%s: ", hook->label);
        if ( sig != NULL ) {
            (void)SEGGER_RTT_printf(0U, "%s", sig);
        } else {
            (void)SEGGER_RTT_printf(0U, "sig_%u", (unsigned)e->sig);
        }
        (void)SEGGER_RTT_printf(0U, ": %s -> %s\r\n",
                                state_label(hook, before),
                                state_label(hook, after));
    } else {
        (void)SEGGER_RTT_printf(0U, "%s: sig=", hook->label);
        if ( sig != NULL ) {
            (void)SEGGER_RTT_printf(0U, "%s", sig);
        } else {
            (void)SEGGER_RTT_printf(0U, "%u", (unsigned)e->sig);
        }
        (void)SEGGER_RTT_printf(0U, " @ %s (no transition)\r\n",
                                state_label(hook, before));
    }
}

void app_test_trace_install(QActive* ao,
                            app_test_trace_hook_t* hook,
                            char const* label,
                            char const* (*state_name)(QStateHandler),
                            char const* default_state)
{
    QAsm* target;
    uint8_t i;
    uint8_t n;

    for ( i = 0U; i < TRACE_HOOK_MAX; ++i ) {
        if ( hooks[i] == NULL ) {
            break;
        }
    }
    if ( i == TRACE_HOOK_MAX ) {
        (void)SEGGER_RTT_printf(
            0U, "trace: hook table full, tracing disabled for this AO\r\n");
        return;
    }

    target                     = &ao->super;
    hook->target               = target;
    hook->orig_vtable          = target->vptr;
    hook->test_vtable          = *target->vptr;
    hook->test_vtable.dispatch = &trace_dispatch;
    hook->state_name           = state_name;
    hook->default_state        = default_state;

    n = 0U;
    while ( (label[n] != '\0') && (n < (sizeof(hook->label) - 1U)) ) {
        hook->label[n] = label[n];
        ++n;
    }
    hook->label[n] = '\0';

    hooks[i]     = hook;
    hook->active = 1U;
    target->vptr = &hook->test_vtable;
}

void app_test_trace_remove(app_test_trace_hook_t* hook)
{
    uint8_t i;

    if ( (hook == NULL) || (hook->active == 0U) ) {
        return;
    }
    if ( hook->target->vptr == &hook->test_vtable ) {
        hook->target->vptr = hook->orig_vtable;
    }
    for ( i = 0U; i < TRACE_HOOK_MAX; ++i ) {
        if ( hooks[i] == hook ) {
            hooks[i] = NULL;
            break;
        }
    }
    hook->active = 0U;
}
