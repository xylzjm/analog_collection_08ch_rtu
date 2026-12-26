#ifndef DIP_SWITCH_BOARD_H
#define DIP_SWITCH_BOARD_H

#include "board_config.h"
#include "dip_switch.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 构造板级 3 路地址拨码驱动对象。
 *
 * @return DIP_SWITCH_OK，或驱动构造返回的状态。
 * @note 调用前须完成 board_pinmap_init()；本函数只装配端口与驱动对象，不访问 GPIO。
 *       需要拨码码时，调用方直接调用 dip_switch_read(dip_switch_board_get_device(), &code)；
 *       RC 稳定由调用方负责，生产 main() 在 board_init() 之后采样，board_test 显式等待 5 ms。
 */
dip_switch_status_t dip_switch_board_ctor(void);

/**
 * @brief 返回板级地址拨码驱动对象。
 *
 * @return 板级静态驱动对象的地址。
 * @note 使用前须成功调用 dip_switch_board_ctor()；需要拨码码时直接调用 dip_switch_read()，
 *       本接口不访问 GPIO、不缓存拨码码。
 */
dip_switch_t* dip_switch_board_get_device(void);

#ifdef __cplusplus
}
#endif

#endif
