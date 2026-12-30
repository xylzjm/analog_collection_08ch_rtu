#ifndef REG_MAP_H
#define REG_MAP_H

/**
 * @file reg_map.h
 * @brief Modbus 数据空间映射：寻址、跨度表与寄存器编解码。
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

/*----------------------------------------------------------------------------*/
/* 数据空间与跨度                                                             */
/*----------------------------------------------------------------------------*/

/** @brief Modbus 四个数据空间。 */
typedef enum {
    REG_SPACE_COIL = 0, /**< 线圈（FC01/05/15），位读写。 */
    REG_SPACE_DISCRETE, /**< 离散输入（FC02），仅位读。 */
    REG_SPACE_HOLDING,  /**< 保持寄存器（FC03/06/16），寄存器读写。 */
    REG_SPACE_INPUT     /**< 输入寄存器（FC04），仅寄存器读。 */
} reg_space_t;

/** @brief 跨度种类：驱动编解码派发。 */
typedef enum {
    REG_SPAN_CH_CFG = 0, /**< 连续通道配置区（每通道 10 个寄存器）。 */
    REG_SPAN_DEV,        /**< 设备寄存器（从站地址基址）。 */
    REG_SPAN_UNLOCK,     /**< 出厂校准解锁状态/控制寄存器 81。 */
    REG_SPAN_CH_CAL,     /**< 连续通道出厂校准区（每通道 16 个寄存器）。 */
    REG_SPAN_INPUT,      /**< 原输入区（27 个寄存器连续布局）。 */
    REG_SPAN_FRONTEND    /**< 通道未校准前端物理量（2 个寄存器）。 */
} reg_span_kind_t;

/** @brief 一个连续的已映射区域（跨度）；配置与校准表分别覆盖全部板位。 */
typedef struct {
    reg_space_t space;    /**< 本跨度所属的数据空间。 */
    uint16_t base;        /**< 首地址（0 基）。 */
    uint16_t n;           /**< 长度，单位寄存器或位。 */
    reg_span_kind_t kind; /**< 跨度种类；驱动编解码派发。 */
    uint8_t channel;      /**< 通道号，0 基；前端携带通道号，其余为 0xFF。 */
} reg_span_t;

/**
 * @brief 校验单跨度访问：异常码加命中的跨度。
 *
 * @param space 被访问的数据空间。
 * @param start 首地址（0 基）。
 * @param count 寄存器或位的数量。
 * @param out 成功时接收命中的跨度；可为 NULL。
 * @return 命中返回 MODBUS_SLAVE_EX_NONE；范围不在单个跨度内返回
 *         MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS（02）；空间完全没有跨度
 *         时返回 MODBUS_SLAVE_EX_ILLEGAL_FUNCTION（01）（本产品：线圈与
 *         离散输入）。
 * @note 写事务使用本检查；保持寄存器与输入寄存器读取分别使用
 *       reg_map_holding_read_check() 与 reg_map_input_read_check()。
 */
modbus_slave_exception_t reg_map_check(reg_space_t space,
                                       uint16_t start,
                                       uint16_t count,
                                       const reg_span_t** out);

/**
 * @brief 校验保持寄存器读取范围，允许跨配置、设备、解锁与校准区的跨度边界。
 *
 * @param start 首地址（0 基）。
 * @param count 寄存器数量；0 为非法。
 * @return 合法返回 MODBUS_SLAVE_EX_NONE；空范围、越过 209 或触及未装配区域
 *         返回 MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS。
 * @note 调用方提供至少 count * 2 字节的可写缓冲区；
 *       未解锁也可读取校准维护镜像。
 */
modbus_slave_exception_t reg_map_holding_read_check(uint16_t start,
                                                    uint16_t count);

/**
 * @brief 校验输入寄存器读取范围，允许原输入区与前端块间及前端通道间连续读取。
 *
 * @param start 首地址（0 基）。
 * @param count 寄存器数量；0 为非法。
 * @return 合法返回 MODBUS_SLAVE_EX_NONE；空范围、越过 42 或触及未装配通道/前端区间
 *         返回 MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS。
 * @note 调用方提供至少 count * 2 字节的可写缓冲区；未解锁也可读取前端 M。
 */
modbus_slave_exception_t reg_map_input_read_check(uint16_t start,
                                                  uint16_t count);

/** @brief 通道校准块基址 = 82 + 16*ch（ch 为 0 基）。 */
#define REG_MAP_CH_CAL_BASE(ch) \
    ((uint16_t)(REG_MAP_CAL_BASE + REG_MAP_CH_CAL_LEN * (uint16_t)(ch)))

/** @brief 通道未校准前端块基址 = 27 + 2*ch（ch 为 0 基）。 */
#define REG_MAP_CH_FRONTEND_BASE(ch) \
    ((uint16_t)(REG_MAP_FRONTEND_BASE + REG_MAP_FRONTEND_CH_LEN * (uint16_t)(ch)))

/**
 * @brief 判断访问范围是否触及校准维护区。
 *
 * @param space 保持寄存器或输入寄存器空间。
 * @param start 首地址（0 基）。
 * @param count 寄存器数量；0 不触及，由 reg_map_check() 拒绝。
 * @return 触及保持寄存器 82..209 或输入寄存器 27..42 时返回 true，否则 false。
 * @note 锁定只限制校准区写入，输入寄存器读取不使用此查询。
 */
bool reg_map_cal_touches(reg_space_t space,
                         uint16_t start,
                         uint16_t count);

/*----------------------------------------------------------------------------*/
/* 通道配置块编解码（10 个寄存器）                                            */
/*----------------------------------------------------------------------------*/

/**
 * @brief 把类型化配置编码为 10 个大端寄存器。
 *
 * @param cfg 待编码的配置；无需已校验或已归一化。
 * @param buf 接收 REG_MAP_CH_CFG_LEN * 2 字节，按线上字节序。
 */
void reg_map_ch_encode(const ch_config_t* cfg,
                       uint8_t* buf);

/**
 * @brief 把 10 个大端寄存器解码为类型化配置。
 *
 * 只做布局：大于 10 的输入类型码解码为 0xFF，以便 config_validate.c 中的
 * config_validate() 拒绝它；语义校验仍由该函数执行（契约记录在 app.h 的
 * ch_config_t 上）。
 *
 * @param buf REG_MAP_CH_CFG_LEN * 2 字节，按线上字节序。
 * @param cfg 接收解码后的配置。
 */
void reg_map_ch_decode(const uint8_t* buf,
                       ch_config_t* cfg);

/*----------------------------------------------------------------------------*/
/* 设备寄存器编解码（1 个寄存器）                                             */
/*----------------------------------------------------------------------------*/

/** @brief 编码从站地址基址寄存器。 */
void reg_map_dev_encode(uint16_t addr,
                        uint8_t* buf);

/** @brief 解码从站地址基址寄存器。 */
uint16_t reg_map_dev_decode(const uint8_t* buf);

/*----------------------------------------------------------------------------*/
/* 工厂校准块编解码（16 个寄存器）                                            */
/*----------------------------------------------------------------------------*/

/**
 * @brief 把通道 4 槽校准系数编码为 16 个大端寄存器。
 *
 * @param cal 待编码的非空系数；无需已校验。
 * @param buf 接收 REG_MAP_CH_CAL_LEN * 2 字节，按 k、b 槽序排列。
 */
void reg_map_cal_encode(const ch_cal_t* cal,
                        uint8_t* buf);

/**
 * @brief 把 16 个大端寄存器解码为通道 4 槽校准系数。
 *
 * @param buf REG_MAP_CH_CAL_LEN * 2 字节，按 k、b 槽序排列。
 * @param cal 接收系数的非空对象；布局解码后由调用方做语义限幅校验。
 */
void reg_map_cal_decode(const uint8_t* buf,
                        ch_cal_t* cal);

/*----------------------------------------------------------------------------*/
/* 输入区                                                                     */
/*----------------------------------------------------------------------------*/

/**
 * @brief 由输入区状态按绝对地址组装输入寄存器。
 *
 * 输入区为 0..26 的紧凑连续布局：0..23 为 8 个通道块（每块 3 寄存器：
 * float32 高/低字 + 状态字），24..25 为冷端温度 float32，26 为设备故障字。
 *
 * @param value 每通道最近测量值（BOARD_CHANNEL_COUNT 项）。
 * @param status 每通道状态码。
 * @param cjc_temp 冷端温度。
 * @param fault_word 设备故障字（寄存器 26）。
 * @param start 首寄存器地址（0 基）。
 * @param count 寄存器数量。
 * @param buf 接收 count * 2 字节，按线上字节序。
 */
void reg_map_input_encode(const float* value,
                          const uint16_t* status,
                          float cjc_temp,
                          uint16_t fault_word,
                          uint16_t start,
                          uint16_t count,
                          uint8_t* buf);

/**
 * @brief 按绝对地址编码一个或多个通道的未校准前端物理量扩展块。
 *
 * @param frontend 每通道 M（BOARD_CHANNEL_COUNT 项）。
 * @param start 首地址（27..42）；请求须已通过 reg_map_input_read_check()，
 *        可跨已装配通道。
 * @param count 寄存器数量，至少 1，可覆盖多个相邻前端块。
 * @param buf 接收 count * 2 字节，float32 高字在前。
 */
void reg_map_frontend_encode(const float* frontend,
                             uint16_t start,
                             uint16_t count,
                             uint8_t* buf);

/*----------------------------------------------------------------------------*/
/* 设备故障字                                                                 */
/*----------------------------------------------------------------------------*/

/** @brief 故障字 b0：冷端无效或未就绪。 */
#define REG_MAP_FAULT_CJC 0x0001U

/** @brief 故障字 b1：参数写入失败（锁存）。 */
#define REG_MAP_FAULT_PARAM_WRITE 0x0002U

/** @brief 故障字 b2：参数加载失败（锁存）。 */
#define REG_MAP_FAULT_PARAM_LOAD 0x0004U

/** @brief 故障字 b3：FlashDB 初始化失败（锁存）。 */
#define REG_MAP_FAULT_FDB_INIT 0x0008U

/** @brief 调用者可传入的锁存故障位掩码。 */
#define REG_MAP_FAULT_LATCHED_MASK \
    (REG_MAP_FAULT_PARAM_WRITE | REG_MAP_FAULT_PARAM_LOAD | REG_MAP_FAULT_FDB_INIT)

/**
 * @brief 合成设备故障字寄存器的值。
 *
 * @param cjc_valid 冷端读数有效时非零。
 * @param latched 锁存位，可为 REG_MAP_FAULT_PARAM_WRITE、
 *        REG_MAP_FAULT_PARAM_LOAD 与 REG_MAP_FAULT_FDB_INIT 的任意组合。
 * @return 寄存器值；b0 实时反映冷端有效性，b1..b3 携带锁存状态。
 *         b4..b15 恒为 0。
 */
uint16_t reg_map_fault_word(uint8_t cjc_valid,
                            uint16_t latched);

#ifdef __cplusplus
}
#endif

#endif
