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

/** @brief 地址拨码引脚无效时返回的实际电平哨兵。 */
#define BOARD_PINMAP_LEVEL_INVALID 0xFFU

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

/**
 * @brief 返回指定位的地址拨码引脚绑定。
 *
 * @param index 拨码位置，0 基；0=SW_ADDR1、1=SW_ADDR2、2=SW_ADDR3。
 * @return 引脚绑定；位置越界时返回 NULL。
 */
const board_pin_binding_t* board_pinmap_addr_switch(uint8_t index);

/**
 * @brief 读取地址拨码引脚的实际电平。
 *
 * @param index 拨码位置，0 基。
 * @return 低电平返回 0，高电平返回 1；位置或绑定无效时返回
 *         BOARD_PINMAP_LEVEL_INVALID。
 * @note 只读取 GPIO 输入，不做低有效换算，也不重新配置引脚。
 */
uint8_t board_pinmap_addr_switch_level(uint8_t index);

#ifdef __cplusplus
}
#endif

#endif
