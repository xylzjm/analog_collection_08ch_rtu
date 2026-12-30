/* SPDX-License-Identifier: MIT */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "float_util.h"
#include "reg_map.h"

static int checks;
static int failures;

#define CHECK(cond)                                                \
    do {                                                           \
        checks++;                                                  \
        if ( !(cond) ) {                                           \
            failures++;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while ( 0 )

/* reg_map_check() 的模型判定，独立于内置表。 */
#define MODEL_EX_NONE 0
#define MODEL_EX_01   1
#define MODEL_EX_02   2

static ch_config_t make_cfg(uint8_t type,
                            uint8_t tc_type,
                            uint16_t rate_code,
                            float linear_min,
                            float linear_max,
                            float offset,
                            float gain)
{
    ch_config_t cfg;

    cfg.type       = type;
    cfg.tc_type    = tc_type;
    cfg.rate_code  = rate_code;
    cfg.linear_min = linear_min;
    cfg.linear_max = linear_max;
    cfg.offset     = offset;
    cfg.gain       = gain;
    return cfg;
}

static float bits_to_float(uint32_t bits)
{
    float value;

    memcpy(&value, &bits, sizeof(value));
    return value;
}

static uint32_t float_to_bits(float value)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/*----------------------------------------------------------------------------*/
/* 往返                                                                       */
/*----------------------------------------------------------------------------*/

static void test_roundtrip(void)
{
    /* 已归一化的输入：decode(encode(x)) 必须逐字节复现 x
     *（语义归一化在 config_validate.c 中运行）。 */
    static const ch_config_t cases[] = {
        {(uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 2U, 0.0f, 0.0f, 0.0f, 1.0f},
        {(uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_B, 12U, 0.0f, 0.0f, 0.125f, 0.99f},
        {(uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, 0U, 0.0f, 0.0f, -0.5f, 1.005f},
        {(uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 7U, 4.0f, 20.0f, 0.0f, 1.0f},
        {(uint8_t)CH_TYPE_0_10V, CH_TC_TYPE_NONE, 3U, -10.0f, 10.0f, 1.5f, 2.5f}};
    size_t i;

    for ( i = 0U; i < (sizeof(cases) / sizeof(cases[0])); ++i ) {
        ch_config_t decoded;
        uint8_t buf[REG_MAP_CH_CFG_LEN * 2U];
        uint8_t again[REG_MAP_CH_CFG_LEN * 2U];

        reg_map_ch_encode(&cases[i], buf);
        reg_map_ch_decode(buf, &decoded);
        CHECK(memcmp(&cases[i], &decoded, sizeof(decoded)) == 0);

        /* 解码后的配置重新编码得到完全相同的总线字节。 */
        reg_map_ch_encode(&decoded, again);
        CHECK(memcmp(buf, again, sizeof(buf)) == 0);
    }
}

/*----------------------------------------------------------------------------*/
/* 编解码字布局                                                               */
/*----------------------------------------------------------------------------*/

static void test_codec_words(void)
{
    ch_config_t cfg;
    ch_config_t decoded;
    uint8_t buf[REG_MAP_CH_CFG_LEN * 2U];
    uint16_t code;

    /* 手工拆分的字：类型码、速率码，然后是大端浮点对。 */
    cfg = make_cfg((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 2U,
                   0.0f, 0.0f, 0.0f, 1.0f);
    reg_map_ch_encode(&cfg, buf);
    CHECK(modbus_slave_get_u16(&buf[0]) == 3U); /* TC 类型 K */
    CHECK(modbus_slave_get_u16(&buf[2]) == 2U);
    CHECK(modbus_slave_get_u16(&buf[4]) == (uint16_t)(float_to_bits(0.0f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[6]) == (uint16_t)(float_to_bits(0.0f) & 0xFFFFU));
    CHECK(modbus_slave_get_u16(&buf[16]) == (uint16_t)(float_to_bits(1.0f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[18]) == (uint16_t)(float_to_bits(1.0f) & 0xFFFFU));

    /* 编码：寄存器编码的复合类型码表。 */
    cfg = make_cfg((uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, 0U, 0.0f, 0.0f, 0.0f, 1.0f);
    reg_map_ch_encode(&cfg, buf);
    CHECK(modbus_slave_get_u16(&buf[0]) == 8U);
    cfg.type = (uint8_t)CH_TYPE_4_20MA;
    reg_map_ch_encode(&cfg, buf);
    CHECK(modbus_slave_get_u16(&buf[0]) == 9U);
    cfg.type = (uint8_t)CH_TYPE_0_10V;
    reg_map_ch_encode(&cfg, buf);
    CHECK(modbus_slave_get_u16(&buf[0]) == 10U);
    cfg.type = (uint8_t)CH_TYPE_MAX; /* 没有这种输入类型 */
    reg_map_ch_encode(&cfg, buf);
    CHECK(modbus_slave_get_u16(&buf[0]) == 11U);

    /* 解码：码 0..7 是热电偶类型，8..10 是固定类型。 */
    for ( code = 0U; code < 8U; ++code ) {
        uint8_t raw[REG_MAP_CH_CFG_LEN * 2U] = {0};

        modbus_slave_put_u16(&raw[0], code);
        modbus_slave_put_u16(&raw[2], 5U);
        reg_map_ch_decode(raw, &decoded);
        CHECK(decoded.type == (uint8_t)CH_TYPE_TC);
        CHECK(decoded.tc_type == (uint8_t)code);
        CHECK(decoded.rate_code == 5U);
    }
    {
        struct {
            uint16_t wire;
            uint8_t type;
        } fixed[] = {
            {8U, (uint8_t)CH_TYPE_PT100},
            {9U, (uint8_t)CH_TYPE_4_20MA},
            {10U, (uint8_t)CH_TYPE_0_10V}};
        size_t i;

        for ( i = 0U; i < (sizeof(fixed) / sizeof(fixed[0])); ++i ) {
            uint8_t raw[REG_MAP_CH_CFG_LEN * 2U] = {0};

            modbus_slave_put_u16(&raw[0], fixed[i].wire);
            reg_map_ch_decode(raw, &decoded);
            CHECK(decoded.type == fixed[i].type);
            CHECK(decoded.tc_type == CH_TC_TYPE_NONE);
        }
    }

    /* 未知复合码解码为无效哨兵值（0xFF）。 */
    {
        static const uint16_t unknown[] = {11U, 0x63U, 0xFFFFU};
        size_t i;

        for ( i = 0U; i < (sizeof(unknown) / sizeof(unknown[0])); ++i ) {
            uint8_t raw[REG_MAP_CH_CFG_LEN * 2U] = {0};

            modbus_slave_put_u16(&raw[0], unknown[i]);
            reg_map_ch_decode(raw, &decoded);
            CHECK(decoded.type == 0xFFU);
            CHECK(decoded.tc_type == CH_TC_TYPE_NONE);
        }
    }

    /* NaN / Inf 逐位通过编解码（校验会拒绝它们）。 */
    reg_map_ch_encode(&cfg, buf);
    modbus_slave_put_u16(&buf[4], 0x7FC0U);
    modbus_slave_put_u16(&buf[6], 0x0000U);
    reg_map_ch_decode(buf, &decoded);
    CHECK(decoded.linear_min != decoded.linear_min);

    reg_map_ch_encode(&cfg, buf);
    modbus_slave_put_u16(&buf[12], 0x7F80U);
    modbus_slave_put_u16(&buf[14], 0x0000U);
    reg_map_ch_decode(buf, &decoded);
    CHECK(float_to_bits(decoded.offset) == 0x7F800000U);

    reg_map_ch_encode(&cfg, buf);
    modbus_slave_put_u16(&buf[16], 0xFF80U);
    modbus_slave_put_u16(&buf[18], 0x0000U);
    reg_map_ch_decode(buf, &decoded);
    CHECK(float_to_bits(decoded.gain) == 0xFF800000U);
}

/*----------------------------------------------------------------------------*/
/* 子块读-改-写                                                               */
/*----------------------------------------------------------------------------*/

/**
 * @brief 在一个已编码块上覆盖一个寄存器，并解码结果。
 *
 * 复刻写流水线的机械步骤：编码当前值、覆盖帧、解码整块。语义校验由
 * config_validate() 执行；此处只验证布局，写流水线由板上 app_test 覆盖。
 */
static void merge_word(const ch_config_t* base,
                       uint16_t reg_off,
                       uint16_t word,
                       ch_config_t* out)
{
    uint8_t buf[REG_MAP_CH_CFG_LEN * 2U];

    reg_map_ch_encode(base, buf);
    modbus_slave_put_u16(&buf[2U * reg_off], word);
    reg_map_ch_decode(buf, out);
}

/**
 * @brief 在一个已编码块上覆盖一个浮点（两个寄存器）。
 */
static void merge_float(const ch_config_t* base,
                        uint16_t reg_off,
                        float value,
                        ch_config_t* out)
{
    uint8_t buf[REG_MAP_CH_CFG_LEN * 2U];
    uint8_t tmp[4];
    uint32_t bits = float_to_bits(value);

    reg_map_ch_encode(base, buf);
    modbus_slave_put_u16(&tmp[0], (uint16_t)(bits >> 16));
    modbus_slave_put_u16(&tmp[2], (uint16_t)(bits & 0xFFFFU));
    memcpy(&buf[2U * reg_off], tmp, sizeof(tmp));
    reg_map_ch_decode(buf, out);
}

static void test_subblock_merge(void)
{
    ch_config_t base = make_cfg((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K,
                                2U, 0.0f, 0.0f, 0.0f, 1.0f);
    ch_config_t got;
    ch_config_t want;

    /* 单寄存器写入保留每个未触碰的字段。 */
    merge_word(&base, 1U, 7U, &got);
    want           = base;
    want.rate_code = 7U;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    /* 写入类型会同时重映射 tc_type（解码归一化）。 */
    merge_word(&base, 0U, 8U, &got);
    want = make_cfg((uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, 2U,
                    0.0f, 0.0f, 0.0f, 1.0f);
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    merge_float(&base, 6U, -1.5f, &got);
    want        = base;
    want.offset = -1.5f;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    merge_float(&base, 8U, 2.5f, &got);
    want      = base;
    want.gain = 2.5f;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    base = make_cfg((uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U,
                    4.0f, 20.0f, 0.0f, 1.0f);
    merge_float(&base, 2U, 0.0f, &got);
    want            = base;
    want.linear_min = 0.0f;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    merge_float(&base, 4U, 100.0f, &got);
    want            = base;
    want.linear_max = 100.0f;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    /* 一个浮点的两半都必须经受住合并。 */
    merge_float(&base, 8U, bits_to_float(0x3FC00000U), &got);
    CHECK(got.gain == 1.5f);
    CHECK(got.offset == 0.0f);
    CHECK(got.linear_min == 4.0f);
    CHECK(got.linear_max == 20.0f);
}

/*----------------------------------------------------------------------------*/
/* 跨段穷举扫描                                                               */
/*----------------------------------------------------------------------------*/

static int model_check(reg_space_t space,
                       uint16_t start,
                       uint16_t count)
{
    uint32_t end;
    uint8_t ch;

    if ( (space == REG_SPACE_COIL) || (space == REG_SPACE_DISCRETE) ) {
        return MODEL_EX_01;
    }
    if ( count == 0U ) {
        return MODEL_EX_02;
    }

    end = (uint32_t)start + (uint32_t)count;
    if ( space == REG_SPACE_INPUT ) {
        uint32_t ch_end = (uint32_t)BOARD_CHANNEL_COUNT * 3U;

        if ( ((uint32_t)start < 27U) && (end <= 27U) ) {
            if ( !((ch_end < 24U) && ((uint32_t)start < 24U) && (end > ch_end)) ) {
                return MODEL_EX_NONE;
            }
        }
        for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
            uint32_t base = REG_MAP_CH_FRONTEND_BASE(ch);

            if ( (base <= (uint32_t)start) && (end <= (base + 2U)) ) {
                return MODEL_EX_NONE;
            }
        }
        return MODEL_EX_02;
    }

    if ( space == REG_SPACE_HOLDING ) {
        uint32_t cfg_end = (uint32_t)BOARD_CHANNEL_COUNT * 10U;
        uint32_t cal_end = 82U + ((uint32_t)BOARD_CHANNEL_COUNT * 16U);

        if ( ((uint32_t)start < cfg_end) && (end <= cfg_end) ) {
            return MODEL_EX_NONE;
        }
        if ( (start == 80U) && (count == 1U) ) {
            return MODEL_EX_NONE;
        }
        if ( (start == 81U) && (count == 1U) ) {
            return MODEL_EX_NONE;
        }
        if ( ((uint32_t)start >= 82U) && (end <= cal_end) ) {
            return MODEL_EX_NONE;
        }
    }
    return MODEL_EX_02;
}

static int code_of(modbus_slave_exception_t ex)
{
    if ( ex == MODBUS_SLAVE_EX_NONE ) {
        return MODEL_EX_NONE;
    }
    if ( ex == MODBUS_SLAVE_EX_ILLEGAL_FUNCTION ) {
        return MODEL_EX_01;
    }
    return MODEL_EX_02;
}

static void test_span_exhaustive(void)
{
    int space;
    uint32_t start;
    uint32_t count;

    for ( space = 0; space < 4; ++space ) {
        for ( start = 0U; start < 270U; ++start ) {
            for ( count = 1U; count <= REG_MAP_HOLDING_LEN; ++count ) {
                const reg_span_t* span = NULL;
                modbus_slave_exception_t ex;

                ex = reg_map_check((reg_space_t)space, (uint16_t)start,
                                   (uint16_t)count, &span);
                if ( code_of(ex)
                     != model_check((reg_space_t)space, (uint16_t)start,
                                    (uint16_t)count) ) {
                    CHECK(0);
                    printf("  space=%d start=%u count=%u ex=%d\n",
                           space, (unsigned)start, (unsigned)count, (int)ex);
                } else {
                    CHECK(1);
                }

                if ( ex == MODBUS_SLAVE_EX_NONE ) {
                    CHECK(span != NULL);
                    if ( span != NULL ) {
                        CHECK(span->space == (reg_space_t)space);
                        CHECK(span->base <= start);
                        CHECK((start + count) <= ((uint32_t)span->base + span->n));
                    }
                }
            }
        }
    }

    /* 零长度请求永不命中。 */
    CHECK(reg_map_check(REG_SPACE_HOLDING, 0U, 0U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_DEV_BASE, 0U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);

    /* 设备寄存器是独立单跨度，不允许跨入解锁区；配置区进入设备区同样拒绝。 */
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_DEV_BASE, 2U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_DEV_BASE - 1U, 2U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);

    /* 输入区紧凑连续：整段读取成功，跨通道/通道到系统区均成功，越界拒绝。 */
    CHECK(reg_map_check(REG_SPACE_INPUT, 0U, REG_MAP_INPUT_LEN, NULL)
          == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_check(REG_SPACE_INPUT, REG_MAP_FRONTEND_END, 1U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_INPUT, REG_MAP_INPUT_LEN - 1U, 2U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_INPUT, 23U, 4U, NULL)
          == MODBUS_SLAVE_EX_NONE);

    /* 线圈和离散输入空间根本没有数据空间（因此永远不会报告命中的段）。 */
    CHECK(reg_map_check(REG_SPACE_COIL, 0U, 1U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_FUNCTION);
    CHECK(reg_map_check(REG_SPACE_DISCRETE, 0U, 1U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_FUNCTION);
}

/** @brief 配置、校准与设备为单跨度，通道字段为 0xFF；前端携带通道号。 */
static void test_span_identity(void)
{
    const reg_span_t* span = NULL;
    uint16_t cfg_len       = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_CFG_LEN);
    uint16_t cal_len       = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_CAL_LEN);

    CHECK(reg_map_check(REG_SPACE_HOLDING, 0U, cfg_len, &span) == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CFG));
    CHECK((span != NULL) && (span->base == 0U));
    CHECK((span != NULL) && (span->n == (uint16_t)(BOARD_POSITION_COUNT * REG_MAP_CH_CFG_LEN)));
    CHECK((span != NULL) && (span->channel == 0xFFU));
    if ( BOARD_CHANNEL_COUNT >= 2U ) {
        CHECK(reg_map_check(REG_SPACE_HOLDING, 5U, REG_MAP_CH_CFG_LEN, &span)
              == MODBUS_SLAVE_EX_NONE);
        CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CFG));
        CHECK((span != NULL) && (span->channel == 0xFFU));
    }

    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_DEV_BASE, 1U, &span)
          == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_DEV));
    CHECK((span != NULL) && (span->base == REG_MAP_DEV_BASE));
    CHECK((span != NULL) && (span->n == 1U));
    CHECK((span != NULL) && (span->channel == 0xFFU));
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_UNLOCK_BASE, 1U, &span)
          == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_UNLOCK));
    CHECK((span != NULL) && (span->channel == 0xFFU));

    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_CAL_BASE, cal_len, &span)
          == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CAL));
    CHECK((span != NULL) && (span->base == REG_MAP_CAL_BASE));
    CHECK((span != NULL) && (span->n == (uint16_t)(BOARD_POSITION_COUNT * REG_MAP_CH_CAL_LEN)));
    CHECK((span != NULL) && (span->channel == 0xFFU));
    if ( BOARD_CHANNEL_COUNT >= 2U ) {
        CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_CAL_BASE, 32U, &span)
              == MODBUS_SLAVE_EX_NONE);
        CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CAL));
        CHECK((span != NULL) && (span->channel == 0xFFU));
    }

#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    CHECK(reg_map_check(REG_SPACE_HOLDING, 0U, 80U, &span) == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CFG));
    CHECK((span != NULL) && (span->channel == 0xFFU));
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_CAL_BASE, 128U, &span)
          == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CAL));
    CHECK((span != NULL) && (span->channel == 0xFFU));
#else
    CHECK(reg_map_check(REG_SPACE_HOLDING, 0U, 80U, &span)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_CAL_BASE, 128U, &span)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
#endif

    CHECK(reg_map_check(REG_SPACE_INPUT, 0U, REG_MAP_INPUT_LEN, &span)
          == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_INPUT));
    CHECK((span != NULL) && (span->base == 0U));
    CHECK((span != NULL) && (span->n == REG_MAP_INPUT_LEN));
    CHECK((span != NULL) && (span->channel == 0xFFU));
    CHECK(reg_map_check(REG_SPACE_INPUT, REG_MAP_SYS_BASE, REG_MAP_SYS_LEN, &span)
          == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_INPUT));
    CHECK((span != NULL) && (span->channel == 0xFFU));
}

/*----------------------------------------------------------------------------*/
/* 工厂区跨度与锁定范围                                                        */
/*----------------------------------------------------------------------------*/

static void test_factory_spans(void)
{
    const reg_span_t* span = NULL;
    uint16_t base;
    uint8_t ch;

    CHECK(REG_MAP_CH_CFG_LEN == 10U);
    CHECK(REG_MAP_DEV_BASE == 80U);
    CHECK(REG_MAP_UNLOCK_BASE == 81U);
    CHECK(REG_MAP_CAL_BASE == 82U);
    CHECK(REG_MAP_CAL_SLOT_LEN == 4U);
    CHECK(REG_MAP_CH_CAL_LEN == 16U);
    CHECK(REG_MAP_HOLDING_LEN == 210U);
    CHECK(REG_MAP_FRONTEND_BASE == 27U);
    CHECK(REG_MAP_FRONTEND_END == 43U);
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_UNLOCK_BASE, 1U, &span)
          == MODBUS_SLAVE_EX_NONE);
    CHECK((span != NULL) && (span->kind == REG_SPAN_UNLOCK));
    CHECK((span != NULL) && (span->channel == 0xFFU));
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_DEV_BASE, 2U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_UNLOCK_BASE, 2U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, 0U, REG_MAP_DEV_BASE + 1U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_DEV_BASE - 1U, 2U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);

    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        base = (uint16_t)(REG_MAP_CH_CFG_LEN * ch);
        CHECK(reg_map_check(REG_SPACE_HOLDING, base, REG_MAP_CH_CFG_LEN, &span)
              == MODBUS_SLAVE_EX_NONE);
        CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CFG));
        CHECK((span != NULL) && (span->channel == 0xFFU));
        if ( (uint8_t)(ch + 1U) < BOARD_CHANNEL_COUNT ) {
            CHECK(reg_map_check(REG_SPACE_HOLDING, (uint16_t)(base + 9U), 2U, NULL)
                  == MODBUS_SLAVE_EX_NONE);
        } else {
            CHECK(reg_map_check(REG_SPACE_HOLDING, (uint16_t)(base + 9U), 2U, NULL)
                  == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        }

        base = REG_MAP_CH_CAL_BASE(ch);
        CHECK(reg_map_check(REG_SPACE_HOLDING, base, REG_MAP_CH_CAL_LEN, &span)
              == MODBUS_SLAVE_EX_NONE);
        CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CAL));
        CHECK((span != NULL) && (span->channel == 0xFFU));
        CHECK(reg_map_check(REG_SPACE_HOLDING, (uint16_t)(base + 15U), 1U, NULL)
              == MODBUS_SLAVE_EX_NONE);
        if ( (uint8_t)(ch + 1U) < BOARD_CHANNEL_COUNT ) {
            CHECK(reg_map_check(REG_SPACE_HOLDING, (uint16_t)(base + 14U), 4U, &span)
                  == MODBUS_SLAVE_EX_NONE);
            CHECK((span != NULL) && (span->kind == REG_SPAN_CH_CAL));
            CHECK((span != NULL) && (span->channel == 0xFFU));
        } else {
            CHECK(reg_map_check(REG_SPACE_HOLDING, (uint16_t)(base + 14U), 4U, NULL)
                  == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        }

        base = REG_MAP_CH_FRONTEND_BASE(ch);
        CHECK(reg_map_check(REG_SPACE_INPUT, base, 2U, &span)
              == MODBUS_SLAVE_EX_NONE);
        CHECK((span != NULL) && (span->kind == REG_SPAN_FRONTEND));
        CHECK((span != NULL) && (span->channel == ch));
        CHECK(reg_map_check(REG_SPACE_INPUT, (uint16_t)(base + 1U), 2U, NULL)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }

    for ( ch = (uint8_t)BOARD_CHANNEL_COUNT; ch < BOARD_POSITION_COUNT; ++ch ) {
        base = (uint16_t)(REG_MAP_CH_CFG_LEN * ch);
        CHECK(reg_map_check(REG_SPACE_HOLDING, base, 1U, NULL)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        base = REG_MAP_CH_CAL_BASE(ch);
        CHECK(reg_map_check(REG_SPACE_HOLDING, base, 1U, NULL)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        base = REG_MAP_CH_FRONTEND_BASE(ch);
        CHECK(reg_map_check(REG_SPACE_INPUT, base, 1U, NULL)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }

#if BOARD_CHANNEL_COUNT < BOARD_POSITION_COUNT
    {
        uint16_t cfg_end = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_CFG_LEN);
        uint16_t cal_end = (uint16_t)(REG_MAP_CAL_BASE
                                      + (BOARD_CHANNEL_COUNT * REG_MAP_CH_CAL_LEN));

        CHECK(reg_map_check(REG_SPACE_HOLDING, (uint16_t)(cfg_end - 1U), 2U, NULL)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_check(REG_SPACE_HOLDING, (uint16_t)(cal_end - 1U), 2U, NULL)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }
#endif

    CHECK(reg_map_check(REG_SPACE_HOLDING, 209U, 2U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, 210U, 1U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, REG_MAP_HOLDING_LEN + 4U, 1U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, 65535U, 1U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_HOLDING, 1U, 65535U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_INPUT, 26U, 2U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_INPUT, 27U, 16U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_check(REG_SPACE_INPUT, 43U, 1U, NULL)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);

    CHECK(!reg_map_cal_touches(REG_SPACE_HOLDING, REG_MAP_UNLOCK_BASE, 1U));
    CHECK(reg_map_cal_touches(REG_SPACE_HOLDING, REG_MAP_UNLOCK_BASE, 2U));
    CHECK(reg_map_cal_touches(REG_SPACE_HOLDING, REG_MAP_CAL_BASE, 1U));
    CHECK(reg_map_cal_touches(REG_SPACE_HOLDING, 209U, 1U));
    CHECK(!reg_map_cal_touches(REG_SPACE_HOLDING, 210U, 1U));
    CHECK(!reg_map_cal_touches(REG_SPACE_INPUT, 0U, 27U));
    CHECK(reg_map_cal_touches(REG_SPACE_INPUT, 0U, 28U));
    CHECK(reg_map_cal_touches(REG_SPACE_INPUT, 27U, 1U));
    CHECK(reg_map_cal_touches(REG_SPACE_INPUT, 42U, 1U));
    CHECK(!reg_map_cal_touches(REG_SPACE_INPUT, 43U, 1U));
    CHECK(!reg_map_cal_touches(REG_SPACE_INPUT, 27U, 0U));
    CHECK(!reg_map_cal_touches(REG_SPACE_COIL, 27U, 1U));
}

/*----------------------------------------------------------------------------*/
/* 保持寄存器读取范围                                                         */
/*----------------------------------------------------------------------------*/

static void test_holding_read_check(void)
{
#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    /* 组合跨区用例针对默认满配 8 通道；少通道 SKU 触及未装配区须返回 EX02。 */
    CHECK(reg_map_holding_read_check(0U, 82U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read_check(REG_MAP_CAL_BASE, 128U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read_check(0U, 125U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read_check(0U, 210U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read_check(209U, 1U) == MODBUS_SLAVE_EX_NONE);
#else
    CHECK(reg_map_holding_read_check(0U, 82U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(REG_MAP_CAL_BASE, 128U)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(0U, 125U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(0U, 210U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(209U, 1U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
#endif

    CHECK(reg_map_holding_read_check(REG_MAP_DEV_BASE, 3U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read_check(0U, 0U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(209U, 2U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(0U, 211U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(1U, 65535U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(210U, 1U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read_check(REG_MAP_DEV_BASE, 2U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read_check(REG_MAP_UNLOCK_BASE, 2U) == MODBUS_SLAVE_EX_NONE);

#if BOARD_CHANNEL_COUNT < BOARD_POSITION_COUNT
    {
        uint16_t cfg_end = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_CFG_LEN);
        uint16_t cal_end = (uint16_t)(REG_MAP_CAL_BASE
                                      + (BOARD_CHANNEL_COUNT * REG_MAP_CH_CAL_LEN));

        CHECK(reg_map_holding_read_check(0U, cfg_end) == MODBUS_SLAVE_EX_NONE);
        CHECK(reg_map_holding_read_check(cfg_end, 1U)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_read_check((uint16_t)(cfg_end - 1U), 2U)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_read_check(cal_end, 1U)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_read_check((uint16_t)(cal_end - 1U), 2U)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }
#endif
}

/*----------------------------------------------------------------------------*/
/* 工厂校准与前端寄存器编解码                                                  */
/*----------------------------------------------------------------------------*/

static void test_cal_codec(void)
{
    static const float k[CH_CAL_SLOT_COUNT] = {0.5f, 0.75f, 1.25f, 2.0f};
    static const float b[CH_CAL_SLOT_COUNT] = {1.0f, -2.0f, 3.0f, -4.0f};
    ch_cal_t cal;
    ch_cal_t decoded;
    uint8_t buf[REG_MAP_CH_CAL_LEN * 2U];
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        cal.k[slot] = k[slot];
        cal.b[slot] = b[slot];
    }
    reg_map_cal_encode(&cal, buf);
    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        uint32_t k_bits = float_to_bits(k[slot]);
        uint32_t b_bits = float_to_bits(b[slot]);
        uint16_t off    = (uint16_t)(4U * slot);

        CHECK(modbus_slave_get_u16(&buf[2U * off]) == (uint16_t)(k_bits >> 16));
        CHECK(modbus_slave_get_u16(&buf[2U * off + 2U])
              == (uint16_t)(k_bits & 0xFFFFU));
        CHECK(modbus_slave_get_u16(&buf[2U * off + 4U]) == (uint16_t)(b_bits >> 16));
        CHECK(modbus_slave_get_u16(&buf[2U * off + 6U])
              == (uint16_t)(b_bits & 0xFFFFU));
    }
    reg_map_cal_decode(buf, &decoded);
    CHECK(memcmp(&cal, &decoded, sizeof(cal)) == 0);

    /* 映射层逐位透传 NaN/Inf；语义限幅由 ch_cal_validate() 在边界执行。 */
    cal.k[0] = bits_to_float(0x7FC00000U);
    cal.b[0] = bits_to_float(0x7F800000U);
    cal.k[1] = bits_to_float(0xFF800000U);
    reg_map_cal_encode(&cal, buf);
    reg_map_cal_decode(buf, &decoded);
    CHECK(float_to_bits(decoded.k[0]) == 0x7FC00000U);
    CHECK(float_to_bits(decoded.b[0]) == 0x7F800000U);
    CHECK(float_to_bits(decoded.k[1]) == 0xFF800000U);
}

static void test_frontend_layout(void)
{
    float frontend[BOARD_CHANNEL_COUNT];
    uint8_t buf[REG_MAP_FRONTEND_CH_LEN * 2U];
    uint16_t base;
    uint32_t bits;
    uint8_t ch;

    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        frontend[ch] = ((float)ch * 3.0f) + 0.25f;
        base         = REG_MAP_CH_FRONTEND_BASE(ch);
        bits         = float_to_bits(frontend[ch]);
        reg_map_frontend_encode(frontend, base, 2U, buf);
        CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(bits >> 16));
        CHECK(modbus_slave_get_u16(&buf[2]) == (uint16_t)(bits & 0xFFFFU));
        reg_map_frontend_encode(frontend, base, 1U, buf);
        CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(bits >> 16));
        reg_map_frontend_encode(frontend, (uint16_t)(base + 1U), 1U, buf);
        CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(bits & 0xFFFFU));
    }
    frontend[0] = float_quiet_nan();
    reg_map_frontend_encode(frontend, REG_MAP_FRONTEND_BASE, 2U, buf);
    CHECK(modbus_slave_get_u16(&buf[0]) == 0x7FC0U);
    CHECK(modbus_slave_get_u16(&buf[2]) == 0x0000U);
}

/*----------------------------------------------------------------------------*/
/* 输入寄存器读取范围                                                         */
/*----------------------------------------------------------------------------*/

static void test_input_read_check(void)
{
#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    /* 组合跨区用例针对默认满配 8 通道；少通道 SKU 触及未装配区须返回 EX02。 */
    CHECK(reg_map_input_read_check(0U, 43U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_input_read_check(26U, 2U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_input_read_check(27U, 4U) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_input_read_check(42U, 1U) == MODBUS_SLAVE_EX_NONE);
#else
    CHECK(reg_map_input_read_check(0U, 43U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read_check(26U, 2U) == MODBUS_SLAVE_EX_NONE);
#if BOARD_CHANNEL_COUNT >= 2U
    CHECK(reg_map_input_read_check(27U, 4U) == MODBUS_SLAVE_EX_NONE);
#else
    CHECK(reg_map_input_read_check(27U, 4U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
#endif
    CHECK(reg_map_input_read_check(42U, 1U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
#endif

    CHECK(reg_map_input_read_check(0U, 0U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read_check(43U, 1U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read_check(0U, 44U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read_check(1U, 65535U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read_check(26U, 3U) == MODBUS_SLAVE_EX_NONE);

#if BOARD_CHANNEL_COUNT < BOARD_POSITION_COUNT
    {
        uint16_t ch_end       = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_IN_STRIDE);
        uint16_t frontend_end = (uint16_t)(REG_MAP_FRONTEND_BASE
                                           + (BOARD_CHANNEL_COUNT * REG_MAP_FRONTEND_CH_LEN));

        CHECK(reg_map_input_read_check(0U, ch_end) == MODBUS_SLAVE_EX_NONE);
        CHECK(reg_map_input_read_check(ch_end, 1U) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_input_read_check((uint16_t)(ch_end - 1U), 2U)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_input_read_check(REG_MAP_FRONTEND_BASE, 2U) == MODBUS_SLAVE_EX_NONE);
        CHECK(reg_map_input_read_check(frontend_end, 1U)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_input_read_check((uint16_t)(frontend_end - 1U), 2U)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }
#endif
}

/*----------------------------------------------------------------------------*/
/* 输入区布局                                                                 */
/*----------------------------------------------------------------------------*/

static uint16_t expect_input_word(const float* value,
                                  const uint16_t* status,
                                  float cjc_temp,
                                  uint16_t fault_word,
                                  uint16_t addr)
{
    if ( addr < REG_MAP_SYS_BASE ) {
        uint16_t ch  = (uint16_t)(addr / REG_MAP_CH_IN_STRIDE);
        uint16_t off = (uint16_t)(addr % REG_MAP_CH_IN_STRIDE);

        if ( off == 0U ) {
            return (uint16_t)(float_to_bits(value[ch]) >> 16);
        }
        if ( off == 1U ) {
            return (uint16_t)(float_to_bits(value[ch]) & 0xFFFFU);
        }
        return status[ch];
    }
    if ( addr == REG_MAP_SYS_BASE ) {
        return (uint16_t)(float_to_bits(cjc_temp) >> 16);
    }
    if ( addr == (REG_MAP_SYS_BASE + 1U) ) {
        return (uint16_t)(float_to_bits(cjc_temp) & 0xFFFFU);
    }
    if ( addr == (REG_MAP_SYS_BASE + 2U) ) {
        return fault_word;
    }
    return 0U;
}

static void test_input_layout(void)
{
    float value[BOARD_CHANNEL_COUNT];
    uint16_t status[BOARD_CHANNEL_COUNT];
    float cjc_temp;
    uint16_t fault_word;
    uint8_t buf[REG_MAP_INPUT_LEN * 2U];
    const reg_span_t* span;
    uint16_t i;
    uint16_t start;
    uint16_t count;

    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        value[i]  = (float)(i + 1U) * 1.5f;
        status[i] = (uint16_t)(100U + i);
    }
    cjc_temp   = -12.5f;
    fault_word = 0x000FU;

    /* 整段一次 reg_map_check + 一次 encode 覆盖全部 27 个地址。 */
    CHECK(reg_map_check(REG_SPACE_INPUT, 0U, REG_MAP_INPUT_LEN, &span)
          == MODBUS_SLAVE_EX_NONE);
    reg_map_input_encode(value, status, cjc_temp, fault_word,
                         0U, REG_MAP_INPUT_LEN, buf);
    for ( i = 0U; i < REG_MAP_INPUT_LEN; ++i ) {
        if ( modbus_slave_get_u16(&buf[2U * i])
             != expect_input_word(value, status, cjc_temp, fault_word, i) ) {
            CHECK(0);
            printf("  addr=%u got=%u want=%u\n", (unsigned)i,
                   (unsigned)modbus_slave_get_u16(&buf[2U * i]),
                   (unsigned)expect_input_word(value, status, cjc_temp,
                                               fault_word, i));
        } else {
            CHECK(1);
        }
    }

    /* 对照手工拆分字的抽查（通道块 3 寄存器、系统区 24..26）。 */
    CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(float_to_bits(1.5f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[2]) == (uint16_t)(float_to_bits(1.5f) & 0xFFFFU));
    CHECK(modbus_slave_get_u16(&buf[4]) == 100U);        /* ch1 状态，地址 2 */
    CHECK(modbus_slave_get_u16(&buf[5U * 2U]) == 101U);  /* ch2 状态，地址 5 */
    CHECK(modbus_slave_get_u16(&buf[23U * 2U]) == 107U); /* ch8 状态，地址 23 */
    CHECK(modbus_slave_get_u16(&buf[24U * 2U]) == (uint16_t)(float_to_bits(-12.5f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[25U * 2U]) == (uint16_t)(float_to_bits(-12.5f) & 0xFFFFU));
    CHECK(modbus_slave_get_u16(&buf[26U * 2U]) == 0x000FU);

    /* 全部连续子区间（含跨通道边界、通道到系统区）均须成功且组装一致。 */
    for ( start = 0U; start < REG_MAP_INPUT_LEN; ++start ) {
        for ( count = 1U; (uint16_t)(start + count) <= REG_MAP_INPUT_LEN; ++count ) {
            CHECK(reg_map_check(REG_SPACE_INPUT, start, count, &span)
                  == MODBUS_SLAVE_EX_NONE);
        }
    }

    /* 跨通道边界：ch1 状态 + ch2 测量值高字。 */
    CHECK(reg_map_check(REG_SPACE_INPUT, 2U, 2U, &span) == MODBUS_SLAVE_EX_NONE);
    reg_map_input_encode(value, status, cjc_temp, fault_word, 2U, 2U, buf);
    for ( i = 2U; i < 4U; ++i ) {
        CHECK(modbus_slave_get_u16(&buf[2U * (i - 2U)])
              == expect_input_word(value, status, cjc_temp, fault_word, i));
    }

    /* 通道到系统区：ch8 状态 + 冷端温度 + 故障字。 */
    CHECK(reg_map_check(REG_SPACE_INPUT, 23U, 4U, &span) == MODBUS_SLAVE_EX_NONE);
    reg_map_input_encode(value, status, cjc_temp, fault_word, 23U, 4U, buf);
    for ( i = 23U; i < 27U; ++i ) {
        CHECK(modbus_slave_get_u16(&buf[2U * (i - 23U)])
              == expect_input_word(value, status, cjc_temp, fault_word, i));
    }

    /* 系统块独立读取。 */
    CHECK(reg_map_check(REG_SPACE_INPUT, REG_MAP_SYS_BASE, REG_MAP_SYS_LEN, &span)
          == MODBUS_SLAVE_EX_NONE);
    reg_map_input_encode(value, status, cjc_temp, fault_word,
                         REG_MAP_SYS_BASE, REG_MAP_SYS_LEN, buf);
    for ( i = REG_MAP_SYS_BASE; i < REG_MAP_INPUT_LEN; ++i ) {
        CHECK(modbus_slave_get_u16(&buf[2U * (i - REG_MAP_SYS_BASE)])
              == expect_input_word(value, status, cjc_temp, fault_word, i));
    }
}

/*----------------------------------------------------------------------------*/
/* 故障测量值规范 NaN                                                         */
/*----------------------------------------------------------------------------*/

static void test_invalid_measure_nan(void)
{
    float value[BOARD_CHANNEL_COUNT];
    uint16_t status[BOARD_CHANNEL_COUNT];
    uint8_t buf[REG_MAP_CH_IN_LEN * 2U];
    const reg_span_t* span;
    float nan_value = float_quiet_nan();
    uint16_t i;

    /* 辅助生成的 NaN 位型精确等于规范值，不依赖 NAN 宏变体。 */
    CHECK(float_to_bits(nan_value) == FLOAT_QUIET_NAN_BITS);
    CHECK(float_to_bits(nan_value) == 0x7FC00000U);

    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        value[i]  = nan_value;
        status[i] = (uint16_t)(i + 1U); /* 覆盖状态 1..8 全部非零码 */
    }

    /* 每个非零状态都经 reg_map 原样透传为高字 0x7FC0、低字 0x0000。 */
    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        uint16_t base = (uint16_t)(i * REG_MAP_CH_IN_STRIDE);

        CHECK(reg_map_check(REG_SPACE_INPUT, base, REG_MAP_CH_IN_LEN, &span)
              == MODBUS_SLAVE_EX_NONE);
        reg_map_input_encode(value, status, 0.0f, 0U, base,
                             REG_MAP_CH_IN_LEN, buf);
        CHECK(modbus_slave_get_u16(&buf[0]) == 0x7FC0U);
        CHECK(modbus_slave_get_u16(&buf[2]) == 0x0000U);
        CHECK(modbus_slave_get_u16(&buf[4]) == status[i]);
    }
}

/*----------------------------------------------------------------------------*/
/* 故障字                                                                     */
/*----------------------------------------------------------------------------*/

static void test_fault_word(void)
{
    CHECK(reg_map_fault_word(1U, 0U) == 0x0000U);
    CHECK(reg_map_fault_word(0U, 0U) == REG_MAP_FAULT_CJC);
    CHECK(reg_map_fault_word(0U, 0x000EU) == 0x000FU);
    CHECK(reg_map_fault_word(1U, 0x000EU) == 0x000EU);

    /* b3 以上的位是保留位，永远不会出现。 */
    CHECK(reg_map_fault_word(1U, 0xFFFFU) == 0x000EU);
    CHECK(reg_map_fault_word(0U, 0xFFFFU) == 0x000FU);
}

int main(void)
{
    test_roundtrip();
    test_codec_words();
    test_subblock_merge();
    test_span_exhaustive();
    test_span_identity();
    test_factory_spans();
    test_holding_read_check();
    test_input_read_check();
    test_cal_codec();
    test_frontend_layout();
    test_input_layout();
    test_invalid_measure_nan();
    test_fault_word();

    printf("%d checks, %d failures\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}
