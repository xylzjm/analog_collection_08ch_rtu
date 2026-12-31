/**
 * @file sig24131_test.c
 * @brief SIG24131 驱动层测试：配置写+回读校验、原始码读取与连续读稳定性。
 */

#include <stddef.h>

#include "SEGGER_RTT.h"

#include "wk_system.h"

#include "board.h"
#include "sig24131.h"
#include "sig24131_board.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 常量与会话状态                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 连续读稳定性判定阈值（24 位码值峰峰值上限）。 */
#define SIG_TEST_STABLE_SPAN_MAX 4096

/** @brief 测试配置的采样率；10 Hz 时每次转换间隔约 100 ms。 */
#define SIG_TEST_SAMPLE_WAIT_MS 100U

/** @brief 配置写入后等待两次转换落定的时间。 */
#define SIG_TEST_SETTLE_MS 250U

/** @brief CONF0/CONF1 的寄存器地址（5 位命令字段中的地址）。 */
#define SIG_TEST_REG_CONF0 0x01U
#define SIG_TEST_REG_CONF1 0x02U

/** @brief 寄存器读写命令字节与 24 位寄存器值上限。 */
#define SIG_TEST_CMD_WRITE_REG 0x20U
#define SIG_TEST_CMD_READ_REG  0x40U
#define SIG_TEST_REG_MAX       0xFFFFFFUL

/** @brief 原始寄存器帧最大 hex 字符数（含可选 0x 前缀之外的有效位）。 */
#define SIG_TEST_REG_HEX_DIGITS_MAX 8U

/** @brief SIG24131 测试会话已建立。 */
static uint8_t s_ready;

/*----------------------------------------------------------------------------*/
/* 状态、配置与会话辅助                                                       */
/*----------------------------------------------------------------------------*/

/** @brief 将 SIG24131 状态转为固定 RTT 文本，未知状态有统一兜底。 */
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

/** @brief 构造本用例固定的采样配置。 */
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

/** @brief 构造并复位全部器件；初始化错误仅报告，保留诊断入口。 */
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

/** @brief 仅结束本用例建立的 SPI 会话，不回写器件寄存器。 */
static void sig_teardown(void)
{
    if ( s_ready != 0U ) {
        bt_spi_teardown();
        s_ready = 0U;
    }
}

/** @brief 复用已建立会话；仅首次交互才执行 setup。 */
static void ensure_ready(void)
{
    if ( s_ready == 0U ) {
        sig_setup();
    }
}

/*----------------------------------------------------------------------------*/
/* 原始寄存器访问                                                             */
/*----------------------------------------------------------------------------*/

/**
 * @brief 解析纯 hex 或 0x 前缀的 24 位寄存器值。
 *
 * @return 最多 8 位且不超过 0xFFFFFF 返回 1，否则返回 0；允许前导零。
 */
static uint8_t sig_reg_hex_parse(char const* text, uint32_t* value)
{
    uint32_t result;
    uint32_t digit;
    uint8_t digits;
    char c;

    if ( (text[0] == '0') && ((text[1] == 'x') || (text[1] == 'X')) ) {
        text = &text[2];
    }
    if ( *text == '\0' ) {
        return 0U;
    }
    result = 0U;
    digits = 0U;
    while ( *text != '\0' ) {
        c = *text;
        if ( (c >= '0') && (c <= '9') ) {
            digit = (uint32_t)(c - '0');
        } else if ( (c >= 'a') && (c <= 'f') ) {
            digit = (uint32_t)((c - 'a') + 10);
        } else if ( (c >= 'A') && (c <= 'F') ) {
            digit = (uint32_t)((c - 'A') + 10);
        } else {
            return 0U;
        }
        if ( digits >= SIG_TEST_REG_HEX_DIGITS_MAX ) {
            return 0U;
        }
        if ( result > ((SIG_TEST_REG_MAX - digit) / 16U) ) {
            return 0U;
        }
        result = (result * 16U) + digit;
        ++digits;
        ++text;
    }
    *value = result;
    return 1U;
}

/**
 * @brief 通过器件端口发送一帧 4 字节寄存器访问。
 *
 * @note 库没有公开的寄存器级 API，故复用端口的片选与 SPI 回调。
 *       片选释放失败仅在传输成功时返回 ERR_IO，否则保留原错误。
 */
static sig24131_status_t sig_reg_transact(sig24131_t* dev,
                                          const uint8_t* tx,
                                          uint8_t* rx)
{
    sig24131_status_t status;

    if ( dev == NULL || dev->port.cs_assert == NULL
         || dev->port.cs_release == NULL || dev->port.spi_transfer == NULL ) {
        return SIG24131_ERR_ARG;
    }
    status = dev->port.cs_assert(dev->port.ctx);
    if ( status != SIG24131_OK ) {
        return status;
    }
    status = dev->port.spi_transfer(dev->port.ctx, tx, rx, 4U);
    if ( dev->port.cs_release(dev->port.ctx) != SIG24131_OK
         && status == SIG24131_OK ) {
        status = SIG24131_ERR_IO;
    }
    return status;
}

/**
 * @brief 不经配置结构原始写入 24 位寄存器。
 *
 * @note 调用方已校验位宽；后续重配置会覆盖原值，应写后用 cfg 回读。
 */
static sig24131_status_t sig_reg_write(sig24131_t* dev,
                                       uint8_t address,
                                       uint32_t value)
{
    uint8_t tx[4];
    uint8_t rx[4] = {0U};

    tx[0] = (uint8_t)(SIG_TEST_CMD_WRITE_REG | address);
    tx[1] = (uint8_t)(value >> 16);
    tx[2] = (uint8_t)(value >> 8);
    tx[3] = (uint8_t)value;
    return sig_reg_transact(dev, tx, rx);
}

/**
 * @brief 经 SPI 原始读取 24 位寄存器，不回显入参。
 *
 * @note 调用方保证结果指针有效；读取失败时不写入结果。
 */
static sig24131_status_t sig_reg_read(sig24131_t* dev,
                                      uint8_t address,
                                      uint32_t* value)
{
    uint8_t tx[4];
    uint8_t rx[4] = {0U};
    sig24131_status_t status;

    tx[0]  = (uint8_t)(SIG_TEST_CMD_READ_REG | address);
    tx[1]  = 0U;
    tx[2]  = 0U;
    tx[3]  = 0U;
    status = sig_reg_transact(dev, tx, rx);
    if ( status == SIG24131_OK ) {
        *value = ((uint32_t)rx[1] << 16) | ((uint32_t)rx[2] << 8)
                 | (uint32_t)rx[3];
    }
    return status;
}

/** @brief 依次读回 CONF0/CONF1，任一步失败则停止输出。 */
static void sig_raw_config_print(sig24131_t* dev, uint8_t channel)
{
    uint32_t conf0;
    uint32_t conf1;
    sig24131_status_t status;

    status = sig_reg_read(dev, SIG_TEST_REG_CONF0, &conf0);
    if ( status != SIG24131_OK ) {
        (void)SEGGER_RTT_printf(0U, "ch%u read cfg0: %s\r\n",
                                (unsigned)channel,
                                sig_status_name(status));
        return;
    }
    status = sig_reg_read(dev, SIG_TEST_REG_CONF1, &conf1);
    if ( status != SIG24131_OK ) {
        (void)SEGGER_RTT_printf(0U, "ch%u read cfg1: %s\r\n",
                                (unsigned)channel,
                                sig_status_name(status));
        return;
    }
    (void)SEGGER_RTT_printf(0U, "ch%u cfg0=0x%06X cfg1=0x%06X\r\n",
                            (unsigned)channel, (unsigned)conf0,
                            (unsigned)conf1);
}

/*----------------------------------------------------------------------------*/
/* 采样与用例流程                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 读取并打印当前配置字段，不回显请求的配置。 */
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
        "ch%u cfg gain=%u ref=%u inter_ref_en=%u mux_p=%u mux_n=%u rate=0x%02X\r\n",
        (unsigned)channel, (unsigned)config.gain,
        (unsigned)config.reference,
        (unsigned)config.internal_reference_enable,
        (unsigned)config.mux_p, (unsigned)config.mux_n,
        (unsigned)config.data_rate);
}

/**
 * @brief 连续采样并按 24 位码值峰峰值判稳，调用方保证 count 非零。
 *
 * @return 读失败或 span 超限返回 0，其余返回 1。
 */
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

/** @brief 执行写配置回读、落定等待与八点采样，最后结束会话。 */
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

/** @brief 解析 cfg0/cfg1 的 "[ch] <hex>" 参数（通道缺省为 0）。 */
static uint8_t sig_cfg_write_arg_parse(char* tok[],
                                       uint8_t argc,
                                       uint32_t* channel,
                                       uint32_t* value)
{
    if ( argc == 2U ) {
        *channel = 0U;
        return sig_reg_hex_parse(tok[1], value);
    }
    if ( argc == 3U ) {
        if ( bt_u32_parse(tok[1], channel) == 0U ) {
            return 0U;
        }
        if ( *channel >= BOARD_CHANNEL_COUNT ) {
            return 0U;
        }
        return sig_reg_hex_parse(tok[2], value);
    }
    return 0U;
}

/*----------------------------------------------------------------------------*/
/* 子命令入口                                                                 */
/*----------------------------------------------------------------------------*/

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
                            "  cfg0 [ch] <hex>   write raw CONF0 (24-bit hex)\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  cfg1 [ch] <hex>   write raw CONF1 (24-bit hex)\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  cfg [ch]          read raw CONF0/CONF1 (default ch 0)\r\n");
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
    int32_t code;
    uint32_t channel;
    uint32_t count;
    uint32_t value;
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
    if ( (bt_str_eq(tok[0], "cfg0") != 0U)
         || (bt_str_eq(tok[0], "cfg1") != 0U) ) {
        if ( sig_cfg_write_arg_parse(tok, argc, &channel, &value) == 0U ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        dev = sig24131_board_get_device((uint8_t)channel);
        if ( bt_str_eq(tok[0], "cfg0") != 0U ) {
            status = sig_reg_write(dev, SIG_TEST_REG_CONF0, value);
            (void)SEGGER_RTT_printf(0U, "ch%u cfg0 write: %s\r\n",
                                    (unsigned)channel,
                                    sig_status_name(status));
        } else {
            status = sig_reg_write(dev, SIG_TEST_REG_CONF1, value);
            (void)SEGGER_RTT_printf(0U, "ch%u cfg1 write: %s\r\n",
                                    (unsigned)channel,
                                    sig_status_name(status));
        }
        return;
    }
    if ( bt_str_eq(tok[0], "cfg") != 0U ) {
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
        ensure_ready();
        sig_raw_config_print(sig24131_board_get_device((uint8_t)channel),
                             (uint8_t)channel);
        return;
    }
    if ( bt_str_eq(tok[0], "read") != 0U ) {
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
