/**
 * @file sig24131_test.c
 * @brief SIG24131 驱动层测试：配置写+回读校验、原始码读取与连续读稳定性。
 */

#include "board.h"
#include "board_test.h"
#include "sig24131.h"
#include "sig24131_board.h"

#include "SEGGER_RTT.h"

#include "wk_system.h"

/** @brief 连续读稳定性判定阈值（24 位码值峰峰值上限）。 */
#define SIG_TEST_STABLE_SPAN_MAX 4096

/** @brief 测试配置的采样率；10 Hz 时每次转换间隔约 100 ms。 */
#define SIG_TEST_SAMPLE_WAIT_MS 100U

/** @brief 配置写入后等待两次转换落定的时间。 */
#define SIG_TEST_SETTLE_MS 250U

static uint8_t s_ready;

static char const* sig_status_name(sig24131_status_t status)
{
    switch ( status ) {
        case SIG24131_OK:         return "OK";
        case SIG24131_ERR_ARG:    return "ERR_ARG";
        case SIG24131_ERR_IO:     return "ERR_IO";
        case SIG24131_ERR_VERIFY: return "ERR_VERIFY";
    }
    return "ERR_UNKNOWN";
}

static void sig_test_config_fill(sig24131_config_t* config)
{
    sig24131_default_config(config);
    config->reference                 = SIG24131_REF_INTERNAL_2V5;
    config->internal_reference_enable = 1U;
    config->gain                      = SIG24131_GAIN_4;
    config->mux_p                     = SIG24131_MUX_AIN0;
    config->mux_n                     = SIG24131_MUX_AVSS;
    config->data_rate                 = SIG24131_RATE_10;
}

static void sig_setup(void)
{
    sig24131_status_t status;

    bt_spi_setup();
    status = sig24131_board_ctor_all();
    if ( status != SIG24131_OK ) {
        (void)SEGGER_RTT_printf(0U, "sig24131 ctor failed: %s\r\n",
                                sig_status_name(status));
    }
    status = sig24131_board_reset_all();
    if ( status != SIG24131_OK ) {
        (void)SEGGER_RTT_printf(0U, "sig24131 reset failed: %s\r\n",
                                sig_status_name(status));
    }
    s_ready = 1U;
}

static void sig_teardown(void)
{
    if ( s_ready != 0U ) {
        bt_spi_teardown();
        s_ready = 0U;
    }
}

static void ensure_ready(void)
{
    if ( s_ready == 0U ) {
        sig_setup();
    }
}

static void sig_config_print(sig24131_t* dev, uint8_t channel)
{
    sig24131_config_t config;
    sig24131_status_t status;

    status = sig24131_read_config(dev, &config);
    if ( status != SIG24131_OK ) {
        (void)SEGGER_RTT_printf(0U, "ch%u read_config: %s\r\n",
                                (unsigned)channel,
                                sig_status_name(status));
        return;
    }
    (void)SEGGER_RTT_printf(
        0U,
        "ch%u cfg gain=%u ref=%u iref=%u mux_p=%u mux_n=%u rate=0x%02X\r\n",
        (unsigned)channel, (unsigned)config.gain,
        (unsigned)config.reference,
        (unsigned)config.internal_reference_enable,
        (unsigned)config.mux_p, (unsigned)config.mux_n,
        (unsigned)config.data_rate);
}

static uint8_t sig_samples_print(sig24131_t* dev,
                                 uint8_t channel,
                                 uint8_t count)
{
    int32_t code;
    int32_t min_code;
    int32_t max_code;
    int32_t span;
    uint8_t i;
    uint8_t ok;

    min_code = 0;
    max_code = 0;
    ok       = 1U;
    for ( i = 0U; i < count; ++i ) {
        if ( i != 0U ) {
            wk_delay_ms(SIG_TEST_SAMPLE_WAIT_MS);
        }
        if ( sig24131_read_data(dev, &code) != SIG24131_OK ) {
            (void)SEGGER_RTT_printf(0U, "ch%u read_data failed at #%u\r\n",
                                    (unsigned)channel, (unsigned)(i + 1U));
            ok = 0U;
            break;
        }
        if ( i == 0U ) {
            min_code = code;
            max_code = code;
        } else {
            if ( code < min_code ) {
                min_code = code;
            }
            if ( code > max_code ) {
                max_code = code;
            }
        }
        (void)SEGGER_RTT_printf(0U, "ch%u #%u raw ", (unsigned)channel,
                                (unsigned)(i + 1U));
        bt_code_print(code);
        (void)SEGGER_RTT_printf(0U, "\r\n");
    }
    if ( ok == 0U ) {
        return 0U;
    }
    span = max_code - min_code;
    (void)SEGGER_RTT_printf(0U, "ch%u min=%d max=%d span=%d\r\n",
                            (unsigned)channel, (int)min_code, (int)max_code,
                            (int)span);
    if ( span <= SIG_TEST_STABLE_SPAN_MAX ) {
        (void)SEGGER_RTT_printf(0U, "ch%u stability: PASS\r\n",
                                (unsigned)channel);
        return 1U;
    }
    (void)SEGGER_RTT_printf(0U, "ch%u stability: FAIL (span > %d)\r\n",
                            (unsigned)channel, SIG_TEST_STABLE_SPAN_MAX);
    return 0U;
}

static void sig_run(uint8_t channel)
{
    sig24131_config_t config;
    sig24131_t* dev;
    sig24131_status_t status;
    uint8_t ok;

    sig_teardown();
    ensure_ready();
    dev = sig24131_board_get_device(channel);
    ok  = 1U;
    (void)SEGGER_RTT_printf(0U, "sig24131_test run ch%u\r\n",
                            (unsigned)channel);
    sig_test_config_fill(&config);
    status = sig24131_write_config(dev, &config);
    (void)SEGGER_RTT_printf(0U, "ch%u write_config: %s\r\n",
                            (unsigned)channel, sig_status_name(status));
    if ( status != SIG24131_OK ) {
        ok = 0U;
    } else {
        sig_config_print(dev, channel);
        wk_delay_ms(SIG_TEST_SETTLE_MS);
        if ( sig_samples_print(dev, channel, 8U) == 0U ) {
            ok = 0U;
        }
    }
    if ( ok != 0U ) {
        (void)SEGGER_RTT_printf(0U, "sig24131_test: PASS\r\n");
    } else {
        (void)SEGGER_RTT_printf(0U, "sig24131_test: FAIL\r\n");
    }
    sig_teardown();
}

void sig24131_test_help(void)
{
    (void)SEGGER_RTT_printf(0U,
                            "sig24131_test: SIG24131 driver layer\r\n");
    (void)SEGGER_RTT_printf(0U, "  help              this list\r\n");
    (void)SEGGER_RTT_printf(0U, "  back              leave and reset pins\r\n");
    (void)SEGGER_RTT_printf(0U, "  reset <ch>        reset device and wait 43 ms\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  write <ch>        write test config + readback verify\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  readcfg <ch>      read back config fields\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  read <ch>         read one raw conversion code\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  samples <ch> [n]  read n samples "
                            "(default 8, max 32), stability\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  run [ch]          full flow with setup/teardown\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  test cfg: gain4 int2.5V AIN0-AVSS 10Hz\r\n");
}

void sig24131_test_exec(char* tok[], uint8_t argc)
{
    uint32_t channel;
    uint32_t count;
    sig24131_t* dev;
    sig24131_config_t config;
    sig24131_status_t status;

    if ( bt_str_eq(tok[0], "reset") != 0U ) {
        if ( (argc != 2U) || (bt_u32_parse(tok[1], &channel) == 0U)
             || (channel >= BOARD_CHANNEL_COUNT) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        status = sig24131_board_reset((uint8_t)channel);
        wk_delay_ms(SIG24131_RESET_DELAY_MS);
        (void)SEGGER_RTT_printf(0U, "ch%u reset: %s\r\n",
                                (unsigned)channel,
                                sig_status_name(status));
        return;
    }
    if ( bt_str_eq(tok[0], "write") != 0U ) {
        if ( (argc != 2U) || (bt_u32_parse(tok[1], &channel) == 0U)
             || (channel >= BOARD_CHANNEL_COUNT) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        dev = sig24131_board_get_device((uint8_t)channel);
        sig_test_config_fill(&config);
        status = sig24131_write_config(dev, &config);
        (void)SEGGER_RTT_printf(0U, "ch%u write_config: %s\r\n",
                                (unsigned)channel,
                                sig_status_name(status));
        if ( status == SIG24131_OK ) {
            sig_config_print(dev, (uint8_t)channel);
        }
        return;
    }
    if ( bt_str_eq(tok[0], "readcfg") != 0U ) {
        if ( (argc != 2U) || (bt_u32_parse(tok[1], &channel) == 0U)
             || (channel >= BOARD_CHANNEL_COUNT) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        sig_config_print(sig24131_board_get_device((uint8_t)channel),
                         (uint8_t)channel);
        return;
    }
    if ( bt_str_eq(tok[0], "read") != 0U ) {
        int32_t code;

        if ( (argc != 2U) || (bt_u32_parse(tok[1], &channel) == 0U)
             || (channel >= BOARD_CHANNEL_COUNT) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        dev    = sig24131_board_get_device((uint8_t)channel);
        status = sig24131_read_data(dev, &code);
        if ( status == SIG24131_OK ) {
            (void)SEGGER_RTT_printf(0U, "ch%u raw ", (unsigned)channel);
            bt_code_print(code);
            (void)SEGGER_RTT_printf(0U, "\r\n");
        } else {
            (void)SEGGER_RTT_printf(0U, "ch%u read_data: %s\r\n",
                                    (unsigned)channel,
                                    sig_status_name(status));
        }
        return;
    }
    if ( bt_str_eq(tok[0], "samples") != 0U ) {
        if ( argc == 2U ) {
            count = 8U;
        } else if ( argc == 3U ) {
            if ( bt_u32_parse(tok[2], &count) == 0U ) {
                bt_error_print();
                return;
            }
        } else {
            bt_error_print();
            return;
        }
        if ( (bt_u32_parse(tok[1], &channel) == 0U)
             || (channel >= BOARD_CHANNEL_COUNT) || (count == 0U)
             || (count > 32U) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        dev = sig24131_board_get_device((uint8_t)channel);
        (void)sig_samples_print(dev, (uint8_t)channel, (uint8_t)count);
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
        sig_run((uint8_t)channel);
        return;
    }
    bt_unknown_print(tok[0]);
}

void sig24131_test_leave(void)
{
    sig_teardown();
}
