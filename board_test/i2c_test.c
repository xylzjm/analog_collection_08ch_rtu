/**
 * @file i2c_test.c
 * @brief 软件 I2C 总线测试：空闲线电平、地址扫描、位拍与总线恢复。
 */

#include "SEGGER_RTT.h"

#include "at32f421_wk_config.h"
#include "wk_gpio.h"
#include "wk_system.h"

#include "i2c_soft.h"

#include "i2c_soft_board.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 常量与会话状态                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 标准 7 位地址扫描范围的起点。 */
#define I2C_TEST_SCAN_FIRST 0x08U

/** @brief 标准 7 位地址扫描范围的终点。 */
#define I2C_TEST_SCAN_LAST 0x77U

/** @brief 位拍默认脉冲数与上限。 */
#define I2C_TEST_PULSE_DEFAULT 9U
#define I2C_TEST_PULSE_MAX     100U

/** @brief 软件 I2C 默认位半周期（微秒）。 */
#define I2C_TEST_HALF_PERIOD_US 5U

/** @brief 交互会话已建立；init 失败后仍允许执行恢复诊断。 */
static uint8_t s_ready;
/** @brief 最近一次软件 I2C 初始化结果。 */
static i2c_soft_status_t s_init_status;

/*----------------------------------------------------------------------------*/
/* 总线状态与会话管理                                                         */
/*----------------------------------------------------------------------------*/

/** @brief 将软件 I2C 状态转为固定 RTT 文本，未知状态有统一兜底。 */
static char const* i2c_status_name(i2c_soft_status_t status)
{
    switch ( status ) {
        case I2C_SOFT_OK:       return "OK";
        case I2C_SOFT_ERR_ARG:  return "ERR_ARG";
        case I2C_SOFT_ERR_NACK: return "ERR_NACK";
        case I2C_SOFT_ERR_BUS:  return "ERR_BUS";
    }
    return "ERR_UNKNOWN";
}

/** @brief 恢复引脚并初始化总线；错误仅报告，保留恢复诊断入口。 */
static void i2c_setup(void)
{
    bt_idle_all();
    s_init_status = i2c_soft_board_init();
    s_ready       = 1U;
    if ( s_init_status != I2C_SOFT_OK ) {
        (void)SEGGER_RTT_printf(0U, "i2c_soft_board_init: %s\r\n",
                                i2c_status_name(s_init_status));
    }
}

/** @brief 仅释放本用例建立的总线会话，恢复 GPIO 空闲态。 */
static void i2c_teardown(void)
{
    if ( s_ready != 0U ) {
        bt_idle_all();
        s_ready = 0U;
    }
}

/** @brief 复用已建立会话；仅首次交互才执行 setup。 */
static void ensure_ready(void)
{
    if ( s_ready == 0U ) {
        i2c_setup();
    }
}

/** @brief 将总线线电平转为 1=释放、0=拉低。 */
static uint8_t line_read(gpio_type* port, uint16_t pin)
{
    return (gpio_input_data_bit_read(port, pin) != RESET) ? 1U : 0U;
}

/** @brief 从 GPIO 独立回读 SDA/SCL，不从缓存推导电平。 */
static void i2c_pins_print(void)
{
    (void)SEGGER_RTT_printf(0U, "i2c sda=%u scl=%u\r\n",
                            (unsigned)line_read(I2C_SDA_GPIO_PORT,
                                                I2C_SDA_PIN),
                            (unsigned)line_read(I2C_SCL_GPIO_PORT,
                                                I2C_SCL_PIN));
}

/*----------------------------------------------------------------------------*/
/* 总线操作与一键流程                                                         */
/*----------------------------------------------------------------------------*/

/** @brief 仅将 ACK 计入 found，非 NACK 异常计入 errors。 */
static void i2c_scan(void)
{
    i2c_soft_t* bus;
    i2c_soft_status_t status;
    uint16_t addr;
    uint8_t found;
    uint8_t errors;

    ensure_ready();
    bus    = i2c_soft_board_get();
    found  = 0U;
    errors = 0U;
    for ( addr = I2C_TEST_SCAN_FIRST; addr <= I2C_TEST_SCAN_LAST; ++addr ) {
        status = i2c_soft_probe(bus, (uint8_t)addr);
        if ( status == I2C_SOFT_OK ) {
            (void)SEGGER_RTT_printf(0U, "  ack 0x%02X\r\n", (unsigned)addr);
            ++found;
        } else if ( status != I2C_SOFT_ERR_NACK ) {
            ++errors;
        }
    }
    (void)SEGGER_RTT_printf(0U, "scan 0x%02X-0x%02X found=%u errors=%u\r\n",
                            (unsigned)I2C_TEST_SCAN_FIRST,
                            (unsigned)I2C_TEST_SCAN_LAST,
                            (unsigned)found, (unsigned)errors);
}

/** @brief 释放开漏总线后，以固定半周期位拍 SCL。 */
static void i2c_pulse(uint32_t count)
{
    uint32_t i;

    ensure_ready();
    /* 开漏输出写 1 即释放总线；位拍直接验证 PA1/PA2 的释放与回读。 */
    gpio_bits_write(I2C_SDA_GPIO_PORT, I2C_SDA_PIN, TRUE);
    gpio_bits_write(I2C_SCL_GPIO_PORT, I2C_SCL_PIN, TRUE);
    wk_delay_us(I2C_TEST_HALF_PERIOD_US);
    i2c_pins_print();
    for ( i = 0U; i < count; ++i ) {
        gpio_bits_write(I2C_SCL_GPIO_PORT, I2C_SCL_PIN, FALSE);
        wk_delay_us(I2C_TEST_HALF_PERIOD_US);
        gpio_bits_write(I2C_SCL_GPIO_PORT, I2C_SCL_PIN, TRUE);
        wk_delay_us(I2C_TEST_HALF_PERIOD_US);
    }
    i2c_pins_print();
    (void)SEGGER_RTT_printf(0U, "pulse=%u done\r\n", (unsigned)count);
}

/** @brief 执行总线恢复，并报告结果与恢复后的线电平。 */
static void i2c_recover(void)
{
    i2c_soft_status_t status;

    ensure_ready();
    status = i2c_soft_bus_recover(i2c_soft_board_get());
    (void)SEGGER_RTT_printf(0U, "recover: %s\r\n",
                            i2c_status_name(status));
    i2c_pins_print();
}

/**
 * @brief 自包含执行 init、扫描、位拍与恢复，最后结束会话。
 *
 * @note PASS 只要求 init 与 recover 成功；扫描计数另行报告。
 */
static void i2c_run(void)
{
    i2c_soft_status_t recover_status;

    i2c_teardown();
    ensure_ready();
    (void)SEGGER_RTT_printf(0U, "i2c_test run\r\n");
    (void)SEGGER_RTT_printf(0U, "init: %s\r\n",
                            i2c_status_name(s_init_status));
    i2c_pins_print();
    i2c_scan();
    i2c_pulse(I2C_TEST_PULSE_DEFAULT);
    recover_status = i2c_soft_bus_recover(i2c_soft_board_get());
    (void)SEGGER_RTT_printf(0U, "recover: %s\r\n",
                            i2c_status_name(recover_status));
    i2c_pins_print();
    if ( (s_init_status == I2C_SOFT_OK)
         && (recover_status == I2C_SOFT_OK) ) {
        (void)SEGGER_RTT_printf(0U, "i2c_test: PASS\r\n");
    } else {
        (void)SEGGER_RTT_printf(0U, "i2c_test: FAIL\r\n");
    }
    i2c_teardown();
}

/*----------------------------------------------------------------------------*/
/* 子命令入口                                                                 */
/*----------------------------------------------------------------------------*/

void i2c_test_help(void)
{
    (void)SEGGER_RTT_printf(0U, "i2c_test: soft I2C bus (PA1 SDA, PA2 SCL)\r\n");
    (void)SEGGER_RTT_printf(0U, "  help              this list\r\n");
    (void)SEGGER_RTT_printf(0U, "  back              leave and reset pins\r\n");
    (void)SEGGER_RTT_printf(0U, "  pins              print SDA/SCL levels\r\n");
    (void)SEGGER_RTT_printf(0U, "  scan              probe 0x08-0x77 addresses\r\n");
    (void)SEGGER_RTT_printf(0U, "  probe <addr>      probe one 7-bit address\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  pulse [n]         release bus and pulse SCL n times\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "                    default 9, max 100, 5 us half period\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  recover           run 9-pulse SDA bus recovery\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  run               init+scan+pulse+recover with teardown\r\n");
    (void)SEGGER_RTT_printf(0U, "  addr accepts decimal or 0x hex\r\n");
}

void i2c_test_exec(char* tok[], uint8_t argc)
{
    uint32_t value;
    i2c_soft_status_t status;

    if ( bt_str_eq(tok[0], "pins") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        i2c_pins_print();
        return;
    }
    if ( bt_str_eq(tok[0], "scan") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        i2c_scan();
        return;
    }
    if ( bt_str_eq(tok[0], "probe") != 0U ) {
        if ( (argc != 2U) || (bt_u32_parse(tok[1], &value) == 0U)
             || (value == 0U) || (value > 0x77U) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        status = i2c_soft_probe(i2c_soft_board_get(), (uint8_t)value);
        (void)SEGGER_RTT_printf(0U, "probe 0x%02X: %s\r\n", (unsigned)value,
                                i2c_status_name(status));
        return;
    }
    if ( bt_str_eq(tok[0], "pulse") != 0U ) {
        if ( argc == 1U ) {
            value = I2C_TEST_PULSE_DEFAULT;
        } else if ( (argc == 2U) && (bt_u32_parse(tok[1], &value) != 0U) ) {
        } else {
            bt_error_print();
            return;
        }
        if ( (value == 0U) || (value > I2C_TEST_PULSE_MAX) ) {
            bt_error_print();
            return;
        }
        i2c_pulse(value);
        return;
    }
    if ( bt_str_eq(tok[0], "recover") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        i2c_recover();
        return;
    }
    if ( bt_str_eq(tok[0], "run") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        i2c_run();
        return;
    }
    bt_unknown_print(tok[0]);
}

void i2c_test_leave(void)
{
    i2c_teardown();
}
