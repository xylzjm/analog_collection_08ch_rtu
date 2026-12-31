/**
 * @file rs485_test.c
 * @brief RS485 测试：USART1 9600 8N1 帧收发与 DE 方向控制。
 */

#include "SEGGER_RTT.h"

#include "at32f421_wk_config.h"
#include "wk_gpio.h"
#include "wk_system.h"
#include "wk_usart.h"

#include "board.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 常量与会话状态                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 发送/接收缓冲容量。 */
#define RS485_TEST_BUF_SIZE 64U

/** @brief 单字节发送标志等待超时，单位毫秒。 */
#define RS485_TEST_BYTE_TIMEOUT_MS 20U

/** @brief 默认接收超时，单位毫秒。 */
#define RS485_TEST_RX_TIMEOUT_MS 300U

/** @brief 每次 xfer/recv 允许的最大超时，单位毫秒。 */
#define RS485_TEST_RX_TIMEOUT_MAX_MS 5000U

/** @brief 默认发送帧：读地址 1 的保持寄存器 0；仅对端线上地址为 1 时有效。 */
static const uint8_t default_frame[] = {
    0x01U, 0x03U, 0x00U, 0x00U, 0x00U, 0x01U, 0x84U, 0x0AU};

/** @brief USART1 测试会话已建立。 */
static uint8_t s_ready;

/*----------------------------------------------------------------------------*/
/* 内部辅助                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 回读 DE，高电平为发送方向。 */
static uint8_t de_read(void)
{
    return (gpio_input_data_bit_read(USART_DE_GPIO_PORT, USART_DE_PIN)
            != RESET)
               ? 1U
               : 0U;
}

/** @brief 设置 DE，非 0 电平选择发送方向。 */
static void de_write(uint8_t level)
{
    if ( level != 0U ) {
        gpio_bits_set(USART_DE_GPIO_PORT, USART_DE_PIN);
    } else {
        gpio_bits_reset(USART_DE_GPIO_PORT, USART_DE_PIN);
    }
}

/** @brief 按毫秒超时等待 USART 标志置位。 */
static uint8_t rs485_wait_flag(uint32_t flag, uint32_t timeout_ms)
{
    uint32_t start_tick;

    start_tick = board_tick_get();
    while ( usart_flag_get(USART1, flag) == RESET ) {
        if ( (uint32_t)(board_tick_get() - start_tick) >= timeout_ms ) {
            return 0U;
        }
    }
    return 1U;
}

/** @brief 初始化 9600 8N1，改用轮询并使 DE 回到接收态。 */
static void rs485_setup(void)
{
    bt_idle_all();
    wk_usart1_init();

    usart_interrupt_enable(USART1, USART_ERR_INT, FALSE);
    usart_interrupt_enable(USART1, USART_RDBF_INT, FALSE);
    usart_interrupt_enable(USART1, USART_TDBE_INT, FALSE);
    usart_interrupt_enable(USART1, USART_TDC_INT, FALSE);
    usart_flag_clear(USART1, USART_TDC_FLAG);
    while ( usart_flag_get(USART1, USART_RDBF_FLAG) != RESET ) {
        (void)usart_data_receive(USART1);
    }
    usart_receiver_enable(USART1, TRUE);
    usart_transmitter_enable(USART1, TRUE);
    de_write(0U);
    s_ready = 1U;
}

/** @brief 先拉低 DE，关闭并复位 USART1，再恢复引脚。 */
static void rs485_teardown(void)
{
    gpio_init_type gpio_init_struct;

    if ( s_ready == 0U ) {
        return;
    }
    de_write(0U);
    usart_interrupt_enable(USART1, USART_ERR_INT, FALSE);
    usart_interrupt_enable(USART1, USART_RDBF_INT, FALSE);
    usart_interrupt_enable(USART1, USART_TDBE_INT, FALSE);
    usart_interrupt_enable(USART1, USART_TDC_INT, FALSE);
    usart_transmitter_enable(USART1, FALSE);
    usart_receiver_enable(USART1, FALSE);
    usart_enable(USART1, FALSE);
    crm_periph_reset(CRM_USART1_PERIPH_RESET, TRUE);
    crm_periph_reset(CRM_USART1_PERIPH_RESET, FALSE);

    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_mode = GPIO_MODE_INPUT;
    gpio_init_struct.gpio_pins = GPIO_PINS_9 | GPIO_PINS_10;
    gpio_init_struct.gpio_pull = GPIO_PULL_NONE;
    gpio_init(GPIOA, &gpio_init_struct);

    bt_idle_all();
    s_ready = 0U;
}

/** @brief 复用已建立会话；仅首次交互才执行 setup。 */
static void ensure_ready(void)
{
    if ( s_ready == 0U ) {
        rs485_setup();
    }
}

/*----------------------------------------------------------------------------*/
/* 收发与用例流程                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 拉高 DE 后发送，等 TDC 完成或超时后拉低 DE。 */
static uint8_t rs485_send(uint8_t const* data, uint8_t len)
{
    uint8_t i;

    usart_flag_clear(USART1, USART_TDC_FLAG);
    de_write(1U);
    wk_delay_us(10U);
    for ( i = 0U; i < len; ++i ) {
        if ( rs485_wait_flag(USART_TDBE_FLAG,
                             RS485_TEST_BYTE_TIMEOUT_MS)
             == 0U ) {
            de_write(0U);
            return 0U;
        }
        usart_data_transmit(USART1, (uint16_t)data[i]);
    }
    if ( rs485_wait_flag(USART_TDC_FLAG, RS485_TEST_BYTE_TIMEOUT_MS)
         == 0U ) {
        de_write(0U);
        return 0U;
    }
    usart_flag_clear(USART1, USART_TDC_FLAG);
    de_write(0U);
    return 1U;
}

/** @brief 接收至缓冲满或静默超时，每收一字节刷新超时。 */
static uint8_t rs485_recv(uint8_t* data, uint8_t max_len, uint32_t timeout_ms)
{
    uint32_t start_tick;
    uint8_t count;
    uint32_t errors;
    uint8_t byte;

    count      = 0U;
    start_tick = board_tick_get();
    while ( (count < max_len)
            && ((uint32_t)(board_tick_get() - start_tick) < timeout_ms) ) {
        /* 先取走 RDBF 数据，再用 sts+dt 读清除错误标志，避免吞掉该字节。 */
        if ( usart_flag_get(USART1, USART_RDBF_FLAG) != RESET ) {
            byte        = (uint8_t)usart_data_receive(USART1);
            data[count] = byte;
            ++count;
            start_tick = board_tick_get();
        }
        errors = 0U;
        if ( usart_flag_get(USART1, USART_NERR_FLAG) != RESET ) {
            errors |= USART_NERR_FLAG;
        }
        if ( usart_flag_get(USART1, USART_ROERR_FLAG) != RESET ) {
            errors |= USART_ROERR_FLAG;
        }
        if ( usart_flag_get(USART1, USART_FERR_FLAG) != RESET ) {
            errors |= USART_FERR_FLAG;
        }
        if ( usart_flag_get(USART1, USART_PERR_FLAG) != RESET ) {
            errors |= USART_PERR_FLAG;
        }
        if ( errors != 0U ) {
            usart_flag_clear(USART1, errors);
        }
    }
    return count;
}

/** @brief 输出发送结果与 DE 回读，不判定对端应答。 */
static void rs485_send_and_report(uint8_t const* data, uint8_t len)
{
    uint8_t ok;

    bt_bytes_print("tx", data, len);
    ok = rs485_send(data, len);
    if ( ok != 0U ) {
        (void)SEGGER_RTT_printf(0U, "send: OK\r\n");
    } else {
        (void)SEGGER_RTT_printf(0U, "send: timeout\r\n");
    }
    (void)SEGGER_RTT_printf(0U, "de_after=%u\r\n", (unsigned)de_read());
}

/** @brief 串联发送与接收，用于半双工“发一帧收一帧”诊断。 */
static void rs485_xfer(uint8_t const* data, uint8_t len, uint32_t timeout_ms)
{
    uint8_t rx[RS485_TEST_BUF_SIZE];
    uint8_t rx_len;

    rs485_send_and_report(data, len);
    rx_len = rs485_recv(rx, (uint8_t)RS485_TEST_BUF_SIZE, timeout_ms);
    bt_bytes_print("rx", rx, rx_len);
    (void)SEGGER_RTT_printf(0U, "rx_count=%u\r\n", (unsigned)rx_len);
}

/**
 * @brief 执行默认或自定义帧的收发，并始终结束会话。
 *
 * @note 无响应只打印提示；PASS 要求发送成功且 DE 已释放。
 */
static void rs485_run(uint8_t const* data, uint8_t len)
{
    uint8_t rx[RS485_TEST_BUF_SIZE];
    uint8_t rx_len;
    uint8_t ok;

    rs485_teardown();
    ensure_ready();
    ok = 1U;
    (void)SEGGER_RTT_printf(0U,
                            "rs485_test run: USART1 9600 8N1 DE=PA11\r\n");
    bt_bytes_print("tx", data, len);
    if ( rs485_send(data, len) == 0U ) {
        (void)SEGGER_RTT_printf(0U, "send: timeout\r\n");
        ok = 0U;
    } else {
        (void)SEGGER_RTT_printf(0U, "send: OK\r\n");
    }
    (void)SEGGER_RTT_printf(0U, "de_after=%u\r\n", (unsigned)de_read());
    if ( de_read() != 0U ) {
        ok = 0U;
    }
    rx_len = rs485_recv(rx, (uint8_t)RS485_TEST_BUF_SIZE,
                        RS485_TEST_RX_TIMEOUT_MS);
    bt_bytes_print("rx", rx, rx_len);
    (void)SEGGER_RTT_printf(0U, "rx_count=%u\r\n", (unsigned)rx_len);
    if ( rx_len == 0U ) {
        (void)SEGGER_RTT_printf(
            0U, "no response received (check wiring/DE/peer)\r\n");
    }
    if ( ok != 0U ) {
        (void)SEGGER_RTT_printf(0U, "rs485_test: PASS\r\n");
    } else {
        (void)SEGGER_RTT_printf(0U, "rs485_test: FAIL\r\n");
    }
    rs485_teardown();
}

/*----------------------------------------------------------------------------*/
/* 子命令入口                                                                 */
/*----------------------------------------------------------------------------*/

void rs485_test_help(void)
{
    (void)SEGGER_RTT_printf(
        0U, "rs485_test: USART1 9600 8N1 TX=PA9 RX=PA10 DE=PA11\r\n");
    (void)SEGGER_RTT_printf(0U, "  help              this list\r\n");
    (void)SEGGER_RTT_printf(0U, "  back              leave and reset pins\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  de <0|1>          drive DE pin and read back\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  send <hex>        assert DE, send bytes, release DE\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  recv [ms]         receive bytes (default 300 ms)\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  xfer <hex> [ms]   send then receive response\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  run [hex]         full flow, default Modbus read frame\r\n");
    (void)SEGGER_RTT_printf(0U, "  hex up to 32 bytes\r\n");
}

void rs485_test_exec(char* tok[], uint8_t argc)
{
    uint8_t tx[BOARD_TEST_HEX_MAX_BYTES];
    uint8_t rx[RS485_TEST_BUF_SIZE];
    uint8_t len;
    uint8_t rx_len;
    uint32_t value;
    uint32_t timeout_ms;

    if ( bt_str_eq(tok[0], "de") != 0U ) {
        if ( (argc != 2U) || (bt_u32_parse(tok[1], &value) == 0U)
             || (value > 1U) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        de_write((uint8_t)value);
        (void)SEGGER_RTT_printf(0U, "de=%u\r\n", (unsigned)de_read());
        return;
    }
    if ( bt_str_eq(tok[0], "send") != 0U ) {
        if ( argc != 2U ) {
            bt_error_print();
            return;
        }
        len = bt_hex_parse(tok[1], tx, BOARD_TEST_HEX_MAX_BYTES);
        if ( len == 0U ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        rs485_send_and_report(tx, len);
        return;
    }
    if ( bt_str_eq(tok[0], "recv") != 0U ) {
        if ( argc == 1U ) {
            timeout_ms = RS485_TEST_RX_TIMEOUT_MS;
        } else if ( (argc == 2U)
                    && (bt_u32_parse(tok[1], &timeout_ms) != 0U) ) {
        } else {
            bt_error_print();
            return;
        }
        if ( (timeout_ms == 0U)
             || (timeout_ms > RS485_TEST_RX_TIMEOUT_MAX_MS) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        rx_len = rs485_recv(rx, (uint8_t)RS485_TEST_BUF_SIZE, timeout_ms);
        bt_bytes_print("rx", rx, rx_len);
        (void)SEGGER_RTT_printf(0U, "rx_count=%u\r\n", (unsigned)rx_len);
        return;
    }
    if ( bt_str_eq(tok[0], "xfer") != 0U ) {
        if ( (argc != 2U) && (argc != 3U) ) {
            bt_error_print();
            return;
        }
        len = bt_hex_parse(tok[1], tx, BOARD_TEST_HEX_MAX_BYTES);
        if ( len == 0U ) {
            bt_error_print();
            return;
        }
        if ( argc == 2U ) {
            timeout_ms = RS485_TEST_RX_TIMEOUT_MS;
        } else if ( bt_u32_parse(tok[2], &timeout_ms) == 0U ) {
            bt_error_print();
            return;
        }
        if ( (timeout_ms == 0U)
             || (timeout_ms > RS485_TEST_RX_TIMEOUT_MAX_MS) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        rs485_xfer(tx, len, timeout_ms);
        return;
    }
    if ( bt_str_eq(tok[0], "run") != 0U ) {
        if ( argc == 1U ) {
            rs485_run(default_frame, (uint8_t)sizeof(default_frame));
            return;
        }
        if ( argc == 2U ) {
            len = bt_hex_parse(tok[1], tx, BOARD_TEST_HEX_MAX_BYTES);
            if ( len == 0U ) {
                bt_error_print();
                return;
            }
            rs485_run(tx, len);
            return;
        }
        bt_error_print();
        return;
    }
    bt_unknown_print(tok[0]);
}

void rs485_test_leave(void)
{
    rs485_teardown();
}
