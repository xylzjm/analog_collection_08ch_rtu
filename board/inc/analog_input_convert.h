#ifndef ANALOG_INPUT_CONVERT_H
#define ANALOG_INPUT_CONVERT_H

#include <stdint.h>

#include "analog_input.h"
#include "float_util.h"

#include "analog_input_board.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file analog_input_convert.h
 * @brief 板级电气常量与纯数学转换公式，仅头文件实现。
 * @note 不访问对象/config/ops；M、工厂 k/b 与用户校准的边界见 README，
 *       完整转换管线拒绝非有限结果。
 */

/*----------------------------------------------------------------------------*/
/* 电气常量                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 有符号 24 位转换的满量程码值。 */
#define FULL_SCALE_CODE 8388608.0f

/** @brief 两种线性输入类型的电气量程。 */
#define CURRENT_SPAN_LOW_MA  4.0f
#define CURRENT_SPAN_HIGH_MA 20.0f
#define VOLTAGE_SPAN_LOW_V   0.0f
#define VOLTAGE_SPAN_HIGH_V  10.0f

/*----------------------------------------------------------------------------*/
/* 纯数学转换                                                                 */
/*----------------------------------------------------------------------------*/

/**
 * @brief 按给定的已编程增益把一个 ADC 码值转换为伏特。
 *
 * @param sample_code 有符号 24 位转换码值。
 * @param gain 已编程的 PGA 增益（1、2、8 或 32）。
 * @return 转换器输入端的电压（伏特）。
 */
static inline float analog_input_convert_adc_volts(int32_t sample_code,
                                                   float gain)
{
    return (float)sample_code
           * ANALOG_INPUT_BOARD_INTERNAL_REFERENCE_VOLTS
           / (FULL_SCALE_CODE * gain);
}

/**
 * @brief 把已滤波 ADC 码转换为未校准前端物理量 M。
 *
 * @param type 输入类别。
 * @param sample_code 有符号 24 位转换码值。
 * @param frontend 接收 M：TC 为不含冷端补偿的 mV，PT100 为 ohm，
 *        4-20 mA 为 mA，0-10 V 为 V。
 * @return 成功返回 ANALOG_INPUT_OK；空指针或未知输入类型返回 ANALOG_INPUT_ERR_ARG。
 * @note M 在工厂 k/b 校正之前取得，工厂系数与用户 gain/offset 均不改变它。
 */
static inline analog_input_status_t analog_input_convert_frontend(
    analog_input_type_t type,
    int32_t sample_code,
    float* frontend)
{
    float gain;
    float value;

    if ( frontend == NULL ) {
        return ANALOG_INPUT_ERR_ARG;
    }

    switch ( type ) {
        case ANALOG_INPUT_TYPE_THERMOCOUPLE:
            gain  = (float)(1UL << ANALOG_INPUT_BOARD_THERMOCOUPLE_GAIN);
            value = analog_input_convert_adc_volts(sample_code, gain) * 1000.0f;
            break;
        case ANALOG_INPUT_TYPE_PT100:
            gain  = (float)(1UL << ANALOG_INPUT_BOARD_RTD_GAIN);
            value = (float)sample_code / FULL_SCALE_CODE
                    * (2.0f * ANALOG_INPUT_BOARD_RTD_REFERENCE_OHMS) / gain;
            break;
        case ANALOG_INPUT_TYPE_4_20MA:
            gain  = (float)(1UL << ANALOG_INPUT_BOARD_CURRENT_GAIN);
            value = analog_input_convert_adc_volts(sample_code, gain)
                    * ANALOG_INPUT_BOARD_ATTENUATION_RATIO
                    / ANALOG_INPUT_BOARD_SHUNT_OHMS * 1000.0f;
            break;
        case ANALOG_INPUT_TYPE_0_10V:
            gain  = (float)(1UL << ANALOG_INPUT_BOARD_VOLTAGE_GAIN);
            value = analog_input_convert_adc_volts(sample_code, gain)
                    * ANALOG_INPUT_BOARD_ATTENUATION_RATIO;
            break;
        default:
            return ANALOG_INPUT_ERR_ARG;
    }

    *frontend = value;
    return ANALOG_INPUT_OK;
}

/**
 * @brief 把线性前端物理量 M' 映射到用户工程量程。
 *
 * @param type 4-20 mA 或 0-10 V 输入类别。
 * @param frontend 工厂校正后的 M'，单位 mA 或 V。
 * @param context 用户线性缩放上下限；gain/offset 不在本函数使用。
 * @param measurement 接收工程量结果，不含用户 gain/offset。
 * @return ANALOG_INPUT_OK；空指针返回 ANALOG_INPUT_ERR_ARG，输入或结果非有限返回
 *         ANALOG_INPUT_ERR_CONVERSION。
 * @note 量程外有意外推，使超量程保持可见而不是被裁剪。
 */
static inline analog_input_status_t analog_input_convert_linear_frontend(
    analog_input_type_t type,
    float frontend,
    const analog_input_conversion_context_t* context,
    float* measurement)
{
    float result;
    float span_low;
    float span_high;

    if ( (context == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }
    if ( !float_is_finite(frontend) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }

    if ( type == ANALOG_INPUT_TYPE_4_20MA ) {
        span_low  = CURRENT_SPAN_LOW_MA;
        span_high = CURRENT_SPAN_HIGH_MA;
    } else {
        span_low  = VOLTAGE_SPAN_LOW_V;
        span_high = VOLTAGE_SPAN_HIGH_V;
    }

    result = context->linear_min
             + (frontend - span_low)
                   * (context->linear_max - context->linear_min)
                   / (span_high - span_low);
    if ( !float_is_finite(result) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }
    *measurement = result;
    return ANALOG_INPUT_OK;
}

/**
 * @brief 把 PT100 电阻 M' 经 CVD 反解为摄氏度。
 *
 * @param resistance 工厂校正后的 M'，单位 ohm。
 * @param measurement 接收温度，不含用户 gain/offset。
 * @return ANALOG_INPUT_OK；空指针返回 ANALOG_INPUT_ERR_ARG；非有限/非正电阻，
 *         或温度非有限、超出本板允许范围时，返回 ANALOG_INPUT_ERR_CONVERSION。
 * @note 范围检查仍使用既有 -200..600 °C 契约。
 */
static inline analog_input_status_t analog_input_convert_pt100_resistance(
    float resistance,
    float* measurement)
{
    analog_input_status_t status;
    float temperature;

    if ( measurement == NULL ) {
        return ANALOG_INPUT_ERR_ARG;
    }
    if ( !float_is_finite(resistance) || (resistance <= 0.0f) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }

    status = analog_input_pt100_resistance_to_temperature(resistance, &temperature);
    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }
    if ( !float_is_finite(temperature)
         || (temperature < ANALOG_INPUT_BOARD_RTD_MIN_TEMPERATURE_C)
         || (temperature > ANALOG_INPUT_BOARD_RTD_MAX_TEMPERATURE_C) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }
    *measurement = temperature;
    return ANALOG_INPUT_OK;
}

/**
 * @brief 把热电偶电动势 M' 加冷端补偿后转换为温度。
 *
 * @param tc_type 已配置通道的热电偶型号。
 * @param emf_mv 工厂校正后的 M'，单位 mV，不含冷端补偿。
 * @param context 携带冷端温度；gain/offset 不在本函数使用。
 * @param measurement 接收温度，不含用户 gain/offset。
 * @return 空指针返回 ANALOG_INPUT_ERR_ARG，非有限输入或结果返回
 *         ANALOG_INPUT_ERR_CONVERSION，其余为组合转换状态。
 */
static inline analog_input_status_t analog_input_convert_thermocouple_emf(
    analog_input_thermocouple_type_t tc_type,
    float emf_mv,
    const analog_input_conversion_context_t* context,
    float* measurement)
{
    analog_input_status_t status;
    float cold_junction_mv;
    float temperature;

    if ( (context == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }
    if ( !float_is_finite(emf_mv) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }

    status = analog_input_thermocouple_temperature_to_mv(tc_type,
                                                         context->cold_junction,
                                                         &cold_junction_mv);
    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }

    status = analog_input_thermocouple_mv_to_temperature(tc_type,
                                                         emf_mv + cold_junction_mv,
                                                         &temperature);
    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }
    if ( !float_is_finite(temperature) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }
    *measurement = temperature;
    return ANALOG_INPUT_OK;
}

/**
 * @brief 将工厂校正后的前端物理量 M' 转换为工程量。
 *
 * @param type 输入类别。
 * @param tc_type 热电偶型号；非 TC 类型时忽略。
 * @param corrected_frontend 已施加工厂 k/b 的 M'，单位随输入类型变化。
 * @param context 冷端温度与线性量程；gain/offset 不在本函数使用。
 * @param measurement 接收工程量，不含用户 gain/offset。
 * @return 空指针或未知输入类型返回 ANALOG_INPUT_ERR_ARG，非有限输入/结果或
 *         超范围返回 ANALOG_INPUT_ERR_CONVERSION。
 * @note 用户 gain/offset 由 channel_ao 在 analog_input_convert() 返回后施加。
 */
static inline analog_input_status_t analog_input_convert_corrected(
    analog_input_type_t type,
    analog_input_thermocouple_type_t tc_type,
    float corrected_frontend,
    const analog_input_conversion_context_t* context,
    float* measurement)
{
    analog_input_status_t status;
    float value;

    if ( (context == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }

    switch ( type ) {
        case ANALOG_INPUT_TYPE_4_20MA:
        case ANALOG_INPUT_TYPE_0_10V:
            status = analog_input_convert_linear_frontend(type, corrected_frontend,
                                                          context, &value);
            break;
        case ANALOG_INPUT_TYPE_PT100:
            status = analog_input_convert_pt100_resistance(corrected_frontend, &value);
            break;
        case ANALOG_INPUT_TYPE_THERMOCOUPLE:
            status = analog_input_convert_thermocouple_emf(tc_type, corrected_frontend,
                                                           context, &value);
            break;
        default:
            return ANALOG_INPUT_ERR_ARG;
    }

    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }
    if ( !float_is_finite(value) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }
    *measurement = value;
    return ANALOG_INPUT_OK;
}

#ifdef __cplusplus
}
#endif

#endif
