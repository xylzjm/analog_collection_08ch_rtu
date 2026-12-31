#ifndef MODBUS_AO_H
#define MODBUS_AO_H

/**
 * @file modbus_ao.h
 * @brief Modbus RTU 从站活动对象：路由、镜像与地址合成。
 *
 * AO 拥有类型化镜像，写事务须校验并同步固化、回读成功才更新镜像；持久化
 * 委托 param_store，reg_map 提供线上映射。线上地址 = 已固化基址 + 上电注入的
 * 拨码码；所有权与事务边界见 docs/ao/modbus_ao.md。
 */

#include "app.h"
#include "modbus_slave.h"
#include "qpc.h"

#ifdef __cplusplus
extern "C" {
#endif

/*----------------------------------------------------------------------------*/
/* 队列与镜像类型                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 队列深度（一轮遥测加一帧加裕量）。 */
#define MODBUS_AO_QUEUE_LEN 16U

/** @brief 配置区镜像：已固化配置与地址基址（变化检查基准；只在 AoModbus 的
 *  RTC 内写入）。 */
typedef struct {
    ch_config_t cfg[BOARD_CHANNEL_COUNT]; /**< 每通道最近一次已固化配置。 */
    ch_cal_t cal[BOARD_CHANNEL_COUNT];    /**< 每通道最近一次已固化工厂系数。 */
    uint8_t cfg_ok_mask;                  /**< bit ch=1：cfg[ch] 已固化且可用。 */
    uint8_t cal_ok_mask;                  /**< bit ch=1：cal[ch] 已固化且可用。 */
    uint8_t applied_mask;                 /**< bit ch=1：通道已接受 cfg[ch]（CFG_APPLIED_SIG）。 */
    uint16_t addr;                        /**< 已固化地址基址；线上地址另含注入的上电采样拨码码。 */
    uint8_t addr_ok;                      /**< addr 基址已固化且可用。 */
} modbus_ao_config_image_t;

/** @brief 遥测区镜像：馈送输入寄存器的最近遥测。 */
typedef struct {
    float value[BOARD_CHANNEL_COUNT];     /**< 最近工程值；通道故障时为规范 NaN。 */
    float frontend[BOARD_CHANNEL_COUNT];  /**< 未校准前端物理量 M；通道故障时为规范 NaN。 */
    uint16_t status[BOARD_CHANNEL_COUNT]; /**< 通道状态码（ch_status_t）。 */
    float cjc_temp;                       /**< 最近冷端温度。 */
    uint8_t cjc_valid;                    /**< 故障字 b0 来源。 */
} modbus_ao_telemetry_image_t;

/*----------------------------------------------------------------------------*/
/* 运行期状态                                                                 */
/*----------------------------------------------------------------------------*/

/** @brief 参数持久化结果状态。 */
typedef struct {
    uint8_t db_ok;         /**< 参数数据库已打开；故障字 b3 = !db_ok。 */
    uint8_t commit_failed; /**< 锁存：最近一次固化失败（故障字 b1）。 */
} modbus_ao_store_t;

/** @brief 运行期诊断（队列水位 / TX 计数）。 */
typedef struct {
    uint16_t tx_done_cnt;    /**< 已发送应答数。 */
    uint16_t tx_timeout_cnt; /**< TX 看门狗事件数。 */
    uint16_t hb_ctr;         /**< 自上次水位上报以来的 CJC 心跳数。 */
} modbus_ao_diag_t;

/** @brief AoModbus 活动对象：协议路由、镜像与地址合成。 */
typedef struct {
    QActive super;                            /**< 活动对象基类。 */
    modbus_slave_t* slave;                    /**< 从站核心；在构造函数中构建。 */
    uint8_t dip_code;                         /**< 上电采样锁存的地址拨码码（0..7，采样失败为 0）。 */
    uint8_t cal_unlocked;                     /**< 校准解锁状态；仅 RAM，复位自动锁定。 */
    uint8_t unlock_step;                      /**< 校准解锁魔数序列进度，0 或 1。 */
    modbus_ao_config_image_t config;          /**< 配置区镜像。 */
    ch_cal_t active_cal[BOARD_CHANNEL_COUNT]; /**< 本次启动生效的工厂系数；CONFIG_SET 唯一来源。 */
    modbus_ao_telemetry_image_t telemetry;    /**< 遥测区镜像。 */
    modbus_ao_store_t store;                  /**< 持久化结果状态。 */
    modbus_ao_diag_t diag;                    /**< 诊断。 */
} modbus_ao_t;

/*----------------------------------------------------------------------------*/
/* 活动对象接口                                                               */
/*----------------------------------------------------------------------------*/

/**
 * @brief 一步构造 Modbus 活动对象及其从站核心。
 *
 * 数据库经 param_store_open() 在本调用内打开，早于 QActive_start() 与 QF_run()；
 * 打开失败令 store.db_ok=0（故障 b3），后续提交返回 EX 04。
 *
 * @param me 调用者拥有的存储。
 * @param slave 调用者拥有的从站存储（板级静态实例）；必需。
 * @param slave_cfg modbus_slave_config_t 的平台半边：线路/定时器/临界区
 *        端口、rx/tx 缓冲、波特率；必需。回调与身份字段由本模块覆盖，
 *        其入参值被忽略。
 * @param dip_code 调用方上电采样一次的拨码码（0..7）；采样失败传 0，
 *        本模块只保存该值，不访问 GPIO。
 */
void modbus_ao_ctor(modbus_ao_t* me,
                    modbus_slave_t* slave,
                    const modbus_slave_config_t* slave_cfg,
                    uint8_t dip_code);

#ifdef __cplusplus
}
#endif

#endif
