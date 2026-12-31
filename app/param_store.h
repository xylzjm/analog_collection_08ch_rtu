#ifndef PARAM_STORE_H
#define PARAM_STORE_H

/** @file param_store.h @brief FlashDB 参数持久化：KV schema/defaults、加载与带回读验证的固化。 */

#include <stdbool.h>
#include <stdint.h>

#include "app.h"

#ifdef __cplusplus
extern "C" {
#endif

/*----------------------------------------------------------------------------*/
/* 提交结果                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 一次同步保存的结果。 */
typedef enum {
    PARAM_STORE_COMMIT_OK        = 0, /**< 回读等于请求值；已固化。 */
    PARAM_STORE_COMMIT_NO_CHANGE = 1, /**< 与有效镜像同值；未触碰存储。 */
    PARAM_STORE_COMMIT_ERR       = -1 /**< 数据库不可用或回读不一致；视为未固化。 */
} param_store_commit_t;

/*----------------------------------------------------------------------------*/
/* 打开与加载                                                                 */
/*----------------------------------------------------------------------------*/

/**
 * @brief 打开唯一的 FlashDB 参数数据库并装入出厂默认表。
 *
 * @return 打开成功时返回 true，失败时返回 false 且数据库不可用。
 * @note 在 QActive_start()/QF_run() 之前由 modbus_ao_ctor() 调用；
 *       失败日志由本模块记录，FlashDB 自行初始化 FAL，无需显式 fal_init()。
 */
bool param_store_open(void);

/**
 * @brief 读取并校验一个通道配置键。
 *
 * @param ch 通道号，从 0 开始。
 * @param cfg 成功时接收已归一化的配置。
 * @return 键存在、长度符合预期且校验通过时返回 true，否则返回 false。
 * @note 调用方已确认参数数据库可用；仅在返回 true 时写入 cfg。
 */
bool param_store_load_cfg(uint8_t ch, ch_config_t* cfg);

/**
 * @brief 读取并校验一个通道的 32 B 工厂校准系数。
 *
 * @param ch 通道号，从 0 开始。
 * @param cal 成功时接收已校验的系数。
 * @return 键存在、长度符合预期且限幅校验通过时返回 true，否则返回 false。
 * @note 调用方已确认参数数据库可用；失败不写 cal，镜像回退 identity 与
 *       cal_ok_mask 位由调用方维护。
 */
bool param_store_load_cal(uint8_t ch, ch_cal_t* cal);

/**
 * @brief 读取并校验从站地址基址键。
 *
 * @param addr 成功时接收存储的地址基址（1..240）。
 * @return 键存在、长度符合预期且位于合法范围时返回 true，否则返回 false。
 * @note 调用方已确认参数数据库可用；仅在返回 true 时写入 addr。
 */
bool param_store_load_addr(uint16_t* addr);

/*----------------------------------------------------------------------------*/
/* 同步提交                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 同步固化通道配置并以回读结果判定成功。
 *
 * @param ch 通道号，从 0 开始。
 * @param cfg 已校验且归一化的非空配置。
 * @param current 调用方有效配置镜像的非空快照。
 * @param current_ok 非零表示 current 已固化且可用，可参与同值免写。
 * @return PARAM_STORE_COMMIT_OK、PARAM_STORE_COMMIT_NO_CHANGE 或
 *         PARAM_STORE_COMMIT_ERR。
 * @note current/current_ok 是有效镜像快照；本函数不更新镜像或可用位，
 *       不重复校验 cfg。调用方已校验 ch，并以 cfg_ok_mask 派生 current_ok。
 */
param_store_commit_t param_store_save_cfg(uint8_t ch,
                                          const ch_config_t* cfg,
                                          const ch_config_t* current,
                                          bool current_ok);

/**
 * @brief 同步固化 32 B 工厂校准系数并以回读结果判定成功。
 *
 * @param ch 通道号，从 0 开始。
 * @param cal 已校验的非空系数。
 * @param current 调用方有效校准镜像的非空快照。
 * @param current_ok 非零表示 current 已固化且可用，可参与同值免写。
 * @return PARAM_STORE_COMMIT_OK、PARAM_STORE_COMMIT_NO_CHANGE 或
 *         PARAM_STORE_COMMIT_ERR。
 * @note current/current_ok 是有效镜像快照；本函数不更新校准镜像、可用位
 *       或启动 active_cal，也不重复 channel_cal_validate()。
 */
param_store_commit_t param_store_save_cal(uint8_t ch,
                                          const ch_cal_t* cal,
                                          const ch_cal_t* current,
                                          bool current_ok);

/**
 * @brief 同步固化从站地址基址并以回读结果判定成功。
 *
 * @param addr 已由调用方校验为 1..240 的地址基址。
 * @param current 调用方有效地址镜像快照。
 * @param current_ok 非零表示 current 已固化且可用，可参与同值免写。
 * @return PARAM_STORE_COMMIT_OK、PARAM_STORE_COMMIT_NO_CHANGE 或
 *         PARAM_STORE_COMMIT_ERR。
 * @note current/current_ok 是有效镜像快照；本函数不更新 addr/addr_ok，
 *       也不重复地址范围校验。
 */
param_store_commit_t param_store_save_addr(uint16_t addr,
                                           uint16_t current,
                                           bool current_ok);

#ifdef __cplusplus
}
#endif

#endif
