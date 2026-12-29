/**
 * @file test_analog_input_convert.c
 * @brief 板级纯转换合成路径的宿主测试。
 *
 * 每个期望值都由电气常数（2.5 V 基准、有符号 24 位码、5:1 衰减、200 ohm 分流、
 * 1650 ohm 比例基准）和公布的 NIST 值手工推导而来，因此合成公式中的接线错误
 * ——这类缺陷在目标板上看起来像校准问题——会在这里失败。
 */

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "analog_input_convert.h"

static int checks;
static int failures;

#define CHECK(cond)                                                \
    do {                                                           \
        ++checks;                                                  \
        if ( !(cond) ) {                                           \
            ++failures;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while ( 0 )

/*----------------------------------------------------------------------------*/
/* PT100 参考：0 C 以上温度的双精度 CVD 反解                                  */
/*----------------------------------------------------------------------------*/

static double cvd_temperature(double resistance_ohm)
{
    const double r0 = 100.0;
    const double a  = 3.9083e-3;
    const double b  = -5.775e-7;
    double ratio    = resistance_ohm / r0;

    return (-a + sqrt((a * a) - (4.0 * b * (1.0 - ratio)))) / (2.0 * b);
}

/*----------------------------------------------------------------------------*/
/* ADC 电压                                                                   */
/*----------------------------------------------------------------------------*/

static void test_adc_volts(void)
{
    /* 单位增益下的满量程就是 2.5 V 内部基准。 */
    CHECK(fabsf(analog_input_convert_adc_volts(8388608, 1.0f) - 2.5f)
          <= 0.00001f);
    CHECK(fabsf(analog_input_convert_adc_volts(4194304, 2.0f) - 0.625f)
          <= 0.00001f);
    CHECK(fabsf(analog_input_convert_adc_volts(-8388608, 1.0f) + 2.5f)
          <= 0.00001f);
}

/*----------------------------------------------------------------------------*/
/* 线性输入：4-20 mA 与 0-10 V                                                */
/*----------------------------------------------------------------------------*/

static void test_current_input(void)
{
    analog_input_conversion_context_t ctx;
    float value;

    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.cold_junction = 0.0f;
    ctx.gain          = 1.0f;
    ctx.offset        = 0.0f;

    /* 12 mA 流过 200 ohm 分流电阻：code = 12 / 62.5 * 2^24 / 2。 */
    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_4_20MA, 3221225,
                                      &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 50.0f) <= 0.01f);

    /* 低于 4 mA 时有意向负方向外推：超量程保持可见。 */
    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_4_20MA, 0,
                                      &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - (-25.0f)) <= 0.01f);

    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_4_20MA, 0, NULL,
                                      &value)
          == ANALOG_INPUT_ERR_ARG);
}

static void test_voltage_input(void)
{
    analog_input_conversion_context_t ctx;
    float value;

    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.cold_junction = 0.0f;
    ctx.gain          = 1.0f;
    ctx.offset        = 0.0f;

    /* 端子处 5 V：code = 5 / 12.5 * 2^24。 */
    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_0_10V, 3355443,
                                      &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 50.0f) <= 0.01f);

    ctx.linear_min = -100.0f;
    ctx.linear_max = 100.0f;
    /* 8 V 映射到量程的 80 % 点。 */
    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_0_10V, 5368709,
                                      &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 60.0f) <= 0.01f);
}

/*----------------------------------------------------------------------------*/
/* PT100：比例电阻转摄氏度                                                    */
/*----------------------------------------------------------------------------*/

static void test_pt100_input(void)
{
    float value;

    /* 半量程：R = 0.5 * (2 * 1650 ohm / gain 8) = 206.25 ohm。 */
    CHECK(analog_input_convert_pt100(4194304, &value) == ANALOG_INPUT_OK);
    CHECK(fabsf(value - (float)cvd_temperature(206.25)) <= 0.05f);

    /* 零码值：非正电阻被拒绝，而不是外推。 */
    CHECK(analog_input_convert_pt100(0, &value) == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100(-9000000, &value)
          == ANALOG_INPUT_ERR_CONVERSION);

    /* 满量程读到 412.5 ohm（约 926 C），超出 600 C 的板级上限。 */
    CHECK(analog_input_convert_pt100(8388608, &value)
          == ANALOG_INPUT_ERR_CONVERSION);

    CHECK(analog_input_convert_pt100(4194304, NULL)
          == ANALOG_INPUT_ERR_ARG);
}

/*----------------------------------------------------------------------------*/
/* 热电偶：冷端合成                                                           */
/*----------------------------------------------------------------------------*/

static void test_thermocouple_input(void)
{
    analog_input_conversion_context_t ctx;
    float value;

    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 0.0f;
    ctx.gain          = 1.0f;
    ctx.offset        = 0.0f;

    /*
     * 200 C 的 K 型热电偶结点、25 C 冷端测得的电动势为
     * E(200) - E(25) = 8.138 - 1.000 = 7.138 mV；码值由 2.5 V 经增益 32
     * 映射到有符号 24 位量程得出。
     */
    CHECK(analog_input_convert_thermocouple(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 766324, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 200.0f) <= 0.1f);

    CHECK(analog_input_convert_thermocouple(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 766324, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
}

/*----------------------------------------------------------------------------*/
/* 派发与校准                                                                 */
/*----------------------------------------------------------------------------*/

static void test_sample_dispatch(void)
{
    analog_input_conversion_context_t ctx;
    float value;

    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.gain          = 1.0f;
    ctx.offset        = 0.0f;

    /* 每种类型都经由唯一的派发入口到达自己的公式。 */
    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              3221225, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 50.0f) <= 0.01f);

    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_0_10V, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              3355443, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 50.0f) <= 0.01f);

    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_THERMOCOUPLE, ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
              766324, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 200.0f) <= 0.1f);

    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_PT100, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              4194304, &ctx, &value)
          == ANALOG_INPUT_OK);

    /* 校准在公式之后只施加一次。 */
    ctx.gain   = 2.0f;
    ctx.offset = 0.5f;
    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              3221225, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 100.5f) <= 0.02f);

    /* 非法参数在同一入口被拒绝。 */
    CHECK(analog_input_convert_sample(
              (analog_input_type_t)99, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, &ctx, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
}

/*----------------------------------------------------------------------------*/
/* 未校准前端物理量 M                                                         */
/*----------------------------------------------------------------------------*/

static void test_frontend_quantities(void)
{
    float frontend;

    /* 半正量程码 2^22，各单位直接由 2.5 V、5:1、200 ohm 与 1650 ohm 推导。 */
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                        4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 39.0625f) <= 0.00001f); /* 2500 mV / 32 的半量程。 */
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_PT100, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 206.25f) <= 0.00001f);
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_4_20MA, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 15.625f) <= 0.00001f);
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_0_10V, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 6.25f) <= 0.00001f);

    /* M 不带冷端补偿，也保留负电压/负电动势的符号。 */
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                        -4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend + 39.0625f) <= 0.00001f);
    CHECK(analog_input_convert_frontend((analog_input_type_t)99, 0, &frontend)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_PT100, 0, NULL)
          == ANALOG_INPUT_ERR_ARG);
}

/*----------------------------------------------------------------------------*/
/* 工厂 k/b 与既有恒等转换一致                                                  */
/*----------------------------------------------------------------------------*/

static void test_factory_identity(void)
{
    analog_input_conversion_context_t ctx;
    float frontend;
    float original;
    float value;

    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.gain          = 2.0f;
    ctx.offset        = 0.5f;

    CHECK(analog_input_convert_sample(ANALOG_INPUT_TYPE_4_20MA,
                                      ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                      4194304, &ctx, &original)
          == ANALOG_INPUT_OK);
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_4_20MA,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              4194304, &ctx, 1.0f, 0.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - original) <= 0.0001f);
    CHECK(fabsf(frontend - 15.625f) <= 0.00001f);

    CHECK(analog_input_convert_sample(ANALOG_INPUT_TYPE_0_10V,
                                      ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                      4194304, &ctx, &original)
          == ANALOG_INPUT_OK);
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_0_10V,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              4194304, &ctx, 1.0f, 0.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - original) <= 0.0001f);
    CHECK(fabsf(frontend - 6.25f) <= 0.00001f);

    CHECK(analog_input_convert_sample(ANALOG_INPUT_TYPE_PT100,
                                      ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                      4194304, &ctx, &original)
          == ANALOG_INPUT_OK);
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_PT100,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              4194304, &ctx, 1.0f, 0.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - original) <= 0.0001f);
    CHECK(fabsf(frontend - 206.25f) <= 0.00001f);

    CHECK(analog_input_convert_sample(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                      ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
                                      766324, &ctx, &original)
          == ANALOG_INPUT_OK);
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
                                              766324, &ctx, 1.0f, 0.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - original) <= 0.0001f);
    CHECK(fabsf(frontend - 7.138f) <= 0.002f);
}

/*----------------------------------------------------------------------------*/
/* 线性类型工厂校正与用户 gain/offset                                          */
/*----------------------------------------------------------------------------*/

static void test_factory_linear_calibration(void)
{
    analog_input_conversion_context_t ctx;
    float frontend;
    float value;

    ctx.cold_junction = 0.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.gain          = 2.0f;
    ctx.offset        = 0.5f;

    /* M=15.625 mA，k=0.8、b=-0.5 后恰为 12 mA，工程量 50。 */
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_4_20MA,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              4194304, &ctx, 0.8f, -0.5f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 15.625f) <= 0.00001f);
    CHECK(fabsf(value - 100.5f) <= 0.02f); /* 50 * 用户 gain 2 + offset 0.5。 */

    /* 校正后 1 mA 仍按既有规则向 4 mA 以下外推。 */
    ctx.gain   = 1.0f;
    ctx.offset = 0.0f;
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_4_20MA,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              0, &ctx, 1.0f, 1.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 0.0f) <= 0.00001f);
    CHECK(fabsf(value + 18.75f) <= 0.0001f);

    /* M=6.25 V，k=1.2、b=-2.5 后恰为 5 V，工程量 50。 */
    ctx.gain   = -2.0f;
    ctx.offset = 3.0f;
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_0_10V,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              4194304, &ctx, 1.2f, -2.5f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 6.25f) <= 0.00001f);
    CHECK(fabsf(value + 97.0f) <= 0.02f); /* 50 * (-2) + 3。 */

    /* 校正后 -1 V 与 12.5 V 均不裁剪。 */
    ctx.gain   = 1.0f;
    ctx.offset = 0.0f;
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_0_10V,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              0, &ctx, 1.0f, -1.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value + 10.0f) <= 0.0001f);
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_0_10V,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              8388608, &ctx, 1.0f, 0.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 12.5f) <= 0.00001f);
    CHECK(fabsf(value - 125.0f) <= 0.0001f);
}

/*----------------------------------------------------------------------------*/
/* PT100 工厂校正与 CVD/范围错误                                               */
/*----------------------------------------------------------------------------*/

static void test_factory_pt100_calibration(void)
{
    analog_input_conversion_context_t ctx;
    float frontend;
    float value;

    ctx.cold_junction = 0.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 0.0f;
    ctx.gain          = 3.0f;
    ctx.offset        = -2.0f;

    /* M=206.25 ohm，k=0.5、b=-3.125 后恰为 100 ohm，即 0 C。 */
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_PT100,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              4194304, &ctx, 0.5f, -3.125f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 206.25f) <= 0.00001f);
    CHECK(fabsf(value + 2.0f) <= 0.001f);

    ctx.gain   = 1.0f;
    ctx.offset = 0.0f;
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_PT100,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              0, &ctx, 1.0f, 0.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(fabsf(frontend - 0.0f) <= 0.00001f);
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_PT100,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              0, &ctx, 1.0f, 10.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_PT100,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              8388608, &ctx, 1.0f, 0.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(0.0f, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(-1.0f, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(100.0f, NULL)
          == ANALOG_INPUT_ERR_ARG);
}

/*----------------------------------------------------------------------------*/
/* 热电偶工厂校正、CJC 与范围错误                                               */
/*----------------------------------------------------------------------------*/

static void test_factory_thermocouple_calibration(void)
{
    analog_input_conversion_context_t ctx;
    float frontend;
    float value;

    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 0.0f;
    ctx.gain          = 2.0f;
    ctx.offset        = 3.0f;

    /*
     * 既有锚点：code=766324 的 M 约 7.138 mV，K 型 E(200)-E(25)=7.138 mV。
     * k=1.25、b=-1.7845 仍得到约 7.138 mV，故温度仍为 200 C；
     * CJC 查表在校正之后加入 E(25)=1.000 mV，最后用户换算为 403。
     */
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
                                              766324, &ctx, 1.25f, -1.7845f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 7.138f) <= 0.002f);
    CHECK(fabsf(value - 403.0f) <= 0.3f);

    /* code=0 时 M=0；b=-1 mV 加 E(25)=1.000 mV，合成 0 mV 即 0 C。 */
    ctx.gain   = 1.0f;
    ctx.offset = 0.0f;
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
                                              0, &ctx, 1.0f, -1.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 0.0f) <= 0.00001f);
    CHECK(fabsf(value - 0.0f) <= 0.05f);

    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 7.138f, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 200.0f) <= 0.1f);

    /* 校正后电动势远超 K 型范围，返回失败，但 M 仍是未校准的 78.125 mV。 */
    CHECK(analog_input_convert_factory_sample(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
                                              8388608, &ctx, 2.0f, 10.0f,
                                              &frontend, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(fabsf(frontend - 78.125f) <= 0.00001f);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 7.138f, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
}

/*----------------------------------------------------------------------------*/
/* 工厂对象入口的参数边界                                                      */
/*----------------------------------------------------------------------------*/

static void test_factory_object_and_args(void)
{
    analog_input_ops_t ops;
    analog_input_t input;
    analog_input_conversion_context_t ctx;
    float frontend;
    float original;
    float value;

    memset(&ops, 0, sizeof(ops));
    input.ops                        = &ops;
    input.config.type                = ANALOG_INPUT_TYPE_PT100;
    input.config.thermocouple_type   = ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE;
    input.config.sample_rate_millihz = 10000U;
    ctx.cold_junction                = 0.0f;
    ctx.linear_min                   = 0.0f;
    ctx.linear_max                   = 0.0f;
    ctx.gain                         = 1.0f;
    ctx.offset                       = 0.0f;

    CHECK(analog_input_convert_sample(ANALOG_INPUT_TYPE_PT100,
                                      ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                      4194304, &ctx, &original)
          == ANALOG_INPUT_OK);
    CHECK(analog_input_convert_factory(&input, 4194304, &ctx, 1.0f, 0.0f,
                                       &frontend, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - original) <= 0.0001f);
    CHECK(analog_input_convert_factory(NULL, 0, &ctx, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory(&input, 0, NULL, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory(&input, 0, &ctx, 1.0f, 0.0f, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory(&input, 0, &ctx, 1.0f, 0.0f, &frontend, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory_sample((analog_input_type_t)99,
                                              ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
                                              0, &ctx, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_ARG);
    input.ops = NULL;
    CHECK(analog_input_convert_factory(&input, 0, &ctx, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_STATE);
}

/*----------------------------------------------------------------------------*/
/* 非有限转换结果                                                              */
/*----------------------------------------------------------------------------*/

static void test_nonfinite_results(void)
{
    analog_input_conversion_context_t ctx;
    float frontend;
    float value;

    /* 正常有限值在原公式与工厂路径上均不回归。 */
    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.gain          = 2.0f;
    ctx.offset        = 0.5f;
    CHECK((analog_input_convert_sample(
               ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
               3221225, &ctx, &value)
           == ANALOG_INPUT_OK)
          && isfinite(value));
    CHECK((analog_input_convert_sample(
               ANALOG_INPUT_TYPE_0_10V, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
               3355443, &ctx, &value)
           == ANALOG_INPUT_OK)
          && isfinite(value));
    CHECK((analog_input_convert_sample(
               ANALOG_INPUT_TYPE_THERMOCOUPLE, ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
               766324, &ctx, &value)
           == ANALOG_INPUT_OK)
          && isfinite(value));
    CHECK((analog_input_convert_sample(
               ANALOG_INPUT_TYPE_PT100, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
               4194304, &ctx, &value)
           == ANALOG_INPUT_OK)
          && isfinite(value));
    CHECK((analog_input_convert_factory_sample(
               ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
               3221225, &ctx, 1.0f, 0.0f, &frontend, &value)
           == ANALOG_INPUT_OK)
          && isfinite(frontend) && isfinite(value));

    /* 线性跨度相减溢出：原 helper、原公式与工厂路径都拒绝。 */
    ctx.cold_junction = 0.0f;
    ctx.linear_min    = -FLT_MAX;
    ctx.linear_max    = FLT_MAX;
    ctx.gain          = 1.0f;
    ctx.offset        = 0.0f;
    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_4_20MA, 3221225, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 12.0f,
                                               &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              3221225, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_factory_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              3221225, &ctx, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(isfinite(frontend) && (fabsf(frontend - 12.0f) <= 0.002f));

    /* TC 的传感器温度本身有限，用户 gain 乘法溢出时最终结果失败。 */
    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 0.0f;
    ctx.gain          = FLT_MAX;
    ctx.offset        = 0.0f;
    CHECK((analog_input_convert_thermocouple(
               ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 766324, &ctx, &value)
           == ANALOG_INPUT_OK)
          && isfinite(value));
    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_THERMOCOUPLE, ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
              766324, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_factory_sample(
              ANALOG_INPUT_TYPE_THERMOCOUPLE, ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
              766324, &ctx, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(isfinite(frontend) && (fabsf(frontend - 7.138f) <= 0.002f));

    /* PT100 的最终用户 gain 乘法溢出同样失败。 */
    ctx.cold_junction = 0.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 0.0f;
    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_PT100, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              4194304, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_factory_sample(
              ANALOG_INPUT_TYPE_PT100, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              4194304, &ctx, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(isfinite(frontend) && (fabsf(frontend - 206.25f) <= 0.00001f));

    /* 0 V 映射得到 -FLT_MAX，再加 -FLT_MAX，覆盖最终用户 offset 加法溢出。 */
    ctx.linear_min = -FLT_MAX;
    ctx.linear_max = 0.0f;
    ctx.gain       = 1.0f;
    ctx.offset     = -FLT_MAX;
    CHECK((analog_input_convert_linear(ANALOG_INPUT_TYPE_0_10V, 0, &ctx, &value)
           == ANALOG_INPUT_OK)
          && isfinite(value) && (value == -FLT_MAX));
    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_0_10V, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_factory_sample(
              ANALOG_INPUT_TYPE_0_10V, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, &ctx, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(frontend == 0.0f);

    /* 公共 helper 收到非有限输入也不得写为成功。 */
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.cold_junction = 0.0f;
    ctx.gain          = 1.0f;
    ctx.offset        = 0.0f;
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, INFINITY,
                                               &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, NAN,
                                               &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(INFINITY, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(NAN, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, INFINITY, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, NAN, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
}

/*----------------------------------------------------------------------------*/
/* 公共转换入口的 NULL 契约                                                    */
/*----------------------------------------------------------------------------*/

static void test_public_null_contracts(void)
{
    analog_input_ops_t ops;
    analog_input_t input;
    analog_input_conversion_context_t ctx;
    float frontend;
    float value;

    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.gain          = 1.0f;
    ctx.offset        = 0.0f;

    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_4_20MA, 0, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_4_20MA, 0, &ctx, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_linear(ANALOG_INPUT_TYPE_4_20MA, 0, NULL, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 0.0f,
                                               NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 0.0f,
                                               &ctx, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 0.0f,
                                               NULL, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_thermocouple(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 0, &ctx, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 0.0f, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 0.0f, &ctx, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, &ctx, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, NULL, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, &ctx, 1.0f, 0.0f, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, &ctx, 1.0f, 0.0f, &frontend, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory_sample(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0, &ctx, 1.0f, 0.0f, NULL, NULL)
          == ANALOG_INPUT_ERR_ARG);

    memset(&ops, 0, sizeof(ops));
    input.ops                        = NULL;
    input.config.type                = ANALOG_INPUT_TYPE_PT100;
    input.config.thermocouple_type   = ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE;
    input.config.sample_rate_millihz = 10000U;
    CHECK(analog_input_convert_factory(&input, 0, NULL, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory(&input, 0, NULL, 1.0f, 0.0f, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory(&input, 0, &ctx, 1.0f, 0.0f, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory(&input, 0, &ctx, 1.0f, 0.0f, &frontend, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_factory(&input, 0, &ctx, 1.0f, 0.0f, &frontend, &value)
          == ANALOG_INPUT_ERR_STATE);
}

/*----------------------------------------------------------------------------*/
/* 断线判定                                                                   */
/*----------------------------------------------------------------------------*/

static void test_wire_verdicts(void)
{
    /* 热电偶：gain=16、阈值 0x500000（等效输入 97.66 mV）；锚点见 README。 */
    CHECK(ANALOG_INPUT_BOARD_BREAK_CODE_THRESHOLD == 0x500000L);
    CHECK(analog_input_convert_thermocouple_wire(0x500001)
          == ANALOG_INPUT_WIRE_BROKEN);
    CHECK(analog_input_convert_thermocouple_wire(-0x500001)
          == ANALOG_INPUT_WIRE_BROKEN);
    CHECK(analog_input_convert_thermocouple_wire(0x500000)
          == ANALOG_INPUT_WIRE_NORMAL);
    CHECK(analog_input_convert_thermocouple_wire(-0x500000)
          == ANALOG_INPUT_WIRE_NORMAL);
    CHECK(analog_input_convert_thermocouple_wire(0x01E0EB)
          == ANALOG_INPUT_WIRE_NORMAL);
    CHECK(analog_input_convert_thermocouple_wire(0x2CF600)
          == ANALOG_INPUT_WIRE_NORMAL);
    CHECK(analog_input_convert_thermocouple_wire(0x7FFFFF)
          == ANALOG_INPUT_WIRE_BROKEN);

    /* PT100：饱和阈值 0x70A3D7（2.2 V）；锚点见 README。 */
    CHECK(ANALOG_INPUT_BOARD_RTD_WIRE_SATURATION_CODE == 0x70A3D7L);
    CHECK(analog_input_convert_rtd_wire_saturated(0x61FBA2) == 0U);
    CHECK(analog_input_convert_rtd_wire_saturated(0x53F42B) == 0U);
    CHECK(analog_input_convert_rtd_wire_saturated(0x29FCCF) == 0U);
    CHECK(analog_input_convert_rtd_wire_saturated(0x70A3D6) == 0U);
    CHECK(analog_input_convert_rtd_wire_saturated(0x70A3D7) == 1U);
    CHECK(analog_input_convert_rtd_wire_saturated(0x7FFFFF) == 1U);
    CHECK(analog_input_convert_rtd_wire_saturated(-0x61FBA2) == 0U);

    /* 四态映射。 */
    CHECK(analog_input_convert_rtd_wire_classify(0U, 0U)
          == ANALOG_INPUT_WIRE_NORMAL);
    CHECK(analog_input_convert_rtd_wire_classify(1U, 0U)
          == ANALOG_INPUT_WIRE_BROKEN_LEAD_P);
    CHECK(analog_input_convert_rtd_wire_classify(0U, 1U)
          == ANALOG_INPUT_WIRE_BROKEN_LEAD_N);
    CHECK(analog_input_convert_rtd_wire_classify(1U, 1U)
          == ANALOG_INPUT_WIRE_BROKEN_RETURN);
    CHECK(analog_input_convert_rtd_wire_classify(0xFFU, 0x01U)
          == ANALOG_INPUT_WIRE_BROKEN_RETURN);
    CHECK(analog_input_convert_rtd_wire_classify(0x02U, 0U)
          == ANALOG_INPUT_WIRE_BROKEN_LEAD_P);
}

/*----------------------------------------------------------------------------*/
/* 稳定延时                                                                   */
/*----------------------------------------------------------------------------*/

static void test_settle_delay(void)
{
    /* 两次转换、向上取整：100 Hz -> 20 ms，10 Hz -> 200 ms，2.5 Hz -> 800 ms。 */
    CHECK(analog_input_convert_settle_delay_ms(100000U) == 20U);
    CHECK(analog_input_convert_settle_delay_ms(10000U) == 200U);
    CHECK(analog_input_convert_settle_delay_ms(2500U) == 800U);
    CHECK(analog_input_convert_settle_delay_ms(1U) == 2000000U);
}

/*----------------------------------------------------------------------------*/

int main(void)
{
    test_adc_volts();
    test_current_input();
    test_voltage_input();
    test_pt100_input();
    test_thermocouple_input();
    test_sample_dispatch();
    test_frontend_quantities();
    test_factory_identity();
    test_factory_linear_calibration();
    test_factory_pt100_calibration();
    test_factory_thermocouple_calibration();
    test_factory_object_and_args();
    test_nonfinite_results();
    test_public_null_contracts();
    test_wire_verdicts();
    test_settle_delay();

    printf("test_analog_input_convert: %d checks, %d failures\n",
           checks, failures);
    return (failures == 0) ? 0 : 1;
}
