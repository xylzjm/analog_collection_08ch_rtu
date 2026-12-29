#ifndef ANALOG_INPUT_CONVERT_H
#define ANALOG_INPUT_CONVERT_H

#include <stdint.h>

#include "analog_input.h"
#include "analog_input_board.h"
#include "float_util.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file analog_input_convert.h
 * @brief 基于电气常量的纯板级转换公式，仅头文件实现，
 *        因而主机测试无需板级编译单元。
 *
 * 每个函数都是对板级电气常量与库中传感器数学的运算；此处不接触
 * 寄存器，主机测试因此可直接到达组合路径（绑定寄存器的 ops
 * 回调仍留在 analog_input_board.c 中）。公共转换出口的结果必须有限，
 * 线性跨度或用户 gain/offset 溢出时返回 ERR_CONVERSION，不写出 Inf/NaN。
 */

/** @brief 有符号 24 位转换的满量程码值。 */
#define FULL_SCALE_CODE 8388608.0f

/** @brief 两种线性输入类型的电气量程。 */
#define CURRENT_SPAN_LOW_MA  4.0f
#define CURRENT_SPAN_HIGH_MA 20.0f
#define VOLTAGE_SPAN_LOW_V   0.0f
#define VOLTAGE_SPAN_HIGH_V  10.0f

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
 * @return 成功返回 ANALOG_INPUT_OK；空指针或未知输入类型返回 ERR_ARG。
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
 * @brief 把线性前端物理量 M 映射到用户工程量程。
 *
 * @param type 4-20 mA 或 0-10 V 输入类别。
 * @param frontend 工厂校正后的 mA 或 V。
 * @param context 用户线性缩放上下限。
 * @param measurement 接收工程量结果。
 * @return ANALOG_INPUT_OK；空指针返回 ERR_ARG，输入或结果非有限返回 ERR_CONVERSION。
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
 * @brief 把 4-20mA 或 0-10V 采样转换为工程量。
 *
 * @param type 输入类别；用于选择电气量程。
 * @param sample_code 有符号 24 位转换码值。
 * @param context 线性缩放上下限。
 * @param measurement 接收工程量结果。
 * @return ANALOG_INPUT_OK；空指针返回 ERR_ARG，结果非有限返回 ERR_CONVERSION。
 * @note 保持既有分派；有意在量程外做外推，使超量程保持可见而不是被裁剪。
 */
static inline analog_input_status_t analog_input_convert_linear(
    analog_input_type_t type,
    int32_t sample_code,
    const analog_input_conversion_context_t* context,
    float* measurement)
{
    float gain;
    float value;

    if ( (context == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }

    if ( type == ANALOG_INPUT_TYPE_4_20MA ) {
        gain  = (float)(1UL << ANALOG_INPUT_BOARD_CURRENT_GAIN);
        value = analog_input_convert_adc_volts(sample_code, gain)
                * ANALOG_INPUT_BOARD_ATTENUATION_RATIO
                / ANALOG_INPUT_BOARD_SHUNT_OHMS * 1000.0f;
    } else {
        gain  = (float)(1UL << ANALOG_INPUT_BOARD_VOLTAGE_GAIN);
        value = analog_input_convert_adc_volts(sample_code, gain)
                * ANALOG_INPUT_BOARD_ATTENUATION_RATIO;
    }

    return analog_input_convert_linear_frontend(type, value, context, measurement);
}

/**
 * @brief 把 PT100 电阻经 CVD 反解为摄氏度。
 *
 * @param resistance 未经过工厂校准的电阻，单位 ohm。
 * @param measurement 接收温度。
 * @return ANALOG_INPUT_OK；空指针、非正电阻或温度超出本板允许范围时，
 *         返回 ANALOG_INPUT_ERR_ARG / ERR_CONVERSION。
 * @note 工厂校准传入的是校正后电阻；范围检查仍使用既有 -200..600 °C 契约。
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
    /* 拒绝非有限或超范围的 PT100 值，而不是外推。 */
    if ( !float_is_finite(temperature)
         || (temperature < ANALOG_INPUT_BOARD_RTD_MIN_TEMPERATURE_C)
         || (temperature > ANALOG_INPUT_BOARD_RTD_MAX_TEMPERATURE_C) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }
    *measurement = temperature;
    return ANALOG_INPUT_OK;
}

/**
 * @brief 把比例式 PT100 采样转换为摄氏度。
 *
 * @param sample_code 有符号 24 位转换码值。
 * @param measurement 接收温度。
 * @return ANALOG_INPUT_OK；空指针、非正电阻或温度超出本板允许的 PT100
 *         范围时，返回 ANALOG_INPUT_ERR_ARG / ERR_CONVERSION。
 */
static inline analog_input_status_t analog_input_convert_pt100(
    int32_t sample_code,
    float* measurement)
{
    float gain;
    float resistance;

    if ( measurement == NULL ) {
        return ANALOG_INPUT_ERR_ARG;
    }

    gain       = (float)(1UL << ANALOG_INPUT_BOARD_RTD_GAIN);
    resistance = (float)sample_code / FULL_SCALE_CODE
                 * (2.0f * ANALOG_INPUT_BOARD_RTD_REFERENCE_OHMS) / gain;
    return analog_input_convert_pt100_resistance(resistance, measurement);
}

/**
 * @brief 把热电偶电动势加冷端补偿后转换为温度。
 *
 * @param tc_type 已配置通道的热电偶型号。
 * @param emf_mv 工厂校正后的热电偶电动势，单位 mV，不含冷端补偿。
 * @param context 携带冷端温度。
 * @param measurement 接收温度。
 * @return 空指针返回 ERR_ARG，非有限输入或结果返回 ERR_CONVERSION，
 *         其余为组合转换状态。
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
 * @brief 转换热电偶采样并做冷端补偿。
 *
 * @param tc_type 已配置通道的热电偶型号。
 * @param sample_code 有符号 24 位转换码值。
 * @param context 携带冷端温度。
 * @param measurement 接收温度。
 * @return 空指针返回 ERR_ARG，非有限结果返回 ERR_CONVERSION，其余为组合转换状态。
 */
static inline analog_input_status_t analog_input_convert_thermocouple(
    analog_input_thermocouple_type_t tc_type,
    int32_t sample_code,
    const analog_input_conversion_context_t* context,
    float* measurement)
{
    float gain;
    float emf_mv;

    if ( (context == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }

    gain   = (float)(1UL << ANALOG_INPUT_BOARD_THERMOCOUPLE_GAIN);
    emf_mv = analog_input_convert_adc_volts(sample_code, gain) * 1000.0f;
    return analog_input_convert_thermocouple_emf(tc_type, emf_mv, context, measurement);
}

/**
 * @brief 把一个采样转换为经校准的工程量。
 *
 * 按输入类型分派，执行对应的纯公式，并应用来自 @p context 的每通道
 * 校准（增益/偏置）。
 *
 * @param type 输入类别。
 * @param tc_type 热电偶型号；除非 @p type 为 THERMOCOUPLE，否则忽略。
 * @param sample_code 有符号 24 位转换码值。
 * @param context 含校准信息的转换上下文。
 * @param measurement 接收校准后的工程量。
 * @return 公式状态；空指针或未知输入类型返回 ERR_ARG，最终结果非有限返回
 *         ERR_CONVERSION。
 */
static inline analog_input_status_t analog_input_convert_sample(
    analog_input_type_t type,
    analog_input_thermocouple_type_t tc_type,
    int32_t sample_code,
    const analog_input_conversion_context_t* context,
    float* measurement)
{
    analog_input_status_t status;
    float result;
    float value;

    if ( (context == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }

    switch ( type ) {
        case ANALOG_INPUT_TYPE_4_20MA:
        case ANALOG_INPUT_TYPE_0_10V:
            status = analog_input_convert_linear(type, sample_code, context,
                                                 &value);
            break;
        case ANALOG_INPUT_TYPE_PT100:
            status = analog_input_convert_pt100(sample_code, &value);
            break;
        case ANALOG_INPUT_TYPE_THERMOCOUPLE:
            status = analog_input_convert_thermocouple(tc_type, sample_code,
                                                       context, &value);
            break;
        default:
            return ANALOG_INPUT_ERR_ARG;
    }

    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }

    result = (value * context->gain) + context->offset;
    if ( !float_is_finite(result) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }
    *measurement = result;
    return ANALOG_INPUT_OK;
}

/**
 * @brief 将前端物理量经工厂 k/b、传感器换算与用户 gain/offset 转换。
 *
 * @param type 输入类别。
 * @param tc_type 热电偶型号；非 TC 类型时忽略。
 * @param sample_code 已滤波的有符号 24 位转换码值。
 * @param context 冷端温度、线性量程与用户 gain/offset。
 * @param factory_gain 对应输入槽的工厂校正增益 k。
 * @param factory_offset 对应输入槽的工厂校正偏置 b，单位与 M 一致。
 * @param frontend 接收工厂校正前的未校准前端物理量 M。
 * @param measurement 接收工厂校正与用户校准后的工程值。
 * @return 组合转换状态；空指针或未知输入类型返回 ERR_ARG，最终结果非有限返回
 *         ERR_CONVERSION。
 * @note k/b 在应用/KV 边界校验，此处不重复限幅；前端换算成功后写入 M。
 */
static inline analog_input_status_t analog_input_convert_factory_sample(
    analog_input_type_t type,
    analog_input_thermocouple_type_t tc_type,
    int32_t sample_code,
    const analog_input_conversion_context_t* context,
    float factory_gain,
    float factory_offset,
    float* frontend,
    float* measurement)
{
    analog_input_status_t status;
    float corrected;
    float result;
    float value;

    if ( (context == NULL) || (frontend == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }

    status = analog_input_convert_frontend(type, sample_code, frontend);
    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }

    corrected = (*frontend * factory_gain) + factory_offset;
    switch ( type ) {
        case ANALOG_INPUT_TYPE_4_20MA:
        case ANALOG_INPUT_TYPE_0_10V:
            status = analog_input_convert_linear_frontend(type, corrected, context, &value);
            break;
        case ANALOG_INPUT_TYPE_PT100:
            status = analog_input_convert_pt100_resistance(corrected, &value);
            break;
        case ANALOG_INPUT_TYPE_THERMOCOUPLE:
            status = analog_input_convert_thermocouple_emf(tc_type, corrected, context, &value);
            break;
        default:
            return ANALOG_INPUT_ERR_ARG;
    }

    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }
    result = (value * context->gain) + context->offset;
    if ( !float_is_finite(result) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }
    *measurement = result;
    return ANALOG_INPUT_OK;
}

/**
 * @brief 按模拟输入对象的当前配置执行出厂校准转换。
 *
 * @param self 已配置的非空模拟输入对象。
 * @param sample_code 已滤波的有符号 24 位转换码值。
 * @param context 含冷端、线性量程与用户 gain/offset 的上下文。
 * @param factory_gain 当前输入类型的工厂校正增益 k。
 * @param factory_offset 当前输入类型的工厂校正偏置 b。
 * @param frontend 接收未校准前端物理量 M。
 * @param measurement 接收工厂校正与用户校准后的工程值。
 * @return 转换状态；空指针返回 ERR_ARG，缺少操作表返回 ERR_STATE。
 */
static inline analog_input_status_t analog_input_convert_factory(
    const analog_input_t* self,
    int32_t sample_code,
    const analog_input_conversion_context_t* context,
    float factory_gain,
    float factory_offset,
    float* frontend,
    float* measurement)
{
    if ( (self == NULL) || (context == NULL)
         || (frontend == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }
    if ( self->ops == NULL ) {
        return ANALOG_INPUT_ERR_STATE;
    }

    return analog_input_convert_factory_sample(self->config.type,
                                               self->config.thermocouple_type,
                                               sample_code, context,
                                               factory_gain, factory_offset,
                                               frontend, measurement);
}

/**
 * @brief 一次热电偶 burnout 检查的接线判定。
 *
 * @param sample_code 有符号 24 位转换码值。
 * @return 绝对值超出 TC 断线阈值时为 ANALOG_INPUT_WIRE_BROKEN，否则为正常。
 */
static inline analog_input_wire_status_t analog_input_convert_thermocouple_wire(
    int32_t sample_code)
{
    if ( sample_code > ANALOG_INPUT_BOARD_BREAK_CODE_THRESHOLD
         || sample_code < -ANALOG_INPUT_BOARD_BREAK_CODE_THRESHOLD ) {
        return ANALOG_INPUT_WIRE_BROKEN;
    }
    return ANALOG_INPUT_WIRE_NORMAL;
}

/**
 * @brief 判断 PT100 单端检测相的原始码是否已正饱和。
 *
 * @param code 有符号 24 位转换码值。
 * @return 非零表示饱和，零表示未饱和。
 */
static inline uint8_t analog_input_convert_rtd_wire_saturated(int32_t code)
{
    return (code >= ANALOG_INPUT_BOARD_RTD_WIRE_SATURATION_CODE) ? 1U : 0U;
}

/**
 * @brief 由 P/N 两相饱和标志判定 PT100 断线类型。
 *
 * @param p_sat P 相饱和标志（非零为饱和）。
 * @param n_sat N 相饱和标志（非零为饱和）。
 * @return 判定出的接线状态。
 */
static inline analog_input_wire_status_t analog_input_convert_rtd_wire_classify(
    uint8_t p_sat,
    uint8_t n_sat)
{
    uint8_t p = (p_sat != 0U) ? 1U : 0U;
    uint8_t n = (n_sat != 0U) ? 1U : 0U;

    if ( p == 0U ) {
        return (n == 0U) ? ANALOG_INPUT_WIRE_NORMAL
                         : ANALOG_INPUT_WIRE_BROKEN_LEAD_N;
    }
    if ( n == 0U ) {
        return ANALOG_INPUT_WIRE_BROKEN_LEAD_P;
    }
    return ANALOG_INPUT_WIRE_BROKEN_RETURN;
}

/**
 * @brief 配置变更后的转换等待时间，单位毫秒。
 *
 * @param rate_millihz 有效采样率，单位毫赫兹。
 * @return ANALOG_INPUT_BOARD_SETTLE_CONVERSIONS 次转换所需毫秒数，
 *         向上取整。
 */
static inline uint32_t analog_input_convert_settle_delay_ms(
    uint32_t rate_millihz)
{
    return ((uint32_t)ANALOG_INPUT_BOARD_SETTLE_CONVERSIONS * 1000000U
            + rate_millihz - 1U)
           / rate_millihz;
}

#ifdef __cplusplus
}
#endif

#endif
