#ifndef REG_MAP_H
#define REG_MAP_H

/**
 * @file reg_map.h
 * @brief Modbus 数据空间映射：几何常量、读视图、写定位与子区间合并。
 *
 * 纯函数，无状态。类型化镜像与写事务位于 modbus_ao.c（由 AoModbus 拥有）。
 * 数据定义（地址、编码）遵循 docs/ao/modbus_ao.md 第 4 节。
 */

#include <stdbool.h>
#include <stdint.h>

#include "app.h"
#include "modbus_slave.h"

#ifdef __cplusplus
extern "C" {
#endif

/*----------------------------------------------------------------------------*/
/* 几何                                                                       */
/*----------------------------------------------------------------------------*/

/** @brief 每通道配置块长度；CHn 基址 = 10*(n-1)，连续覆盖 0..79。 */
#define REG_MAP_CH_CFG_LEN 10U

/** @brief 从站地址基址寄存器（保持寄存器 80）。 */
#define REG_MAP_DEV_BASE (BOARD_POSITION_COUNT * REG_MAP_CH_CFG_LEN)

/** @brief 工厂校准解锁控制寄存器（保持寄存器 81）。 */
#define REG_MAP_UNLOCK_BASE (REG_MAP_DEV_BASE + 1U)

/** @brief 工厂校准系数表的首地址（保持寄存器 82）。 */
#define REG_MAP_CAL_BASE (REG_MAP_UNLOCK_BASE + 1U)

/** @brief 每个工厂校准槽的寄存器数（k float32 + b float32）。 */
#define REG_MAP_CAL_SLOT_LEN 4U

/** @brief 每个通道的工厂校准块寄存器数（4 槽）。 */
#define REG_MAP_CH_CAL_LEN 16U

/** @brief 保持寄存器总长度（地址 0..209）。 */
#define REG_MAP_HOLDING_LEN \
    (REG_MAP_CAL_BASE + (BOARD_POSITION_COUNT * REG_MAP_CH_CAL_LEN))

/** @brief 每个通道遥测块的寄存器数（输入寄存器：float32 + 状态）。 */
#define REG_MAP_CH_IN_LEN 3U

/** @brief 通道遥测块之间的地址步进（输入寄存器）。 */
#define REG_MAP_CH_IN_STRIDE 3U

/** @brief 系统块基址（输入寄存器：冷端温度 + 故障字）。 */
#define REG_MAP_SYS_BASE 24U

/** @brief 系统块的寄存器数（输入寄存器）。 */
#define REG_MAP_SYS_LEN 3U

/** @brief 原有输入寄存器总长度（地址 0..26，紧凑无保留占位）。 */
#define REG_MAP_INPUT_LEN 27U

/** @brief 未校准前端物理量扩展块首地址（输入寄存器）。 */
#define REG_MAP_FRONTEND_BASE 27U

/** @brief 每通道未校准前端物理量的寄存器数（float32）。 */
#define REG_MAP_FRONTEND_CH_LEN 2U

/** @brief 扩展输入块的结束地址（不含；27..42 为各通道独立块）。 */
#define REG_MAP_FRONTEND_END 43U

/** @brief 出厂默认 Modbus 从站地址基址（1）。 */
#define REG_MAP_DEFAULT_DEV_ADDR MODBUS_SLAVE_ADDRESS_MIN

/** @brief 从站地址基址上限；为 3 位拨码保留 0..7 的偏移。 */
#define REG_MAP_DEV_ADDR_MAX \
    (MODBUS_SLAVE_ADDRESS_MAX - BOARD_ADDR_SWITCH_CODE_MAX)

/** @brief 通道校准块基址 = 82 + 16*ch（ch 为 0 基）。 */
#define REG_MAP_CH_CAL_BASE(ch) \
    ((uint16_t)(REG_MAP_CAL_BASE + REG_MAP_CH_CAL_LEN * (uint16_t)(ch)))

/** @brief 通道未校准前端块基址 = 27 + 2*ch（ch 为 0 基）。 */
#define REG_MAP_CH_FRONTEND_BASE(ch) \
    ((uint16_t)(REG_MAP_FRONTEND_BASE + REG_MAP_FRONTEND_CH_LEN * (uint16_t)(ch)))

/*----------------------------------------------------------------------------*/
/* 读视图与写定位                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 保持寄存器只读视图。 */
typedef struct {
    const ch_config_t* cfg; /**< BOARD_POSITION_COUNT 个通道配置。 */
    const ch_cal_t* cal;    /**< BOARD_POSITION_COUNT 个通道工厂系数。 */
    uint16_t dev_addr;      /**< 从站地址基址。 */
    uint8_t cal_unlocked;   /**< 非零表示校准区已解锁。 */
} reg_map_holding_view_t;

/** @brief 输入寄存器只读视图。 */
typedef struct {
    const float* value;     /**< 每通道工程值。 */
    const float* frontend;  /**< 每通道未校准前端物理量 M。 */
    const uint16_t* status; /**< 每通道状态码。 */
    float cjc_temp;         /**< 冷端温度。 */
    uint16_t fault_word;    /**< 设备故障字（输入寄存器 26）。 */
} reg_map_input_view_t;

/** @brief 保持寄存器写请求的目标种类。 */
typedef enum {
    REG_MAP_WRITE_DEV = 0, /**< 从站地址基址寄存器 80。 */
    REG_MAP_WRITE_UNLOCK,  /**< 工厂校准解锁控制寄存器 81。 */
    REG_MAP_WRITE_CH_CFG,  /**< 单通道配置块（每通道 10 个寄存器）。 */
    REG_MAP_WRITE_CH_CAL   /**< 单通道工厂校准块（每通道 16 个寄存器）。 */
} reg_map_write_kind_t;

/** @brief 保持寄存器单跨度写请求的定位结果。 */
typedef struct {
    reg_map_write_kind_t kind; /**< 命中的写目标种类。 */
    uint8_t channel;           /**< CH_CFG/CH_CAL 为通道号；DEV/UNLOCK 为 0xFF。 */
    uint16_t offset;           /**< CH_CFG/CH_CAL 为块内偏移；DEV/UNLOCK 为 0。 */
} reg_map_write_t;

/*----------------------------------------------------------------------------*/
/* 数据空间读写与合并                                                         */
/*----------------------------------------------------------------------------*/

/**
 * @brief 读取保持寄存器区间并编码为大端线上字节。
 *
 * 允许跨配置、设备、解锁与校准区边界读取；未解锁时同样可读校准维护区。
 *
 * @param view 非空只读视图；其 cfg 与 cal 指向至少 BOARD_CHANNEL_COUNT 项的有效数组。
 * @param start 首寄存器地址（0 基，合法范围 0..209）。
 * @param count 寄存器数量；须 >= 1 且 start + count <= REG_MAP_HOLDING_LEN。
 * @param buf 非空输出缓冲区，至少提供 count * 2 字节可写空间。
 * @return 合法返回 MODBUS_SLAVE_EX_NONE；空范围、越过 209 或触及未装配 SKU 区域
 *         返回 MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS（02）。
 * @note 调用方保证 view、view->cfg、view->cal 与 buf 非空。
 */
modbus_slave_exception_t reg_map_holding_read(const reg_map_holding_view_t* view,
                                              uint16_t start, uint16_t count,
                                              uint8_t* buf);

/**
 * @brief 读取输入寄存器区间并编码为大端线上字节。
 *
 * 覆盖整个 0..42 布局：0..23 通道遥测块、24..25 冷端温度、26 设备故障字、
 * 27..42 未校准前端物理量；支持跨 0..26 与 27..42 连续读取。
 *
 * @param view 非空只读视图；其 value、frontend 与 status 指向至少 BOARD_CHANNEL_COUNT 项的有效数组。
 * @param start 首寄存器地址（0 基，合法范围 0..42）。
 * @param count 寄存器数量；须 >= 1 且 start + count <= REG_MAP_FRONTEND_END。
 * @param buf 非空输出缓冲区，至少提供 count * 2 字节可写空间。
 * @return 合法返回 MODBUS_SLAVE_EX_NONE；空范围、越过 42 或触及未装配 SKU 区域
 *         返回 MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS（02）。
 * @note 未解锁时同样可读前端 M；调用方保证 view 及其数组成员与 buf 非空。
 */
modbus_slave_exception_t reg_map_input_read(const reg_map_input_view_t* view,
                                            uint16_t start, uint16_t count,
                                            uint8_t* buf);

/**
 * @brief 校验并定位保持寄存器单跨度写入请求。
 *
 * 锁定检查先于范围检查：未解锁时，非空请求触及校准区 82..209 直接返回
 * 异常码 02；合法写入须完全落在已装配的单通道配置块、寄存器 80、寄存器 81
 * 或已装配的单通道校准块内。
 *
 * @param start 首寄存器地址（0 基，合法范围 0..209）。
 * @param count 寄存器数量；须 >= 1。
 * @param cal_unlocked 非零表示校准区已解锁，零表示锁定。
 * @param out 非空输出指针，成功时写入目标种类、通道号与块内偏移。
 * @return 命中返回 MODBUS_SLAVE_EX_NONE；锁定下触及 82..209、空范围、越界、
 *         触及未装配 SKU 区域、跨区或跨通道块返回 MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS（02）。
 * @note 失败时不修改 *out；调用方保证 out 非空。
 */
modbus_slave_exception_t reg_map_holding_write_locate(uint16_t start,
                                                      uint16_t count,
                                                      bool cal_unlocked,
                                                      reg_map_write_t* out);

/**
 * @brief 将通道配置块的线上大端寄存器子区间合并到当前配置。
 *
 * @param current 非空当前配置；允许与 out 指向同一对象。
 * @param offset 块内寄存器偏移（0..9）。
 * @param bytes 非空线上大端输入缓冲区，至少提供 count * 2 字节。
 * @param count 寄存器数量（1..10 且 offset + count <= REG_MAP_CH_CFG_LEN）。
 * @param out 非空输出配置；允许与 current 相同；大于 10 的复合类型码解码为
 *        type = 0xFF、tc_type = CH_TC_TYPE_NONE。
 * @note 仅做布局合并，不做语义校验；offset 与 count 须由调用方经
 *       reg_map_holding_write_locate() 保证合法，此处不重复校验。
 */
void reg_map_ch_merge(const ch_config_t* current, uint16_t offset,
                      const uint8_t* bytes, uint16_t count,
                      ch_config_t* out);

/**
 * @brief 将通道校准块的线上大端寄存器子区间合并到当前工厂系数。
 *
 * @param current 非空当前工厂系数；允许与 out 指向同一对象。
 * @param offset 块内寄存器偏移（0..15）。
 * @param bytes 非空线上大端输入缓冲区，至少提供 count * 2 字节。
 * @param count 寄存器数量（1..16 且 offset + count <= REG_MAP_CH_CAL_LEN）。
 * @param out 非空输出系数；允许与 current 相同。
 * @note 仅做布局合并，不做限幅或有限性校验；offset 与 count 须由调用方经
 *       reg_map_holding_write_locate() 保证合法，此处不重复校验。
 */
void reg_map_cal_merge(const ch_cal_t* current, uint16_t offset,
                       const uint8_t* bytes, uint16_t count,
                       ch_cal_t* out);

/*----------------------------------------------------------------------------*/
/* 设备故障字                                                                 */
/*----------------------------------------------------------------------------*/

/** @brief 故障字 b0：冷端无效或未就绪。 */
#define REG_MAP_FAULT_CJC 0x0001U

/** @brief 故障字 b1：参数写入失败（锁存）。 */
#define REG_MAP_FAULT_PARAM_WRITE 0x0002U

/** @brief 故障字 b2：存储可用时的参数加载失败，由加载结果与 SKU 掩码推导。 */
#define REG_MAP_FAULT_PARAM_LOAD 0x0004U

/** @brief 故障字 b3：FlashDB 初始化失败，由数据库可用状态推导。 */
#define REG_MAP_FAULT_FDB_INIT 0x0008U

/** @brief 故障字合成接口接受的参数故障位掩码（b1..b3）。 */
#define REG_MAP_FAULT_LATCHED_MASK \
    (REG_MAP_FAULT_PARAM_WRITE | REG_MAP_FAULT_PARAM_LOAD | REG_MAP_FAULT_FDB_INIT)

/**
 * @brief 合成设备故障字寄存器的值。
 *
 * @param cjc_valid 冷端读数有效时非零。
 * @param latched 输入 b1..b3 的故障位；b1 锁存，b2 在数据库可用时按 SKU 掩码由
 *        加载结果推导，b3 由数据库可用状态推导。
 * @return 寄存器值；b0 实时反映冷端有效性，b1..b3 携带参数故障状态。
 *         b4..b15 恒为 0。
 */
uint16_t reg_map_fault_word(uint8_t cjc_valid,
                            uint16_t latched);

#ifdef __cplusplus
}
#endif

#endif
