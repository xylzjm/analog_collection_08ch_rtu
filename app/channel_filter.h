#ifndef CHANNEL_FILTER_H
#define CHANNEL_FILTER_H

/**
 * @file channel_filter.h
 * @brief convert() 前对中值与一阶 EMA 级联的 ADC 码值滤波（无 QP 依赖）。
 *
 * 参数编译期固定、全通道同参，不进 KV 且不动 ch_config_t 布局；改配仅复位状态并重算 α。
 * 码值域契约与准入规则见 docs/ao/channel_ao.md 的滤波小节。
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*----------------------------------------------------------------------------*/
/* 编译期参数（单一出处）                                                     */
/*----------------------------------------------------------------------------*/

/** @brief 滤波总开关：0 时 push() 直通、init/reset() 编译为 no-op（ROM 逃生口）。 */
#ifndef CHANNEL_FILTER_ENABLE
#define CHANNEL_FILTER_ENABLE 1
#endif

/** @brief EMA 时间常数 τ，单位秒（阶跃 95 % 落定 ≈ 3τ）。 */
#define CHANNEL_FILTER_TAU_SEC 0.2f

/**
 * @brief 中值窗口长度，编译期可覆盖，必须为正奇数。
 *
 * 整窗预填、滑窗与排序使用同一长度；正奇数保证唯一中位数。
 */
#ifndef CHANNEL_FILTER_WINDOW
#define CHANNEL_FILTER_WINDOW 3
#endif

#if ( CHANNEL_FILTER_WINDOW < 1 ) || ((CHANNEL_FILTER_WINDOW % 2) == 0)
#error "CHANNEL_FILTER_WINDOW must be a positive odd integer"
#endif

/*----------------------------------------------------------------------------*/
/* 滤波状态                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 每通道滤波状态（channel_ao_t 内嵌，一 AO 一实例）。
 *
 * 码值契约：24 位有符号域（SIG24131 解码结果），float 状态可精确表达
 * 其全部整数。
 */
typedef struct {
    int32_t window[CHANNEL_FILTER_WINDOW]; /**< 中值窗口（首值预填）。 */
    uint8_t count;                         /**< 0 = 复位后未推入，首次推入预填后恒为 CHANNEL_FILTER_WINDOW。 */
    float ema_state;                       /**< EMA 状态（float 域）。 */
    float alpha;                           /**< EMA 系数 α = 1/(1+τ·R)。 */
} channel_filter_t;

/*----------------------------------------------------------------------------*/
/* 公开接口                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 初始化滤波状态：按采样速率重算 α 并复位窗口。
 *
 * @param f 滤波状态。
 * @param rate_millihz 采样速率，单位 mHz；0 表示关闭 EMA 平滑（α = 1）。
 * @note CHANNEL_FILTER_ENABLE 为 0 时编译为空操作。
 */
void channel_filter_init(channel_filter_t* f,
                         uint32_t rate_millihz);

/**
 * @brief 复位窗口与 EMA 状态，保留 α；下次推入重新预填。
 *
 * @param f 滤波状态。
 * @note CHANNEL_FILTER_ENABLE 为 0 时编译为空操作。
 */
void channel_filter_reset(channel_filter_t* f);

/**
 * @brief 推入一个码值并取回滤波结果。
 *
 * 中值后按 α 做 EMA，向最近整数取整（±0.5 LSB）且不越出已推入码值极值；首值预填
 * 窗口与 EMA 并原样返回，立即生效。准入规则见 docs/ao/channel_ao.md 的滤波小节。
 *
 * @param f 滤波状态。
 * @param code ADC 码值（24 位有符号域）。
 * @return 滤波后的码值。
 * @note CHANNEL_FILTER_ENABLE 为 0 时直通返回 code。
 */
int32_t channel_filter_push(channel_filter_t* f,
                            int32_t code);

#ifdef __cplusplus
}
#endif

#endif
