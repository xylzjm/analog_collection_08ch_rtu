#include <stddef.h>
#include <stdint.h>

#include "at32f421_wk_config.h"
#include "wk_system.h"

#include "board.h"
#include "board_pinmap.h"

#include "sig24131_board.h"

/*----------------------------------------------------------------------------*/
/* 传输时序与状态                                                             */
/*----------------------------------------------------------------------------*/

/** @brief SPI 标志超时，单位为板级节拍毫秒。 */
#define SPI_TRANSFER_TIMEOUT_TICKS 10U

/** @brief 片选拉低到首字节时钟的建立时间。
 *  手册 t8 仅要求 50 ns，但实际 CS 路径带回弹，过早起时钟会使位计数错位；
 *  100 us 为覆盖回弹的实测取值，推导与压测记录见 README。 */
#define CS_SETUP_DELAY_US 100U

/** @brief 已装配通道的驱动对象，板级拥有存储。 */
static sig24131_t devices[BOARD_CHANNEL_COUNT];

/*----------------------------------------------------------------------------*/
/* SPI 传输与片选端口                                                         */
/*----------------------------------------------------------------------------*/

/** @brief 等 SPI 标志置位，超时返回 SIG24131_ERR_IO。 */
static sig24131_status_t wait_flag_set(uint32_t flag)
{
    uint32_t start_tick;

    start_tick = board_tick_get();
    while ( spi_i2s_flag_get(SPI1, flag) == RESET ) {
        if ( (uint32_t)(board_tick_get() - start_tick)
             >= SPI_TRANSFER_TIMEOUT_TICKS ) {
            return SIG24131_ERR_IO;
        }
    }
    return SIG24131_OK;
}

/** @brief 等 SPI 标志清零，超时返回 SIG24131_ERR_IO。 */
static sig24131_status_t wait_flag_clear(uint32_t flag)
{
    uint32_t start_tick;

    start_tick = board_tick_get();
    while ( spi_i2s_flag_get(SPI1, flag) != RESET ) {
        if ( (uint32_t)(board_tick_get() - start_tick)
             >= SPI_TRANSFER_TIMEOUT_TICKS ) {
            return SIG24131_ERR_IO;
        }
    }
    return SIG24131_OK;
}

/** @brief 全双工传输一帧，清接收残留并等待末位移出。 */
static sig24131_status_t spi_transfer(void* ctx,
                                      const uint8_t* tx,
                                      uint8_t* rx,
                                      size_t len)
{
    size_t index;
    sig24131_status_t status;

    (void)ctx;
    if ( (tx == NULL || rx == NULL) && len != 0U ) {
        return SIG24131_ERR_ARG;
    }

    /* 先清上一帧残留，否则读窗口错后一个字节，末字节少一个时钟。 */
    while ( spi_i2s_flag_get(SPI1, SPI_I2S_RDBF_FLAG) != RESET ) {
        (void)spi_i2s_data_receive(SPI1);
    }

    for ( index = 0U; index < len; ++index ) {
        status = wait_flag_set(SPI_I2S_TDBE_FLAG);
        if ( status != SIG24131_OK ) {
            return status;
        }

        spi_i2s_data_transmit(SPI1, tx[index]);

        status = wait_flag_set(SPI_I2S_RDBF_FLAG);
        if ( status != SIG24131_OK ) {
            return status;
        }

        rx[index] = (uint8_t)spi_i2s_data_receive(SPI1);
    }

    /* 等移位器空闲再释放片选，否则末字节的时钟落在 CS 之后被截断。 */
    return wait_flag_clear(SPI_I2S_BF_FLAG);
}

/** @brief 拉低片选并按硬件路径等待建立。 */
static sig24131_status_t cs_assert(void* ctx)
{
    const board_pin_binding_t* cs;

    cs = (const board_pin_binding_t*)ctx;
    if ( cs == NULL || cs->port == NULL ) {
        return SIG24131_ERR_ARG;
    }
    gpio_bits_reset(cs->port, cs->pin);
    /* 等片选在芯片脚上真正落下再开时钟（见 CS_SETUP_DELAY_US）。 */
    wk_delay_us(CS_SETUP_DELAY_US);
    return SIG24131_OK;
}

/** @brief 拉高片选，结束当前帧。 */
static sig24131_status_t cs_release(void* ctx)
{
    const board_pin_binding_t* cs;

    cs = (const board_pin_binding_t*)ctx;
    if ( cs == NULL || cs->port == NULL ) {
        return SIG24131_ERR_ARG;
    }
    gpio_bits_set(cs->port, cs->pin);
    return SIG24131_OK;
}

/*----------------------------------------------------------------------------*/
/* 板级驱动接口                                                               */
/*----------------------------------------------------------------------------*/

sig24131_status_t sig24131_board_ctor(uint8_t channel)
{
    sig24131_port_t port;
    sig24131_status_t status;

    if ( channel >= BOARD_CHANNEL_COUNT ) {
        return SIG24131_ERR_ARG;
    }

    port.ctx          = (void*)board_pinmap_ncs(channel);
    port.spi_transfer = spi_transfer;
    port.cs_assert    = cs_assert;
    port.cs_release   = cs_release;

    status = sig24131_ctor(&devices[channel], &port);
    if ( status != SIG24131_OK ) {
        return status;
    }

    return cs_release(port.ctx);
}

sig24131_status_t sig24131_board_ctor_all(void)
{
    sig24131_status_t status;
    uint8_t channel;

    for ( channel = 0U; channel < BOARD_CHANNEL_COUNT; ++channel ) {
        status = sig24131_board_ctor(channel);
        if ( status != SIG24131_OK ) {
            return status;
        }
    }

    return SIG24131_OK;
}

sig24131_status_t sig24131_board_reset(uint8_t channel)
{
    if ( channel >= BOARD_CHANNEL_COUNT ) {
        return SIG24131_ERR_ARG;
    }

    return sig24131_reset(&devices[channel]);
}

sig24131_status_t sig24131_board_reset_all(void)
{
    sig24131_status_t status;
    sig24131_status_t result = SIG24131_OK;
    uint8_t channel;

    for ( channel = 0U; channel < BOARD_CHANNEL_COUNT; ++channel ) {
        status = sig24131_board_reset(channel);
        if ( status != SIG24131_OK && result == SIG24131_OK ) {
            result = status;
        }
    }

    /* 不提前返回，确保所有已装配器件都收到复位；保留首个失败状态。
     * 所有复位命令发出后，共享一次 SIG24131_RESET_DELAY_MS 稳定等待。 */
    wk_delay_ms(SIG24131_RESET_DELAY_MS);
    return result;
}

sig24131_t* sig24131_board_get_device(uint8_t channel)
{
    if ( channel >= BOARD_CHANNEL_COUNT ) {
        return NULL;
    }
    return &devices[channel];
}
