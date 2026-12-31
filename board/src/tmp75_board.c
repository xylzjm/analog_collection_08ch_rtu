#include <stddef.h>

#include "i2c_soft.h"

#include "i2c_soft_board.h"

#include "tmp75_board.h"

/** @brief 板级唯一 TMP75 驱动对象，板级拥有其存储。 */
static tmp75_t device;

/*----------------------------------------------------------------------------*/
/* I2C 传输端口                                                               */
/*----------------------------------------------------------------------------*/

/** @brief 选择 I2C 写或写-读事务；恢复重试复用同一帧。 */
static i2c_soft_status_t transfer_once(i2c_soft_t* bus,
                                       uint8_t address,
                                       const uint8_t* tx,
                                       size_t tx_len,
                                       uint8_t* rx,
                                       size_t rx_len)
{
    if ( rx_len == 0U ) {
        return i2c_soft_write(bus, address, tx, tx_len);
    }
    return i2c_soft_write_read(bus, address, tx, tx_len, rx, rx_len);
}

/** @brief 经共享总线完成一帧；I2C 错误统一映射为 TMP75_ERR_IO。 */
static tmp75_status_t transfer(void* ctx,
                               uint8_t address,
                               const uint8_t* tx,
                               size_t tx_len,
                               uint8_t* rx,
                               size_t rx_len)
{
    i2c_soft_t* bus = (i2c_soft_t*)ctx;
    i2c_soft_status_t status;

    status = transfer_once(bus, address, tx, tx_len, rx, rx_len);
    if ( status == I2C_SOFT_ERR_BUS ) {
        (void)i2c_soft_bus_recover(bus);
        status = transfer_once(bus, address, tx, tx_len, rx, rx_len);
    }
    return (status == I2C_SOFT_OK) ? TMP75_OK : TMP75_ERR_IO;
}

/*----------------------------------------------------------------------------*/
/* 板级驱动接口                                                               */
/*----------------------------------------------------------------------------*/

tmp75_status_t tmp75_board_ctor(void)
{
    tmp75_port_t port;

    port.ctx      = (void*)i2c_soft_board_get();
    port.transfer = transfer;

    return tmp75_ctor(&device, &port, TMP75_BOARD_ADDRESS);
}

tmp75_t* tmp75_board_get_device(void)
{
    return &device;
}
