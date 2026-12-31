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

/*----------------------------------------------------------------------------*/
/* 定时与队列                                                                 */
/*----------------------------------------------------------------------------*/

/**
 * @brief 队列深度（启动突发 + CJC + 节拍 + APPLY 事件 = 13；不设显式裕量，
 *        安全性来自 QV 排空特性）。
 */
#define CHANNEL_AO_QUEUE_LEN 13U

/** @brief 正常测量期的断线检查周期，单位 tick（3 s）。 */
#define CHANNEL_AO_BREAK_WINDOW_MS 3000U

/** @brief 断线锁存期的重检周期，单位 tick（1 s）。 */
#define CHANNEL_AO_BREAK_RETRY_MS 1000U

/*----------------------------------------------------------------------------*/
/* 活动对象接口                                                               */
/*----------------------------------------------------------------------------*/

/** @brief AoChannel 活动对象。 */
typedef struct {
    QActive super;                   /**< 活动对象基类。 */
    QTimeEvt te_sample;              /**< 采样周期定时器。 */
    QTimeEvt te_settle;              /**< 稳定/检查期限定时器。 */
    QTimeEvt te_break;               /**< 断线窗口/重检定时器。 */
    analog_input_t* input;           /**< 板级通道对象（借用）。 */
    ch_config_t cfg;                 /**< 生效配置。 */
    ch_cal_t cal;                    /**< 当前工厂系数；只在 CONFIG_SET_SIG 时复制。 */
    ch_config_t pending;             /**< 等待 APPLY_SIG 的配置。 */
    channel_filter_t filt;           /**< 码值滤波状态（中值 + EMA）。 */
    float cjc_temp;                  /**< 缓存的冷端温度。 */
    uint32_t settle_ms;              /**< 下一次进入 Settling 的延迟。 */
    uint8_t cjc_valid;               /**< 缓存的冷端有效性。 */
    analog_input_wire_status_t wire; /**< 最近一次检查的断线结果。 */
    uint8_t ch;                      /**< 通道索引，0 基；与事件载荷及镜像/KV 同基。 */
    ch_status_t fault_status;        /**< 故障日志边沿检测的基线状态码。 */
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
