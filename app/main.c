#include <stdio.h>

#include "SEGGER_RTT.h"
#include "elog.h"
#include "qpc.h"

#include "analog_input_board.h"
#include "board.h"
#include "dip_switch_board.h"
#include "modbus_slave_board.h"
#include "tmp75_board.h"

#include "app.h"
#include "channel_ao.h"
#include "cold_junction_ao.h"
#include "modbus_ao.h"

/*----------------------------------------------------------------------------*/
/* 日志初始化                                                                 */
/*----------------------------------------------------------------------------*/

/** @brief 将 EasyLogger 断言转接到项目错误处理函数。 */
static void elog_assert_handler(char const* expr, char const* func, size_t line)
{
    (void)expr;
    (void)func;
    Q_onError("EasyLogger", (int_t)line);
}

/** @brief 初始化 RTT/EasyLogger 并桥接断言；必须早于 board_init()。 */
static void log_init(void)
{
    uint8_t level;

    /* RTT 必须先于 EasyLogger 和 printf 兜底路径可用。 */
    SEGGER_RTT_Init();

    if ( elog_init() != ELOG_NO_ERR ) {
        printf("log: elog_init failed\r\n");
        return;
    }

    elog_assert_set_hook(elog_assert_handler);

    /* 每个级别都需要 ELOG_FMT_LVL；否则 elog_find_lvl() 会断言。 */
    for ( level = ELOG_LVL_ASSERT; level < ELOG_LVL_TOTAL_NUM; ++level ) {
        elog_set_fmt(level, ELOG_FMT_LVL | ELOG_FMT_TAG);
    }
    elog_start();
}

/*----------------------------------------------------------------------------*/
/* 组合根                                                                     */
/*----------------------------------------------------------------------------*/

static channel_ao_t channels[BOARD_CHANNEL_COUNT];
static cold_junction_ao_t cold_junction;
static modbus_ao_t modbus;

static QEvtPtr ch_queue[BOARD_CHANNEL_COUNT][CHANNEL_AO_QUEUE_LEN];
static QEvtPtr cjc_queue[COLD_JUNCTION_AO_QUEUE_LEN];
static QEvtPtr modbus_queue[MODBUS_AO_QUEUE_LEN];

static QSubscrList subscrSto[MAX_SIG];

static QF_MPOOL_EL(measure_evt_t) pool_a[APP_POOL_A_BLOCK_NUM];
static QF_MPOOL_EL(config_set_evt_t) pool_b[APP_POOL_B_BLOCK_NUM];

/*----------------------------------------------------------------------------*/
/* 应用入口                                                                   */
/*----------------------------------------------------------------------------*/

int main(void)
{
    uint8_t i;
    uint8_t dip_code;
    uint16_t dip_raw;

    log_init();
    board_init();

    QF_init();
    QActive_psInit(subscrSto, MAX_SIG);
    QF_poolInit(pool_a, sizeof(pool_a), sizeof(pool_a[0]));
    QF_poolInit(pool_b, sizeof(pool_b), sizeof(pool_b[0]));

    /* board_init() 的 300 ms 等待已覆盖拨码 RC；只在上电时采样一次，失败按码 0。 */
    dip_code = 0U;
    dip_raw  = 0U;
    if ( dip_switch_read(dip_switch_board_get_device(), &dip_raw) == DIP_SWITCH_OK ) {
        dip_code = (uint8_t)dip_raw;
    }

    /* 平台半配置与拨码码在此注入；AO 构建从站核心并打开参数数据库。 */
    modbus_ao_ctor(&modbus, modbus_slave_board_get(), modbus_slave_board_config(), dip_code);

    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        channel_ao_ctor(&channels[i], i, analog_input_board_get(i));
    }
    cold_junction_ao_ctor(&cold_junction, tmp75_board_get_device());

    /* 先启动通道订阅者，再由 AoModbus 加载/发布 CONFIG_SET_SIG；最后启动
     * AoColdJunction，确保首条 CJC_SIG 到达全部订阅者。订阅在各 AO 初始转换内完成。
     * 顺序理由见 docs/qp-application-design.md §8。 */
    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        QActive_start(Q_ACTIVE_UPCAST(&channels[i]),
                      Q_PRIO((uint8_t)(APP_PRIO_CH_FIRST + i), 0U),
                      ch_queue[i], CHANNEL_AO_QUEUE_LEN,
                      NULL, 0U,
                      NULL);
    }

    QActive_start(Q_ACTIVE_UPCAST(&modbus),
                  Q_PRIO(APP_PRIO_MODBUS, 0U),
                  modbus_queue, MODBUS_AO_QUEUE_LEN,
                  NULL, 0U,
                  NULL);

    QActive_start(Q_ACTIVE_UPCAST(&cold_junction),
                  Q_PRIO(APP_PRIO_CJC, 0U),
                  cjc_queue, COLD_JUNCTION_AO_QUEUE_LEN,
                  NULL, 0U,
                  NULL);

    return QF_run();
}
