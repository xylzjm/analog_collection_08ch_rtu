#include "at32f421_wk_config.h"
#include "wk_system.h"

#include "analog_input_convert.h"
#include "board_pinmap.h"
#include "float_util.h"

#include "analog_input_board.h"

/*----------------------------------------------------------------------------*/
/* 内部状态                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief PT100 断线检测内部阶段（枚举仅在本 .c 可见）。 */
typedef enum {
    WIRE_IDLE = 0, /**< 未处于 PT100 两相检测序列。 */
    WIRE_P,        /**< P 相对地相待测。 */
    WIRE_N,        /**< N 相对地相待测。 */
    WIRE_DONE      /**< 本轮两相检测完成。 */
} wire_phase_t;

static analog_input_board_t instances[BOARD_CHANNEL_COUNT];

/*----------------------------------------------------------------------------*/
/* 硬件与配置辅助                                                             */
/*----------------------------------------------------------------------------*/

/** @brief 把驱动状态映射到接口；回读校验失败按 IO 错误返回。 */
static analog_input_status_t map_status(sig24131_status_t status)
{
    switch ( status ) {
        case SIG24131_OK:
            return ANALOG_INPUT_OK;
        case SIG24131_ERR_ARG:
            return ANALOG_INPUT_ERR_ARG;
        case SIG24131_ERR_IO:
            return ANALOG_INPUT_ERR_IO;
        case SIG24131_ERR_VERIFY:
            return ANALOG_INPUT_ERR_IO;
    }
    return ANALOG_INPUT_ERR_IO;
}

/** @brief 设置前端开关电平，非零电平为高。 */
static void write_switch(gpio_type* port,
                         uint16_t pin,
                         uint8_t level)
{
    if ( level != 0U ) {
        gpio_bits_set(port, pin);
    } else {
        gpio_bits_reset(port, pin);
    }
}

/** @brief 切换输入前端；必须在写 ADC 配置之前完成。 */
static void set_front_end(const analog_input_board_t* instance,
                          analog_input_type_t type)
{
    const board_pin_binding_t* com;
    const board_pin_binding_t* cv_pin;
    uint8_t com_level;
    uint8_t cv_level;

    com       = board_pinmap_com(instance->channel);
    cv_pin    = board_pinmap_cv(instance->channel);
    com_level = (uint8_t)((type == ANALOG_INPUT_TYPE_PT100) ? 0U : 1U);
    cv_level  = (uint8_t)((type == ANALOG_INPUT_TYPE_4_20MA) ? 1U : 0U);

    write_switch(com->port, com->pin, com_level);
    write_switch(cv_pin->port, cv_pin->pin, cv_level);
}

/** @brief 按输入类型填写测量配置，保持 REF_EN=0。 */
static void fill_config(sig24131_config_t* adc,
                        analog_input_type_t type)
{
    /* 默认配置关闭 REF_EN，避免驱动 REFP 节点。 */
    sig24131_default_config(adc);

    /* 所有工作模式启用快速启动（CONF0 bit18）。 */
    adc->fast_startup = 1U;
    switch ( type ) {
        case ANALOG_INPUT_TYPE_THERMOCOUPLE:
            adc->vbias_enable = 1U;
            adc->reference    = SIG24131_REF_INTERNAL_2V5;
            adc->gain         = ANALOG_INPUT_BOARD_THERMOCOUPLE_GAIN;
            adc->mux_p        = ANALOG_INPUT_BOARD_SENSOR_MUX_P;
            adc->mux_n        = ANALOG_INPUT_BOARD_SENSOR_MUX_N;
            break;

        case ANALOG_INPUT_TYPE_PT100:
            adc->reference        = SIG24131_REF_EXTERNAL;
            adc->gain             = ANALOG_INPUT_BOARD_RTD_GAIN;
            adc->mux_p            = ANALOG_INPUT_BOARD_SENSOR_MUX_P;
            adc->mux_n            = ANALOG_INPUT_BOARD_SENSOR_MUX_N;
            adc->idac_current     = ANALOG_INPUT_BOARD_RTD_IDAC_CURRENT;
            adc->idac1_mux        = ANALOG_INPUT_BOARD_RTD_IDAC1_MUX;
            adc->idac2_mux        = ANALOG_INPUT_BOARD_RTD_IDAC2_MUX;
            adc->idac_pair_enable = 1U;
            break;

        case ANALOG_INPUT_TYPE_4_20MA:
            adc->reference = SIG24131_REF_INTERNAL_2V5;
            adc->gain      = ANALOG_INPUT_BOARD_CURRENT_GAIN;
            adc->mux_p     = ANALOG_INPUT_BOARD_LINEAR_MUX_P;
            adc->mux_n     = ANALOG_INPUT_BOARD_LINEAR_MUX_N;
            break;

        case ANALOG_INPUT_TYPE_0_10V:
            adc->reference = SIG24131_REF_INTERNAL_2V5;
            adc->gain      = ANALOG_INPUT_BOARD_VOLTAGE_GAIN;
            adc->mux_p     = ANALOG_INPUT_BOARD_LINEAR_MUX_P;
            adc->mux_n     = ANALOG_INPUT_BOARD_LINEAR_MUX_N;
            break;
    }
}

/** @brief 在测量配置上叠加断线检测设置。 */
static void fill_break_config(sig24131_config_t* adc,
                              analog_input_type_t type)
{
    fill_config(adc, type);

    switch ( type ) {
        case ANALOG_INPUT_TYPE_THERMOCOUPLE:
            adc->gain                = SIG24131_GAIN_16;
            adc->input_buffer_enable = 1U;
            adc->burnout_enable      = 1U;
            adc->vbias_enable        = 1U;
            /* vbias 偏置与 GAIN_16 放大使开路迅速饱和；推导见 README。 */
            break;

        case ANALOG_INPUT_TYPE_PT100:
            /* P 相对地单端采样（N 相仅 mux_p=AIN4）。 */
            adc->reference           = SIG24131_REF_INTERNAL_2V5;
            adc->gain                = SIG24131_GAIN_1;
            adc->input_buffer_enable = 1U;
            adc->mux_p               = SIG24131_MUX_AIN5;
            adc->mux_n               = SIG24131_MUX_AVSS;
            break;

        case ANALOG_INPUT_TYPE_4_20MA:
        case ANALOG_INPUT_TYPE_0_10V:
            break;
    }
}

/** @brief 用热电偶 NONE 哨兵区分未配置对象。 */
static uint8_t is_configured(const analog_input_board_t* instance)
{
    if ( instance->base.config.type != ANALOG_INPUT_TYPE_THERMOCOUPLE ) {
        return 1U;
    }
    return (instance->base.config.thermocouple_type
            != ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE)
               ? 1U
               : 0U;
}

/** @brief 写入与构造函数一致的未配置哨兵。 */
static void mark_unconfigured(analog_input_t* self)
{
    self->config.type                = ANALOG_INPUT_TYPE_THERMOCOUPLE;
    self->config.thermocouple_type   = ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE;
    self->config.sample_rate_millihz = 0U;
}

/** @brief 仅热电偶与 PT100 支持断线检测。 */
static uint8_t has_break_detection(analog_input_type_t type)
{
    return (type == ANALOG_INPUT_TYPE_THERMOCOUPLE
            || type == ANALOG_INPUT_TYPE_PT100)
               ? 1U
               : 0U;
}

/** @brief 断线检测统一使用 100 Hz，不继承测量速率。 */
static uint32_t detection_rate_millihz(void)
{
    return ANALOG_INPUT_BOARD_RATE_100_HZ;
}

/** @brief 配置变更后的转换等待毫秒数，按有效速率向上取整。 */
static uint32_t settle_delay_ms(uint32_t rate_millihz)
{
    return ((uint32_t)ANALOG_INPUT_BOARD_SETTLE_CONVERSIONS * 1000000U
            + rate_millihz - 1U)
           / rate_millihz;
}

/*----------------------------------------------------------------------------*/
/* 断线判定                                                                   */
/*----------------------------------------------------------------------------*/

/** @brief 热电偶开路判定：绝对码值超出阈值返回断线，否则正常。 */
static analog_input_wire_status_t thermocouple_wire_status(int32_t sample_code)
{
    if ( sample_code > ANALOG_INPUT_BOARD_BREAK_CODE_THRESHOLD
         || sample_code < -ANALOG_INPUT_BOARD_BREAK_CODE_THRESHOLD ) {
        return ANALOG_INPUT_WIRE_BROKEN;
    }
    return ANALOG_INPUT_WIRE_NORMAL;
}

/** @brief 判断 PT100 单端检测码是否达到正饱和阈值。 */
static uint8_t rtd_wire_saturated(int32_t code)
{
    return (code >= ANALOG_INPUT_BOARD_RTD_WIRE_SATURATION_CODE) ? 1U : 0U;
}

/**
 * @brief 按 P/N 两相饱和标志判定 PT100 接线状态。
 * @note 两脚都饱和时，多线断统一归并为回流线断。
 */
static analog_input_wire_status_t rtd_wire_classify(uint8_t p_sat,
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

/*----------------------------------------------------------------------------*/
/* 接口操作                                                                   */
/*----------------------------------------------------------------------------*/

static analog_input_status_t configure(analog_input_t* self,
                                       const analog_input_config_t* config,
                                       uint32_t* first_conversion_delay_ms)
{
    analog_input_board_t* instance;
    sig24131_config_t adc;
    sig24131_data_rate_t data_rate;
    analog_input_status_t status;
    uint32_t rate_millihz;

    instance = (analog_input_board_t*)self;

    rate_millihz = (config->sample_rate_millihz == 0U)
                       ? ANALOG_INPUT_BOARD_DEFAULT_SAMPLE_RATE_MILLIHZ
                       : config->sample_rate_millihz;

    if ( rate_millihz > ANALOG_INPUT_BOARD_MAX_SAMPLE_RATE_MILLIHZ ) {
        return ANALOG_INPUT_ERR_UNSUPPORTED;
    }

    if ( sig24131_data_rate_from_millihz(rate_millihz, &data_rate)
         != SIG24131_OK ) {
        return ANALOG_INPUT_ERR_UNSUPPORTED;
    }

    fill_config(&adc, config->type);
    adc.data_rate = data_rate;

    /* 先切换前端再写 CONF1；写配置会重新启动转换。 */
    set_front_end(instance, config->type);

    status = map_status(sig24131_write_config(instance->device, &adc));
    if ( status != ANALOG_INPUT_OK ) {
        /* 配置写失败可能留下半写状态，丢弃缓存；恢复须重新 configure()。 */
        mark_unconfigured(self);
        instance->wire_phase = WIRE_IDLE;
        return status;
    }

    *first_conversion_delay_ms = settle_delay_ms(rate_millihz);

    self->config                     = *config;
    self->config.sample_rate_millihz = rate_millihz;
    instance->wire_phase             = WIRE_IDLE;
    instance->wire_p_saturated       = 0U;
    return ANALOG_INPUT_OK;
}

static analog_input_status_t read_sample(analog_input_t* self,
                                         int32_t* sample_code)
{
    analog_input_board_t* instance;
    analog_input_status_t status;
    int32_t code;

    instance = (analog_input_board_t*)self;
    if ( is_configured(instance) == 0U ) {
        return ANALOG_INPUT_ERR_STATE;
    }

    status = map_status(sig24131_read_data(instance->device, &code));
    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }
    *sample_code = code;
    return ANALOG_INPUT_OK;
}

static analog_input_status_t convert(analog_input_t* self,
                                     int32_t sample_code,
                                     const analog_input_conversion_context_t* context,
                                     float* measurement)
{
    analog_input_board_t* instance;
    analog_input_status_t status;
    float corrected;
    float frontend;

    instance = (analog_input_board_t*)self;
    if ( is_configured(instance) == 0U ) {
        return ANALOG_INPUT_ERR_STATE;
    }
    if ( (context == NULL) || (measurement == NULL) ) {
        return ANALOG_INPUT_ERR_ARG;
    }

    status = analog_input_convert_frontend(self->config.type, sample_code, &frontend);
    if ( status != ANALOG_INPUT_OK ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }

    /* context.gain/offset 是工厂 k/b；用户校准由调用方施加。 */
    corrected = (frontend * context->gain) + context->offset;
    if ( !float_is_finite(corrected) ) {
        return ANALOG_INPUT_ERR_CONVERSION;
    }
    return analog_input_convert_corrected(self->config.type,
                                          self->config.thermocouple_type,
                                          corrected, context, measurement);
}

/*----------------------------------------------------------------------------*/
/* 断线检测操作                                                               */
/*----------------------------------------------------------------------------*/

static analog_input_status_t enable_break_detection(analog_input_t* self,
                                                    uint32_t* first_check_delay_ms)
{
    analog_input_board_t* instance;
    sig24131_config_t adc;
    sig24131_data_rate_t data_rate;
    analog_input_status_t status;
    uint32_t detection_rate;

    instance = (analog_input_board_t*)self;
    if ( is_configured(instance) == 0U ) {
        return ANALOG_INPUT_ERR_STATE;
    }
    if ( has_break_detection(self->config.type) == 0U ) {
        return ANALOG_INPUT_ERR_UNSUPPORTED;
    }

    detection_rate = detection_rate_millihz();
    if ( sig24131_data_rate_from_millihz(detection_rate, &data_rate)
         != SIG24131_OK ) {
        return ANALOG_INPUT_ERR_STATE;
    }

    fill_break_config(&adc, self->config.type);
    adc.data_rate = data_rate;

    status = map_status(sig24131_write_config(instance->device, &adc));
    if ( status != ANALOG_INPUT_OK ) {
        mark_unconfigured(self);
        instance->wire_phase = WIRE_IDLE;
        return status;
    }

    if ( self->config.type == ANALOG_INPUT_TYPE_PT100 ) {
        instance->wire_phase       = WIRE_P;
        instance->wire_p_saturated = 0U;
        *first_check_delay_ms      = settle_delay_ms(detection_rate);
    } else {
        instance->wire_phase = WIRE_IDLE;
        /* TC 等待覆盖 GAIN_16 开路饱和，为实测保守值（见 README）。 */
        *first_check_delay_ms = ANALOG_INPUT_BOARD_TC_BREAK_SETTLE_MS;
    }
    return ANALOG_INPUT_OK;
}

static analog_input_status_t disable_break_detection(analog_input_t* self,
                                                     uint32_t* first_conversion_delay_ms)
{
    analog_input_board_t* instance;
    sig24131_config_t adc;
    sig24131_data_rate_t data_rate;
    analog_input_status_t status;

    instance = (analog_input_board_t*)self;
    if ( is_configured(instance) == 0U ) {
        instance->wire_phase = WIRE_IDLE;
        return ANALOG_INPUT_ERR_STATE;
    }
    if ( sig24131_data_rate_from_millihz(self->config.sample_rate_millihz,
                                         &data_rate)
         != SIG24131_OK ) {
        instance->wire_phase = WIRE_IDLE;
        return ANALOG_INPUT_ERR_STATE;
    }

    /* 恢复测量幂等；成功时清除两相检测状态。 */
    fill_config(&adc, self->config.type);
    adc.data_rate = data_rate;

    status = map_status(sig24131_write_config(instance->device, &adc));
    if ( status != ANALOG_INPUT_OK ) {
        mark_unconfigured(self);
        instance->wire_phase = WIRE_IDLE;
        return status;
    }

    instance->wire_phase       = WIRE_IDLE;
    instance->wire_p_saturated = 0U;
    *first_conversion_delay_ms =
        settle_delay_ms(self->config.sample_rate_millihz);
    return ANALOG_INPUT_OK;
}

static analog_input_status_t check_wire_break(analog_input_t* self,
                                              analog_input_wire_status_t* wire_status,
                                              uint32_t* wait_ms)
{
    analog_input_board_t* instance;
    sig24131_config_t adc;
    sig24131_data_rate_t data_rate;
    analog_input_status_t status;
    int32_t sample_code;
    uint32_t detection_rate;
    uint8_t sat;

    instance = (analog_input_board_t*)self;
    *wait_ms = 0U;

    if ( has_break_detection(self->config.type) == 0U ) {
        return ANALOG_INPUT_ERR_UNSUPPORTED;
    }

    if ( self->config.type == ANALOG_INPUT_TYPE_PT100 ) {
        if ( instance->wire_phase == WIRE_P ) {
            status = read_sample(self, &sample_code);
            if ( status != ANALOG_INPUT_OK ) {
                /* 原始码读失败只复位阶段，不改配置；调用方负责恢复测量。 */
                instance->wire_phase = WIRE_IDLE;
                return status;
            }
            instance->wire_p_saturated =
                rtd_wire_saturated(sample_code);

            detection_rate = detection_rate_millihz();
            if ( sig24131_data_rate_from_millihz(detection_rate, &data_rate)
                 != SIG24131_OK ) {
                instance->wire_phase = WIRE_IDLE;
                return ANALOG_INPUT_ERR_STATE;
            }
            /* 仅切换 mux_p；继承 P 相的参考、缓冲与激励配置。 */
            fill_break_config(&adc, ANALOG_INPUT_TYPE_PT100);
            adc.mux_p     = SIG24131_MUX_AIN4;
            adc.data_rate = data_rate;
            status        = map_status(sig24131_write_config(instance->device, &adc));
            if ( status != ANALOG_INPUT_OK ) {
                mark_unconfigured(self);
                instance->wire_phase = WIRE_IDLE;
                return status;
            }
            instance->wire_phase = WIRE_N;
            *wait_ms =
                settle_delay_ms(detection_rate);
            return ANALOG_INPUT_PENDING;
        }

        if ( instance->wire_phase == WIRE_N ) {
            status = read_sample(self, &sample_code);
            if ( status != ANALOG_INPUT_OK ) {
                instance->wire_phase = WIRE_IDLE;
                return status;
            }
            sat = rtd_wire_saturated(sample_code);
            *wire_status =
                rtd_wire_classify(instance->wire_p_saturated, sat);
            instance->wire_phase = WIRE_DONE;
            return ANALOG_INPUT_OK;
        }

        return ANALOG_INPUT_ERR_STATE;
    }

    /* 热电偶单次读取即得结果；读失败保留配置。 */
    status = read_sample(self, &sample_code);
    if ( status != ANALOG_INPUT_OK ) {
        instance->wire_phase = WIRE_IDLE;
        return status;
    }
    *wire_status = thermocouple_wire_status(sample_code);
    return ANALOG_INPUT_OK;
}

static const analog_input_ops_t ops = {
    .configure               = configure,
    .read_sample             = read_sample,
    .convert                 = convert,
    .enable_break_detection  = enable_break_detection,
    .disable_break_detection = disable_break_detection,
    .check_wire_break        = check_wire_break,
};

/*----------------------------------------------------------------------------*/
/* 板级对象接口                                                               */
/*----------------------------------------------------------------------------*/

analog_input_status_t analog_input_board_ctor(uint8_t channel)
{
    analog_input_board_t* instance;
    analog_input_status_t status;

    if ( channel >= BOARD_CHANNEL_COUNT ) {
        return ANALOG_INPUT_ERR_ARG;
    }
    instance = &instances[channel];

    status = analog_input_ctor(&instance->base, &ops);
    if ( status != ANALOG_INPUT_OK ) {
        return status;
    }
    instance->device           = sig24131_board_get_device(channel);
    instance->channel          = channel;
    instance->wire_phase       = WIRE_IDLE;
    instance->wire_p_saturated = 0U;
    return ANALOG_INPUT_OK;
}

analog_input_status_t analog_input_board_ctor_all(void)
{
    analog_input_status_t status;
    uint8_t channel;

    for ( channel = 0U; channel < BOARD_CHANNEL_COUNT; ++channel ) {
        status = analog_input_board_ctor(channel);
        if ( status != ANALOG_INPUT_OK ) {
            return status;
        }
    }
    return ANALOG_INPUT_OK;
}

analog_input_t* analog_input_board_get(uint8_t channel)
{
    if ( channel >= BOARD_CHANNEL_COUNT ) {
        return NULL;
    }
    return &instances[channel].base;
}
