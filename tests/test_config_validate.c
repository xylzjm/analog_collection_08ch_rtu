/**
 * @file test_config_validate.c
 * @brief 配置校验、归一化与从站地址基址范围的宿主测试。
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "channel_rules.h"
#include "float_util.h"
#include "reg_map.h"

/*----------------------------------------------------------------------------*/
/* 测试断言与辅助                                                             */
/*----------------------------------------------------------------------------*/

static int checks;
static int failures;

/** @brief 累计断言结果，失败时打印表达式与源码位置。 */
#define CHECK(cond)                                                \
    do {                                                           \
        ++checks;                                                  \
        if ( !(cond) ) {                                           \
            ++failures;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while ( 0 )

static ch_config_t make_cfg(uint8_t type,
                            uint8_t tc_type,
                            uint16_t rate_code,
                            float linear_min,
                            float linear_max,
                            float offset,
                            float gain)
{
    ch_config_t cfg = {0};

    cfg.type       = type;
    cfg.tc_type    = tc_type;
    cfg.rate_code  = rate_code;
    cfg.linear_min = linear_min;
    cfg.linear_max = linear_max;
    cfg.offset     = offset;
    cfg.gain       = gain;
    return cfg;
}

static ch_config_t make_tc_cfg(void)
{
    return make_cfg((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 2U,
                    1.25f, 2.5f, -0.5f, 1.5f);
}

/** @brief 校验 TC 配置的归一化及 offset/gain 保留契约。 */
static void check_valid_tc(uint8_t tc_type,
                           uint16_t rate_code)
{
    ch_config_t cfg    = make_cfg((uint8_t)CH_TYPE_TC, tc_type, rate_code,
                                  -3.25f, 17.5f, 0.75f, 1.25f);
    ch_config_t before = cfg;

    CHECK(channel_cfg_validate(&cfg));
    CHECK(cfg.type == (uint8_t)CH_TYPE_TC);
    CHECK(cfg.tc_type == tc_type);
    CHECK(cfg.rate_code == rate_code);
    CHECK(cfg.linear_min == 0.0f);
    CHECK(cfg.linear_max == 0.0f);
    CHECK(cfg.offset == before.offset);
    CHECK(cfg.gain == before.gain);
}

/** @brief 无效配置须返回 false 且保持输入逐字节不变。 */
static void check_invalid_unchanged(const ch_config_t* input)
{
    ch_config_t cfg    = *input;
    ch_config_t before = cfg;

    CHECK(!channel_cfg_validate(&cfg));
    CHECK(memcmp(&cfg, &before, sizeof(cfg)) == 0);
}

/*----------------------------------------------------------------------------*/
/* 配置校验与边界                                                             */
/*----------------------------------------------------------------------------*/

static void test_valid_tc(void)
{
    check_valid_tc((uint8_t)CH_TC_TYPE_B, 0U);
    check_valid_tc((uint8_t)CH_TC_TYPE_B, (uint16_t)CH_CONFIG_RATE_CODE_MAX);
    check_valid_tc((uint8_t)CH_TC_TYPE_T, 0U);
    check_valid_tc((uint8_t)CH_TC_TYPE_T, (uint16_t)CH_CONFIG_RATE_CODE_MAX);
}

static void test_non_tc_normalization(void)
{
    static const uint8_t tc_types[] = {
        (uint8_t)CH_TC_TYPE_B,
        (uint8_t)CH_TC_TYPE_T,
        0xA5U,
    };
    uint8_t type;
    size_t i;

    for ( type = (uint8_t)CH_TYPE_PT100; type <= (uint8_t)CH_TYPE_0_10V; ++type ) {
        for ( i = 0U; i < (sizeof(tc_types) / sizeof(tc_types[0])); ++i ) {
            ch_config_t cfg = make_cfg(type, tc_types[i], 5U,
                                       -2.5f, 12.5f, 1.5f, 0.75f);

            CHECK(channel_cfg_validate(&cfg));
            CHECK(cfg.type == type);
            CHECK(cfg.tc_type == CH_TC_TYPE_NONE);
            CHECK(cfg.rate_code == 5U);
            if ( (type == (uint8_t)CH_TYPE_4_20MA) || (type == (uint8_t)CH_TYPE_0_10V) ) {
                CHECK(cfg.linear_min == -2.5f);
                CHECK(cfg.linear_max == 12.5f);
            } else {
                CHECK(cfg.linear_min == 0.0f);
                CHECK(cfg.linear_max == 0.0f);
            }
            CHECK(cfg.offset == 1.5f);
            CHECK(cfg.gain == 0.75f);
        }
    }
}

static void test_invalid_configs(void)
{
    static const uint8_t bad_types[] = {
        (uint8_t)CH_TYPE_MAX,
        0xFFU,
    };
    static const uint8_t bad_tc_types[] = {
        (uint8_t)(CH_TC_TYPE_T + 1U),
        0xFFU,
    };
    ch_config_t cfg;
    size_t i;

    for ( i = 0U; i < (sizeof(bad_types) / sizeof(bad_types[0])); ++i ) {
        cfg      = make_tc_cfg();
        cfg.type = bad_types[i];
        check_invalid_unchanged(&cfg);
    }

    for ( i = 0U; i < (sizeof(bad_tc_types) / sizeof(bad_tc_types[0])); ++i ) {
        cfg         = make_tc_cfg();
        cfg.tc_type = bad_tc_types[i];
        check_invalid_unchanged(&cfg);
    }

    cfg           = make_tc_cfg();
    cfg.rate_code = (uint16_t)(CH_CONFIG_RATE_CODE_MAX + 1U);
    check_invalid_unchanged(&cfg);
}

static void test_nonfinite_floats(void)
{
    static const float values[] = {
        NAN,
        INFINITY,
        -INFINITY,
    };
    size_t i;

    for ( i = 0U; i < (sizeof(values) / sizeof(values[0])); ++i ) {
        ch_config_t cfg = make_tc_cfg();

        cfg.linear_min = values[i];
        check_invalid_unchanged(&cfg);

        cfg            = make_tc_cfg();
        cfg.linear_max = values[i];
        check_invalid_unchanged(&cfg);

        cfg        = make_tc_cfg();
        cfg.offset = values[i];
        check_invalid_unchanged(&cfg);

        cfg      = make_tc_cfg();
        cfg.gain = values[i];
        check_invalid_unchanged(&cfg);
    }
}

/*----------------------------------------------------------------------------*/
/* 从站地址范围                                                               */
/*----------------------------------------------------------------------------*/

static void test_addr_valid(void)
{
    CHECK(channel_cfg_addr_valid(1U));
    CHECK(channel_cfg_addr_valid(240U));
    CHECK(channel_cfg_addr_valid(REG_MAP_DEFAULT_DEV_ADDR));
    CHECK(!channel_cfg_addr_valid(0U));
    CHECK(!channel_cfg_addr_valid(241U));
    CHECK(!channel_cfg_addr_valid(65535U));
}

/*----------------------------------------------------------------------------*/
/* 测试入口                                                                   */
/*----------------------------------------------------------------------------*/

int main(void)
{
    test_valid_tc();
    test_non_tc_normalization();
    test_invalid_configs();
    test_nonfinite_floats();
    test_addr_valid();

    printf("test_config_validate: %d checks, %d failures\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}
