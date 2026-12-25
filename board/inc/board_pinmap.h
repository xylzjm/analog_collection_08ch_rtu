#ifndef BOARD_PINMAP_H
#define BOARD_PINMAP_H

#include <stdint.h>

#include "at32f421.h"
#include "board_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 一个逻辑板级引脚绑定：GPIO 端口、引脚掩码与丝印标签。 */
typedef struct {
    gpio_type* port;   /**< GPIO 端口。 */
    uint16_t pin;      /**< 引脚掩码（GPIO_PINS_x）。 */
    char const* label; /**< 丝印标签，如 "PB3"。 */
} board_pin_binding_t;

/**
 * @brief 初始化板级专用 GPIO（时钟、COM/CV/nCS 与地址拨码输入）。
 *
 * 可反复调用；使能 GPIOA/B/C/F 时钟，将当前 BOARD_HW_REV 修订的 COM/CV
 * 复位为低电平、nCS 置高电平并配置为推挽输出，地址拨码输入配置为无上下拉输入。
 */
void board_pinmap_init(void);

/**
 * @brief 返回指定通道的 COM 引脚绑定。
 *
 * @param channel 通道号，0 基。
 * @return 引脚绑定；通道越界时返回 NULL。
 */
const board_pin_binding_t* board_pinmap_com(uint8_t channel);

/**
 * @brief 返回指定通道的 CV 引脚绑定。
 *
 * @param channel 通道号，0 基。
 * @return 引脚绑定；通道越界时返回 NULL。
 */
const board_pin_binding_t* board_pinmap_cv(uint8_t channel);

/**
 * @brief 返回指定通道的 SIG24131 片选（nCS）引脚绑定。
 *
 * @param channel 通道号，0 基。
 * @return 引脚绑定；通道越界时返回 NULL。
 */
const board_pin_binding_t* board_pinmap_ncs(uint8_t channel);

#ifdef __cplusplus
}
#endif

#endif
