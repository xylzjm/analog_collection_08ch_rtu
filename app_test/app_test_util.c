/**
 * @file app_test_util.c
 * @brief app_test 命令行解析、数值转换与统一打印工具。
 */

#include "app_test.h"

#include "SEGGER_RTT.h"

#include "board.h"

/** @brief 十六进制半字节无效哨兵。 */
#define HEX_NIBBLE_INVALID 0xFFU

/** @brief 浮点小数部分的十进制缩放上限。 */
#define FLOAT_FRAC_MAX_DIGITS 6U

uint8_t app_test_str_eq(char const* a, char const* b)
{
    while ( (*a != '\0') && (*a == *b) ) {
        ++a;
        ++b;
    }
    return (*a == *b) ? 1U : 0U;
}

uint8_t app_test_line_split(char* line, char* tok[], uint8_t max_tok)
{
    uint8_t n;
    char* p;

    n = 0U;
    p = line;
    while ( *p != '\0' ) {
        while ( *p == ' ' ) {
            *p = '\0';
            ++p;
        }
        if ( *p == '\0' ) {
            break;
        }
        if ( n < max_tok ) {
            tok[n] = p;
        }
        ++n;
        while ( (*p != '\0') && (*p != ' ') ) {
            ++p;
        }
    }
    return n;
}

uint8_t app_test_u32_parse(char const* text, uint32_t* value)
{
    uint32_t result;
    uint32_t base;
    uint32_t digit;
    char const* p;

    if ( text[0] == '\0' ) {
        return 0U;
    }
    base = 10U;
    p    = text;
    if ( (text[0] == '0') && ((text[1] == 'x') || (text[1] == 'X')) ) {
        base = 16U;
        p    = &text[2];
        if ( *p == '\0' ) {
            return 0U;
        }
    }
    result = 0U;
    while ( *p != '\0' ) {
        if ( (*p >= '0') && (*p <= '9') ) {
            digit = (uint32_t)(*p - '0');
        } else if ( (base == 16U) && (*p >= 'a') && (*p <= 'f') ) {
            digit = (uint32_t)((*p - 'a') + 10);
        } else if ( (base == 16U) && (*p >= 'A') && (*p <= 'F') ) {
            digit = (uint32_t)((*p - 'A') + 10);
        } else {
            return 0U;
        }
        if ( digit >= base ) {
            return 0U;
        }
        if ( result > ((0xFFFFFFFFUL - digit) / base) ) {
            return 0U;
        }
        result = (result * base) + digit;
        ++p;
    }
    *value = result;
    return 1U;
}

uint8_t app_test_float_parse(char const* text, float* value)
{
    char const* p;
    uint8_t negative;
    uint8_t digits;
    uint8_t frac_digits;
    uint32_t int_part;
    uint32_t frac_part;
    uint32_t scale;
    uint32_t digit;

    p           = text;
    negative    = 0U;
    digits      = 0U;
    frac_digits = 0U;
    int_part    = 0U;
    frac_part   = 0U;
    scale       = 1U;

    if ( *p == '-' ) {
        negative = 1U;
        ++p;
    } else if ( *p == '+' ) {
        ++p;
    }
    while ( (*p >= '0') && (*p <= '9') ) {
        digit = (uint32_t)(*p - '0');
        if ( int_part > 1000000U ) {
            return 0U;
        }
        int_part = (int_part * 10U) + digit;
        ++digits;
        ++p;
    }
    if ( *p == '.' ) {
        ++p;
        while ( (*p >= '0') && (*p <= '9') ) {
            if ( frac_digits >= FLOAT_FRAC_MAX_DIGITS ) {
                return 0U;
            }
            digit     = (uint32_t)(*p - '0');
            frac_part = (frac_part * 10U) + digit;
            scale *= 10U;
            ++frac_digits;
            ++digits;
            ++p;
        }
    }
    if ( (digits == 0U) || (*p != '\0') ) {
        return 0U;
    }
    *value = (float)int_part + ((float)frac_part / (float)scale);
    if ( negative != 0U ) {
        *value = -*value;
    }
    return 1U;
}

void app_test_error_print(void)
{
    (void)SEGGER_RTT_printf(0U, "bad arguments (type help)\r\n");
}

void app_test_unknown_print(char const* command)
{
    (void)SEGGER_RTT_printf(0U, "unknown command: %s (type help)\r\n",
                            command);
}

void app_test_fixed3_print(float value)
{
    uint32_t scaled;
    uint8_t negative;
    float magnitude;

    if ( value != value ) {
        (void)SEGGER_RTT_printf(0U, "nan");
        return;
    }
    negative  = (value < 0.0f) ? 1U : 0U;
    magnitude = (negative != 0U) ? -value : value;
    if ( magnitude > 3000000.0f ) {
        (void)SEGGER_RTT_printf(0U, "inf");
        return;
    }
    scaled = (uint32_t)((magnitude * 1000.0f) + 0.5f);
    if ( (negative != 0U) && (scaled != 0U) ) {
        (void)SEGGER_RTT_printf(0U, "-");
    }
    (void)SEGGER_RTT_printf(0U, "%u.%03u", (unsigned)(scaled / 1000U),
                            (unsigned)(scaled % 1000U));
}

void app_test_bytes_print(char const* label, uint8_t const* data, uint16_t len)
{
    uint16_t i;

    if ( len == 0U ) {
        (void)SEGGER_RTT_printf(0U, "%s: (none)\r\n", label);
        return;
    }
    (void)SEGGER_RTT_printf(0U, "%s:", label);
    for ( i = 0U; i < len; ++i ) {
        (void)SEGGER_RTT_printf(0U, " %02X", (unsigned)data[i]);
    }
    (void)SEGGER_RTT_printf(0U, "\r\n");
}

void app_test_wait_ms(uint32_t ms)
{
    uint32_t start;

    start = board_tick_get();
    while ( (uint32_t)(board_tick_get() - start) < ms ) {
    }
}

void app_test_ao_stop(QActive* ao, QEvtPtr qsto[], uint_fast16_t qlen)
{
    QEvt const* e;

    /* 先抽干队列，使池事件归还且静态事件不致残留在下一个实例。 */
    while ( !QEQueue_isEmpty(&ao->eQueue) ) {
        e = QActive_get_(ao);
        QF_gc(e);
    }

    /*
     * QP 8.1.3 的 QActive_stop 只做退订、清 readySet 位与注销；
     * 时间事件撤防和队列清空由调用方显式完成（本文件与各上下文）。
     */
    QActive_stop(ao);

    QF_CRIT_ENTRY();
    QEQueue_init(&ao->eQueue, qsto, qlen);
    QF_CRIT_EXIT();
}
