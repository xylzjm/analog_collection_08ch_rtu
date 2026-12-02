#ifndef CHANNEL_FILTER_H
#define CHANNEL_FILTER_H

/**
 * @file channel_filter.h
 * @brief 通道码值软件滤波：中值-3 与一阶 EMA 级联（纯模块，无 QP 依赖）。
 *
 * 滤波作用于 ADC 码值域（convert() 之前）：中值级抹单点毛刺，EMA 级按
 * 时间常数 τ 平滑。参数编译期固定、全通道同参；改配只复位状态并按速率
 * 重算 α，不改参数（KV 与 ch_config_t 布局因此不受影响）。准入规则与
 * 设计依据见 docs/ao/channel_ao.md 的滤波小节。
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

/** @brief 中值窗口长度（中值-3）。 */
#define CHANNEL_FILTER_WINDOW 3

/**
 * @brief 每通道滤波状态（channel_ao_t 内嵌，一 AO 一实例）。
 *
 * 码值契约：24 位有符号域（SIG24131 解码结果），float 状态可精确表达
 * 其全部整数。
 */
typedef struct {
    int32_t window[CHANNEL_FILTER_WINDOW]; /**< 中值窗口（首值预填）。 */
    uint8_t count;                         /**< 窗内有效样点数：0 = 复位后未推入，首次推入预填后恒 3。 */
    float ema_state;                       /**< EMA 状态（float 域）。 */
    float alpha;                           /**< EMA 系数 α = 1/(1+τ·R)。 */
} channel_filter_t;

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
 * 中值-3 先抹单点毛刺，EMA 再按 α 平滑；输出向最近整数取整（±0.5 LSB
 * 量化），且恒落在已推入码值的极值范围内。首次推入预填整个窗口与 EMA
 * 状态，返回入参本身（立即有效，无暖机跳变）。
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
