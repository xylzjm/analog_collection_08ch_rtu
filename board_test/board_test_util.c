/**
 * @file board_test_util.c
 * @brief board_test 命令行解析、十六进制转换与统一打印工具。
 */

#include "SEGGER_RTT.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 共享常量                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 非十六进制字符的解析哨兵。 */
#define HEX_NIBBLE_INVALID 0xFFU

/*----------------------------------------------------------------------------*/
/* 内部辅助                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 将单个十六进制字符转为半字节，非法字符返回哨兵。 */
static uint8_t hex_nibble(char c)
{
    if ( (c >= '0') && (c <= '9') ) {
        return (uint8_t)(c - '0');
    }
    if ( (c >= 'a') && (c <= 'f') ) {
        return (uint8_t)((c - 'a') + 10U);
    }
    if ( (c >= 'A') && (c <= 'F') ) {
        return (uint8_t)((c - 'A') + 10U);
    }
    return HEX_NIBBLE_INVALID;
}

/*----------------------------------------------------------------------------*/
/* 命令行解析                                                                 */
/*----------------------------------------------------------------------------*/

uint8_t bt_str_eq(char const* a, char const* b)
{
    while ( (*a != '\0') && (*a == *b) ) {
        ++a;
        ++b;
    }
    return (*a == *b) ? 1U : 0U;
}

uint8_t bt_line_split(char* line, char* tok[], uint8_t max_tok)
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

uint8_t bt_hex_parse(char const* text, uint8_t* bytes, uint8_t max_bytes)
{
    uint8_t len;
    uint8_t count;
    uint8_t i;
    uint8_t hi;
    uint8_t lo;

    len = 0U;
    while ( text[len] != '\0' ) {
        ++len;
    }
    if ( (len == 0U) || ((len & 1U) != 0U)
         || (len > (uint8_t)(max_bytes * 2U)) ) {
        return 0U;
    }
    count = (uint8_t)(len / 2U);
    for ( i = 0U; i < count; ++i ) {
        hi = hex_nibble(text[2U * i]);
        lo = hex_nibble(text[(2U * i) + 1U]);
        if ( (hi == HEX_NIBBLE_INVALID) || (lo == HEX_NIBBLE_INVALID) ) {
            return 0U;
        }
        bytes[i] = (uint8_t)((uint8_t)(hi << 4) | lo);
    }
    return count;
}

uint8_t bt_u32_parse(char const* text, uint32_t* value)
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
        if ( result > (((0xFFFFFFFFUL - digit) / base)) ) {
            return 0U;
        }
        result = (result * base) + digit;
        ++p;
    }
    *value = result;
    return 1U;
}

/*----------------------------------------------------------------------------*/
/* RTT 输出                                                                   */
/*----------------------------------------------------------------------------*/

void bt_error_print(void)
{
    (void)SEGGER_RTT_printf(0U, "bad arguments (type help)\r\n");
}

void bt_unknown_print(char const* command)
{
    (void)SEGGER_RTT_printf(0U, "unknown command: %s (type help)\r\n",
                            command);
}

void bt_bytes_print(char const* label, uint8_t const* data, uint8_t len)
{
    uint8_t i;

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

void bt_code_print(int32_t code)
{
    (void)SEGGER_RTT_printf(0U, "dec=%d hex=0x%06X", (int)code,
                            (unsigned)((uint32_t)code & 0x00FFFFFFUL));
}

void bt_fixed3_print(float value)
{
    uint32_t scaled;
    uint8_t negative;
    float magnitude;

    /* 自不等检测 NaN，避免浮点进入 RTT printf。 */
    if ( value != value ) {
        (void)SEGGER_RTT_printf(0U, "nan");
        return;
    }
    negative  = (value < 0.0f) ? 1U : 0U;
    magnitude = (negative != 0U) ? -value : value;
    /* 显示上限同时拦截 Inf 与缩放溢出。 */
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
