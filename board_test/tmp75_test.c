/**
 * @file tmp75_test.c
 * @brief TMP75 板上温度传感器测试：配置、读温与合理性检查。
 */

#include <stddef.h>

#include "SEGGER_RTT.h"

#include "wk_system.h"

#include "i2c_soft.h"
#include "tmp75.h"

#include "i2c_soft_board.h"
#include "tmp75_board.h"

#include "board_test.h"

/*----------------------------------------------------------------------------*/
/* 常量与会话状态                                                             */
/*----------------------------------------------------------------------------*/

/** @brief TMP75 合理温度下限（器件工作范围）。 */
#define TMP75_TEST_MIN_C -40.0f

/** @brief TMP75 合理温度上限（器件工作范围）。 */
#define TMP75_TEST_MAX_C 125.0f

/** @brief 连续读数之间的间隔，单位毫秒。 */
#define TMP75_TEST_SAMPLE_WAIT_MS 100U

/** @brief 连续读数允许的最大温漂，单位摄氏度。 */
#define TMP75_TEST_MAX_SPREAD_C 2.0f

/** @brief 温度测试会话已建立。 */
static uint8_t s_ready;
/** @brief 软件 I2C 初始化成功。 */
static uint8_t s_bus_ok;
/** @brief TMP75 驱动构造成功。 */
static uint8_t s_dev_ok;
/** @brief 地址探测结果；总线初始化失败时记 ERR_BUS，不执行探测。 */
static i2c_soft_status_t s_probe_status;

/*----------------------------------------------------------------------------*/
/* 状态与配置辅助                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 将 TMP75 状态转为固定 RTT 文本，未知状态有统一兜底。 */
static char const* tmp_status_name(tmp75_status_t status)
{
    switch ( status ) {
        case TMP75_OK:         return "OK";
        case TMP75_ERR_ARG:    return "ERR_ARG";
        case TMP75_ERR_IO:     return "ERR_IO";
        case TMP75_ERR_VERIFY: return "ERR_VERIFY";
        case TMP75_ERR_STATE:  return "ERR_STATE";
    }
    return "ERR_UNKNOWN";
}

/** @brief 将软件 I2C 状态转为固定 RTT 文本，未知状态有统一兜底。 */
static char const* i2c_status_name(i2c_soft_status_t status)
{
    switch ( status ) {
        case I2C_SOFT_OK:       return "OK";
        case I2C_SOFT_ERR_ARG:  return "ERR_ARG";
        case I2C_SOFT_ERR_NACK: return "ERR_NACK";
        case I2C_SOFT_ERR_BUS:  return "ERR_BUS";
    }
    return "ERR_UNKNOWN";
}

/** @brief 构造本用例固定的 12 位连续转换配置。 */
static void tmp75_config_fill(tmp75_config_t* config)
{
    tmp75_default_config(config);
    config->resolution      = TMP75_RESOLUTION_12_BIT;
    config->fault_queue     = TMP75_FAULT_1;
    config->thermostat_mode = TMP75_THERMOSTAT_COMPARATOR;
    config->alert_polarity  = TMP75_ALERT_ACTIVE_LOW;
    config->shutdown        = 0U;
}

/*----------------------------------------------------------------------------*/
/* 会话与初始化                                                               */
/*----------------------------------------------------------------------------*/

/** @brief 初始化总线并构造 TMP75，仅总线正常时探测地址。 */
static void tmp75_setup(void)
{
    bt_idle_all();
    s_bus_ok       = (i2c_soft_board_init() == I2C_SOFT_OK) ? 1U : 0U;
    s_dev_ok       = (tmp75_board_ctor() == TMP75_OK) ? 1U : 0U;
    s_probe_status = I2C_SOFT_ERR_BUS;
    if ( s_bus_ok != 0U ) {
        s_probe_status = i2c_soft_probe(i2c_soft_board_get(),
                                        TMP75_BOARD_ADDRESS);
    }
    s_ready = 1U;
}

/** @brief 尽力恢复默认配置，再释放引脚并结束会话。 */
static void tmp75_teardown(void)
{
    tmp75_config_t config;

    if ( s_ready != 0U ) {
        if ( (s_bus_ok != 0U) && (s_dev_ok != 0U) ) {
            tmp75_default_config(&config);
            (void)tmp75_write_config(tmp75_board_get_device(), &config);
        }
        bt_idle_all();
        s_ready = 0U;
    }
}

/** @brief 首次交互时建立温度测试会话。 */
static void ensure_ready(void)
{
    if ( s_ready == 0U ) {
        tmp75_setup();
    }
}

/** @brief 分别报告总线就绪与探测状态，不把初始化成功当作 ACK。 */
static void tmp75_ready_check_print(void)
{
    (void)SEGGER_RTT_printf(0U, "i2c bus=%s addr=0x%02X probe=%s\r\n",
                            (s_bus_ok != 0U) ? "OK" : "FAIL",
                            (unsigned)TMP75_BOARD_ADDRESS,
                            i2c_status_name(s_probe_status));
}

/** @brief 写入测试配置，并等待驱动给出的最坏转换时间。 */
static uint8_t tmp75_write_12bit(void)
{
    tmp75_config_t config;
    tmp75_status_t status;

    tmp75_config_fill(&config);
    status = tmp75_write_config(tmp75_board_get_device(), &config);
    (void)SEGGER_RTT_printf(0U, "write 12-bit config: %s\r\n",
                            tmp_status_name(status));
    if ( status != TMP75_OK ) {
        return 0U;
    }
    wk_delay_ms(tmp75_conversion_time_ms(TMP75_RESOLUTION_12_BIT));
    return 1U;
}

/*----------------------------------------------------------------------------*/
/* 读温与用例流程                                                             */
/*----------------------------------------------------------------------------*/

/**
 * @brief 连续读温并打印，调用方保证 count 非零。
 *
 * @return 全部读成功返回 1，否则返回 0 且不更新可选极值。
 */
static uint8_t tmp75_read_samples(uint8_t count,
                                  float* min_out,
                                  float* max_out)
{
    float celsius;
    float min_c;
    float max_c;
    tmp75_status_t status;
    uint8_t i;

    min_c = 0.0f;
    max_c = 0.0f;
    for ( i = 0U; i < count; ++i ) {
        if ( i != 0U ) {
            wk_delay_ms(TMP75_TEST_SAMPLE_WAIT_MS);
        }
        status = tmp75_read_temperature(tmp75_board_get_device(), &celsius);
        if ( status != TMP75_OK ) {
            (void)SEGGER_RTT_printf(0U, "read #%u: %s\r\n",
                                    (unsigned)(i + 1U),
                                    tmp_status_name(status));
            return 0U;
        }
        if ( i == 0U ) {
            min_c = celsius;
            max_c = celsius;
        } else {
            if ( celsius < min_c ) {
                min_c = celsius;
            }
            if ( celsius > max_c ) {
                max_c = celsius;
            }
        }
        (void)SEGGER_RTT_printf(0U, "t%u=", (unsigned)(i + 1U));
        bt_fixed3_print(celsius);
        (void)SEGGER_RTT_printf(0U, " C\r\n");
    }
    if ( min_out != NULL ) {
        *min_out = min_c;
    }
    if ( max_out != NULL ) {
        *max_out = max_c;
    }
    return 1U;
}

/** @brief 打印配置与可读取的高低温限值。 */
static void tmp75_config_print(void)
{
    tmp75_t* dev;
    tmp75_config_t config;
    tmp75_status_t status;
    float low;
    float high;

    dev    = tmp75_board_get_device();
    status = tmp75_read_config(dev, &config);
    if ( status != TMP75_OK ) {
        (void)SEGGER_RTT_printf(0U, "read config: %s\r\n",
                                tmp_status_name(status));
        return;
    }
    (void)SEGGER_RTT_printf(
        0U, "cfg res=%u fault=%u mode=%u pol=%u sd=%u\r\n",
        (unsigned)config.resolution, (unsigned)config.fault_queue,
        (unsigned)config.thermostat_mode,
        (unsigned)config.alert_polarity, (unsigned)config.shutdown);
    if ( tmp75_read_limit(dev, TMP75_LIMIT_LOW, &low) == TMP75_OK ) {
        (void)SEGGER_RTT_printf(0U, "t_low=");
        bt_fixed3_print(low);
        (void)SEGGER_RTT_printf(0U, " C\r\n");
    }
    if ( tmp75_read_limit(dev, TMP75_LIMIT_HIGH, &high) == TMP75_OK ) {
        (void)SEGGER_RTT_printf(0U, "t_high=");
        bt_fixed3_print(high);
        (void)SEGGER_RTT_printf(0U, " C\r\n");
    }
}

/** @brief 以三点读温做工作范围与温漂检查，随后结束会话。 */
static void tmp75_run(void)
{
    float min_c;
    float max_c;
    float spread;
    uint8_t ok;

    tmp75_teardown();
    ensure_ready();
    ok = 1U;
    (void)SEGGER_RTT_printf(0U, "tmp75_test run\r\n");
    tmp75_ready_check_print();
    if ( (s_bus_ok == 0U) || (s_dev_ok == 0U)
         || (s_probe_status != I2C_SOFT_OK) ) {
        ok = 0U;
    }
    if ( (ok != 0U) && (tmp75_write_12bit() == 0U) ) {
        ok = 0U;
    }
    if ( (ok != 0U)
         && (tmp75_read_samples(3U, &min_c, &max_c) == 0U) ) {
        ok = 0U;
    }
    if ( ok != 0U ) {
        spread = max_c - min_c;
        (void)SEGGER_RTT_printf(0U, "range %d..%d C: ", (int)TMP75_TEST_MIN_C,
                                (int)TMP75_TEST_MAX_C);
        if ( (min_c >= TMP75_TEST_MIN_C) && (max_c <= TMP75_TEST_MAX_C) ) {
            (void)SEGGER_RTT_printf(0U, "PASS\r\n");
        } else {
            (void)SEGGER_RTT_printf(0U, "FAIL\r\n");
            ok = 0U;
        }
        (void)SEGGER_RTT_printf(0U, "spread=");
        bt_fixed3_print(spread);
        (void)SEGGER_RTT_printf(0U, " C: ");
        if ( spread <= TMP75_TEST_MAX_SPREAD_C ) {
            (void)SEGGER_RTT_printf(0U, "PASS\r\n");
        } else {
            (void)SEGGER_RTT_printf(0U, "FAIL\r\n");
            ok = 0U;
        }
    }
    if ( ok != 0U ) {
        (void)SEGGER_RTT_printf(0U, "tmp75_test: PASS\r\n");
    } else {
        (void)SEGGER_RTT_printf(0U, "tmp75_test: FAIL\r\n");
    }
    tmp75_teardown();
}

/*----------------------------------------------------------------------------*/
/* 子命令入口                                                                 */
/*----------------------------------------------------------------------------*/

void tmp75_test_help(void)
{
    (void)SEGGER_RTT_printf(0U,
                            "tmp75_test: TMP75 at 0x48 on soft I2C\r\n");
    (void)SEGGER_RTT_printf(0U, "  help              this list\r\n");
    (void)SEGGER_RTT_printf(0U, "  back              leave and reset pins\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  read [n]          read n temperatures (default 3, max 10)\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  cfg               read config and alert limits\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  set12             write 12-bit config and wait\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  run               probe+12bit+3 reads+sanity check\r\n");
}

void tmp75_test_exec(char* tok[], uint8_t argc)
{
    uint32_t count;

    if ( bt_str_eq(tok[0], "read") != 0U ) {
        if ( argc == 1U ) {
            count = 3U;
        } else if ( (argc == 2U) && (bt_u32_parse(tok[1], &count) != 0U) ) {
        } else {
            bt_error_print();
            return;
        }
        if ( (count == 0U) || (count > 10U) ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        tmp75_ready_check_print();
        if ( (s_bus_ok == 0U) || (s_dev_ok == 0U) ) {
            return;
        }
        (void)tmp75_read_samples((uint8_t)count, NULL, NULL);
        return;
    }
    if ( bt_str_eq(tok[0], "cfg") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        tmp75_ready_check_print();
        if ( (s_bus_ok == 0U) || (s_dev_ok == 0U) ) {
            return;
        }
        tmp75_config_print();
        return;
    }
    if ( bt_str_eq(tok[0], "set12") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        ensure_ready();
        tmp75_ready_check_print();
        if ( (s_bus_ok == 0U) || (s_dev_ok == 0U) ) {
            return;
        }
        if ( tmp75_write_12bit() != 0U ) {
            (void)tmp75_read_samples(1U, NULL, NULL);
        }
        return;
    }
    if ( bt_str_eq(tok[0], "run") != 0U ) {
        if ( argc != 1U ) {
            bt_error_print();
            return;
        }
        tmp75_run();
        return;
    }
    bt_unknown_print(tok[0]);
}

void tmp75_test_leave(void)
{
    tmp75_teardown();
}
