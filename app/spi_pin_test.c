/**
 * @file spi_pin_test.c
 * @brief SPI 引脚手动位拍测试固件（硬件排障专用独立入口）。
 *
 * 不初始化 SPI1 外设、不触碰任何芯片：SCK/MOSI/片选全部当普通 GPIO 手动
 * 驱动并回读实际电平，MISO 只读，配合逻辑分析仪在 MCU 侧与隔离器两侧逐
 * 段定位硬件故障。与 app/main.c 互斥参与构建（都提供 main）：正常固件构
 * 建排除本文件，排障时改为排除 app/main.c 并启用本文件。命令经 SEGGER
 * RTT 通道 0 收发，运行期字符串全部为英文。
 */

#include "SEGGER_RTT.h"

#include "at32f421_wk_config.h"
#include "board_config.h"
#include "wk_gpio.h"
#include "wk_system.h"

/*----------------------------------------------------------------------------*/
/* 引脚绑定                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 手动位拍用的 SPI 引脚（PA5/PA6/PA7，全部按普通 GPIO 使用）。 */
#define SCK_GPIO_PORT  GPIOA
#define SCK_PIN        GPIO_PINS_5
#define SCK_LABEL      "PA5"
#define MOSI_GPIO_PORT GPIOA
#define MOSI_PIN       GPIO_PINS_7
#define MOSI_LABEL     "PA7"
#define MISO_GPIO_PORT GPIOA
#define MISO_PIN       GPIO_PINS_6
#define MISO_LABEL     "PA6"

/** @brief 命令行缓冲长度（含结尾 NUL）。 */
#define LINE_BUF_SIZE 64U

/** @brief 每次轮询 RTT 下行缓冲的块长度。 */
#define READ_CHUNK_SIZE 16U

/** @brief 一次 x 事务最多传输的字节数（对应 8 个 hex 字符）。 */
#define XFER_MAX_BYTES 4U

/** @brief hex_nibble() 对非法字符的返回值。 */
#define HEX_NIBBLE_INVALID 0xFFU

/** @brief 一路片选的 GPIO 绑定与丝印标签。 */
typedef struct {
    gpio_type* port;   /**< 片选所在 GPIO 端口。 */
    uint16_t pin;      /**< 片选引脚掩码。 */
    char const* label; /**< 丝印标签，如 "PB10"。 */
} cs_binding_t;

/* 可选通道随 BOARD_CHANNEL_COUNT 一同编译剔除（照 sig24131_board.c）。 */
static const cs_binding_t cs_bindings[BOARD_CHANNEL_COUNT] = {
    {CTRL_nCS_1_GPIO_PORT, CTRL_nCS_1_PIN, "PB10"},
    {CTRL_nCS_2_GPIO_PORT, CTRL_nCS_2_PIN, "PA8"},
    {CTRL_nCS_3_GPIO_PORT, CTRL_nCS_3_PIN, "PB9"},
    {CTRL_nCS_4_GPIO_PORT, CTRL_nCS_4_PIN, "PB2"},
#if BOARD_CHANNEL_COUNT >= 5U
    {CTRL_nCS_5_GPIO_PORT, CTRL_nCS_5_PIN, "PB0"},
#endif
#if BOARD_CHANNEL_COUNT >= 6U
    {CTRL_nCS_6_GPIO_PORT, CTRL_nCS_6_PIN, "PF7"},
#endif
#if BOARD_CHANNEL_COUNT >= 7U
    {CTRL_nCS_7_GPIO_PORT, CTRL_nCS_7_PIN, "PB13"},
#endif
#if BOARD_CHANNEL_COUNT >= 8U
    {CTRL_nCS_8_GPIO_PORT, CTRL_nCS_8_PIN, "PF0"},
#endif
};

/* 指令电平记录：cmd 回显用；实际电平一律另读输入数据寄存器。 */
static uint8_t sck_cmd;
static uint8_t mosi_cmd;
static uint8_t cs_cmd[BOARD_CHANNEL_COUNT];
static gpio_pull_type miso_pull;

/*----------------------------------------------------------------------------*/
/* 电平控制                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 读取引脚实际电平（读输入数据寄存器，输出脚也能读出外部拉扯）。
 *
 * @param port GPIO 端口。
 * @param pin  引脚掩码（GPIO_PINS_x）。
 * @return 电平 0/1。
 */
static uint8_t pin_read(gpio_type* port, uint16_t pin)
{
    if ( gpio_input_data_bit_read(port, pin) != RESET ) {
        return 1U;
    }
    return 0U;
}

/** @brief 设置 SCK 电平并记录指令值。 */
static void sck_write(uint8_t level)
{
    uint8_t value;

    value = ( level != 0U ) ? 1U : 0U;
    if ( value != 0U ) {
        gpio_bits_set(SCK_GPIO_PORT, SCK_PIN);
    } else {
        gpio_bits_reset(SCK_GPIO_PORT, SCK_PIN);
    }
    sck_cmd = value;
}

/** @brief 设置 MOSI 电平并记录指令值。 */
static void mosi_write(uint8_t level)
{
    uint8_t value;

    value = ( level != 0U ) ? 1U : 0U;
    if ( value != 0U ) {
        gpio_bits_set(MOSI_GPIO_PORT, MOSI_PIN);
    } else {
        gpio_bits_reset(MOSI_GPIO_PORT, MOSI_PIN);
    }
    mosi_cmd = value;
}

/** @brief 设置第 index 路片选电平并记录指令值。 */
static void cs_write(uint8_t index, uint8_t level)
{
    const cs_binding_t* cs;
    uint8_t value;

    cs = &cs_bindings[index];
    value = ( level != 0U ) ? 1U : 0U;
    if ( value != 0U ) {
        gpio_bits_set(cs->port, cs->pin);
    } else {
        gpio_bits_reset(cs->port, cs->pin);
    }
    cs_cmd[index] = value;
}

/** @brief 重新以输入模式配置 MISO 并切换内部上下拉。 */
static void miso_pull_set(gpio_pull_type pull)
{
    gpio_init_type gpio_init_struct;

    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_mode = GPIO_MODE_INPUT;
    gpio_init_struct.gpio_pins = MISO_PIN;
    gpio_init_struct.gpio_pull = pull;
    gpio_init(MISO_GPIO_PORT, &gpio_init_struct);
    miso_pull = pull;
}

/*----------------------------------------------------------------------------*/
/* 状态输出                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 上下拉配置的命令短名。 */
static char const* pull_name_get(gpio_pull_type pull)
{
    if ( pull == GPIO_PULL_UP ) {
        return "up";
    }
    if ( pull == GPIO_PULL_DOWN ) {
        return "dn";
    }
    return "off";
}

/** @brief 打印一个输出脚的指令值与实际电平（st 与回显共用）。 */
static void out_pin_print(char const* name,
                          char const* label,
                          gpio_type* port,
                          uint16_t pin,
                          uint8_t cmd)
{
    (void)SEGGER_RTT_printf(0U, "%s %s cmd=%u pin=%u\r\n",
                            name, label, (unsigned)cmd,
                            (unsigned)pin_read(port, pin));
}

/** @brief 打印第 index 路片选的指令值与实际电平。 */
static void cs_print(uint8_t index)
{
    const cs_binding_t* cs;

    cs = &cs_bindings[index];
    (void)SEGGER_RTT_printf(0U, "CS%u %s cmd=%u pin=%u\r\n", (unsigned)index,
                            cs->label, (unsigned)cs_cmd[index],
                            (unsigned)pin_read(cs->port, cs->pin));
}

/** @brief 打印 MISO 实际电平与当前上下拉。 */
static void miso_print(void)
{
    (void)SEGGER_RTT_printf(0U, "MISO %s pin=%u pull=%s\r\n", MISO_LABEL,
                            (unsigned)pin_read(MISO_GPIO_PORT, MISO_PIN),
                            pull_name_get(miso_pull));
}

/** @brief 打印全部引脚状态（st 命令）。 */
static void status_print(void)
{
    uint8_t i;

    out_pin_print("SCK", SCK_LABEL, SCK_GPIO_PORT, SCK_PIN, sck_cmd);
    out_pin_print("MOSI", MOSI_LABEL, MOSI_GPIO_PORT, MOSI_PIN, mosi_cmd);
    miso_print();
    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        cs_print(i);
    }
}

/** @brief 打印命令表（help 命令）。 */
static void help_print(void)
{
    (void)SEGGER_RTT_printf(0U, "SPI pin test commands:\r\n");
    (void)SEGGER_RTT_printf(0U, "  help              this list\r\n");
    (void)SEGGER_RTT_printf(0U, "  idle              sck=0 mosi=0 all cs=1\r\n");
    (void)SEGGER_RTT_printf(0U, "  st                pin status: cmd vs pin\r\n");
    (void)SEGGER_RTT_printf(0U, "  sck <0|1>         set SCK (PA5)\r\n");
    (void)SEGGER_RTT_printf(0U, "  mosi <0|1>        set MOSI (PA7)\r\n");
    (void)SEGGER_RTT_printf(0U, "  miso              read MISO (PA6)\r\n");
    (void)SEGGER_RTT_printf(0U, "  miso <up|dn|off>  set MISO pull (PA6)\r\n");
    (void)SEGGER_RTT_printf(0U, "  cs <0-7|a> <0|1>  chip select (0=nCS_1 .. 7=nCS_8)\r\n");
    (void)SEGGER_RTT_printf(0U, "  clk <1-9999>      pulse SCK n times, 10 kHz\r\n");
    (void)SEGGER_RTT_printf(0U, "  x <0-7> <hex>     spi mode1 xfer, max 4 bytes\r\n");
    (void)SEGGER_RTT_printf(0U, "  x hex: 2-8 chars, rtt input buf limit 16 bytes\r\n");
    (void)SEGGER_RTT_printf(0U, "  e.g. x 0 21090000 -> rx: 21 09 00 00\r\n");
}

/** @brief 打印错误标记（未知命令或参数非法）。 */
static void error_print(void)
{
    (void)SEGGER_RTT_printf(0U, "?\r\n");
}

/** @brief 打印接收字节流（"rx: XX XX"，两位大写 hex）。 */
static void rx_print(uint8_t const* rx, uint8_t len)
{
    uint8_t i;

    (void)SEGGER_RTT_printf(0U, "rx:");
    for ( i = 0U; i < len; ++i ) {
        (void)SEGGER_RTT_printf(0U, " %02X", (unsigned)rx[i]);
    }
    (void)SEGGER_RTT_printf(0U, "\r\n");
}

/*----------------------------------------------------------------------------*/
/* 命令执行                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 判断两个 C 字符串是否完全相同；相同返回 1。 */
static uint8_t str_eq(char const* a, char const* b)
{
    while ( (*a != '\0') && (*a == *b) ) {
        ++a;
        ++b;
    }
    return ( *a == *b ) ? 1U : 0U;
}

/**
 * @brief 以空格切分命令行，就地把分隔符改写为 NUL。
 *
 * @param line    可改写的命令行。
 * @param tok     记号指针输出（只填前 max_tok 个）。
 * @param max_tok tok 容量。
 * @return 记号总数（可能大于 max_tok，供调用方拒绝多余参数）。
 */
static uint8_t line_split(char* line, char* tok[], uint8_t max_tok)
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

/** @brief 解析电平参数 "0"/"1"；成功返回 1 并写 *level。 */
static uint8_t level_parse(char const* text, uint8_t* level)
{
    if ( (text[0] == '0') && (text[1] == '\0') ) {
        *level = 0U;
        return 1U;
    }
    if ( (text[0] == '1') && (text[1] == '\0') ) {
        *level = 1U;
        return 1U;
    }
    return 0U;
}

/**
 * @brief 解析片选参数："a" 表示全部，"0".."7" 表示单路。
 *
 * @param text  参数文本。
 * @param index 单路序号输出。
 * @param all   全部标志输出（1=全部）。
 * @return 解析成功返回 1。
 */
static uint8_t cs_arg_parse(char const* text, uint8_t* index, uint8_t* all)
{
    if ( (text[0] == 'a') && (text[1] == '\0') ) {
        *all = 1U;
        *index = 0U;
        return 1U;
    }
    if ( (text[0] >= '0') && (text[0] <= '7') && (text[1] == '\0') ) {
        *all = 0U;
        *index = (uint8_t)(text[0] - '0');
        return 1U;
    }
    return 0U;
}

/** @brief 解析 1..9999 的十进制脉冲数；成功返回 1 并写 *pulses。 */
static uint8_t pulses_parse(char const* text, uint32_t* pulses)
{
    uint32_t value;
    char const* p;

    value = 0U;
    p = text;
    if ( *p == '\0' ) {
        return 0U;
    }
    while ( *p != '\0' ) {
        if ( (*p < '0') || (*p > '9') ) {
            return 0U;
        }
        value = (value * 10U) + (uint32_t)(*p - '0');
        if ( value > 9999U ) {
            return 0U;
        }
        ++p;
    }
    if ( value == 0U ) {
        return 0U;
    }
    *pulses = value;
    return 1U;
}

/** @brief 十六进制字符转半字节；非法字符返回 HEX_NIBBLE_INVALID。 */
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

/**
 * @brief 解析十六进制字节流（2..8 个 hex 字符，个数必须为偶数）。
 *
 * @param text      字节流文本。
 * @param bytes     字节输出缓冲。
 * @param max_bytes 缓冲容量（最大 4）。
 * @return 解析出的字节数；格式非法返回 0。
 */
static uint8_t hex_parse(char const* text, uint8_t* bytes, uint8_t max_bytes)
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
    if ( (len == 0U) || ((len & 1U) != 0U) || (len > (uint8_t)(max_bytes * 2U)) ) {
        return 0U;
    }
    count = len / 2U;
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

/**
 * @brief 手动位拍一次 SPI mode1（CPOL=0/CPHA=1）事务，MSB 先行。
 *
 * 逐位置序列：置 MOSI -> 2 us -> SCK=1 -> 2 us -> 采样 MISO -> SCK=0 -> 2 us。
 * CS 只做起止片选，全部电平操作都经记录函数，st 的 cmd/pin 与事务一致。
 */
static void xfer_run(uint8_t index,
                     uint8_t const* tx,
                     uint8_t* rx,
                     uint8_t len)
{
    uint8_t byte_i;
    uint8_t bit_i;
    uint8_t sample;

    cs_write(index, 0U);
    wk_delay_us(10U);
    for ( byte_i = 0U; byte_i < len; ++byte_i ) {
        rx[byte_i] = 0U;
        for ( bit_i = 0U; bit_i < 8U; ++bit_i ) {
            mosi_write((uint8_t)((tx[byte_i] >> (7U - bit_i)) & 0x01U));
            wk_delay_us(2U);
            sck_write(1U);
            wk_delay_us(2U);
            sample = pin_read(MISO_GPIO_PORT, MISO_PIN);
            rx[byte_i] |= (uint8_t)(sample << (7U - bit_i));
            sck_write(0U);
            wk_delay_us(2U);
        }
    }
    cs_write(index, 1U);
    wk_delay_us(10U);
}

/** @brief 执行一条以 NUL 结尾的命令行。 */
static void cmd_exec(char* line)
{
    char* tok[3];
    uint8_t n;
    uint8_t level;
    uint8_t index;
    uint8_t all;
    uint8_t len;
    uint8_t i;
    uint32_t pulses;
    uint8_t tx[XFER_MAX_BYTES];
    uint8_t rx[XFER_MAX_BYTES];

    index = 0U;
    all = 0U;
    level = 0U;
    pulses = 0U;

    n = line_split(line, tok, 3U);
    if ( n == 0U ) {
        return;
    }
    if ( n > 3U ) {
        error_print();
        return;
    }

    if ( str_eq(tok[0], "help") != 0U ) {
        if ( n != 1U ) {
            error_print();
            return;
        }
        help_print();
        return;
    }
    if ( str_eq(tok[0], "idle") != 0U ) {
        if ( n != 1U ) {
            error_print();
            return;
        }
        sck_write(0U);
        mosi_write(0U);
        for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
            cs_write(i, 1U);
        }
        return;
    }
    if ( str_eq(tok[0], "st") != 0U ) {
        if ( n != 1U ) {
            error_print();
            return;
        }
        status_print();
        return;
    }
    if ( str_eq(tok[0], "sck") != 0U ) {
        if ( (n != 2U) || (level_parse(tok[1], &level) == 0U) ) {
            error_print();
            return;
        }
        sck_write(level);
        out_pin_print("SCK", SCK_LABEL, SCK_GPIO_PORT, SCK_PIN, sck_cmd);
        return;
    }
    if ( str_eq(tok[0], "mosi") != 0U ) {
        if ( (n != 2U) || (level_parse(tok[1], &level) == 0U) ) {
            error_print();
            return;
        }
        mosi_write(level);
        out_pin_print("MOSI", MOSI_LABEL, MOSI_GPIO_PORT, MOSI_PIN, mosi_cmd);
        return;
    }
    if ( str_eq(tok[0], "miso") != 0U ) {
        if ( n == 1U ) {
            miso_print();
            return;
        }
        if ( n == 2U ) {
            if ( str_eq(tok[1], "up") != 0U ) {
                miso_pull_set(GPIO_PULL_UP);
                miso_print();
                return;
            }
            if ( str_eq(tok[1], "dn") != 0U ) {
                miso_pull_set(GPIO_PULL_DOWN);
                miso_print();
                return;
            }
            if ( str_eq(tok[1], "off") != 0U ) {
                miso_pull_set(GPIO_PULL_NONE);
                miso_print();
                return;
            }
        }
        error_print();
        return;
    }
    if ( str_eq(tok[0], "cs") != 0U ) {
        if ( (n != 3U) || (cs_arg_parse(tok[1], &index, &all) == 0U)
             || (level_parse(tok[2], &level) == 0U) ) {
            error_print();
            return;
        }
        if ( all != 0U ) {
            for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
                cs_write(i, level);
            }
            for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
                cs_print(i);
            }
            return;
        }
        if ( index >= BOARD_CHANNEL_COUNT ) {
            error_print();
            return;
        }
        cs_write(index, level);
        cs_print(index);
        return;
    }
    if ( str_eq(tok[0], "clk") != 0U ) {
        if ( (n != 2U) || (pulses_parse(tok[1], &pulses) == 0U) ) {
            error_print();
            return;
        }
        while ( pulses > 0U ) {
            sck_write(1U);
            wk_delay_us(50U);
            sck_write(0U);
            wk_delay_us(50U);
            --pulses;
        }
        out_pin_print("SCK", SCK_LABEL, SCK_GPIO_PORT, SCK_PIN, sck_cmd);
        return;
    }
    if ( str_eq(tok[0], "x") != 0U ) {
        if ( (n != 3U) || (cs_arg_parse(tok[1], &index, &all) == 0U)
             || (all != 0U) ) {
            error_print();
            return;
        }
        if ( index >= BOARD_CHANNEL_COUNT ) {
            error_print();
            return;
        }
        len = hex_parse(tok[2], tx, XFER_MAX_BYTES);
        if ( len == 0U ) {
            error_print();
            return;
        }
        xfer_run(index, tx, rx, len);
        rx_print(rx, len);
        return;
    }

    error_print();
}

/*----------------------------------------------------------------------------*/
/* 命令循环                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 轮询 RTT 收字节并组行执行；永不返回。 */
static void command_loop(void)
{
    char line[LINE_BUF_SIZE];
    uint8_t chunk[READ_CHUNK_SIZE];
    uint8_t line_len;
    uint8_t line_bad;
    unsigned got;
    unsigned i;
    char c;

    line_len = 0U;
    line_bad = 0U;
    for ( ;; ) {
        got = SEGGER_RTT_Read(0U, chunk, READ_CHUNK_SIZE);
        for ( i = 0U; i < got; ++i ) {
            c = (char)chunk[i];
            if ( (c == '\r') || (c == '\n') ) {
                if ( line_bad != 0U ) {
                    error_print();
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
            } else if ( line_len < (LINE_BUF_SIZE - 1U) ) {
                line[line_len] = c;
                ++line_len;
            } else {
                /* 超长行整体不执行，行尾报错，避免截断命令误动作。 */
                line_bad = 1U;
            }
        }
    }
}

/*----------------------------------------------------------------------------*/
/* 固件入口                                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 测试固件入口：初始化引脚后进入 RTT 命令循环。
 *
 * @return 不返回。
 */
int main(void)
{
    gpio_init_type gpio_init_struct;
    uint8_t i;

    /* 1：RTT 先就绪，后续输出全走它。 */
    SEGGER_RTT_Init();

    /* 2-3：系统与外设时钟（GPIO、TMR6 均依赖）。 */
    wk_system_clock_config();
    wk_periph_clock_config();

    /* 4：TMR6 时基，wk_delay_us() 依赖；不使能 SysTick。 */
    wk_timebase_init();

    /* 5：板级常规空闲态：全部 nCS 拉高、DE 拉低。 */
    wk_gpio_config();

    /* 6：SCK/MOSI 先清 ODR 再切输出，避免输出生效瞬间毛刺。 */
    gpio_bits_reset(SCK_GPIO_PORT, SCK_PIN);
    gpio_bits_reset(MOSI_GPIO_PORT, MOSI_PIN);
    gpio_default_para_init(&gpio_init_struct);
    gpio_init_struct.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init_struct.gpio_out_type       = GPIO_OUTPUT_PUSH_PULL;
    gpio_init_struct.gpio_mode           = GPIO_MODE_OUTPUT;
    gpio_init_struct.gpio_pins           = SCK_PIN;
    gpio_init_struct.gpio_pull           = GPIO_PULL_NONE;
    gpio_init(SCK_GPIO_PORT, &gpio_init_struct);
    gpio_init_struct.gpio_pins           = MOSI_PIN;
    gpio_init(MOSI_GPIO_PORT, &gpio_init_struct);

    /* 7：MISO 输入、默认无上下拉。 */
    miso_pull_set(GPIO_PULL_NONE);

    /* 记录初始指令值：nCS 由 wk_gpio_config() 拉高，SCK/MOSI 已清零。 */
    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        cs_cmd[i] = 1U;
    }

    (void)SEGGER_RTT_printf(0U, "SPI pin test (manual bit-bang) - type help\r\n");

    command_loop();
    return 0;
}
