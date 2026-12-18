#include "analog_input_board.h"

#include "analog_input_convert.h"

#include "at32f421_wk_config.h"
#include "wk_system.h"

/** @brief PT100 断线检测内部阶段（枚举仅在本 .c 可见）。 */
typedef enum {
    WIRE_IDLE = 0, /**< 未处于 PT100 两相检测序列。 */
    WIRE_P,        /**< P 相对地相待测。 */
    WIRE_N,        /**< N 相对地相待测。 */
    WIRE_DONE      /**< 本轮两相检测完成。 */
} wire_phase_t;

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

/** @brief 一个模拟通道的 CV/COM 开关引脚。 */
typedef struct {
    gpio_type* cv_port;
    uint16_t cv_pin;
    gpio_type* com_port;
    uint16_t com_pin;
} front_end_switch_t;

/* 可选通道随 BOARD_CHANNEL_COUNT 一同编译剔除。 */
static const front_end_switch_t switches[BOARD_CHANNEL_COUNT] = {
    {CTRL_CV_1_GPIO_PORT, CTRL_CV_1_PIN, CTRL_COM_1_GPIO_PORT, CTRL_COM_1_PIN},
    {CTRL_CV_2_GPIO_PORT, CTRL_CV_2_PIN, CTRL_COM_2_GPIO_PORT, CTRL_COM_2_PIN},
    {CTRL_CV_3_GPIO_PORT, CTRL_CV_3_PIN, CTRL_COM_3_GPIO_PORT, CTRL_COM_3_PIN},
    {CTRL_CV_4_GPIO_PORT, CTRL_CV_4_PIN, CTRL_COM_4_GPIO_PORT, CTRL_COM_4_PIN},
#if BOARD_CHANNEL_COUNT >= 5U
    {CTRL_CV_5_GPIO_PORT, CTRL_CV_5_PIN, CTRL_COM_5_GPIO_PORT, CTRL_COM_5_PIN},
#endif
#if BOARD_CHANNEL_COUNT >= 6U
    {CTRL_CV_6_GPIO_PORT, CTRL_CV_6_PIN, CTRL_COM_6_GPIO_PORT, CTRL_COM_6_PIN},
#endif
#if BOARD_CHANNEL_COUNT >= 7U
    {CTRL_CV_7_GPIO_PORT, CTRL_CV_7_PIN, CTRL_COM_7_GPIO_PORT, CTRL_COM_7_PIN},
#endif
#if BOARD_CHANNEL_COUNT >= 8U
    {CTRL_CV_8_GPIO_PORT, CTRL_CV_8_PIN, CTRL_COM_8_GPIO_PORT, CTRL_COM_8_PIN},
#endif
};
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

static void set_front_end(const analog_input_board_t* instance,
                          analog_input_type_t type)
{
    const front_end_switch_t* entry;
    uint8_t com;
    uint8_t cv;

    entry = &switches[instance->channel];
    com   = (uint8_t)((type == ANALOG_INPUT_TYPE_PT100) ? 0U : 1U);
    cv    = (uint8_t)((type == ANALOG_INPUT_TYPE_4_20MA) ? 1U : 0U);

    write_switch(entry->com_port, entry->com_pin, com);
    write_switch(entry->cv_port, entry->cv_pin, cv);
}

static void fill_config(sig24131_config_t* adc,
                        analog_input_type_t type)
{
    sig24131_default_config(adc);

    /* 开启 SIG24131 快速启动模式（CONF0 bit18 FAST_ON）；该配置组合已在台架验证通过。 */
    adc->fast_startup = 1U;
    switch ( type ) {
        case ANALOG_INPUT_TYPE_THERMOCOUPLE:

            adc->vbias_enable              = 1U;
            adc->reference                 = SIG24131_REF_INTERNAL_2V5;
            adc->internal_reference_enable = 1U;
            adc->gain                      = ANALOG_INPUT_BOARD_THERMOCOUPLE_GAIN;
            adc->mux_p                     = ANALOG_INPUT_BOARD_SENSOR_MUX_P;
            adc->mux_n                     = ANALOG_INPUT_BOARD_SENSOR_MUX_N;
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
            adc->reference                 = SIG24131_REF_INTERNAL_2V5;
            adc->internal_reference_enable = 1U;
            adc->gain                      = ANALOG_INPUT_BOARD_CURRENT_GAIN;
            adc->mux_p                     = ANALOG_INPUT_BOARD_LINEAR_MUX_P;
            adc->mux_n                     = ANALOG_INPUT_BOARD_LINEAR_MUX_N;
            break;

        case ANALOG_INPUT_TYPE_0_10V:
            adc->reference                 = SIG24131_REF_INTERNAL_2V5;
            adc->internal_reference_enable = 1U;
            adc->gain                      = ANALOG_INPUT_BOARD_VOLTAGE_GAIN;
            adc->mux_p                     = ANALOG_INPUT_BOARD_LINEAR_MUX_P;
            adc->mux_n                     = ANALOG_INPUT_BOARD_LINEAR_MUX_N;
            break;
    }
}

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
            /* vbias=1 偏置＋GAIN_16 放大：开路差模在 200 ms 时≈0.394 V 仍在
             * 爬升（稳态 1.685 V，τ≈0.75 s，自然稳需 2 s+），×16 后顶满量程
             * 饱和到 0x7FFFFF，高于阈值 0x500000 判 BROKEN。健康 K 型满量程
             * EMF≈54.9 mV → 输出≈0.878 V → 码≈0x2CF6xx，距阈值裕量充足；
             * AIN_P/AIN_N 短接实测 raw=0x01E0EB（等效输入 2.29 mV，burnout
             * 电流×约 1 kΩ 短接电阻）。gain>2 时器件忽略 BUF 位并强制开启输入
             * 缓冲（驱动校验掩码 BUF），实测无害，input_buffer_enable=1 的
             * 语义保留。不用 vbias=0（burnout 小电流充输入电容太慢），也不靠
             * 加长等待（vbias=1＋单位增益稳态 τ≈0.75 s 太慢）。 */
            break;

        case ANALOG_INPUT_TYPE_PT100:
            /* 新方案：P 相对地单端采（内部 2.5 V 基准、gain=1、BUF=1）。
             * REF_EN 保持关闭表示不驱动 REFP 节点（台架实测验证可用，
             * 以台架为准）；IDAC 与 fast_startup 继承 fill_config。 */
            adc->reference                 = SIG24131_REF_INTERNAL_2V5;
            adc->internal_reference_enable = 0U;
            adc->gain                      = SIG24131_GAIN_1;
            adc->input_buffer_enable       = 1U;
            adc->mux_p                     = SIG24131_MUX_AIN5;
            adc->mux_n                     = SIG24131_MUX_AVSS;
            break;

        case ANALOG_INPUT_TYPE_4_20MA:
        case ANALOG_INPUT_TYPE_0_10V:

            break;
    }
}

static uint8_t is_configured(const analog_input_board_t* instance)
{
    /* THERMOCOUPLE + NONE 是构造函数留下的无效哨兵值。 */
    if ( instance->base.config.type != ANALOG_INPUT_TYPE_THERMOCOUPLE ) {
        return 1U;
    }
    return (instance->base.config.thermocouple_type
            != ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE)
               ? 1U
               : 0U;
}

static void mark_unconfigured(analog_input_t* self)
{
    self->config.type                = ANALOG_INPUT_TYPE_THERMOCOUPLE;
    self->config.thermocouple_type   = ANALOG_INPUT_THERMOCOUPLE_TYPE_NONE;
    self->config.sample_rate_millihz = 0U;
}

static uint8_t has_break_detection(analog_input_type_t type)
{
    return (type == ANALOG_INPUT_TYPE_THERMOCOUPLE
            || type == ANALOG_INPUT_TYPE_PT100)
               ? 1U
               : 0U;
}

/**
 * @brief 断线检测相的统一数据率：固定 100 Hz（TC 与 PT100 检测相都适用）。
 *
 * 恢复测量仍按通道原速率；TC 检测相等待单独决定（见
 * ANALOG_INPUT_BOARD_TC_BREAK_SETTLE_MS），PT100 仍按 2 转换建立。
 */
static uint32_t detection_rate_millihz(void)
{
    return ANALOG_INPUT_BOARD_RATE_100_HZ;
}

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

    /* 本板规格上限为 100 Hz，尽管 SIG24131 可以更高。 */
    if ( rate_millihz > ANALOG_INPUT_BOARD_MAX_SAMPLE_RATE_MILLIHZ ) {
        return ANALOG_INPUT_ERR_UNSUPPORTED;
    }

    if ( sig24131_data_rate_from_millihz(rate_millihz, &data_rate)
         != SIG24131_OK ) {
        return ANALOG_INPUT_ERR_UNSUPPORTED;
    }

    fill_config(&adc, config->type);
    adc.data_rate = data_rate;

    /* 先切换开关：写 CONF1 会重新启动转换。 */
    set_front_end(instance, config->type);

    status = map_status(sig24131_write_config(instance->device, &adc));
    if ( status != ANALOG_INPUT_OK ) {
        /* 器件可能只持有部分配置；丢弃已缓存的配置。 */
        mark_unconfigured(self);
        instance->wire_phase = WIRE_IDLE;
        return status;
    }

    *first_conversion_delay_ms = analog_input_convert_settle_delay_ms(rate_millihz);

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

    instance = (analog_input_board_t*)self;
    if ( is_configured(instance) == 0U ) {
        return ANALOG_INPUT_ERR_STATE;
    }

    return analog_input_convert_sample(self->config.type,
                                       self->config.thermocouple_type,
                                       sample_code, context, measurement);
}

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
        *first_check_delay_ms      = analog_input_convert_settle_delay_ms(
            detection_rate);
    } else {
        instance->wire_phase = WIRE_IDLE;
        /* TC 检测相：GAIN_16 下约 73 ms 即饱和，200 ms 为保守等待。 */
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

    /* 幂等：任何 phase 都写回测量配置并复位到 IDLE。 */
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
    *first_conversion_delay_ms = analog_input_convert_settle_delay_ms(
        self->config.sample_rate_millihz);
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
                /* 读失败不改配置，交由 disable 写回测量配置。 */
                instance->wire_phase = WIRE_IDLE;
                return status;
            }
            instance->wire_p_saturated =
                analog_input_convert_rtd_wire_saturated(sample_code);

            detection_rate = detection_rate_millihz();
            if ( sig24131_data_rate_from_millihz(detection_rate, &data_rate)
                 != SIG24131_OK ) {
                instance->wire_phase = WIRE_IDLE;
                return ANALOG_INPUT_ERR_STATE;
            }
            /* N 相对地相：与 P 相同构，仅 mux_p 换成 AIN4。 */
            fill_break_config(&adc, ANALOG_INPUT_TYPE_PT100);
            adc.mux_p     = SIG24131_MUX_AIN4;
            adc.data_rate = data_rate;
            status        = map_status(
                sig24131_write_config(instance->device, &adc));
            if ( status != ANALOG_INPUT_OK ) {
                mark_unconfigured(self);
                instance->wire_phase = WIRE_IDLE;
                return status;
            }
            instance->wire_phase = WIRE_N;
            *wait_ms             = analog_input_convert_settle_delay_ms(
                detection_rate);
            return ANALOG_INPUT_PENDING;
        }

        if ( instance->wire_phase == WIRE_N ) {
            status = read_sample(self, &sample_code);
            if ( status != ANALOG_INPUT_OK ) {
                instance->wire_phase = WIRE_IDLE;
                return status;
            }
            sat          = analog_input_convert_rtd_wire_saturated(sample_code);
            *wire_status = analog_input_convert_rtd_wire_classify(
                instance->wire_p_saturated, sat);
            instance->wire_phase = WIRE_DONE;
            return ANALOG_INPUT_OK;
        }

        return ANALOG_INPUT_ERR_STATE;
    }

    /* TC：原逻辑单次读取即得最终结果。 */
    status = read_sample(self, &sample_code);
    if ( status != ANALOG_INPUT_OK ) {
        instance->wire_phase = WIRE_IDLE;
        return status;
    }
    *wire_status = analog_input_convert_thermocouple_wire(sample_code);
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

static analog_input_board_t instances[BOARD_CHANNEL_COUNT];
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
