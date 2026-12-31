#include "board_pinmap.h"

#include "dip_switch_board.h"

static dip_switch_t device;

/** @brief 按拨码位置读取低有效开关逻辑位。 */
static uint8_t read_pin(void* ctx, uint8_t index)
{
    const board_pin_binding_t* pin;

    (void)ctx;
    /* 驱动固定为 3 路，引脚表由 PIN_BIND 静态生成；闭合的低电平映射为逻辑 1。 */
    pin = board_pinmap_addr_switch(index);
    return (gpio_input_data_bit_read(pin->port, pin->pin) == RESET) ? 1U : 0U;
}

dip_switch_status_t dip_switch_board_ctor(void)
{
    dip_switch_port_t port;

    port.ctx      = NULL;
    port.read_pin = read_pin;
    return dip_switch_ctor(&device, &port, (uint8_t)BOARD_ADDR_SWITCH_COUNT);
}

dip_switch_t* dip_switch_board_get_device(void)
{
    return &device;
}
