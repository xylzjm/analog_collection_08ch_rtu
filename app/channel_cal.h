#ifndef CHANNEL_CAL_H
#define CHANNEL_CAL_H

/**
 * @file channel_cal.h
 * @brief 出厂两点校准的纯逻辑：恒等系数与边界校验。
 */

#include <stdbool.h>
#include <stdint.h>

#include "app.h"
#include "float_util.h"

#ifdef __cplusplus
extern "C" {
#endif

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

/**
 * @brief 将通道校准设为恒等校正（k=1，b=0）。
 *
 * @param cal 调用者拥有的非空系数对象。
 */
void ch_cal_identity(ch_cal_t* cal);

/**
 * @brief 按通道全部四个槽校验工厂系数。
 *
 * @param cal 待校验的非空系数对象，不修改内容。
 * @return 每个 k 与 b 均有限且位于槽限幅内时返回 true，否则返回 false。
 * @note 调用方拥有对象；协议写入与 KV 读入各在此处完成一次边界校验。
 */
bool ch_cal_validate(const ch_cal_t* cal);

#ifdef __cplusplus
}
#endif

#endif
