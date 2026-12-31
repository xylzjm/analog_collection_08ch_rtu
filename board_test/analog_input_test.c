/**
 * @file analog_input_test.c
 * @brief 模拟输入功能层测试：原始码与 TC/PT100 断线检测。
 *
 * 接线、输出字段、判定阈值与转换上下文约定见 board_test/README.md。
 */

#include "SEGGER_RTT.h"

#include "wk_gpio.h"
#include "wk_system.h"

#include "analog_input.h"
#include "analog_input_board.h"
#include "analog_input_convert.h"
#include "board_pinmap.h"
#include "sig24131_board.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 常量与会话状态                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 默认采样率 10 Hz 下两次读数的间隔，单位毫秒。 */
#define ANALOG_TEST_SAMPLE_WAIT_MS 100U

/** @brief 热端补偿默认冷端温度，单位摄氏度。 */
#define ANALOG_TEST_COLD_JUNCTION_C 25.0f

/** @brief 板级驱动会话已建立。 */
static uint8_t s_ready;
/** @brief 当前通道的类型配置已由 cfg 成功建立。 */
static uint8_t s_configured;
/** @brief 当前配置会话的通道，仅 s_configured 非零时有效。 */
static uint8_t s_channel;
/** @brief 当前配置会话的输入类型，仅 s_configured 非零时有效。 */
static analog_input_type_t s_type;

/*----------------------------------------------------------------------------*/
/* 类型与转换上下文辅助                                                       */
/*----------------------------------------------------------------------------*/

/** @brief 将模拟输入状态转换为 RTT 文本。 */
static char const* analog_status_name(analog_input_status_t status)
{
    switch ( status ) {
        case ANALOG_INPUT_OK:              return "OK";
        case ANALOG_INPUT_ERR_ARG:         return "ERR_ARG";
        case ANALOG_INPUT_ERR_STATE:       return "ERR_STATE";
        case ANALOG_INPUT_ERR_UNSUPPORTED: return "ERR_UNSUPPORTED";
        case ANALOG_INPUT_ERR_IO:          return "ERR_IO";
        case ANALOG_INPUT_ERR_CONVERSION:  return "ERR_CONVERSION";
        case ANALOG_INPUT_PENDING:         return "PENDING";
    }
    return "ERR_UNKNOWN";
}

static char const* wire_status_name(analog_input_wire_status_t status)
{
    switch ( status ) {
        case ANALOG_INPUT_WIRE_NORMAL:        return "NORMAL";
        case ANALOG_INPUT_WIRE_BROKEN:        return "BROKEN";
        case ANALOG_INPUT_WIRE_BROKEN_LEAD:   return "BROKEN_LEAD";
        case ANALOG_INPUT_WIRE_BROKEN_RETURN: return "BROKEN_RETURN";
        case ANALOG_INPUT_WIRE_BROKEN_LEAD_P: return "BROKEN_LEAD_P";
        case ANALOG_INPUT_WIRE_BROKEN_LEAD_N: return "BROKEN_LEAD_N";
    }
    return "UNKNOWN";
}

static char const* type_name(analog_input_type_t type)
{
    switch ( type ) {
        case ANALOG_INPUT_TYPE_THERMOCOUPLE: return "tc";
        case ANALOG_INPUT_TYPE_PT100:        return "pt100";
        case ANALOG_INPUT_TYPE_4_20MA:       return "4-20ma";
        case ANALOG_INPUT_TYPE_0_10V:        return "0-10v";
    }
    return "unknown";
}

static char const* type_unit(analog_input_type_t type)
{
    if ( type == ANALOG_INPUT_TYPE_4_20MA ) {
        return "mA";
    }
    if ( type == ANALOG_INPUT_TYPE_0_10V ) {
        return "V";
    }
    return "C";
}

static uint8_t type_parse(char const* text, analog_input_type_t* type)
{
    if ( bt_str_eq(text, "tc") != 0U ) {
        *type = ANALOG_INPUT_TYPE_THERMOCOUPLE;
        return 1U;
    }
    if ( bt_str_eq(text, "pt100") != 0U ) {
        *type = ANALOG_INPUT_TYPE_PT100;
        return 1U;
    }
    if ( (bt_str_eq(text, "ma") != 0U) || (bt_str_eq(text, "4-20ma") != 0U) ) {
        *type = ANALOG_INPUT_TYPE_4_20MA;
        return 1U;
    }
    if ( (bt_str_eq(text, "v") != 0U) || (bt_str_eq(text, "0-10v") != 0U) ) {
        *type = ANALOG_INPUT_TYPE_0_10V;
        return 1U;
    }
    return 0U;
}

/**
 * @brief 构造显示 value 的转换上下文，工厂 k/b 固定为恒等 1/0。
 *
 * @note 不叠加用户校准；linear_min/max 只设置线性工程量的显示量程。
 */
static void fill_context(analog_input_conversion_context_t* context,
                         analog_input_type_t type)
{
    context->cold_junction = ANALOG_TEST_COLD_JUNCTION_C;
    context->gain          = 1.0f;
    context->offset        = 0.0f;
    context->linear_min    = 0.0f;
    context->linear_max    = 10.0f;
    if ( type == ANALOG_INPUT_TYPE_4_20MA ) {
        context->linear_min = 4.0f;
        context->linear_max = 20.0f;
    } else if ( type == ANALOG_INPUT_TYPE_0_10V ) {
        context->linear_min = 0.0f;
        context->linear_max = 10.0f;
    }
}

/*----------------------------------------------------------------------------*/
/* 会话与前端开关                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 建立驱动会话并复位全部器件；ctor 错误仅报告，保留诊断入口。 */
static void analog_setup(void)
{
    sig24131_status_t sig_status;
    analog_input_status_t analog_status;

    bt_spi_setup();
    sig_status = sig24131_board_ctor_all();
    if ( sig_status != SIG24131_OK ) {
        (void)SEGGER_RTT_printf(0U, "sig24131 ctor failed (%d)\r\n",
                                (int)sig_status);
    }
    analog_status = analog_input_board_ctor_all();
    if ( analog_status != ANALOG_INPUT_OK ) {
        (void)SEGGER_RTT_printf(0U, "analog_input ctor failed (%d)\r\n",
                                (int)analog_status);
    }
    sig_status = sig24131_board_reset_all();
    if ( sig_status != SIG24131_OK ) {
        (void)SEGGER_RTT_printf(0U, "sig24131 reset failed (%d)\r\n",
                                (int)sig_status);
    }
    s_configured = 0U;
    s_ready      = 1U;
}

/** @brief 清理 MCU 侧外设并结束配置会话，不回写器件寄存器。 */
static void analog_teardown(void)
{
    if ( s_ready != 0U ) {
        bt_spi_teardown();
    }
    s_ready      = 0U;
    s_configured = 0U;
}

/** @brief 复用已建立会话；仅首次交互才执行 setup。 */
static void ensure_ready(void)
{
    if ( s_ready == 0U ) {
        analog_setup();
    }
}

/** @brief 独立回读 COM/CV，不从输入配置推导电平。 */
static uint8_t pin_read(gpio_type* port, uint16_t pin)
{
    return (gpio_input_data_bit_read(port, pin) != RESET) ? 1U : 0U;
}

/** @brief 手动覆盖 COM/CV 输出电平，非 0 表示拉高。 */
static void pin_write(gpio_type* port, uint16_t pin, uint8_t level)
{
    if ( level != 0U ) {
        gpio_bits_set(port, pin);
    } else {
        gpio_bits_reset(port, pin);
    }
}

/**
 * @brief 读取或设置 COM/CV 的实际电平。
 *
 * @note 不改变已建立的配置会话；未 setup 时先建立驱动，configured 仍为 0。
 */
static void analog_sw_exec(char* tok[], uint8_t argc)
{
    uint32_t channel;
    uint32_t com = 0U;
    uint32_t cv  = 0U;
    const board_pin_binding_t* com_pin;
    const board_pin_binding_t* cv_pin;

    if ( (argc != 2U) && (argc != 4U) ) {
        bt_error_print();
        return;
    }
    if ( (bt_u32_parse(tok[1], &channel) == 0U)
         || (channel >= BOARD_CHANNEL_COUNT) ) {
        bt_error_print();
        return;
    }
    if ( argc == 4U ) {
        if ( (bt_u32_parse(tok[2], &com) == 0U) || (com > 1U)
             || (bt_u32_parse(tok[3], &cv) == 0U) || (cv > 1U) ) {
            bt_error_print();
            return;
        }
    }

    ensure_ready();
    com_pin = board_pinmap_com((uint8_t)channel);
    cv_pin  = board_pinmap_cv((uint8_t)channel);
    if ( argc == 4U ) {
        pin_write(com_pin->port, com_pin->pin, (uint8_t)com);
        pin_write(cv_pin->port, cv_pin->pin, (uint8_t)cv);
    }
    (void)SEGGER_RTT_printf(0U, "ch%u sw: COM=%s(%u) CV=%s(%u)\r\n",
                            (unsigned)channel,
                            com_pin->label,
                            (unsigned)pin_read(com_pin->port, com_pin->pin),
                            cv_pin->label,
                            (unsigned)pin_read(cv_pin->port, cv_pin->pin));
    (void)SEGGER_RTT_printf(
        0U,
        "note: manual levels overridden by next cfg/run; back resets them\r\n");
}

/*----------------------------------------------------------------------------*/
/* 配置、测量与断线检测                                                       */
/*----------------------------------------------------------------------------*/

/**
 * @brief 配置测量模式；TC 固定 K 型，采样率 0 沿用板级默认值。
 *
 * @note 命令入口与全通道循环已验证 channel，板级对象必然存在。
 */
static analog_input_status_t analog_configure_channel(
    uint8_t channel,
    analog_input_type_t type,
    uint32_t* delay_ms)
{
    analog_input_config_t config;
    analog_input_t* object;

    object                     = analog_input_board_get(channel);
    config.type                = type;
    config.thermocouple_type   = (type == ANALOG_INPUT_TYPE_THERMOCOUPLE)
                                     ? ANALOG_INPUT_THERMOCOUPLE_TYPE_K
                                     : ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE;
    config.sample_rate_millihz = 0U;
    return analog_input_configure(object, &config, delay_ms);
}

/**
 * @brief 从原始码计算 PT100 电阻或 TC 热电势，供诊断显示。
 *
 * @note 未做 PT100 温度换算或 TC 冷端补偿。
 */
static float raw_sensor_value(analog_input_type_t type, int32_t code)
{
    float gain;

    if ( type == ANALOG_INPUT_TYPE_PT100 ) {
        gain = (float)(1UL << ANALOG_INPUT_BOARD_RTD_GAIN);
        return (float)code / FULL_SCALE_CODE
               * (2.0f * ANALOG_INPUT_BOARD_RTD_REFERENCE_OHMS) / gain;
    }
    gain = (float)(1UL << ANALOG_INPUT_BOARD_THERMOCOUPLE_GAIN);
    return analog_input_convert_adc_volts(code, gain) * 1000.0f;
}

/**
 * @brief 输出原始码、按需输出前端量与工程量，原始读失败返回 0。
 *
 * @note convert 失败仍输出原始码并返回 1，供台架诊断。
 */
static uint8_t report_measurement(uint8_t channel,
                                  analog_input_type_t type,
                                  char const* tag)
{
    analog_input_t* object;
    analog_input_conversion_context_t context;
    analog_input_status_t status;
    int32_t code;
    float value;

    object = analog_input_board_get(channel);
    status = analog_input_read_sample(object, &code);
    if ( status != ANALOG_INPUT_OK ) {
        (void)SEGGER_RTT_printf(0U, "ch%u %s: read_sample %s\r\n",
                                (unsigned)channel, tag,
                                analog_status_name(status));
        return 0U;
    }
    (void)SEGGER_RTT_printf(0U, "ch%u %s: raw ", (unsigned)channel, tag);
    bt_code_print(code);
    if ( type == ANALOG_INPUT_TYPE_PT100 ) {
        (void)SEGGER_RTT_printf(0U, " resistance=");
        bt_fixed3_print(raw_sensor_value(type, code));
        (void)SEGGER_RTT_printf(0U, " ohm");
    } else if ( type == ANALOG_INPUT_TYPE_THERMOCOUPLE ) {
        (void)SEGGER_RTT_printf(0U, " mv=");
        bt_fixed3_print(raw_sensor_value(type, code));
        (void)SEGGER_RTT_printf(0U, " mV");
    }
    fill_context(&context, type);
    status = analog_input_convert(object, code, &context, &value);
    if ( status == ANALOG_INPUT_OK ) {
        (void)SEGGER_RTT_printf(0U, " value=");
        bt_fixed3_print(value);
        (void)SEGGER_RTT_printf(0U, " %s\r\n", type_unit(type));
    } else {
        (void)SEGGER_RTT_printf(0U, " convert=%s\r\n",
                                analog_status_name(status));
    }
    return 1U;
}

/**
 * @brief 执行测量、断线检测与恢复对比；线性类型仅提示不支持。
 *
 * @note PT100 遵循 PENDING/wait_ms 契约，enable/disable 失败立即返回 0。
 */
static uint8_t report_break_compare(uint8_t channel, analog_input_type_t type)
{
    analog_input_t* object;
    analog_input_wire_status_t wire;
    analog_input_status_t status;
    int32_t code;
    uint32_t delay_ms;
    uint32_t wait_ms;
    uint8_t ok;

    if ( (type != ANALOG_INPUT_TYPE_THERMOCOUPLE)
         && (type != ANALOG_INPUT_TYPE_PT100) ) {
        (void)SEGGER_RTT_printf(
            0U, "ch%u break detection: unsupported for %s\r\n",
            (unsigned)channel, type_name(type));
        return 1U;
    }
    object = analog_input_board_get(channel);
    ok     = 1U;

    if ( report_measurement(channel, type, "measure") == 0U ) {
        ok = 0U;
    }
    status = analog_input_enable_break_detection(object, &delay_ms);
    if ( status != ANALOG_INPUT_OK ) {
        (void)SEGGER_RTT_printf(0U, "ch%u enable_break: %s\r\n",
                                (unsigned)channel,
                                analog_status_name(status));
        return 0U;
    }
    wk_delay_ms(delay_ms);
    for ( ;; ) {
        status = analog_input_read_sample(object, &code);
        if ( status != ANALOG_INPUT_OK ) {
            (void)SEGGER_RTT_printf(0U, "ch%u break: read_sample %s\r\n",
                                    (unsigned)channel,
                                    analog_status_name(status));
            ok = 0U;
            break;
        }
        (void)SEGGER_RTT_printf(0U, "ch%u break: raw ", (unsigned)channel);
        bt_code_print(code);
        status = analog_input_check_wire_break(object, &wire, &wait_ms);
        if ( status == ANALOG_INPUT_PENDING ) {
            (void)SEGGER_RTT_printf(0U, " pending wait=%u ms\r\n",
                                    (unsigned)wait_ms);
            wk_delay_ms(wait_ms);
            continue;
        }
        if ( status == ANALOG_INPUT_OK ) {
            (void)SEGGER_RTT_printf(0U, " wire=%s\r\n",
                                    wire_status_name(wire));
        } else {
            (void)SEGGER_RTT_printf(0U, " wire_check=%s\r\n",
                                    analog_status_name(status));
            ok = 0U;
        }
        break;
    }
    status = analog_input_disable_break_detection(object, &delay_ms);
    if ( status != ANALOG_INPUT_OK ) {
        (void)SEGGER_RTT_printf(0U, "ch%u disable_break: %s\r\n",
                                (unsigned)channel,
                                analog_status_name(status));
        return 0U;
    }
    wk_delay_ms(delay_ms);
    if ( report_measurement(channel, type, "restore") == 0U ) {
        ok = 0U;
    }
    return ok;
}

/**
 * @brief 对单通道或全通道执行自包含配置与读取，最后结束会话。
 *
 * @note 转换错误不判 FAIL；配置、原始读取或断线操作失败会判 FAIL。
 */
static void analog_run(analog_input_type_t type,
                       uint8_t channel,
                       uint8_t all_channels)
{
    uint8_t first;
    uint8_t last;
    uint8_t ch;
    uint8_t ok;
    uint8_t one_ok;
    uint32_t delay_ms;
    analog_input_status_t status;

    analog_teardown();
    analog_setup();
    ok    = 1U;
    first = channel;
    last  = channel;
    if ( all_channels != 0U ) {
        first = 0U;
        last  = (uint8_t)(BOARD_CHANNEL_COUNT - 1U);
    }
    (void)SEGGER_RTT_printf(0U, "analog_input_function_test run type=%s\r\n",
                            type_name(type));
    for ( ch = first; ch <= last; ++ch ) {
        status = analog_configure_channel(ch, type, &delay_ms);
        if ( status != ANALOG_INPUT_OK ) {
            (void)SEGGER_RTT_printf(0U, "ch%u configure: %s\r\n",
                                    (unsigned)ch,
                                    analog_status_name(status));
            ok = 0U;
            if ( all_channels == 0U ) {
                break;
            }
            continue;
        }
        wk_delay_ms(delay_ms);
        if ( (type == ANALOG_INPUT_TYPE_THERMOCOUPLE)
             || (type == ANALOG_INPUT_TYPE_PT100) ) {
            one_ok = report_break_compare(ch, type);
        } else {
            one_ok = report_measurement(ch, type, "measure");
        }
        if ( one_ok == 0U ) {
            ok = 0U;
        }
    }
    if ( ok != 0U ) {
        (void)SEGGER_RTT_printf(0U, "analog_input_function_test: PASS\r\n");
    } else {
        (void)SEGGER_RTT_printf(0U, "analog_input_function_test: FAIL\r\n");
    }
    analog_teardown();
}

/** @brief 复位并配置通道；成功后保存会话，再等待落定读取一次。 */
static void analog_cfg(uint8_t channel, analog_input_type_t type)
{
    uint32_t delay_ms;
    analog_input_status_t status;
    sig24131_status_t sig_status;

    ensure_ready();
    sig_status = sig24131_board_reset(channel);
    if ( sig_status != SIG24131_OK ) {
        (void)SEGGER_RTT_printf(0U, "ch%u reset: %d\r\n",
                                (unsigned)channel, (int)sig_status);
    }
    wk_delay_ms(SIG24131_RESET_DELAY_MS);
    status = analog_configure_channel(channel, type, &delay_ms);
    if ( status != ANALOG_INPUT_OK ) {
        (void)SEGGER_RTT_printf(0U, "ch%u configure: %s\r\n",
                                (unsigned)channel,
                                analog_status_name(status));
        s_configured = 0U;
        return;
    }
    s_configured = 1U;
    s_channel    = channel;
    s_type       = type;
    (void)SEGGER_RTT_printf(
        0U, "ch%u configured type=%s delay=%u ms\r\n", (unsigned)channel,
        type_name(type), (unsigned)delay_ms);
    wk_delay_ms(delay_ms);
    (void)report_measurement(channel, type, "measure");
}

/*----------------------------------------------------------------------------*/
/* 子命令入口                                                                 */
/*----------------------------------------------------------------------------*/

void analog_input_test_help(void)
{
    (void)SEGGER_RTT_printf(0U,
                            "analog_input_function_test: analog function layer\r\n");
    (void)SEGGER_RTT_printf(0U, "  help                    this list\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  back                    leave and reset pins\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  cfg <type> <ch>         configure + one measurement\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  read [n]                read n samples (default 1)\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  burnout                 TC/PT100 burnout on/off compare\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  run <type> <ch|all>     full flow with setup/teardown\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  status                  print active config state\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  sw <ch> [com cv]        read/set COM/CV front-end pins\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  types: tc pt100 ma (4-20ma) v (0-10v)\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  channels 0-%u; TC uses type K; cold junction 25 C\r\n",
                            (unsigned)(BOARD_CHANNEL_COUNT - 1U));
    (void)SEGGER_RTT_printf(0U,
                            "  linear convert prints mA (4-20) or V (0-10)\r\n");
}

void analog_input_test_exec(char* tok[], uint8_t argc)
{
    uint32_t channel;
    uint32_t count;
    uint32_t i;
    analog_input_type_t type;

    if ( bt_str_eq(tok[0], "cfg") != 0U ) {
        if ( (argc != 3U) || (type_parse(tok[1], &type) == 0U)
             || (bt_u32_parse(tok[2], &channel) == 0U)
             || (channel >= BOARD_CHANNEL_COUNT) ) {
            bt_error_print();
            return;
        }
        analog_cfg((uint8_t)channel, type);
        return;
    }
    if ( bt_str_eq(tok[0], "read") != 0U ) {
        if ( argc == 1U ) {
            count = 1U;
        } else if ( (argc == 2U) && (bt_u32_parse(tok[1], &count) != 0U) ) {
        } else {
            bt_error_print();
            return;
        }
        if ( (count == 0U) || (count > 50U) ) {
            bt_error_print();
            return;
        }
        if ( s_configured == 0U ) {
            (void)SEGGER_RTT_printf(
                0U, "no active config, run cfg <type> <ch> first\r\n");
            return;
        }
        ensure_ready();
        for ( i = 0U; i < count; ++i ) {
            if ( i != 0U ) {
                wk_delay_ms(ANALOG_TEST_SAMPLE_WAIT_MS);
            }
            (void)report_measurement(s_channel, s_type, "measure");
        }
        return;
    }
    if ( bt_str_eq(tok[0], "burnout") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        if ( s_configured == 0U ) {
            (void)SEGGER_RTT_printf(
                0U, "no active config, run cfg <type> <ch> first\r\n");
            return;
        }
        ensure_ready();
        (void)report_break_compare(s_channel, s_type);
        return;
    }
    if ( bt_str_eq(tok[0], "run") != 0U ) {
        uint8_t all_channels;
        uint8_t target;

        if ( (argc != 3U) || (type_parse(tok[1], &type) == 0U) ) {
            bt_error_print();
            return;
        }
        if ( bt_str_eq(tok[2], "all") != 0U ) {
            all_channels = 1U;
            target       = 0U;
        } else if ( (bt_u32_parse(tok[2], &channel) != 0U)
                    && (channel < BOARD_CHANNEL_COUNT) ) {
            all_channels = 0U;
            target       = (uint8_t)channel;
        } else {
            bt_error_print();
            return;
        }
        analog_run(type, target, all_channels);
        return;
    }
    if ( bt_str_eq(tok[0], "status") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        if ( s_configured == 0U ) {
            (void)SEGGER_RTT_printf(0U, "configured=0\r\n");
        } else {
            (void)SEGGER_RTT_printf(0U,
                                    "configured=1 ch=%u type=%s\r\n",
                                    (unsigned)s_channel, type_name(s_type));
        }
        return;
    }
    if ( bt_str_eq(tok[0], "sw") != 0U ) {
        analog_sw_exec(tok, argc);
        return;
    }
    bt_unknown_print(tok[0]);
}

void analog_input_test_leave(void)
{
    analog_teardown();
}
