/**
 * @file cold_junction_ao_test.c
 * @brief cold_junction_ao_test 上下文：启动 AoColdJunction 并注入心跳/故障。
 */

#include "app_test.h"

#include "SEGGER_RTT.h"

#include "app_test_trace.h"
#include "cold_junction_ao.h"
#include "tmp75.h"
#include "tmp75_board.h"

/** @brief TMP75 代理设备上下文。 */
typedef struct {
    tmp75_t* real; /**< 板级真实 TMP75 设备。 */
    uint8_t fail;  /**< 非零表示下一次传输注入 IO 失败。 */
} tmp75_proxy_t;

static tmp75_proxy_t proxy;
static tmp75_t test_dev;
static cold_junction_ao_t cjc;
static QEvtPtr cjc_queue[COLD_JUNCTION_AO_QUEUE_LEN];
static app_test_trace_hook_t hook;
static uint8_t started;

static QEvt const tickEvt = QEVT_INITIALIZER(TICK_SIG);

static tmp75_status_t proxy_transfer(void* ctx,
                                     uint8_t address,
                                     const uint8_t* tx,
                                     size_t tx_len,
                                     uint8_t* rx,
                                     size_t rx_len)
{
    tmp75_proxy_t* p = (tmp75_proxy_t*)ctx;

    if ( (p == NULL) || (p->fail != 0U) || (p->real == NULL)
         || (p->real->port.transfer == NULL) ) {
        return TMP75_ERR_IO;
    }
    return p->real->port.transfer(p->real->port.ctx, address, tx, tx_len, rx,
                                  rx_len);
}

static void tick_exec(char* tok[], uint8_t argc)
{
    uint32_t count;
    uint32_t i;

    if ( argc == 1U ) {
        count = 1U;
    } else if ( argc == 2U ) {
        if ( app_test_u32_parse(tok[1], &count) == 0U ) {
            app_test_error_print();
            return;
        }
    } else {
        app_test_error_print();
        return;
    }
    if ( (count == 0U) || (count > 32U) ) {
        app_test_error_print();
        return;
    }
    if ( started == 0U ) {
        (void)SEGGER_RTT_printf(0U, "cold_junction_ao not started\r\n");
        return;
    }
    for ( i = 0U; i < count; ++i ) {
        QACTIVE_POST(Q_ACTIVE_UPCAST(&cjc), &tickEvt, (void*)0);
    }
    (void)SEGGER_RTT_printf(0U, "posted %u TICK_SIG\r\n", (unsigned)count);
}

static void fault_exec(char* tok[], uint8_t argc)
{
    if ( argc != 2U ) {
        app_test_error_print();
        return;
    }
    if ( app_test_str_eq(tok[1], "on") != 0U ) {
        proxy.fail = 1U;
    } else if ( app_test_str_eq(tok[1], "off") != 0U ) {
        proxy.fail = 0U;
    } else {
        app_test_error_print();
        return;
    }
    (void)SEGGER_RTT_printf(0U, "tmp75 fault injection=%s\r\n",
                            (proxy.fail != 0U) ? "on" : "off");
}

void cold_junction_ao_test_help(void)
{
    (void)SEGGER_RTT_printf(
        0U, "cold_junction_ao_test: AoColdJunction isolation\r\n");
    (void)SEGGER_RTT_printf(0U, "  help                  this list\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  exit | back           stop AO and return\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  tick [n]              post n TICK_SIG (default 1, max 32)\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  fault on|off          inject TMP75 IO failure / recover\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  state                 print current AO state\r\n");
}

void cold_junction_ao_test_exec(char* tok[], uint8_t argc)
{
    if ( app_test_str_eq(tok[0], "tick") != 0U ) {
        tick_exec(tok, argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "fault") != 0U ) {
        fault_exec(tok, argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "state") != 0U ) {
        if ( argc != 1U ) {
            app_test_error_print();
            return;
        }
        if ( started == 0U ) {
            (void)SEGGER_RTT_printf(0U, "cold_junction_ao not started\r\n");
        } else {
            (void)SEGGER_RTT_printf(
                0U, "cjc: state=%s err_cnt=%u have_reading=%u\r\n",
                cold_junction_ao_state_name(QASM_GET_STATE_HANDLER(
                    Q_ACTIVE_UPCAST(&cjc))),
                (unsigned)cjc.err_cnt, (unsigned)cjc.have_reading);
        }
        return;
    }
    app_test_unknown_print(tok[0]);
}

void cold_junction_ao_test_enter(void)
{
    tmp75_port_t port;
    tmp75_status_t st;

    proxy.real    = tmp75_board_get_device();
    proxy.fail    = 0U;
    port.ctx      = (void*)&proxy;
    port.transfer = &proxy_transfer;
    st            = tmp75_ctor(&test_dev, &port,
                               (tmp75_address_t)proxy.real->address);
    if ( st != TMP75_OK ) {
        (void)SEGGER_RTT_printf(0U, "tmp75 proxy ctor failed (%d)\r\n",
                                (int)st);
    }
    cold_junction_ao_ctor(&cjc, &test_dev);
    app_test_trace_install(&cjc.super, &hook, "cjc",
                           cold_junction_ao_state_name, "unknown");
    QActive_start(&cjc.super, Q_PRIO(APP_PRIO_CJC, 0U),
                  cjc_queue, COLD_JUNCTION_AO_QUEUE_LEN,
                  (void*)0, 0U, (void*)0);
    started = 1U;
    (void)SEGGER_RTT_printf(0U,
                            "cold_junction_ao_test: AoColdJunction started\r\n");
}

void cold_junction_ao_test_leave(void)
{
    if ( started == 0U ) {
        return;
    }
    (void)QTimeEvt_disarm(&cjc.te_tick);
    app_test_wait_ms(2U);
    app_test_ao_stop(&cjc.super, cjc_queue, COLD_JUNCTION_AO_QUEUE_LEN);
    app_test_trace_remove(&hook);
    proxy.fail = 0U;
    started    = 0U;
}
