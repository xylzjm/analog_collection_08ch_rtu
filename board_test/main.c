/**
 * @file main.c
 * @brief board_test 固件入口与 RTT 命令树。
 *
 * RTT 通道 0 收发；初始化顺序与 help/back 约定见 board_test/README.md。
 */

#include "SEGGER_RTT.h"

#include "at32f421_wk_config.h"
#include "wk_system.h"

#include "board_pinmap.h"
#include "dip_switch_board.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 命令上下文                                                                 */
/*----------------------------------------------------------------------------*/

/** @brief 子命令上下文描述。 */
typedef struct {
    char const* name;                        /**< 主菜单中的命令名。 */
    void (*help)(void);                      /**< 子命令帮助打印函数。 */
    void (*exec)(char* tok[], uint8_t argc); /**< 子命令执行函数。 */
    void (*leave)(void);                     /**< 退出上下文时的清理函数。 */
} test_context_t;

/** @brief 六个子用例的命令、回调与固定入口顺序。 */
static const test_context_t contexts[] = {
    {"spi_test", spi_test_help, spi_test_exec, spi_test_leave},
    {"i2c_test", i2c_test_help, i2c_test_exec, i2c_test_leave},
    {"rs485_test", rs485_test_help, rs485_test_exec, rs485_test_leave},
    {"tmp75_test", tmp75_test_help, tmp75_test_exec, tmp75_test_leave},
    {"sig24131_test", sig24131_test_help, sig24131_test_exec,
     sig24131_test_leave},
    {"analog_input_function_test", analog_input_test_help,
     analog_input_test_exec, analog_input_test_leave},
};

/** @brief 当前活动的子上下文下标；-1 表示主菜单。 */
static int32_t s_active_context = -1;

/*----------------------------------------------------------------------------*/
/* 命令处理                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 实时读取拨码电平与码，不锁存；驱动构造本身不读 GPIO。 */
static void addr_print(void)
{
    const board_pin_binding_t* pin;
    dip_switch_status_t status;
    uint16_t raw;
    uint8_t index;
    uint8_t level;
    uint8_t bit;
    uint8_t code;

    bt_idle_all();
    status = dip_switch_read(dip_switch_board_get_device(), &raw);
    if ( status != DIP_SWITCH_OK ) {
        (void)SEGGER_RTT_printf(0U, "addr: read failed (%d)\r\n", (int)status);
        return;
    }
    code = (uint8_t)raw;

    /* 固定三路使用静态绑定；实际电平由板级引脚服务独立读取。 */
    for ( index = 0U; index < BOARD_ADDR_SWITCH_COUNT; ++index ) {
        pin   = board_pinmap_addr_switch(index);
        level = board_pinmap_addr_switch_level(index);
        bit   = (uint8_t)((code >> index) & 1U);
        (void)SEGGER_RTT_printf(0U, "SW_ADDR%u %s level=%u bit=%u\r\n",
                                (unsigned)(index + 1U), pin->label,
                                (unsigned)level, (unsigned)bit);
    }
    (void)SEGGER_RTT_printf(0U, "addr: code=%u (live)\r\n", (unsigned)code);
}

/** @brief 按固定顺序打印英文 ASCII 主菜单与子用例入口。 */
static void main_help_print(void)
{
    (void)SEGGER_RTT_printf(0U, "board_test commands:\r\n");
    (void)SEGGER_RTT_printf(0U, "  help                         this list\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  addr                         live address DIP levels and raw code\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  spi_test                     raw SPI1 bus layer test\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  i2c_test                     soft I2C bus scan/bit test\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  rs485_test                   USART1 RS485 frame test\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  tmp75_test                   TMP75 temperature test\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  sig24131_test                SIG24131 driver layer test\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  analog_input_function_test   analog input function "
                            "layer test\r\n");
    (void)SEGGER_RTT_printf(
        0U, "enter a test name, then type help or back\r\n");
}

/** @brief 按活动上下文路由命令，返回主菜单前执行子用例清理。 */
static void cmd_exec(char* line)
{
    char* tok[4];
    uint8_t argc;
    uint8_t i;
    uint8_t count;

    argc = bt_line_split(line, tok, 4U);
    if ( argc == 0U ) {
        return;
    }
    if ( argc > 4U ) {
        bt_error_print();
        return;
    }

    if ( s_active_context >= 0 ) {
        if ( bt_str_eq(tok[0], "back") != 0U ) {
            if ( argc != 1U ) {
                bt_error_print();
                return;
            }
            contexts[s_active_context].leave();
            s_active_context = -1;
            (void)SEGGER_RTT_printf(0U, "back to main\r\n");
            return;
        }
        if ( bt_str_eq(tok[0], "help") != 0U ) {
            if ( argc != 1U ) {
                bt_error_print();
                return;
            }
            contexts[s_active_context].help();
            return;
        }
        contexts[s_active_context].exec(tok, argc);
        return;
    }

    if ( bt_str_eq(tok[0], "help") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        main_help_print();
        return;
    }

    if ( bt_str_eq(tok[0], "addr") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        addr_print();
        return;
    }

    count = (uint8_t)(sizeof(contexts) / sizeof(contexts[0]));
    for ( i = 0U; i < count; ++i ) {
        if ( bt_str_eq(tok[0], contexts[i].name) != 0U ) {
            if ( argc != 1U ) {
                bt_error_print();
                return;
            }
            s_active_context = (int32_t)i;
            (void)SEGGER_RTT_printf(0U, "enter %s (type help or back)\r\n",
                                    contexts[i].name);
            return;
        }
    }
    bt_unknown_print(tok[0]);
}

/** @brief 轮询 RTT 收字节并组行执行；永不返回。 */
static void command_loop(void)
{
    char line[BOARD_TEST_LINE_BUF_SIZE];
    uint8_t chunk[BOARD_TEST_READ_CHUNK_SIZE];
    uint8_t line_len;
    uint8_t line_bad;
    unsigned got;
    unsigned i;
    char c;

    line_len = 0U;
    line_bad = 0U;
    for ( ;; ) {
        got = SEGGER_RTT_Read(0U, chunk, BOARD_TEST_READ_CHUNK_SIZE);
        for ( i = 0U; i < got; ++i ) {
            c = (char)chunk[i];
            if ( (c == '\r') || (c == '\n') ) {
                if ( line_bad != 0U ) {
                    bt_error_print();
                } else if ( line_len > 0U ) {
                    line[line_len] = '\0';
                    cmd_exec(line);
                }
                line_len = 0U;
                line_bad = 0U;
            } else if ( c == '\0' ) {
                /* RTT 填充字节，忽略。 */
            } else if ( line_bad != 0U ) {
                /* 超长行余下部分丢弃到行尾。 */
            } else if ( line_len < (BOARD_TEST_LINE_BUF_SIZE - 1U) ) {
                line[line_len] = c;
                ++line_len;
            } else {
                /* 超长行整体不执行，行尾报错。 */
                line_bad = 1U;
            }
        }
    }
}

/*----------------------------------------------------------------------------*/
/* 固件入口                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 初始化基础时基与 RTT，然后进入命令循环。
 *
 * @note 初始化顺序见 board_test/README.md，正常路径不返回。
 */
int main(void)
{
    SEGGER_RTT_Init();

    wk_system_clock_config();
    wk_periph_clock_config();
    wk_timebase_init();
    bt_tick_init();

    bt_idle_all();

    (void)SEGGER_RTT_printf(
        0U, "board_test (board driver tests) - type help\r\n");

    command_loop();
    return 0;
}
