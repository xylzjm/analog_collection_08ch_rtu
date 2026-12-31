/*
 * Copyright (c) 2020, Armink, <armink.ztl@gmail.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _FDB_CFG_H_
#define _FDB_CFG_H_

#include "elog.h"
#include "qpc.h"

/*----------------------------------------------------------------------------*/
/* 存储配置                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 启用键值数据库。 */
#define FDB_USING_KVDB

/* 不得定义 FDB_KV_AUTO_UPDATE：自动回填会掩盖缺键与损坏，破坏 b2 故障语义。 */

/** @brief 通过 FAL 存放数据库。 */
#define FDB_USING_FAL_MODE

#ifdef FDB_USING_FAL_MODE
/**
 * @brief 写入粒度的唯一来源。
 * @note FAL 移植层直接消费此值；不一致的编程粒度会破坏 KV 布局。
 */
#define FDB_WRITE_GRAN 8
#endif

/*----------------------------------------------------------------------------*/
/* 日志与断言                                                                 */
/*----------------------------------------------------------------------------*/

/** @brief 将 FlashDB 日志路由到 EasyLogger/RTT。 */
#define FDB_PRINT(...) elog_raw(__VA_ARGS__)

#ifdef Q_UNSAFE
/** @brief 断言随 QP 一同被编译剔除。 */
#define FDB_ASSERT(EXPR) \
    if ( 0 ) {           \
        (void)(EXPR);    \
    }
#else
/** @brief 将 FlashDB 断言路由到项目错误处理函数。 */
#define FDB_ASSERT(EXPR)                \
    if ( !(EXPR) ) {                    \
        Q_onError("FlashDB", __LINE__); \
    }
#endif

/** @brief 启用调试日志；生产发布应关闭，以节省 ROM 与 RTT 流量。 */
#define FDB_DEBUG_ENABLE

#endif
