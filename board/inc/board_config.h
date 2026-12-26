#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

/**
 * @file board_config.h
 * @brief 板级拓扑与总线事实；编译期开关的唯一归属地。
 *
 * 自包含：不包含其他头文件、不含代码，任何上下文都可安全使用。
 * board.h 重新导出本文件。
 */

/**
 * @brief 唯一的板位列表（8 槽背板布局）。
 *
 * 各层都从该展开式派生自己的按位行：寄存器映射区间表与 KV 默认表
 * （后者即使 SKU 装配的通道更少也保留 8 位键集）。不得存在第二份
 * 手工维护的板位列表。
 */
#define BOARD_POSITIONS(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7)

/**
 * @brief 板位数量，由 BOARD_POSITIONS 自身派生。
 *
 * BOARD_POSITION_ONE 只统计行数，因此数量不会与列表脱节。它必须保
 * 持定义：BOARD_POSITION_COUNT 在每个使用点（包括 #if 表达式）都会
 * 展开它。
 */
#define BOARD_POSITION_ONE(pos) +1U
#define BOARD_POSITION_COUNT    (0U BOARD_POSITIONS(BOARD_POSITION_ONE))

/**
 * @brief 存放参数的 FAL 分区。
 *
 * 由 FAL 分区表（fal_cfg.h）命名，并由 modbus_ao.c 传给
 * fdb_kvdb_init()，两处调用点因此不会相互脱节。
 */
#define BOARD_PARAM_PARTITION "fdb_kvdb"

/**
 * @brief 已装配通道数（取值 1..BOARD_POSITION_COUNT）。
 *
 * SKU 变体由构建系统在 EIDE defineList 中预定义本宏；未定义时默认
 * 全部板位，范围由下方 #error 校验。板级与应用代码都直接使用这一个
 * 名字，仓库内不存在第二个名字。
 */
#ifndef BOARD_CHANNEL_COUNT
#define BOARD_CHANNEL_COUNT BOARD_POSITION_COUNT
#endif

#if ( BOARD_CHANNEL_COUNT < 1U ) \
    || (BOARD_CHANNEL_COUNT > BOARD_POSITION_COUNT)
#error BOARD_CHANNEL_COUNT out of range (1..BOARD_POSITION_COUNT)
#endif

/**
 * @brief 硬件修订：1=旧板（REV1），2=新板（REV2）。
 */
#ifndef BOARD_HW_REV
#define BOARD_HW_REV 1U
#endif

#if ( BOARD_HW_REV != 1U ) && (BOARD_HW_REV != 2U)
#error BOARD_HW_REV out of range (1..2)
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
 * modbus_slave_board.c 将其提供给从站核心（T3.5 与发送看门狗均由其
 * 派生）；wk_usart.c 中向导生成的 USART1 初始化必须与该值保持同步。
 */
#define BOARD_MODBUS_BAUDRATE 9600U

#endif
