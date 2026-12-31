/**
 * @file test_analog_input_convert.c
 * @brief 板级纯数学转换路径的宿主测试。
 *
 * 每个期望值都由电气常数（2.5 V 基准、有符号 24 位码、5:1 衰减、200 ohm 分流、
 * 1650 ohm 比例基准）和公布的 NIST 值手工推导而来。
 */

#include <float.h>
#include <math.h>
#include <stdio.h>

#include "analog_input_convert.h"

/*----------------------------------------------------------------------------*/
/* 测试断言                                                                   */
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

/*----------------------------------------------------------------------------*/
/* PT100 参考：0 C 以上温度的双精度 CVD 反解                                  */
/*----------------------------------------------------------------------------*/

/** @brief 反解 0 C 以上的双精度近似 CVD，作为独立参考。 */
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
/* 未校准前端物理量 M                                                         */
/*----------------------------------------------------------------------------*/

static void test_frontend_quantities(void)
{
    float frontend;

    /* 半正量程码 2^22，各单位直接由 2.5 V、5:1、200 ohm 与 1650 ohm 推导。 */
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                        4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 39.0625f) <= 0.00001f);
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_PT100, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 206.25f) <= 0.00001f);
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_4_20MA, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 15.625f) <= 0.00001f);
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_0_10V, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 6.25f) <= 0.00001f);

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
/* 线性前端映射                                                               */
/*----------------------------------------------------------------------------*/

static void test_linear_frontend(void)
{
    analog_input_conversion_context_t ctx;
    float value;

    ctx.cold_junction = 0.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.gain          = FLT_MAX;
    ctx.offset        = -FLT_MAX;

    /* M'=12 mA 映射到量程中点；context.gain/offset 不参与本 helper。 */
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 12.0f,
                                               &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 50.0f) <= 0.001f);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 0.0f,
                                               &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - (-25.0f)) <= 0.001f);

    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_0_10V, 5.0f,
                                               &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 50.0f) <= 0.001f);

    ctx.linear_min = -100.0f;
    ctx.linear_max = 100.0f;
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_0_10V, 8.0f,
                                               &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 60.0f) <= 0.001f);

    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 0.0f,
                                               NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 0.0f,
                                               &ctx, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, INFINITY,
                                               &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, NAN,
                                               &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);

    ctx.linear_min = -FLT_MAX;
    ctx.linear_max = FLT_MAX;
    CHECK(analog_input_convert_linear_frontend(ANALOG_INPUT_TYPE_4_20MA, 12.0f,
                                               &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
}

/*----------------------------------------------------------------------------*/
/* PT100 电阻转摄氏度                                                         */
/*----------------------------------------------------------------------------*/

static void test_pt100_resistance(void)
{
    float value;

    CHECK(analog_input_convert_pt100_resistance(206.25f, &value) == ANALOG_INPUT_OK);
    CHECK(fabsf(value - (float)cvd_temperature(206.25)) <= 0.05f);
    CHECK(analog_input_convert_pt100_resistance(100.0f, &value) == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 0.0f) <= 0.001f);

    CHECK(analog_input_convert_pt100_resistance(0.0f, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(-1.0f, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(INFINITY, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(NAN, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(412.5f, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_pt100_resistance(100.0f, NULL)
          == ANALOG_INPUT_ERR_ARG);
}

/*----------------------------------------------------------------------------*/
/* 热电偶电动势与冷端补偿                                                     */
/*----------------------------------------------------------------------------*/

static void test_thermocouple_emf(void)
{
    analog_input_conversion_context_t ctx;
    float value;

    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 0.0f;
    ctx.gain          = FLT_MAX;
    ctx.offset        = -FLT_MAX;

    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 7.138f, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 200.0f) <= 0.1f);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, -1.0f, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(value - 0.0f) <= 0.05f);

    CHECK(analog_input_convert_thermocouple_emf(
              (analog_input_thermocouple_type_t)99, 7.138f, &ctx, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 7.138f, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 7.138f, &ctx, NULL)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, INFINITY, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, NAN, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_thermocouple_emf(
              ANALOG_INPUT_THERMOCOUPLE_TYPE_K, 1000.0f, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
}

/*----------------------------------------------------------------------------*/
/* corrected 类型分派与工厂校正顺序                                           */
/*----------------------------------------------------------------------------*/

static void test_corrected_dispatch(void)
{
    analog_input_conversion_context_t ctx;
    float corrected;
    float frontend;
    float value;

    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.gain          = FLT_MAX;
    ctx.offset        = -FLT_MAX;

    /* M=15.625 mA，k=0.8、b=-0.5 后 M'=12 mA，再映射为工程量 50。 */
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_4_20MA, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    corrected = (frontend * 0.8f) - 0.5f;
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              corrected, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 15.625f) <= 0.00001f);
    CHECK(fabsf(corrected - 12.0f) <= 0.001f);
    CHECK(fabsf(value - 50.0f) <= 0.02f);

    /* M=6.25 V，k=1.2、b=-2.5 后 M'=5 V，再映射为工程量 50。 */
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_0_10V, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    corrected = (frontend * 1.2f) - 2.5f;
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_0_10V, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              corrected, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 6.25f) <= 0.00001f);
    CHECK(fabsf(corrected - 5.0f) <= 0.001f);
    CHECK(fabsf(value - 50.0f) <= 0.02f);

    /* M=206.25 ohm，k=0.5、b=-3.125 后 M'=100 ohm，即 0 C。 */
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_PT100, 4194304, &frontend)
          == ANALOG_INPUT_OK);
    corrected = (frontend * 0.5f) - 3.125f;
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_PT100, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              corrected, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 206.25f) <= 0.00001f);
    CHECK(fabsf(corrected - 100.0f) <= 0.001f);
    CHECK(fabsf(value - 0.0f) <= 0.001f);
    /* 若在温度域才施加 k/b 会得到约 137.6 C，证明校正先于非线性换算。 */
    CHECK(fabsf(value
                - (((float)cvd_temperature(206.25) * 0.5f) - 3.125f))
          > 100.0f);

    /* M≈7.138 mV，k=1.25、b=-1.7845 后仍约 7.138 mV，合成 K 型 200 C。 */
    CHECK(analog_input_convert_frontend(ANALOG_INPUT_TYPE_THERMOCOUPLE,
                                        766324, &frontend)
          == ANALOG_INPUT_OK);
    corrected = (frontend * 1.25f) - 1.7845f;
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_THERMOCOUPLE, ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
              corrected, &ctx, &value)
          == ANALOG_INPUT_OK);
    CHECK(fabsf(frontend - 7.138f) <= 0.002f);
    CHECK(fabsf(corrected - 7.138f) <= 0.002f);
    CHECK(fabsf(value - 200.0f) <= 0.1f);
    /* 若在温度域才施加 k/b 会远离 200 C，证明校正先于 CJC 与 TC 查表。 */
    CHECK(fabsf(value - ((200.0f * 1.25f) - 1.7845f)) > 10.0f);

    /* 上述 gain/offset 极大值未导致溢出，证明 corrected 不施加用户校准。 */
    CHECK(isfinite(value));
}

/*----------------------------------------------------------------------------*/
/* corrected 的参数与错误契约                                                 */
/*----------------------------------------------------------------------------*/

static void test_corrected_errors(void)
{
    analog_input_conversion_context_t ctx;
    float value;

    ctx.cold_junction = 25.0f;
    ctx.linear_min    = 0.0f;
    ctx.linear_max    = 100.0f;
    ctx.gain          = 1.0f;
    ctx.offset        = 0.0f;

    CHECK(analog_input_convert_corrected(
              (analog_input_type_t)99, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0.0f, &ctx, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0.0f, NULL, &value)
          == ANALOG_INPUT_ERR_ARG);
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0.0f, &ctx, NULL)
          == ANALOG_INPUT_ERR_ARG);

    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              INFINITY, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              NAN, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_PT100, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              0.0f, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_PT100, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              NAN, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_THERMOCOUPLE, ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
              INFINITY, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_THERMOCOUPLE, ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
              NAN, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_THERMOCOUPLE, ANALOG_INPUT_THERMOCOUPLE_TYPE_K,
              1000.0f, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);

    ctx.linear_min = -FLT_MAX;
    ctx.linear_max = FLT_MAX;
    CHECK(analog_input_convert_corrected(
              ANALOG_INPUT_TYPE_4_20MA, ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE,
              12.0f, &ctx, &value)
          == ANALOG_INPUT_ERR_CONVERSION);
}

/*----------------------------------------------------------------------------*/
/* 测试入口                                                                   */
/*----------------------------------------------------------------------------*/

int main(void)
{
    test_adc_volts();
    test_frontend_quantities();
    test_linear_frontend();
    test_pt100_resistance();
    test_thermocouple_emf();
    test_corrected_dispatch();
    test_corrected_errors();

    printf("test_analog_input_convert: %d checks, %d failures\n",
           checks, failures);
    return (failures == 0) ? 0 : 1;
}
