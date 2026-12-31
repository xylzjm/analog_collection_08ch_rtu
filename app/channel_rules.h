#ifndef CHANNEL_RULES_H
#define CHANNEL_RULES_H

/**
 * @file channel_rules.h
 * @brief 配置校验与归一化、从站地址基址范围、工厂校准规则的纯逻辑。
 */

#include <stdbool.h>
#include <stdint.h>

#include "app.h"

#ifdef __cplusplus
extern "C" {
#endif

/*----------------------------------------------------------------------------*/
/* 校准限幅                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 工厂线性校正增益的下限。 */
#define CH_CAL_K_MIN 0.5f

/** @brief 工厂线性校正增益的上限。 */
#define CH_CAL_K_MAX 2.0f

/** @brief 热电偶前端物理量的校准偏置限幅，单位 mV。 */
#define CH_CAL_TC_B_LIMIT_MV 10.0f

/** @brief PT100 前端物理量的校准偏置限幅，单位 ohm。 */
#define CH_CAL_PT100_B_LIMIT_OHM 50.0f

/** @brief 4-20 mA 前端物理量的校准偏置限幅，单位 mA。 */
#define CH_CAL_CURRENT_B_LIMIT_MA 10.0f

/** @brief 0-10 V 前端物理量的校准偏置限幅，单位 V。 */
#define CH_CAL_VOLTAGE_B_LIMIT_V 5.0f

Q_ASSERT_STATIC((int)CH_TYPE_MAX == ((int)CH_TYPE_0_10V + 1));

/*----------------------------------------------------------------------------*/
/* 公开接口                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 将通道校准设为恒等校正（k=1，b=0）。
 *
 * @param cal 调用者拥有的非空系数对象。
 */
void channel_cal_identity(ch_cal_t* cal);

/**
 * @brief 按通道全部四个槽校验工厂系数。
 *
 * @param cal 待校验的非空系数对象，不修改内容。
 * @return 每个 k 与 b 均有限且位于槽限幅内时返回 true，否则返回 false。
 * @note 调用方拥有对象；协议写入与 KV 读入各在此处完成一次边界校验。
 */
bool channel_cal_validate(const ch_cal_t* cal);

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
bool channel_cfg_validate(ch_config_t* cfg);

/**
 * @brief 判断 Modbus 从站地址基址是否合法。
 *
 * @param addr 待检查的从站地址基址。
 * @return 位于 1..240（MODBUS_SLAVE_ADDRESS_MIN..REG_MAP_DEV_ADDR_MAX）时
 *         返回 true。
 * @note 合法基址加上锁存的 3 位拨码码仍位于 Modbus 从站地址范围内。
 */
bool channel_cfg_addr_valid(uint16_t addr);

#ifdef __cplusplus
}
#endif

#endif
