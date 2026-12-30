/* app/config_validate.h */
#ifndef CONFIG_VALIDATE_H
#define CONFIG_VALIDATE_H

/** @file config_validate.h @brief 配置校验与归一化、从站地址基址范围的纯逻辑。 */

#include <stdbool.h>
#include <stdint.h>

#include "app.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 校验一份配置并就地归一化。
 *
 * 校验与归一化是同一次操作，使语义相同的配置始终逐字节相等
 * （param_store 的保存变化检查依赖 memcmp）。契约记录在 ch_config_t 上。
 *
 * @param cfg 待校验的非空配置；仅在成功时写回。
 * @return 配置有效（且已归一化）时返回 true，必须拒绝时返回 false。
 *         返回 false 时入参保持不变。
 * @note 调用方传入配置对象地址，不做空指针兜底。
 */
bool config_validate(ch_config_t* cfg);

/**
 * @brief 判断 Modbus 从站地址基址是否合法。
 *
 * @param addr 待检查的从站地址基址。
 * @return 位于 1..240（MODBUS_SLAVE_ADDRESS_MIN..REG_MAP_DEV_ADDR_MAX）时
 *         返回 true。
 * @note 合法基址加上锁存的 3 位拨码码仍位于 Modbus 从站地址范围内。
 */
bool config_addr_valid(uint16_t addr);

#ifdef __cplusplus
}
#endif

#endif
