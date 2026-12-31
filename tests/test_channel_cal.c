/**
 * @file test_channel_cal.c
 * @brief 出厂校准系数限幅、ch_cal_t 布局与事件尺寸的宿主测试。
 */

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>

#include "channel_rules.h"
#include "float_util.h"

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

/** @brief 使用规范静默 NaN，避免依赖 NAN 宏的位型。 */
static float nan_value(void)
{
    return float_quiet_nan();
}

/*----------------------------------------------------------------------------*/
/* 恒等与系数限幅                                                             */
/*----------------------------------------------------------------------------*/

static void test_identity_and_limits(void)
{
    ch_cal_t cal;
    uint8_t slot;

    CHECK(sizeof(ch_cal_t) == 32U);
    CHECK(sizeof(ch_config_t) == 20U);
    CHECK(offsetof(ch_cal_t, k) == 0U);
    CHECK(offsetof(ch_cal_t, b) == 16U);

    channel_cal_identity(&cal);
    CHECK(channel_cal_validate(&cal));
    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        CHECK(cal.k[slot] == 1.0f);
        CHECK(cal.b[slot] == 0.0f);
    }
    CHECK(float_is_finite(0.0f));
    CHECK(float_is_finite(FLT_MAX));
    CHECK(!float_is_finite(nan_value()));
    CHECK(!float_is_finite(INFINITY));
    CHECK(!float_is_finite(-INFINITY));

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        channel_cal_identity(&cal);
        cal.k[slot] = CH_CAL_K_MIN;
        CHECK(channel_cal_validate(&cal));
        cal.k[slot] = CH_CAL_K_MAX;
        CHECK(channel_cal_validate(&cal));
        cal.k[slot] = CH_CAL_K_MIN - 0.0001f;
        CHECK(!channel_cal_validate(&cal));
        cal.k[slot] = CH_CAL_K_MAX + 0.0001f;
        CHECK(!channel_cal_validate(&cal));
        cal.k[slot] = nan_value();
        CHECK(!channel_cal_validate(&cal));
        cal.k[slot] = INFINITY;
        CHECK(!channel_cal_validate(&cal));
    }
}

static void test_offset_limits(void)
{
    static const float limits[CH_CAL_SLOT_COUNT] = {
        CH_CAL_TC_B_LIMIT_MV,
        CH_CAL_PT100_B_LIMIT_OHM,
        CH_CAL_CURRENT_B_LIMIT_MA,
        CH_CAL_VOLTAGE_B_LIMIT_V,
    };
    ch_cal_t cal;
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        channel_cal_identity(&cal);
        cal.b[slot] = limits[slot];
        CHECK(channel_cal_validate(&cal));
        cal.b[slot] = -limits[slot];
        CHECK(channel_cal_validate(&cal));
        cal.b[slot] = limits[slot] + 0.0001f;
        CHECK(!channel_cal_validate(&cal));
        cal.b[slot] = -limits[slot] - 0.0001f;
        CHECK(!channel_cal_validate(&cal));
        cal.b[slot] = nan_value();
        CHECK(!channel_cal_validate(&cal));
        cal.b[slot] = -INFINITY;
        CHECK(!channel_cal_validate(&cal));
    }
}

/*----------------------------------------------------------------------------*/
/* 事件与池块尺寸                                                             */
/*----------------------------------------------------------------------------*/

static void test_event_sizes(void)
{
    CHECK(sizeof(QEvt) == 8U);
    CHECK(sizeof(measure_evt_t) == 24U);
    CHECK(sizeof(config_set_evt_t) == 64U);
    CHECK(sizeof(QF_MPOOL_EL(measure_evt_t)) == 24U);
    CHECK(sizeof(QF_MPOOL_EL(config_set_evt_t)) == 64U);
    CHECK(sizeof(cfg_applied_evt_t) <= sizeof(measure_evt_t));
    CHECK(sizeof(cjc_evt_t) <= sizeof(measure_evt_t));
}

/*----------------------------------------------------------------------------*/
/* 测试入口                                                                   */
/*----------------------------------------------------------------------------*/

int main(void)
{
    test_identity_and_limits();
    test_offset_limits();
    test_event_sizes();

    printf("test_channel_cal: %d checks, %d failures\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}
