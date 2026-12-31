#ifndef APP_H
#define APP_H

/**
 * @file app.h
 * @brief 应用层词汇：通道模型、信号与事件载荷。
 *
 * 供活动对象与纯映射共用；事件契约及事件存储见 docs/qp-application-design.md §4。
 */

#include <stdint.h>

#include "board_config.h"
#include "qpc.h"

#ifdef __cplusplus
extern "C" {
#endif

/*----------------------------------------------------------------------------*/
/* 通道模型                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 存放于 ch_config_t::type 的输入类型码。 */
typedef enum {
    CH_TYPE_TC     = 0, /**< 热电偶。 */
    CH_TYPE_PT100  = 1, /**< RTD（热电阻）。 */
    CH_TYPE_4_20MA = 2, /**< 电流输入。 */
    CH_TYPE_0_10V  = 3, /**< 电压输入。 */
    CH_TYPE_MAX    = 4  /**< 支持的输入类型数量（非有效类型码）。 */
} ch_type_t;

/** @brief 存放于 ch_config_t::tc_type 的热电偶分度类型码。 */
typedef enum {
    CH_TC_TYPE_B = 0,
    CH_TC_TYPE_E = 1,
    CH_TC_TYPE_J = 2,
    CH_TC_TYPE_K = 3,
    CH_TC_TYPE_N = 4,
    CH_TC_TYPE_R = 5,
    CH_TC_TYPE_S = 6,
    CH_TC_TYPE_T = 7,
} ch_tc_type_t;

/** @brief 表示“不是热电偶”的 tc_type 值（归一化结果）。 */
#define CH_TC_TYPE_NONE 0xFFU

/**
 * @brief 速率码与板级 mHz 档位的 X 宏表。
 *
 * X(code, millihertz)：名称列构成 rate_code_t，数值列构成驱动速率表。
 */
#define APP_RATE_LIST(X)                                \
    X(CH_RATE_2_5_HZ, ANALOG_INPUT_BOARD_RATE_2_5_HZ)   \
    X(CH_RATE_5_HZ, ANALOG_INPUT_BOARD_RATE_5_HZ)       \
    X(CH_RATE_10_HZ, ANALOG_INPUT_BOARD_RATE_10_HZ)     \
    X(CH_RATE_12_5_HZ, ANALOG_INPUT_BOARD_RATE_12_5_HZ) \
    X(CH_RATE_15_HZ, ANALOG_INPUT_BOARD_RATE_15_HZ)     \
    X(CH_RATE_20_HZ, ANALOG_INPUT_BOARD_RATE_20_HZ)     \
    X(CH_RATE_25_HZ, ANALOG_INPUT_BOARD_RATE_25_HZ)     \
    X(CH_RATE_30_HZ, ANALOG_INPUT_BOARD_RATE_30_HZ)     \
    X(CH_RATE_40_HZ, ANALOG_INPUT_BOARD_RATE_40_HZ)     \
    X(CH_RATE_50_HZ, ANALOG_INPUT_BOARD_RATE_50_HZ)     \
    X(CH_RATE_60_HZ, ANALOG_INPUT_BOARD_RATE_60_HZ)     \
    X(CH_RATE_80_HZ, ANALOG_INPUT_BOARD_RATE_80_HZ)     \
    X(CH_RATE_100_HZ, ANALOG_INPUT_BOARD_RATE_100_HZ)

/** @brief Modbus 的采样速率编码。 */
typedef enum {
#define X(code, millihertz) code,
    APP_RATE_LIST(X)
#undef X
} rate_code_t;

/** @brief 最大有效速率码（含）；0..CH_CONFIG_RATE_CODE_MAX。 */
#define CH_CONFIG_RATE_CODE_MAX CH_RATE_100_HZ

/** @brief 采样速率表中的条目数。 */
#define CH_CONFIG_RATE_CODE_COUNT (CH_CONFIG_RATE_CODE_MAX + 1U)

/** @brief 编译期速率表计数项；防止枚举范围与行数漂移。 */
#define APP_RATE_COUNT_ONE(code, millihertz) +1U
Q_ASSERT_STATIC((0U APP_RATE_LIST(APP_RATE_COUNT_ONE)) == CH_CONFIG_RATE_CODE_COUNT);
#undef APP_RATE_COUNT_ONE

/**
 * @brief 通道配置；也是 cfg/chN 的 KV 值与寄存器块编码源。
 *
 * 布局与字段顺序固定，无填充/版本字段，未使用 packed。channel_cfg_validate()
 * 必须将语义相同的配置归一化为逐字节相等（保存变化检查依赖 memcmp）；
 * 完整校验规则见 docs/component/channel_rules.md。
 */
typedef struct {
    uint8_t type;       /**< 输入类型，ch_type_t。 */
    uint8_t tc_type;    /**< 热电偶分度类型（CH_TC_TYPE_*）或 CH_TC_TYPE_NONE。 */
    uint16_t rate_code; /**< 采样速率码，rate_code_t（0..CH_CONFIG_RATE_CODE_MAX）。 */
    float linear_min;   /**< 线性输入下限，工程值。 */
    float linear_max;   /**< 线性输入上限，工程值。 */
    float offset;       /**< 用户偏置：value = 工程值 * gain + offset。 */
    float gain;         /**< 用户增益。 */
} ch_config_t;

/** @brief 每个通道的工厂校准槽数；槽序为 TC、PT100、4-20 mA、0-10 V。 */
#define CH_CAL_SLOT_COUNT CH_TYPE_MAX

/**
 * @brief 每通道工厂校准的四槽 k/b 系数，固定 32 B。
 *
 * 直接用作 cal/chN 的 KV 值与寄存器系数块，无填充/版本字段、未使用 packed；
 * 槽序随 ch_type_t，TC 各分型共用槽 0。对前端量 M 先计算 M*k+b，随后执行
 * 传感器/量程换算与用户校正；详见 docs/qp-application-design.md §5。
 */
typedef struct {
    float k[CH_CAL_SLOT_COUNT]; /**< 工厂校正增益，恒等值为 1.0。 */
    float b[CH_CAL_SLOT_COUNT]; /**< 工厂校正偏置，恒等值为 0.0。 */
} ch_cal_t;

/** @brief 通道状态寄存器码（线上编码固定）。 */
typedef enum {
    CH_STATUS_OK               = 0, /**< 有效测量。 */
    CH_STATUS_UNCONFIGURED     = 1, /**< 无生效配置。 */
    CH_STATUS_TC_BREAK         = 2, /**< 热电偶回路开路。 */
    CH_STATUS_RTD_LEAD_P_BREAK = 3, /**< PT100 激励线 P（AIN_P）开路。 */
    CH_STATUS_RTD_LEAD_N_BREAK = 4, /**< PT100 激励线 N（AIN_N）开路。 */
    CH_STATUS_RTD_RETURN_BREAK = 5, /**< PT100 回流线开路。 */
    CH_STATUS_NO_CJC           = 6, /**< 冷端无效（TC）。 */
    CH_STATUS_HW_ERROR         = 7, /**< 硬件或 IO 错误。 */
    CH_STATUS_OUT_OF_RANGE     = 8, /**< 转换超量程。 */
} ch_status_t;

/*----------------------------------------------------------------------------*/
/* 信号与事件载荷                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 应用层信号。 */
typedef enum {
    CONFIG_SET_SIG = Q_USER_SIG, /**< {ch, cfg, cal}：生效配置与工厂系数。 */
    APPLY_SIG,                   /**< 改配重入（静态）。 */
    CFG_APPLIED_SIG,             /**< {ch, applied}：通道配置接受/降级。 */
    MEASURE_SIG,                 /**< {ch, value, frontend, status}：一次采样。 */
    CJC_SIG,                     /**< {temp_c, valid}：冷端心跳。 */
    SAMPLE_SIG,                  /**< 采样节拍（时间事件）。 */
    SETTLE_SIG,                  /**< 稳定/检查期限（时间事件）。 */
    BREAK_WINDOW_SIG,            /**< 断线窗口/重检（时间事件）。 */
    TICK_SIG,                    /**< 冷端 1 Hz 节拍（时间事件）。 */
    FRAME_SIG,                   /**< 捕获到 Modbus 帧（静态）。 */
    TX_DONE_SIG,                 /**< Modbus 应答已发送（静态）。 */
    TX_TIMEOUT_SIG,              /**< Modbus TX 看门狗触发（静态）。 */
    DETECT_ABORT_SIG,            /**< 断线检测启动失败自投（静态）。 */
    MAX_SIG                      /**< 信号总数（psInit 上界）。 */
} app_signal_t;

/** @brief CONFIG_SET_SIG 载荷（池 B）。 */
typedef struct {
    QEvt super;      /**< 事件头。 */
    uint8_t ch;      /**< 通道索引，0 基。 */
    ch_config_t cfg; /**< 新的生效配置。 */
    ch_cal_t cal;    /**< 本次启动 active cal；普通改配也沿用，校准写后经复位才换值。 */
} config_set_evt_t;

/** @brief MEASURE_SIG 载荷（池 A）。 */
typedef struct {
    QEvt super;      /**< 事件头。 */
    uint8_t ch;      /**< 通道索引，0 基。 */
    float value;     /**< 工厂校准与用户校准后的工程值；非 OK 时为规范 NaN。 */
    float frontend;  /**< 未校准前端物理量 M；非 OK 时为规范 NaN。 */
    uint16_t status; /**< 通道状态码（ch_status_t）；非 0 时两个 float 均为 NaN。 */
} measure_evt_t;

/** @brief CFG_APPLIED_SIG 载荷（池 A）。 */
typedef struct {
    QEvt super;      /**< 事件头。 */
    uint8_t ch;      /**< 通道索引，0 基。 */
    uint8_t applied; /**< 1=配置已接受，0=运行期降级为未应用。 */
} cfg_applied_evt_t;

/** @brief CJC_SIG 载荷（池 A）。 */
typedef struct {
    QEvt super;    /**< 事件头。 */
    float temp_c;  /**< 最近一次有效的冷端温度。 */
    uint8_t valid; /**< 非零表示 temp_c 可用。 */
} cjc_evt_t;

/* 池 A 的公共块必须容纳 MEASURE/CFG_APPLIED/CJC 三种事件。 */
Q_ASSERT_STATIC(sizeof(cfg_applied_evt_t) <= sizeof(measure_evt_t));
Q_ASSERT_STATIC(sizeof(cjc_evt_t) <= sizeof(measure_evt_t));

/*----------------------------------------------------------------------------*/
/* 活动对象优先级                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 第一个 AoChannel 的优先级（各通道占用 first..first+N-1）。 */
#define APP_PRIO_CH_FIRST 2U

/** @brief AoColdJunction 的优先级。 */
#define APP_PRIO_CJC 10U

/**
 * @brief AoModbus 的优先级；必须始终是所有活动对象中最高的。
 *
 * QV 的队列容量论证依赖其立即抽干已发布事件，见 docs/qp-application-design.md §7。
 */
#define APP_PRIO_MODBUS 11U

/*----------------------------------------------------------------------------*/
/* 事件池                                                                     */
/*----------------------------------------------------------------------------*/

/**
 * @brief 池 A 的块数量（MEASURE/CFG_APPLIED/CJC 事件）。
 *
 * 容量依据见 docs/qp-application-design.md 第 7 节。
 */
#define APP_POOL_A_BLOCK_NUM 16U

/**
 * @brief 池 B 的块数量（CONFIG_SET 事件）。
 *
 * 容量依据见 docs/qp-application-design.md 第 7 节。
 */
#define APP_POOL_B_BLOCK_NUM 16U

#ifdef __cplusplus
}
#endif

#endif
