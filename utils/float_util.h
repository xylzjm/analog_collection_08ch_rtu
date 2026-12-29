#ifndef FLOAT_UTIL_H
#define FLOAT_UTIL_H

/**
 * @file float_util.h
 * @brief 纯浮点判断与构造工具。
 */

#include <stdbool.h>
#include <float.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 判断 float32 是否为有限值。
 *
 * @param value 待测值。
 * @return 有限值返回 true；NaN 与正负无穷返回 false。
 * @note 使用有序比较排除 NaN/±Inf；不使用 fast-math/finite-math 改变语义。
 */
static inline bool float_is_finite(float value)
{
    return (value >= -FLT_MAX) && (value <= FLT_MAX);
}

/** @brief 规范静默 NaN 的 float32 位型（0x7FC00000）。 */
#define FLOAT_QUIET_NAN_BITS 0x7FC00000UL

/** @brief 构造规范静默 NaN float32（精确位型 0x7FC00000）。 */
static inline float float_quiet_nan(void)
{
    uint32_t bits = (uint32_t)FLOAT_QUIET_NAN_BITS;
    float value;

    memcpy(&value, &bits, sizeof(value));
    return value;
}

#ifdef __cplusplus
}
#endif

#endif
