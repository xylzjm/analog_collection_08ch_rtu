/**
 * @file main.c
 * @brief app_test 应用层测试固件入口。
 *
 * 启动顺序沿用生产硬性不变量（log_init 先于 board_init），随后只启动
 * AoTestMenu，原生 QF_run()/QV 内核调度；被测 AO 由菜单上下文按需启停。
 */

#include <stddef.h>

#include "SEGGER_RTT.h"
#include "board.h"
#include "elog.h"
#include "qpc.h"

#include "app.h"
#include "app_test.h"

/** @brief 将 EasyLogger 断言转接到项目错误处理函数。 */
static void elog_assert_handler(char const* expr, char const* func, size_t line)
{
    (void)expr;
    (void)func;
    Q_onError("EasyLogger", (int_t)line);
}

/** @brief 在任何日志之前初始化 SEGGER RTT 与 EasyLogger。 */
static void log_init(void)
{
    uint8_t level;

    SEGGER_RTT_Init();

    if ( elog_init() != ELOG_NO_ERR ) {
        (void)SEGGER_RTT_printf(0U, "log: elog_init failed\r\n");
        return;
    }

    elog_assert_set_hook(elog_assert_handler);

    for ( level = ELOG_LVL_ASSERT; level < ELOG_LVL_TOTAL_NUM; ++level ) {
        elog_set_fmt(level, ELOG_FMT_LVL | ELOG_FMT_TAG);
    }
    elog_start();
}

static ao_test_menu_t menu;
static QEvtPtr menu_queue[APP_TEST_MENU_QUEUE_LEN];
static QSubscrList subscrSto[MAX_SIG];

static QF_MPOOL_EL(measure_evt_t) pool_a[APP_POOL_A_BLOCK_NUM];
static QF_MPOOL_EL(config_set_evt_t) pool_b[APP_POOL_B_BLOCK_NUM];

Q_ASSERT_STATIC(sizeof(pool_a[0]) == sizeof(measure_evt_t));
Q_ASSERT_STATIC(sizeof(pool_b[0]) == sizeof(config_set_evt_t));

int main(void)
{
    log_init();
    board_init(); /* 完成驱动对象构造，末尾等待 TMP75 与拨码 RC 稳定 */

    QF_init();
    QActive_psInit(subscrSto, MAX_SIG);
    QF_poolInit(pool_a, sizeof(pool_a), sizeof(pool_a[0]));
    QF_poolInit(pool_b, sizeof(pool_b), sizeof(pool_b[0]));

    ao_test_menu_ctor(&menu);
    QActive_start(Q_ACTIVE_UPCAST(&menu),
                  Q_PRIO(APP_TEST_MENU_PRIO, 0U),
                  menu_queue, APP_TEST_MENU_QUEUE_LEN,
                  NULL, 0U, NULL);

    (void)SEGGER_RTT_printf(
        0U, "app_test (application AO tests) - type help\r\n");

    return QF_run();
}
