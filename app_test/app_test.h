#ifndef APP_TEST_H
#define APP_TEST_H

/**
 * @file app_test.h
 * @brief app_test 应用层测试固件的共享声明与命令行工具接口。
 */

#include <stdint.h>

#include "app.h"
#include "qpc.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 命令行行缓冲长度（含 NUL）。 */
#define APP_TEST_LINE_BUF_SIZE 128U

/** @brief 每次轮询 RTT 下行的最大字节数。 */
#define APP_TEST_READ_CHUNK_SIZE 16U

/** @brief 每次轮询最多处理的字节数。 */
#define APP_TEST_READ_BUDGET 64U

/** @brief RTT 命令行轮询周期，单位 tick（10 ms）。 */
#define APP_TEST_POLL_MS 10U

/** @brief AoTestMenu 的时间事件信号（独立于应用已发布信号）。 */
#define APP_TEST_POLL_SIG ((enum_t)MAX_SIG)

/** @brief AoTestMenu 的活动对象优先级（高于生产最高优先级 AoModbus）。 */
#define APP_TEST_MENU_PRIO 12U

/** @brief AoTestMenu 的事件队列深度。 */
#define APP_TEST_MENU_QUEUE_LEN 4U

/** @brief 测试上下文。 */
typedef enum {
    APP_TEST_CTX_NONE = 0, /**< 主菜单。 */
    APP_TEST_CTX_MODBUS,   /**< modbus_ao_test。 */
    APP_TEST_CTX_CJC,      /**< cold_junction_ao_test。 */
    APP_TEST_CTX_CHANNEL   /**< channel_ao_test。 */
} app_test_ctx_t;

/** @brief AoTestMenu 活动对象。 */
typedef struct {
    QActive super;                     /**< 活动对象基类。 */
    QTimeEvt te_poll;                  /**< RTT 轮询时间事件。 */
    char line[APP_TEST_LINE_BUF_SIZE]; /**< 行组装缓冲。 */
    uint8_t line_len;                  /**< 当前行长度。 */
    uint8_t line_bad;                  /**< 当前行已超长。 */
    uint8_t context;                   /**< 活动上下文（app_test_ctx_t）。 */
} ao_test_menu_t;

/*----------------------------------------------------------------------------*/
/* 命令行工具                                                                 */
/*----------------------------------------------------------------------------*/

uint8_t app_test_str_eq(char const* a, char const* b);
uint8_t app_test_line_split(char* line, char* tok[], uint8_t max_tok);
uint8_t app_test_u32_parse(char const* text, uint32_t* value);
uint8_t app_test_float_parse(char const* text, float* value);
void app_test_error_print(void);
void app_test_unknown_print(char const* command);
void app_test_fixed3_print(float value);
void app_test_bytes_print(char const* label, uint8_t const* data, uint16_t len);

/*----------------------------------------------------------------------------*/
/* AO 生命周期与上下文                                                        */
/*----------------------------------------------------------------------------*/

/**
 * @brief 停止一个 AO 并显式清理队列。
 *
 * 调用前必须先撤防该 AO 的全部 QTimeEvt 并停止其硬件生产者。
 *
 * @param ao   要停止的活动对象。
 * @param qsto 启动时传入的队列存储。
 * @param qlen 启动时传入的队列长度。
 */
void app_test_ao_stop(QActive* ao, QEvtPtr qsto[], uint_fast16_t qlen);

/**
 * @brief 忙等指定毫秒数（供 QTimeEvt 撤防后的列表摘除窗口）。
 *
 * @param ms 等待的毫秒数。
 */
void app_test_wait_ms(uint32_t ms);

void ao_test_menu_ctor(ao_test_menu_t* me);

void modbus_ao_test_enter(void);
void modbus_ao_test_leave(void);
void modbus_ao_test_help(void);
void modbus_ao_test_exec(char* tok[], uint8_t argc);

void cold_junction_ao_test_enter(void);
void cold_junction_ao_test_leave(void);
void cold_junction_ao_test_help(void);
void cold_junction_ao_test_exec(char* tok[], uint8_t argc);

void channel_ao_test_enter(void);
void channel_ao_test_leave(void);
void channel_ao_test_help(void);
void channel_ao_test_exec(char* tok[], uint8_t argc);

#ifdef __cplusplus
}
#endif

#endif
