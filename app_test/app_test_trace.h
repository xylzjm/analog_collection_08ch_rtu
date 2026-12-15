#ifndef APP_TEST_TRACE_H
#define APP_TEST_TRACE_H

/**
 * @file app_test_trace.h
 * @brief L2 轨迹层：活动对象虚表三通与状态轨迹输出（仅 app_test）。
 */

#include "qpc.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 单个 AO 的轨迹钩子；由测试上下文静态持有。 */
typedef struct {
    QAsm* target;                             /**< 被替换 vptr 的 QAsm。 */
    struct QAsmVtable const* orig_vtable;     /**< 构造后捕获的原厂虚表。 */
    struct QAsmVtable test_vtable;            /**< 复制后改写 dispatch 的测试虚表。 */
    char const* (*state_name)(QStateHandler); /**< 状态名查找函数，可为 NULL。 */
    char const* default_state;                /**< 无查找函数时的默认状态名。 */
    char label[8];                            /**< 轨迹输出前缀（如 ch0）。 */
    uint8_t active;                           /**< 钩子已安装。 */
} app_test_trace_hook_t;

/**
 * @brief 为已构造的 AO 安装测试虚表。
 *
 * @param ao           活动对象（构造完成后、QActive_start 之前）。
 * @param hook         调用方提供的钩子存储。
 * @param label        轨迹输出前缀。
 * @param state_name   状态处理函数到可读名的映射，可为 NULL。
 * @param default_state 无映射或映射未知时的状态名。
 */
void app_test_trace_install(QActive* ao,
                            app_test_trace_hook_t* hook,
                            char const* label,
                            char const* (*state_name)(QStateHandler),
                            char const* default_state);

/**
 * @brief 卸载测试虚表并恢复原厂 vptr。
 *
 * @param hook 由 app_test_trace_install() 安装的钩子。
 */
void app_test_trace_remove(app_test_trace_hook_t* hook);

#ifdef __cplusplus
}
#endif

#endif
