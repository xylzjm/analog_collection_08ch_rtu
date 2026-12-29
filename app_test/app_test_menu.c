/**
 * @file app_test_menu.c
 * @brief AoTestMenu：RTT 通道 0 命令行与上下文切换。
 */

#include "app_test.h"

#include "SEGGER_RTT.h"

/** @brief 子命令记号上限（config 命令最多 9 个记号）。 */
#define CMD_MAX_TOKENS 12U

static QState menu_initial(ao_test_menu_t* const me, void const* const par);
static QState menu_active(ao_test_menu_t* const me, QEvt const* const e);

/** @brief 上下文名，索引与 app_test_ctx_t 一致。 */
static char const* context_name(app_test_ctx_t ctx)
{
    static char const* const names[] = {
        "", "modbus_ao_test", "cold_junction_ao_test", "channel_ao_test"};

    return names[ctx];
}

static void main_help_print(void)
{
    (void)SEGGER_RTT_WriteString(0U,
                                 "app_test commands:\r\n"
                                 "  help\r\n"
                                 "  modbus_ao_test\r\n"
                                 "  cold_junction_ao_test\r\n"
                                 "  channel_ao_test\r\n");
}

static void exit_context(ao_test_menu_t* me)
{
    switch ( (app_test_ctx_t)me->context ) {
        case APP_TEST_CTX_MODBUS:
            modbus_ao_test_leave();
            (void)SEGGER_RTT_printf(0U, "exit %s\r\n", context_name(APP_TEST_CTX_MODBUS));
            break;
        case APP_TEST_CTX_CJC:
            cold_junction_ao_test_leave();
            (void)SEGGER_RTT_printf(0U, "exit %s\r\n",
                                    context_name(APP_TEST_CTX_CJC));
            break;
        case APP_TEST_CTX_CHANNEL:
            channel_ao_test_leave();
            (void)SEGGER_RTT_printf(0U, "exit %s\r\n",
                                    context_name(APP_TEST_CTX_CHANNEL));
            break;
        default:
            break;
    }
    me->context = (uint8_t)APP_TEST_CTX_NONE;
}

static void enter_context(ao_test_menu_t* me, app_test_ctx_t ctx)
{
    me->context = (uint8_t)ctx;
    switch ( ctx ) {
        case APP_TEST_CTX_MODBUS:
            modbus_ao_test_enter();
            (void)SEGGER_RTT_printf(0U, "enter %s\r\n", context_name(APP_TEST_CTX_MODBUS));
            break;
        case APP_TEST_CTX_CJC:
            cold_junction_ao_test_enter();
            (void)SEGGER_RTT_printf(0U, "enter %s\r\n",
                                    context_name(APP_TEST_CTX_CJC));
            break;
        case APP_TEST_CTX_CHANNEL:
            channel_ao_test_enter();
            (void)SEGGER_RTT_printf(0U, "enter %s\r\n",
                                    context_name(APP_TEST_CTX_CHANNEL));
            break;
        default:
            break;
    }
}

static void cmd_exec(ao_test_menu_t* me, char* line)
{
    char* tok[CMD_MAX_TOKENS];
    uint8_t argc;

    argc = app_test_line_split(line, tok, CMD_MAX_TOKENS);
    if ( argc == 0U ) {
        return;
    }
    if ( argc > CMD_MAX_TOKENS ) {
        app_test_error_print();
        return;
    }

    if ( me->context != (uint8_t)APP_TEST_CTX_NONE ) {
        if ( app_test_str_eq(tok[0], "exit") != 0U ) {
            if ( argc != 1U ) {
                app_test_error_print();
                return;
            }
            exit_context(me);
            return;
        }
        if ( app_test_str_eq(tok[0], "back") != 0U ) {
            if ( argc != 1U ) {
                app_test_error_print();
                return;
            }
            exit_context(me);
            return;
        }
        if ( app_test_str_eq(tok[0], "help") != 0U ) {
            if ( argc != 1U ) {
                app_test_error_print();
                return;
            }
            switch ( (app_test_ctx_t)me->context ) {
                case APP_TEST_CTX_MODBUS:
                    modbus_ao_test_help();
                    break;
                case APP_TEST_CTX_CJC:
                    cold_junction_ao_test_help();
                    break;
                case APP_TEST_CTX_CHANNEL:
                    channel_ao_test_help();
                    break;
                default:
                    break;
            }
            return;
        }
        switch ( (app_test_ctx_t)me->context ) {
            case APP_TEST_CTX_MODBUS:
                modbus_ao_test_exec(tok, argc);
                break;
            case APP_TEST_CTX_CJC:
                cold_junction_ao_test_exec(tok, argc);
                break;
            case APP_TEST_CTX_CHANNEL:
                channel_ao_test_exec(tok, argc);
                break;
            default:
                break;
        }
        return;
    }

    if ( app_test_str_eq(tok[0], "help") != 0U ) {
        if ( argc != 1U ) {
            app_test_error_print();
            return;
        }
        main_help_print();
        return;
    }
    if ( app_test_str_eq(tok[0], "modbus_ao_test") != 0U ) {
        if ( argc != 1U ) {
            app_test_error_print();
            return;
        }
        enter_context(me, APP_TEST_CTX_MODBUS);
        return;
    }
    if ( app_test_str_eq(tok[0], "cold_junction_ao_test") != 0U ) {
        if ( argc != 1U ) {
            app_test_error_print();
            return;
        }
        enter_context(me, APP_TEST_CTX_CJC);
        return;
    }
    if ( app_test_str_eq(tok[0], "channel_ao_test") != 0U ) {
        if ( argc != 1U ) {
            app_test_error_print();
            return;
        }
        enter_context(me, APP_TEST_CTX_CHANNEL);
        return;
    }
    app_test_unknown_print(tok[0]);
}

static void poll_rtt(ao_test_menu_t* me)
{
    uint8_t chunk[APP_TEST_READ_CHUNK_SIZE];
    unsigned got;
    unsigned consumed;
    unsigned i;
    char c;

    consumed = 0U;
    while ( consumed < APP_TEST_READ_BUDGET ) {
        got = SEGGER_RTT_Read(0U, chunk, APP_TEST_READ_CHUNK_SIZE);
        if ( got == 0U ) {
            break;
        }
        consumed += got;
        for ( i = 0U; i < got; ++i ) {
            c = (char)chunk[i];
            if ( (c == '\r') || (c == '\n') ) {
                if ( me->line_bad != 0U ) {
                    app_test_error_print();
                } else if ( me->line_len > 0U ) {
                    me->line[me->line_len] = '\0';
                    cmd_exec(me, me->line);
                }
                me->line_len = 0U;
                me->line_bad = 0U;
            } else if ( c == '\0' ) {
                /* RTT 填充字节，忽略。 */
            } else if ( me->line_bad != 0U ) {
                /* 超长行余下部分丢弃到行尾。 */
            } else if ( me->line_len < (APP_TEST_LINE_BUF_SIZE - 1U) ) {
                me->line[me->line_len] = c;
                ++me->line_len;
            } else {
                me->line_bad = 1U;
            }
        }
    }
}

static QState menu_initial(ao_test_menu_t* const me, void const* const par)
{
    Q_UNUSED_PAR(par);
    return Q_TRAN(&menu_active);
}

static QState menu_active(ao_test_menu_t* const me, QEvt const* const e)
{
    QState status;

    switch ( e->sig ) {
        case Q_ENTRY_SIG: {
            QTimeEvt_armX(&me->te_poll, APP_TEST_POLL_MS, APP_TEST_POLL_MS);
            status = Q_HANDLED();
            break;
        }
        case APP_TEST_POLL_SIG: {
            poll_rtt(me);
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

void ao_test_menu_ctor(ao_test_menu_t* me)
{
    QActive_ctor(&me->super, Q_STATE_CAST(&menu_initial));
    QTimeEvt_ctorX(&me->te_poll, Q_ACTIVE_UPCAST(me), APP_TEST_POLL_SIG, 0U);
    me->line_len = 0U;
    me->line_bad = 0U;
    me->context  = (uint8_t)APP_TEST_CTX_NONE;
}
