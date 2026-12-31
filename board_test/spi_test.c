/**
 * @file spi_test.c
 * @brief SPI1 总线层测试：片选 GPIO、SPI1 配置与原始全双工字节传输。
 *
 * 只验证 MCU 侧总线路径，不涉及 SIG24131 协议；用例说明见 board_test/README.md。
 */

#include "SEGGER_RTT.h"

#include "at32f421_wk_config.h"
#include "wk_gpio.h"
#include "wk_spi.h"
#include "wk_system.h"

#include "board.h"
#include "board_pinmap.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 常量与会话状态                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 原始传输的最大字节数。 */
#define SPI_TEST_MAX_BYTES 16U

/** @brief 片选拉低到首字节时钟的建立时间，与生产驱动一致。 */
#define SPI_TEST_CS_SETUP_US 100U

/** @brief SPI1 标志等待超时，单位毫秒。 */
#define SPI_TEST_TIMEOUT_MS 10U

/** @brief SPI 测试会话已建立。 */
static uint8_t s_ready;
/** @brief 最近应用的 SPI1 模式。 */
static uint8_t s_mode;
/** @brief 最近应用的分频档，0..9 对应 DIV_2..DIV_1024。 */
static uint8_t s_div;

/*----------------------------------------------------------------------------*/
/* 内部辅助与会话管理                                                         */
/*----------------------------------------------------------------------------*/

static void spi_pins_status_print(void);

/** @brief 将片选 GPIO 读值转为 1/0 电平。 */
static uint8_t pin_read(gpio_type* port, uint16_t pin)
{
    return (gpio_input_data_bit_read(port, pin) != RESET) ? 1U : 0U;
}

/** @brief 设置片选电平，非 0 表示释放片选。 */
static void cs_write(uint8_t index, uint8_t level)
{
    const board_pin_binding_t* cs;

    cs = board_pinmap_ncs(index);
    if ( level != 0U ) {
        gpio_bits_set(cs->port, cs->pin);
    } else {
        gpio_bits_reset(cs->port, cs->pin);
    }
}

/** @brief 应用模式与分频档，并更新供显示使用的缓存。 */
static void spi_cfg_apply(uint8_t mode, uint8_t div)
{
    static const spi_clock_polarity_type pol_tab[2] = {
        SPI_CLOCK_POLARITY_LOW, SPI_CLOCK_POLARITY_HIGH};
    static const spi_clock_phase_type pha_tab[2] = {
        SPI_CLOCK_PHASE_1EDGE, SPI_CLOCK_PHASE_2EDGE};
    static const spi_mclk_freq_div_type div_tab[10] = {
        SPI_MCLK_DIV_2, SPI_MCLK_DIV_4, SPI_MCLK_DIV_8,
        SPI_MCLK_DIV_16, SPI_MCLK_DIV_32, SPI_MCLK_DIV_64,
        SPI_MCLK_DIV_128, SPI_MCLK_DIV_256, SPI_MCLK_DIV_512,
        SPI_MCLK_DIV_1024};
    spi_init_type spi_init_struct;

    spi_enable(SPI1, FALSE);
    spi_default_para_init(&spi_init_struct);
    spi_init_struct.transmission_mode      = SPI_TRANSMIT_FULL_DUPLEX;
    spi_init_struct.master_slave_mode      = SPI_MODE_MASTER;
    spi_init_struct.frame_bit_num          = SPI_FRAME_8BIT;
    spi_init_struct.first_bit_transmission = SPI_FIRST_BIT_MSB;
    spi_init_struct.mclk_freq_division     = div_tab[div];
    spi_init_struct.clock_polarity         = pol_tab[(mode >> 1) & 1U];
    spi_init_struct.clock_phase            = pha_tab[mode & 1U];
    spi_init_struct.cs_mode_selection      = SPI_CS_SOFTWARE_MODE;
    spi_init(SPI1, &spi_init_struct);
    spi_enable(SPI1, TRUE);

    while ( spi_i2s_flag_get(SPI1, SPI_I2S_RDBF_FLAG) != RESET ) {
        (void)spi_i2s_data_receive(SPI1);
    }

    s_mode = mode;
    s_div  = div;
}

/** @brief 打印当前模式与基于 120 MHz 主频的时钟。 */
static void spi_cfg_print(void)
{
    (void)SEGGER_RTT_printf(0U, "spi mode=%u div=2^%u clk=%u kHz\r\n",
                            (unsigned)s_mode, (unsigned)(s_div + 1U),
                            (unsigned)(120000UL >> (s_div + 1U)));
}

/** @brief 首次交互时建立总线，默认使用 mode 1、分频档 6。 */
static void ensure_ready(void)
{
    if ( s_ready == 0U ) {
        bt_spi_setup();
        spi_cfg_apply(1U, 6U);
        s_ready = 1U;
    }
}

/** @brief 仅清理本用例建立的 SPI 会话。 */
static void spi_teardown(void)
{
    if ( s_ready != 0U ) {
        bt_spi_teardown();
        s_ready = 0U;
    }
}

/*----------------------------------------------------------------------------*/
/* 总线传输与用例流程                                                         */
/*----------------------------------------------------------------------------*/

/** @brief 等待标志置位，超时基于毫秒节拍。 */
static uint8_t spi_wait_flag_set(uint32_t flag)
{
    uint32_t start_tick;

    start_tick = board_tick_get();
    while ( spi_i2s_flag_get(SPI1, flag) == RESET ) {
        if ( (uint32_t)(board_tick_get() - start_tick)
             >= SPI_TEST_TIMEOUT_MS ) {
            return 0U;
        }
    }
    return 1U;
}

/** @brief 等待标志清零，沿用同一毫秒超时契约。 */
static uint8_t spi_wait_flag_clear(uint32_t flag)
{
    uint32_t start_tick;

    start_tick = board_tick_get();
    while ( spi_i2s_flag_get(SPI1, flag) != RESET ) {
        if ( (uint32_t)(board_tick_get() - start_tick)
             >= SPI_TEST_TIMEOUT_MS ) {
            return 0U;
        }
    }
    return 1U;
}

/**
 * @brief 执行一次全双工传输，首字节前等待片选建立时间。
 *
 * @return 全部标志等待成功返回 1，超时返回 0；结束前始终释放片选。
 */
static uint8_t spi_transfer(uint8_t index,
                            uint8_t const* tx,
                            uint8_t* rx,
                            uint8_t len)
{
    uint8_t i;
    uint8_t ok;

    ok = 1U;
    while ( spi_i2s_flag_get(SPI1, SPI_I2S_RDBF_FLAG) != RESET ) {
        (void)spi_i2s_data_receive(SPI1);
    }
    cs_write(index, 0U);
    wk_delay_us(SPI_TEST_CS_SETUP_US);
    for ( i = 0U; i < len; ++i ) {
        if ( spi_wait_flag_set(SPI_I2S_TDBE_FLAG) == 0U ) {
            ok = 0U;
            break;
        }
        spi_i2s_data_transmit(SPI1, tx[i]);
        if ( spi_wait_flag_set(SPI_I2S_RDBF_FLAG) == 0U ) {
            ok = 0U;
            break;
        }
        rx[i] = (uint8_t)spi_i2s_data_receive(SPI1);
    }
    if ( spi_wait_flag_clear(SPI_I2S_BF_FLAG) == 0U ) {
        ok = 0U;
    }
    cs_write(index, 1U);
    return ok;
}

/** @brief 直接回读片选电平，不把 GPIO 设定当作实际释放。 */
static void spi_pins_status_print(void)
{
    const board_pin_binding_t* cs;
    uint8_t i;

    (void)SEGGER_RTT_printf(0U, "spi pins: SCK=PA5 MISO=PA6 MOSI=PA7\r\n");
    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        cs = board_pinmap_ncs(i);
        (void)SEGGER_RTT_printf(0U, "  cs%u %s=%u\r\n", (unsigned)i,
                                cs->label,
                                (unsigned)pin_read(cs->port, cs->pin));
    }
}

/** @brief 解析片选参数；"a" 表示全部通道。 */
static uint8_t cs_arg_parse(char const* text, uint8_t* index, uint8_t* all)
{
    if ( bt_str_eq(text, "a") != 0U ) {
        *all   = 1U;
        *index = 0U;
        return 1U;
    }
    if ( (text[0] >= '0') && (text[0] <= '7') && (text[1] == '\0') ) {
        *all   = 0U;
        *index = (uint8_t)(text[0] - '0');
        return 1U;
    }
    return 0U;
}

/** @brief 执行两字节传输；传输完成且片选释放才判为 PASS。 */
static void spi_run(uint8_t channel)
{
    uint8_t tx[2] = {0x00U, 0x00U};
    uint8_t rx[2] = {0U, 0U};
    uint8_t ok;

    spi_teardown();
    ensure_ready();
    (void)SEGGER_RTT_printf(0U, "spi_test run ch%u\r\n",
                            (unsigned)channel);
    spi_cfg_print();
    bt_bytes_print("tx", tx, 2U);
    ok = spi_transfer(channel, tx, rx, 2U);
    if ( ok != 0U ) {
        bt_bytes_print("rx", rx, 2U);
    } else {
        (void)SEGGER_RTT_printf(0U, "spi timeout\r\n");
    }
    {
        const board_pin_binding_t* cs = board_pinmap_ncs(channel);

        (void)SEGGER_RTT_printf(
            0U, "cs_after=%u\r\n",
            (unsigned)pin_read(cs->port, cs->pin));
        if ( (ok != 0U) && (pin_read(cs->port, cs->pin) == 1U) ) {
            (void)SEGGER_RTT_printf(0U, "spi_test: PASS\r\n");
        } else {
            (void)SEGGER_RTT_printf(0U, "spi_test: FAIL\r\n");
        }
    }
    spi_teardown();
}

/*----------------------------------------------------------------------------*/
/* 子命令入口                                                                 */
/*----------------------------------------------------------------------------*/

void spi_test_help(void)
{
    (void)SEGGER_RTT_printf(0U, "spi_test: raw SPI1 bus layer\r\n");
    (void)SEGGER_RTT_printf(0U, "  help              this list\r\n");
    (void)SEGGER_RTT_printf(0U, "  back              leave and reset pins\r\n");
    (void)SEGGER_RTT_printf(0U, "  pins              print chip-select pin levels\r\n");
    (void)SEGGER_RTT_printf(0U, "  cfg               show SPI1 mode/div\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  cfg <mode> <div>  set mode 0-3, div 0-9\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "                    default mode 1 div 6\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  cs <ch|a> <0|1>   set chip select, a=all\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  xfer <ch> <hex>   SPI1 full-duplex, 1-16 bytes\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  run [ch]          2-byte transfer with setup/teardown\r\n");
}

void spi_test_exec(char* tok[], uint8_t argc)
{
    uint8_t index;
    uint8_t all;
    uint32_t level;
    uint8_t len;
    uint8_t i;
    uint32_t mode;
    uint32_t div;
    uint32_t channel;
    uint8_t tx[SPI_TEST_MAX_BYTES];
    uint8_t rx[SPI_TEST_MAX_BYTES];

    if ( bt_str_eq(tok[0], "pins") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        spi_pins_status_print();
        spi_cfg_print();
        return;
    }
    if ( bt_str_eq(tok[0], "cfg") != 0U ) {
        if ( argc == 1U ) {
            ensure_ready();
            spi_cfg_print();
            return;
        }
        if ( (argc != 3U) || (bt_u32_parse(tok[1], &mode) == 0U)
             || (bt_u32_parse(tok[2], &div) == 0U) || (mode > 3U)
             || (div > 9U) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        spi_cfg_apply((uint8_t)mode, (uint8_t)div);
        spi_cfg_print();
        return;
    }
    if ( bt_str_eq(tok[0], "cs") != 0U ) {
        if ( (argc != 3U) || (cs_arg_parse(tok[1], &index, &all) == 0U)
             || (bt_u32_parse(tok[2], &level) == 0U) || (level > 1U) ) {
            bt_error_print();
            return;
        }
        if ( (all == 0U) && (index >= BOARD_CHANNEL_COUNT) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        if ( all != 0U ) {
            const board_pin_binding_t* cs;

            for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
                cs_write(i, (uint8_t)level);
            }
            for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
                cs = board_pinmap_ncs(i);
                (void)SEGGER_RTT_printf(
                    0U, "cs%u %s=%u\r\n", (unsigned)i, cs->label,
                    (unsigned)pin_read(cs->port, cs->pin));
            }
            return;
        }
        {
            const board_pin_binding_t* cs = board_pinmap_ncs(index);

            cs_write(index, (uint8_t)level);
            (void)SEGGER_RTT_printf(
                0U, "cs%u %s=%u\r\n", (unsigned)index, cs->label,
                (unsigned)pin_read(cs->port, cs->pin));
        }
        return;
    }
    if ( bt_str_eq(tok[0], "xfer") != 0U ) {
        if ( (argc != 3U) || (bt_u32_parse(tok[1], &channel) == 0U)
             || (channel >= BOARD_CHANNEL_COUNT) ) {
            bt_error_print();
            return;
        }
        len = bt_hex_parse(tok[2], tx, SPI_TEST_MAX_BYTES);
        if ( len == 0U ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        bt_bytes_print("tx", tx, len);
        if ( spi_transfer((uint8_t)channel, tx, rx, len) == 0U ) {
            (void)SEGGER_RTT_printf(0U, "spi timeout\r\n");
            return;
        }
        bt_bytes_print("rx", rx, len);
        return;
    }
    if ( bt_str_eq(tok[0], "run") != 0U ) {
        if ( argc == 1U ) {
            channel = 0U;
        } else if ( (argc == 2U) && (bt_u32_parse(tok[1], &channel) != 0U) ) {
        } else {
            bt_error_print();
            return;
        }
        if ( channel >= BOARD_CHANNEL_COUNT ) {
            bt_error_print();
            return;
        }
        spi_run((uint8_t)channel);
        return;
    }
    bt_unknown_print(tok[0]);
}

void spi_test_leave(void)
{
    spi_teardown();
}
