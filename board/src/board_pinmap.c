#include <stddef.h>

#include "board_pinmap.h"

/*----------------------------------------------------------------------------*/
/* 引脚绑定                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 由端口字母与引脚号生成绑定项，保证标签与硬件绑定一致。 */
#define PIN_BIND(port, pin_num) \
    {GPIO##port, GPIO_PINS_##pin_num, "P" #port #pin_num}

/* 旧板硬件已停用，以下引脚定义仅保留供参考。 */
#if 0
static const board_pin_binding_t com_bindings[BOARD_CHANNEL_COUNT] = {
    PIN_BIND(A, 4),
    PIN_BIND(B, 12),
    PIN_BIND(F, 6),
    PIN_BIND(C, 15),
#if BOARD_CHANNEL_COUNT >= 5U
    PIN_BIND(A, 0),
#endif
#if BOARD_CHANNEL_COUNT >= 6U
    PIN_BIND(B, 15),
#endif
#if BOARD_CHANNEL_COUNT >= 7U
    PIN_BIND(B, 6),
#endif
#if BOARD_CHANNEL_COUNT >= 8U
    PIN_BIND(F, 1),
#endif
};

static const board_pin_binding_t cv_bindings[BOARD_CHANNEL_COUNT] = {
    PIN_BIND(B, 1),
    PIN_BIND(B, 14),
    PIN_BIND(B, 4),
    PIN_BIND(C, 14),
#if BOARD_CHANNEL_COUNT >= 5U
    PIN_BIND(A, 3),
#endif
#if BOARD_CHANNEL_COUNT >= 6U
    PIN_BIND(A, 12),
#endif
#if BOARD_CHANNEL_COUNT >= 7U
    PIN_BIND(B, 5),
#endif
#if BOARD_CHANNEL_COUNT >= 8U
    PIN_BIND(B, 11),
#endif
};

static const board_pin_binding_t ncs_bindings[BOARD_CHANNEL_COUNT] = {
    PIN_BIND(B, 10),
    PIN_BIND(A, 8),
    PIN_BIND(B, 9),
    PIN_BIND(B, 2),
#if BOARD_CHANNEL_COUNT >= 5U
    PIN_BIND(B, 0),
#endif
#if BOARD_CHANNEL_COUNT >= 6U
    PIN_BIND(F, 7),
#endif
#if BOARD_CHANNEL_COUNT >= 7U
    PIN_BIND(B, 13),
#endif
#if BOARD_CHANNEL_COUNT >= 8U
    PIN_BIND(F, 0),
#endif
};
#endif

/** @brief 新板的 COM/CV/nCS 引脚绑定。 */
static const board_pin_binding_t com_bindings[BOARD_CHANNEL_COUNT] = {
    PIN_BIND(B, 3),
    PIN_BIND(C, 15),
    PIN_BIND(B, 11),
    PIN_BIND(A, 12),
#if BOARD_CHANNEL_COUNT >= 5U
    PIN_BIND(B, 14),
#endif
#if BOARD_CHANNEL_COUNT >= 6U
    PIN_BIND(B, 10),
#endif
#if BOARD_CHANNEL_COUNT >= 7U
    PIN_BIND(B, 0),
#endif
#if BOARD_CHANNEL_COUNT >= 8U
    PIN_BIND(F, 1),
#endif
};

static const board_pin_binding_t cv_bindings[BOARD_CHANNEL_COUNT] = {
    PIN_BIND(B, 5),
    PIN_BIND(F, 0),
    PIN_BIND(F, 7),
    PIN_BIND(A, 8),
#if BOARD_CHANNEL_COUNT >= 5U
    PIN_BIND(B, 13),
#endif
#if BOARD_CHANNEL_COUNT >= 6U
    PIN_BIND(B, 2),
#endif
#if BOARD_CHANNEL_COUNT >= 7U
    PIN_BIND(A, 4),
#endif
#if BOARD_CHANNEL_COUNT >= 8U
    PIN_BIND(A, 15),
#endif
};

static const board_pin_binding_t ncs_bindings[BOARD_CHANNEL_COUNT] = {
    PIN_BIND(B, 6),
    PIN_BIND(C, 14),
    PIN_BIND(F, 6),
    PIN_BIND(B, 15),
#if BOARD_CHANNEL_COUNT >= 5U
    PIN_BIND(B, 12),
#endif
#if BOARD_CHANNEL_COUNT >= 6U
    PIN_BIND(B, 1),
#endif
#if BOARD_CHANNEL_COUNT >= 7U
    PIN_BIND(A, 3),
#endif
#if BOARD_CHANNEL_COUNT >= 8U
    PIN_BIND(B, 4),
#endif
};

/** @brief 地址拨码输入（PC13/PB8/PB7）。 */
static const board_pin_binding_t addr_switch_bindings[BOARD_ADDR_SWITCH_COUNT] = {
    PIN_BIND(C, 13),
    PIN_BIND(B, 8),
    PIN_BIND(B, 7),
};

/*----------------------------------------------------------------------------*/
/* 板级接口                                                                   */
/*----------------------------------------------------------------------------*/

void board_pinmap_init(void)
{
    gpio_init_type gpio_init_struct;
    const board_pin_binding_t* pin;
    uint8_t ch;
    uint8_t i;

    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOC_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOF_PERIPH_CLOCK, TRUE);

    /* 先设置输出电平再初始化输出，避免初始化期间误选 SIG24131。 */
    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        pin = board_pinmap_com(ch);
        gpio_bits_reset(pin->port, pin->pin);
        pin = board_pinmap_cv(ch);
        gpio_bits_reset(pin->port, pin->pin);
        pin = board_pinmap_ncs(ch);
        gpio_bits_set(pin->port, pin->pin);
    }

    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init_struct.gpio_out_type       = GPIO_OUTPUT_PUSH_PULL;
    gpio_init_struct.gpio_mode           = GPIO_MODE_OUTPUT;
    gpio_init_struct.gpio_pull           = GPIO_PULL_NONE;
    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        pin                        = board_pinmap_com(ch);
        gpio_init_struct.gpio_pins = pin->pin;
        gpio_init(pin->port, &gpio_init_struct);
        pin                        = board_pinmap_cv(ch);
        gpio_init_struct.gpio_pins = pin->pin;
        gpio_init(pin->port, &gpio_init_struct);
        pin                        = board_pinmap_ncs(ch);
        gpio_init_struct.gpio_pins = pin->pin;
        gpio_init(pin->port, &gpio_init_struct);
    }

    /* 拨码依赖外部上拉，不启用 MCU 内部上下拉。 */
    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_mode = GPIO_MODE_INPUT;
    gpio_init_struct.gpio_pull = GPIO_PULL_NONE;
    for ( i = 0U; i < BOARD_ADDR_SWITCH_COUNT; ++i ) {
        gpio_init_struct.gpio_pins = addr_switch_bindings[i].pin;
        gpio_init(addr_switch_bindings[i].port, &gpio_init_struct);
    }
}

const board_pin_binding_t* board_pinmap_com(uint8_t channel)
{
    if ( channel >= BOARD_CHANNEL_COUNT ) {
        return NULL;
    }
    return &com_bindings[channel];
}

const board_pin_binding_t* board_pinmap_cv(uint8_t channel)
{
    if ( channel >= BOARD_CHANNEL_COUNT ) {
        return NULL;
    }
    return &cv_bindings[channel];
}

const board_pin_binding_t* board_pinmap_ncs(uint8_t channel)
{
    if ( channel >= BOARD_CHANNEL_COUNT ) {
        return NULL;
    }
    return &ncs_bindings[channel];
}

const board_pin_binding_t* board_pinmap_addr_switch(uint8_t index)
{
    if ( index >= BOARD_ADDR_SWITCH_COUNT ) {
        return NULL;
    }
    return &addr_switch_bindings[index];
}

uint8_t board_pinmap_addr_switch_level(uint8_t index)
{
    const board_pin_binding_t* pin;

    pin = board_pinmap_addr_switch(index);
    if ( (pin == NULL) || (pin->port == NULL) || (pin->pin == 0U) ) {
        return BOARD_PINMAP_LEVEL_INVALID;
    }
    return (gpio_input_data_bit_read(pin->port, pin->pin) == RESET) ? 0U : 1U;
}
