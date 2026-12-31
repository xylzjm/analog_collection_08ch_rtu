#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

/**
 * @file board_config.h
 * @brief 板级拓扑与总线事实；编译期开关的唯一归属地。
 * @note 自包含且不含代码，board.h 重新导出本文件。
 */

/*----------------------------------------------------------------------------*/
/* 板位与 SKU                                                                 */
/*----------------------------------------------------------------------------*/

/**
 * @brief 唯一的板位列表（8 槽背板布局）。
 *
 * @note 寄存器映射与 KV 默认表共用该展开式；SKU 不缩减 8 位置的 KV 布局。
 */
#define BOARD_POSITIONS(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7)

/**
 * @brief 板位数量，由 BOARD_POSITIONS 自身派生。
 *
 * @note 行数计数辅助宏须在每个使用点展开，包括 #if 表达式。
 */
#define BOARD_POSITION_ONE(pos) +1U
#define BOARD_POSITION_COUNT    (0U BOARD_POSITIONS(BOARD_POSITION_ONE))

/*----------------------------------------------------------------------------*/
/* 存储与通信配置                                                             */
/*----------------------------------------------------------------------------*/

/**
 * @brief 存放参数的 FAL 分区。
 *
 * @note fal_cfg.h 与 param_store_open() 共用此分区名。
 */
#define BOARD_PARAM_PARTITION "fdb_kvdb"

/**
 * @brief 已装配通道数（取值 1..BOARD_POSITION_COUNT）。
 *
 * @note SKU 由 EIDE defineList 定义；默认全部板位，范围由下方 #error 校验。
 *       板级与应用代码共用此宏。
 */
#ifndef BOARD_CHANNEL_COUNT
#define BOARD_CHANNEL_COUNT BOARD_POSITION_COUNT
#endif

#if ( BOARD_CHANNEL_COUNT < 1U ) \
    || (BOARD_CHANNEL_COUNT > BOARD_POSITION_COUNT)
#error BOARD_CHANNEL_COUNT out of range (1..BOARD_POSITION_COUNT)
#endif

/**
 * @brief 地址拨码开关路数；bit0=SW_ADDR1、bit1=SW_ADDR2、bit2=SW_ADDR3。
 */
#define BOARD_ADDR_SWITCH_COUNT 3U

/** @brief 地址拨码码的上限（各路闭合对应逻辑 1）。 */
#define BOARD_ADDR_SWITCH_CODE_MAX ((1U << BOARD_ADDR_SWITCH_COUNT) - 1U)

/**
 * @brief Modbus RTU 总线波特率，按核心时序计算所假定的值。
 *
 * @note 核心由此派生 T3.5 与发送看门狗；wk_usart.c 的 USART1 初始化须与其同步。
 */
#define BOARD_MODBUS_BAUDRATE 9600U

#endif
