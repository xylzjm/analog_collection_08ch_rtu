/**
 * @file channel_ao_test.c
 * @brief channel_ao_test 上下文：按通道启动/停止 AoChannel 并注入事件。
 */

#include "app_test.h"

#include "SEGGER_RTT.h"

#include "analog_input_board.h"
#include "app_test_trace.h"
#include "channel_ao.h"

static channel_ao_t channels[BOARD_CHANNEL_COUNT];
static QEvtPtr channel_queue[BOARD_CHANNEL_COUNT][CHANNEL_AO_QUEUE_LEN];
static app_test_trace_hook_t channel_hooks[BOARD_CHANNEL_COUNT];
static uint8_t channel_started[BOARD_CHANNEL_COUNT];

static QEvt const sampleEvt = QEVT_INITIALIZER(SAMPLE_SIG);
static QEvt const settleEvt = QEVT_INITIALIZER(SETTLE_SIG);
static QEvt const breakEvt  = QEVT_INITIALIZER(BREAK_WINDOW_SIG);

static uint8_t parse_type(char const* text, uint8_t* type)
{
    uint32_t value;

    if ( app_test_str_eq(text, "tc") != 0U ) {
        *type = (uint8_t)CH_TYPE_TC;
        return 1U;
    }
    if ( app_test_str_eq(text, "pt100") != 0U ) {
        *type = (uint8_t)CH_TYPE_PT100;
        return 1U;
    }
    if ( (app_test_str_eq(text, "ma") != 0U)
         || (app_test_str_eq(text, "4-20ma") != 0U) ) {
        *type = (uint8_t)CH_TYPE_4_20MA;
        return 1U;
    }
    if ( (app_test_str_eq(text, "v") != 0U)
         || (app_test_str_eq(text, "0-10v") != 0U) ) {
        *type = (uint8_t)CH_TYPE_0_10V;
        return 1U;
    }
    if ( (app_test_u32_parse(text, &value) != 0U)
         && (value <= (uint32_t)CH_TYPE_0_10V) ) {
        *type = (uint8_t)value;
        return 1U;
    }
    return 0U;
}

static uint8_t parse_tc_type(char const* text, uint8_t* tc_type)
{
    uint32_t value;

    if ( app_test_str_eq(text, "b") != 0U ) {
        *tc_type = (uint8_t)CH_TC_TYPE_B;
        return 1U;
    }
    if ( app_test_str_eq(text, "e") != 0U ) {
        *tc_type = (uint8_t)CH_TC_TYPE_E;
        return 1U;
    }
    if ( app_test_str_eq(text, "j") != 0U ) {
        *tc_type = (uint8_t)CH_TC_TYPE_J;
        return 1U;
    }
    if ( app_test_str_eq(text, "k") != 0U ) {
        *tc_type = (uint8_t)CH_TC_TYPE_K;
        return 1U;
    }
    if ( app_test_str_eq(text, "n") != 0U ) {
        *tc_type = (uint8_t)CH_TC_TYPE_N;
        return 1U;
    }
    if ( app_test_str_eq(text, "r") != 0U ) {
        *tc_type = (uint8_t)CH_TC_TYPE_R;
        return 1U;
    }
    if ( app_test_str_eq(text, "s") != 0U ) {
        *tc_type = (uint8_t)CH_TC_TYPE_S;
        return 1U;
    }
    if ( app_test_str_eq(text, "t") != 0U ) {
        *tc_type = (uint8_t)CH_TC_TYPE_T;
        return 1U;
    }
    if ( (app_test_u32_parse(text, &value) != 0U)
         && (value <= (uint32_t)CH_TC_TYPE_T) ) {
        *tc_type = (uint8_t)value;
        return 1U;
    }
    return 0U;
}

static void start_one(uint8_t n)
{
    char label[8];

    if ( channel_started[n] != 0U ) {
        (void)SEGGER_RTT_printf(0U, "ch%u already started\r\n", (unsigned)n);
        return;
    }
    channel_ao_ctor(&channels[n], n, analog_input_board_get(n));
    label[0] = 'c';
    label[1] = 'h';
    label[2] = (char)('0' + n);
    label[3] = '\0';
    app_test_trace_install(&channels[n].super, &channel_hooks[n], label,
                           channel_ao_state_name, "unknown");
    QActive_start(&channels[n].super,
                  Q_PRIO((uint8_t)(APP_PRIO_CH_FIRST + n), 0U),
                  channel_queue[n], CHANNEL_AO_QUEUE_LEN,
                  (void*)0, 0U, (void*)0);
    channel_started[n] = 1U;
    (void)SEGGER_RTT_printf(0U, "ch%u started\r\n", (unsigned)n);
}

static void stop_one(uint8_t n)
{
    if ( channel_started[n] == 0U ) {
        (void)SEGGER_RTT_printf(0U, "ch%u not started\r\n", (unsigned)n);
        return;
    }
    (void)QTimeEvt_disarm(&channels[n].te_sample);
    (void)QTimeEvt_disarm(&channels[n].te_settle);
    (void)QTimeEvt_disarm(&channels[n].te_break);
    app_test_wait_ms(2U);
    app_test_ao_stop(&channels[n].super, channel_queue[n],
                     CHANNEL_AO_QUEUE_LEN);
    app_test_trace_remove(&channel_hooks[n]);
    channel_started[n] = 0U;
    (void)SEGGER_RTT_printf(0U, "ch%u stopped\r\n", (unsigned)n);
}

static uint8_t any_started(void)
{
    uint8_t i;

    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        if ( channel_started[i] != 0U ) {
            return 1U;
        }
    }
    return 0U;
}

static void ao_exec(char* tok[], uint8_t argc)
{
    uint32_t ch;
    uint8_t i;

    if ( (app_test_str_eq(tok[1], "start") != 0U)
         || (app_test_str_eq(tok[1], "stop") != 0U) ) {
        if ( argc != 3U ) {
            app_test_error_print();
            return;
        }
        if ( app_test_str_eq(tok[2], "all") != 0U ) {
            for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
                if ( app_test_str_eq(tok[1], "start") != 0U ) {
                    if ( channel_started[i] == 0U ) {
                        start_one(i);
                    } else {
                        (void)SEGGER_RTT_printf(
                            0U, "ch%u already started\r\n", (unsigned)i);
                    }
                } else if ( channel_started[i] != 0U ) {
                    stop_one(i);
                }
            }
            return;
        }
        if ( (app_test_u32_parse(tok[2], &ch) == 0U)
             || (ch >= BOARD_CHANNEL_COUNT) ) {
            app_test_error_print();
            return;
        }
        if ( app_test_str_eq(tok[1], "start") != 0U ) {
            start_one((uint8_t)ch);
        } else {
            stop_one((uint8_t)ch);
        }
        return;
    }
    if ( app_test_str_eq(tok[1], "list") != 0U ) {
        if ( argc != 2U ) {
            app_test_error_print();
            return;
        }
        for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
            if ( channel_started[i] != 0U ) {
                (void)SEGGER_RTT_printf(
                    0U, "ch%u: started state=%s\r\n", (unsigned)i,
                    channel_ao_state_name(
                        QASM_GET_STATE_HANDLER(Q_ACTIVE_UPCAST(&channels[i]))));
            } else {
                (void)SEGGER_RTT_printf(0U, "ch%u: stopped\r\n", (unsigned)i);
            }
        }
        return;
    }
    app_test_error_print();
}

static void config_exec(char* tok[], uint8_t argc)
{
    uint32_t ch;
    uint32_t rate;
    uint8_t type;
    uint8_t tc_type;
    ch_config_t cfg;
    config_set_evt_t* evt;

    if ( (argc != 5U) && (argc != 9U) ) {
        app_test_error_print();
        return;
    }
    if ( (app_test_u32_parse(tok[1], &ch) == 0U)
         || (ch >= BOARD_CHANNEL_COUNT)
         || (parse_type(tok[2], &type) == 0U)
         || (app_test_u32_parse(tok[4], &rate) == 0U)
         || (rate > (uint32_t)CH_CONFIG_RATE_CODE_MAX) ) {
        app_test_error_print();
        return;
    }
    if ( type == (uint8_t)CH_TYPE_TC ) {
        if ( parse_tc_type(tok[3], &tc_type) == 0U ) {
            app_test_error_print();
            return;
        }
    } else {
        tc_type = CH_TC_TYPE_NONE;
    }

    cfg.type       = type;
    cfg.tc_type    = tc_type;
    cfg.rate_code  = (uint16_t)rate;
    cfg.linear_min = 0.0f;
    cfg.linear_max = 0.0f;
    cfg.offset     = 0.0f;
    cfg.gain       = 1.0f;
    if ( argc == 9U ) {
        if ( (app_test_float_parse(tok[5], &cfg.linear_min) == 0U)
             || (app_test_float_parse(tok[6], &cfg.linear_max) == 0U)
             || (app_test_float_parse(tok[7], &cfg.offset) == 0U)
             || (app_test_float_parse(tok[8], &cfg.gain) == 0U) ) {
            app_test_error_print();
            return;
        }
    }
    if ( (type != (uint8_t)CH_TYPE_4_20MA)
         && (type != (uint8_t)CH_TYPE_0_10V) ) {
        cfg.linear_min = 0.0f;
        cfg.linear_max = 0.0f;
    }
    if ( channel_started[ch] == 0U ) {
        (void)SEGGER_RTT_printf(0U, "ch%u not started\r\n", (unsigned)ch);
        return;
    }
    evt      = Q_NEW(config_set_evt_t, CONFIG_SET_SIG);
    evt->ch  = (uint8_t)ch;
    evt->cfg = cfg;
    QACTIVE_PUBLISH(&evt->super, (void*)0);
    (void)SEGGER_RTT_printf(0U, "inject CONFIG_SET_SIG ch%u\r\n",
                            (unsigned)ch);
}

static void cjc_exec(char* tok[], uint8_t argc)
{
    float temp;
    uint32_t valid;
    cjc_evt_t* evt;

    if ( argc != 3U ) {
        app_test_error_print();
        return;
    }
    if ( (app_test_float_parse(tok[1], &temp) == 0U)
         || (app_test_u32_parse(tok[2], &valid) == 0U) || (valid > 1U) ) {
        app_test_error_print();
        return;
    }
    if ( any_started() == 0U ) {
        (void)SEGGER_RTT_printf(0U, "no channel started\r\n");
        return;
    }
    evt         = Q_NEW(cjc_evt_t, CJC_SIG);
    evt->temp_c = temp;
    evt->valid  = (uint8_t)valid;
    QACTIVE_PUBLISH(&evt->super, (void*)0);
    (void)SEGGER_RTT_printf(0U, "inject CJC_SIG valid=%u\r\n",
                            (unsigned)valid);
}

static void signal_exec(char* tok[], uint8_t argc)
{
    uint32_t ch;
    QEvt const* evt;

    if ( argc != 2U ) {
        app_test_error_print();
        return;
    }
    if ( (app_test_u32_parse(tok[1], &ch) == 0U)
         || (ch >= BOARD_CHANNEL_COUNT) ) {
        app_test_error_print();
        return;
    }
    if ( channel_started[ch] == 0U ) {
        (void)SEGGER_RTT_printf(0U, "ch%u not started\r\n", (unsigned)ch);
        return;
    }
    if ( app_test_str_eq(tok[0], "sample") != 0U ) {
        evt = &sampleEvt;
    } else if ( app_test_str_eq(tok[0], "settle") != 0U ) {
        evt = &settleEvt;
    } else {
        evt = &breakEvt;
    }
    QACTIVE_POST(Q_ACTIVE_UPCAST(&channels[ch]), evt, (void*)0);
    (void)SEGGER_RTT_printf(0U, "posted %s to ch%u\r\n", tok[0],
                            (unsigned)ch);
}

static void status_exec(char* tok[], uint8_t argc)
{
    uint32_t ch;

    if ( argc != 2U ) {
        app_test_error_print();
        return;
    }
    if ( (app_test_u32_parse(tok[1], &ch) == 0U)
         || (ch >= BOARD_CHANNEL_COUNT) ) {
        app_test_error_print();
        return;
    }
    if ( channel_started[ch] == 0U ) {
        (void)SEGGER_RTT_printf(0U, "ch%u: stopped\r\n", (unsigned)ch);
        return;
    }
    (void)SEGGER_RTT_printf(
        0U, "ch%u: state=%s fault_status=%u cfg_type=%u cfg_rate=%u\r\n",
        (unsigned)ch,
        channel_ao_state_name(
            QASM_GET_STATE_HANDLER(Q_ACTIVE_UPCAST(&channels[ch]))),
        (unsigned)channels[ch].fault_status,
        (unsigned)channels[ch].cfg.type,
        (unsigned)channels[ch].cfg.rate_code);
}

void channel_ao_test_help(void)
{
    (void)SEGGER_RTT_printf(0U,
                            "channel_ao_test: per-channel AO isolation\r\n");
    (void)SEGGER_RTT_printf(0U, "  help                  this list\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  exit | back           stop AOs and return\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  ao start <n|all>      start one or all channels\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  ao stop <n|all>       stop one or all channels\r\n");
    (void)SEGGER_RTT_printf(0U, "  ao list               list channel states\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  config <ch> <tc|pt100|ma|v> <tc_type> <rate>\r\n");
    (void)SEGGER_RTT_printf(
        0U, "         [lin_min lin_max offset gain]\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  cjc <temp_c> <valid>  publish CJC_SIG to channels\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  sample <ch>           post SAMPLE_SIG to channel\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  settle <ch>           post SETTLE_SIG to channel\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  breakwin <ch>         post BREAK_WINDOW_SIG to channel\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  status <ch>           print state and config\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  tc_type: 0..7 or b/e/j/k/n/r/s/t; rate: 0..12\r\n");
    (void)SEGGER_RTT_printf(0U, "  channels 0-%u\r\n",
                            (unsigned)(BOARD_CHANNEL_COUNT - 1U));
}

void channel_ao_test_exec(char* tok[], uint8_t argc)
{
    if ( app_test_str_eq(tok[0], "ao") != 0U ) {
        if ( argc < 2U ) {
            app_test_error_print();
            return;
        }
        ao_exec(tok, argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "config") != 0U ) {
        config_exec(tok, argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "cjc") != 0U ) {
        cjc_exec(tok, argc);
        return;
    }
    if ( (app_test_str_eq(tok[0], "sample") != 0U)
         || (app_test_str_eq(tok[0], "settle") != 0U)
         || (app_test_str_eq(tok[0], "breakwin") != 0U) ) {
        signal_exec(tok, argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "status") != 0U ) {
        status_exec(tok, argc);
        return;
    }
    app_test_unknown_print(tok[0]);
}

void channel_ao_test_enter(void)
{
    uint8_t i;

    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        channel_started[i] = 0U;
    }
    (void)SEGGER_RTT_printf(
        0U, "channel_ao_test: no channel started (ao start <n|all>)\r\n");
}

void channel_ao_test_leave(void)
{
    uint8_t i;

    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        if ( channel_started[i] != 0U ) {
            stop_one(i);
        }
    }
}
