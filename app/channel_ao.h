#ifndef CHANNEL_AO_H
#define CHANNEL_AO_H

/**
 * @file channel_ao.h
 * @brief 通道采集活动对象（每通道一个实例）。
 *
 * 拥有单个通道的整个采集生命周期：配置应用、采样、校准、断线检测循环
 * 以及通道状态。参见 docs/ao/channel_ao.md。
 */

#include "analog_input.h"
#include "qpc.h"

#include "app.h"
#include "channel_filter.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 队列深度（启动突发 + CJC + 节拍 + APPLY 事件 = 13；不设显式裕量，
 *        安全性来自 QV 排空特性）。
 */
#define CHANNEL_AO_QUEUE_LEN 13U

/** @brief 断线检查周期，单位 tick（3 s）。 */
#define CHANNEL_AO_BREAK_WINDOW_MS 3000U

/**
 * @brief 采样值日志总开关：0 时编译裁剪每样点与统计窗输出。
 *
 * 错误与状态日志不受它控制。
 */
#ifndef CHANNEL_AO_LOG_MEAS
#define CHANNEL_AO_LOG_MEAS 1
#endif

/** @brief 每通道日志输出掩码，bit 0 = ch0（0 基）；1 = 输出。 */
#ifndef CHANNEL_AO_LOG_MASK
#define CHANNEL_AO_LOG_MASK 0xFFU
#endif

/** @brief 采样值日志节流：每 N 样点输出一行；1 = 每样点全量。 */
#ifndef CHANNEL_AO_LOG_MEAS_N
#define CHANNEL_AO_LOG_MEAS_N 1
#endif

/**
 * @brief 统计窗容量（样点数）；到顶即停止入窗，绝不回绕。
 *
 * 255 × 2^23 < 2^31：窗内码值（24 位有符号域）的累加和恒在 int32 内。
 */
#define CHANNEL_AO_LOG_WIN_MAX 255U

/**
 * @brief AoChannel 日志状态：只被日志专区读写，改配时整体清零。
 */
typedef struct {
    int32_t raw_min;     /**< 窗内滤波前码最小值（win_n 归零后首样点播种）。 */
    int32_t raw_max;     /**< 窗内滤波前码最大值。 */
    int32_t raw_sum;     /**< 窗内滤波前码累加和。 */
    int32_t filt_min;    /**< 窗内滤波后码最小值。 */
    int32_t filt_max;    /**< 窗内滤波后码最大值。 */
    int32_t filt_sum;    /**< 窗内滤波后码累加和。 */
    int32_t cjc_mc;      /**< 上次记录的冷端温度，mC（变更检测；INT32_MIN = 哨兵未记录）。 */
    uint16_t win_n;      /**< 窗内样点计数，封顶 CHANNEL_AO_LOG_WIN_MAX。 */
    uint16_t tick_n;     /**< 采样日志节流计数，到 CHANNEL_AO_LOG_MEAS_N 归零。 */
    uint8_t read_streak; /**< 连续读失败计数，饱和 255。 */
    uint8_t cjc_valid;   /**< 上次记录的冷端有效性（变更检测）。 */
} channel_ao_log_t;

/** @brief AoChannel 活动对象。 */
typedef struct {
    QActive super;         /**< 活动对象基类。 */
    QTimeEvt te_sample;    /**< 采样周期定时器。 */
    QTimeEvt te_settle;    /**< 稳定/检查期限定时器。 */
    QTimeEvt te_break;     /**< 断线窗口定时器。 */
    analog_input_t* input; /**< 板级通道对象（借用）。 */
    ch_config_t cfg;       /**< 生效配置。 */
    ch_config_t pending;   /**< 等待 APPLY_SIG 的配置。 */
    channel_filter_t filt; /**< 码值软件滤波状态（中值-3 + EMA）。 */
    channel_ao_log_t log;  /**< 日志状态（仅日志专区读写）。 */
    float cjc_temp;        /**< 缓存的冷端温度。 */
    float last_value;      /**< 最近发布的值（故障时冻结）。 */
    uint32_t settle_ms;    /**< 下一次进入 Settling 的延迟。 */
    uint8_t cjc_valid;     /**< 缓存的冷端有效性。 */
    uint8_t wire;          /**< 最近一次检查的 analog_input_wire_status_t。 */
    uint8_t ch;            /**< 通道索引，0 基（0..COUNT-1）；与事件载荷和
                                镜像/KV 存储同基。 */
} channel_ao_t;

/**
 * @brief 构造一个通道活动对象。
 *
 * @param me 调用者拥有的存储。
 * @param ch 通道索引，0 基（0..BOARD_CHANNEL_COUNT-1）。
 * @param input 要接管的板级通道对象；借用，其生命周期必须长于本 AO。
 */
void channel_ao_ctor(channel_ao_t* me,
                     uint8_t ch,
                     analog_input_t* input);

#ifdef __cplusplus
}
#endif

#endif
