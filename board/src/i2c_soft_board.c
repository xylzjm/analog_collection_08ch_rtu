#include "at32f421_wk_config.h"
#include "wk_system.h"

#include "board.h"

#include "i2c_soft_board.h"

static i2c_soft_t i2c_bus;

/*----------------------------------------------------------------------------*/
/* 端口与临界区回调                                                           */
/*----------------------------------------------------------------------------*/

/** @brief 开漏写端口：写 1 释放总线，库不会主动拉高。 */
static void sda_write(void* ctx, uint8_t level)
{
    (void)ctx;
    gpio_bits_write(I2C_SDA_GPIO_PORT, I2C_SDA_PIN,
                    (level != 0U) ? TRUE : FALSE);
}

/** @brief 软件 I2C 的 SCL 开漏写端口。 */
static void scl_write(void* ctx, uint8_t level)
{
    (void)ctx;
    gpio_bits_write(I2C_SCL_GPIO_PORT, I2C_SCL_PIN,
                    (level != 0U) ? TRUE : FALSE);
}

/** @brief 读实际引脚电平；释放的线由外部上拉保持高。 */
static uint8_t sda_read(void* ctx)
{
    (void)ctx;
    return (gpio_input_data_bit_read(I2C_SDA_GPIO_PORT, I2C_SDA_PIN) != RESET)
               ? 1U
               : 0U;
}

/** @brief 读实际 SCL 引脚电平，不使用输出锁存。 */
static uint8_t scl_read(void* ctx)
{
    (void)ctx;
    return (gpio_input_data_bit_read(I2C_SCL_GPIO_PORT, I2C_SCL_PIN) != RESET)
               ? 1U
               : 0U;
}

/** @brief 基于 TMR6 的位延时，在关中断的边沿组内仍可工作。 */
static void delay_us(void* ctx, uint32_t us)
{
    (void)ctx;
    wk_delay_us(us);
}

/** @brief 进入与 QP 共享嵌套计数的临界区。 */
static void critical_enter(void* ctx)
{
    (void)ctx;
    board_critical_enter();
}

/** @brief 退出与 QP 共享嵌套计数的临界区。 */
static void critical_exit(void* ctx)
{
    (void)ctx;
    board_critical_exit();
}

/*----------------------------------------------------------------------------*/
/* 板级总线接口                                                               */
/*----------------------------------------------------------------------------*/

i2c_soft_status_t i2c_soft_board_init(void)
{
    i2c_soft_config_t config;
    i2c_soft_status_t status;

    config.port.ctx       = NULL;
    config.port.sda_write = sda_write;
    config.port.scl_write = scl_write;
    config.port.sda_read  = sda_read;
    config.port.scl_read  = scl_read;
    config.port.delay_us  = delay_us;
    config.critical.ctx   = NULL;
    config.critical.enter = critical_enter;
    config.critical.exit  = critical_exit;
    /* 0 选择默认 5 us；更低半周期不受标准模式保证。 */
    config.half_period_us = 0U;

    status = i2c_soft_ctor(&i2c_bus, &config);
    if ( status != I2C_SOFT_OK ) {
        return status;
    }

    return i2c_soft_init(&i2c_bus);
}

i2c_soft_t* i2c_soft_board_get(void)
{
    return &i2c_bus;
}
