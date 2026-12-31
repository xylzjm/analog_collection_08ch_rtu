#ifndef DIP_SWITCH_BOARD_H
#define DIP_SWITCH_BOARD_H

#include "dip_switch.h"

#include "board_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 构造板级 3 路地址拨码驱动对象。
 *
 * @return DIP_SWITCH_OK，或驱动构造返回的状态。
 * @note 前置条件为 board_pinmap_init() 与调用方负责的 RC 稳定等待；构造不访问 GPIO、不锁存。
 *       需要拨码码时直接调用 dip_switch_read()；启动与等待时机见 README。
 */
dip_switch_status_t dip_switch_board_ctor(void);

/**
 * @brief 返回板级地址拨码驱动对象。
 *
 * @return 板级静态驱动对象的地址。
 * @note 使用前须成功调用 dip_switch_board_ctor()；板级拥有对象存储，整个运行期有效。
 *       本接口不访问 GPIO、不缓存拨码码，不另行采样或锁存。
 */
dip_switch_t* dip_switch_board_get_device(void);

#ifdef __cplusplus
}
#endif

#endif
