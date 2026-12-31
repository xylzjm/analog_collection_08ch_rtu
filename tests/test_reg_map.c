/* SPDX-License-Identifier: MIT */

/**
 * @file test_reg_map.c
 * @brief reg_map 纯逻辑的宿主测试：几何、读写、写定位、子区间合并与故障字。
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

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
        checks++;                                                  \
        if ( !(cond) ) {                                           \
            failures++;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while ( 0 )

/* 未写入定位结果的哨兵标记，用于验证失败时不修改 out。 */
#define LOCATE_SENTINEL_KIND    REG_MAP_WRITE_DEV
#define LOCATE_SENTINEL_CHANNEL 0xA5U
#define LOCATE_SENTINEL_OFFSET  0x5A5AU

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

static ch_cal_t make_cal(float k0,
                         float k1,
                         float k2,
                         float k3,
                         float b0,
                         float b1,
                         float b2,
                         float b3)
{
    ch_cal_t cal;

    cal.k[0] = k0;
    cal.k[1] = k1;
    cal.k[2] = k2;
    cal.k[3] = k3;
    cal.b[0] = b0;
    cal.b[1] = b1;
    cal.b[2] = b2;
    cal.b[3] = b3;
    return cal;
}

/** @brief 按位重建 float，保留 NaN/Inf 位型。 */
static float bits_to_float(uint32_t bits)
{
    float value;

    memcpy(&value, &bits, sizeof(value));
    return value;
}

/** @brief 提取 float 位型，不做数值转换。 */
static uint32_t float_to_bits(float value)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static reg_map_write_t sentinel_write(void)
{
    reg_map_write_t out;

    out.kind    = LOCATE_SENTINEL_KIND;
    out.channel = LOCATE_SENTINEL_CHANNEL;
    out.offset  = LOCATE_SENTINEL_OFFSET;
    return out;
}

static int write_equal(const reg_map_write_t* a,
                       const reg_map_write_t* b)
{
    return (a->kind == b->kind) && (a->channel == b->channel) && (a->offset == b->offset);
}

/*----------------------------------------------------------------------------*/
/* 独立参考模型                                                               */
/*----------------------------------------------------------------------------*/

static modbus_slave_exception_t model_holding_read(uint16_t start,
                                                   uint16_t count)
{
    uint32_t end     = (uint32_t)start + (uint32_t)count;
    uint32_t cfg_end = (uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_CFG_LEN;
    uint32_t cal_end = (uint32_t)REG_MAP_CAL_BASE
                       + ((uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_CAL_LEN);

    if ( (count == 0U) || (end > (uint32_t)REG_MAP_HOLDING_LEN) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( (cfg_end < (uint32_t)REG_MAP_DEV_BASE)
         && ((uint32_t)start < (uint32_t)REG_MAP_DEV_BASE)
         && (end > cfg_end) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( (cal_end < (uint32_t)REG_MAP_HOLDING_LEN)
         && ((uint32_t)start < (uint32_t)REG_MAP_HOLDING_LEN)
         && (end > cal_end) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    return MODBUS_SLAVE_EX_NONE;
}

static modbus_slave_exception_t model_input_read(uint16_t start,
                                                 uint16_t count)
{
    uint32_t end          = (uint32_t)start + (uint32_t)count;
    uint32_t ch_end       = (uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_IN_STRIDE;
    uint32_t frontend_end = (uint32_t)REG_MAP_FRONTEND_BASE
                            + ((uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_FRONTEND_CH_LEN);

    if ( (count == 0U) || (end > (uint32_t)REG_MAP_FRONTEND_END) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( (ch_end < (uint32_t)REG_MAP_SYS_BASE)
         && ((uint32_t)start < (uint32_t)REG_MAP_SYS_BASE)
         && (end > ch_end) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( (frontend_end < (uint32_t)REG_MAP_FRONTEND_END)
         && ((uint32_t)start < (uint32_t)REG_MAP_FRONTEND_END)
         && (end > frontend_end) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    return MODBUS_SLAVE_EX_NONE;
}

static modbus_slave_exception_t model_write_locate(uint16_t start,
                                                   uint16_t count,
                                                   bool cal_unlocked,
                                                   reg_map_write_t* out)
{
    uint32_t end     = (uint32_t)start + (uint32_t)count;
    uint32_t cfg_end = (uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_CFG_LEN;
    uint32_t cal_end = (uint32_t)REG_MAP_CAL_BASE
                       + ((uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_CAL_LEN);

    if ( !cal_unlocked && (count != 0U) && ((uint32_t)start < (uint32_t)REG_MAP_HOLDING_LEN)
         && (end > (uint32_t)REG_MAP_CAL_BASE) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( (count == 0U) || (end > (uint32_t)REG_MAP_HOLDING_LEN) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( (uint32_t)start < (uint32_t)REG_MAP_DEV_BASE ) {
        uint32_t ch_first = (uint32_t)start / (uint32_t)REG_MAP_CH_CFG_LEN;
        uint32_t ch_last  = (end - 1U) / (uint32_t)REG_MAP_CH_CFG_LEN;

        if ( (end > cfg_end) || (ch_first != ch_last) ) {
            return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
        }
        out->kind    = REG_MAP_WRITE_CH_CFG;
        out->channel = (uint8_t)ch_first;
        out->offset  = (uint16_t)((uint32_t)start % (uint32_t)REG_MAP_CH_CFG_LEN);
        return MODBUS_SLAVE_EX_NONE;
    }
    if ( (start == REG_MAP_DEV_BASE) && (count == 1U) ) {
        out->kind    = REG_MAP_WRITE_DEV;
        out->channel = 0xFFU;
        out->offset  = 0U;
        return MODBUS_SLAVE_EX_NONE;
    }
    if ( (start == REG_MAP_UNLOCK_BASE) && (count == 1U) ) {
        out->kind    = REG_MAP_WRITE_UNLOCK;
        out->channel = 0xFFU;
        out->offset  = 0U;
        return MODBUS_SLAVE_EX_NONE;
    }
    if ( (uint32_t)start >= (uint32_t)REG_MAP_CAL_BASE ) {
        uint32_t rel      = (uint32_t)start - (uint32_t)REG_MAP_CAL_BASE;
        uint32_t ch_first = rel / (uint32_t)REG_MAP_CH_CAL_LEN;
        uint32_t ch_last  = (rel + (uint32_t)count - 1U) / (uint32_t)REG_MAP_CH_CAL_LEN;

        if ( (end > cal_end) || (ch_first != ch_last) ) {
            return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
        }
        out->kind    = REG_MAP_WRITE_CH_CAL;
        out->channel = (uint8_t)ch_first;
        out->offset  = (uint16_t)(rel % (uint32_t)REG_MAP_CH_CAL_LEN);
        return MODBUS_SLAVE_EX_NONE;
    }
    return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
}

/*----------------------------------------------------------------------------*/
/* 配置编解码往返与字布局                                                     */
/*----------------------------------------------------------------------------*/

static void test_roundtrip(void)
{
    /* 输入已归一化：decode(encode(x)) 必须逐字节复现 x，
     * 语义归一化由 channel_rules 完成。 */
    static const ch_config_t cases[] = {
        {(uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 2U, 0.0f, 0.0f, 0.0f, 1.0f},
        {(uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_B, 12U, 0.0f, 0.0f, 0.125f, 0.99f},
        {(uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, 0U, 0.0f, 0.0f, -0.5f, 1.005f},
        {(uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 7U, 4.0f, 20.0f, 0.0f, 1.0f},
        {(uint8_t)CH_TYPE_0_10V, CH_TC_TYPE_NONE, 3U, -10.0f, 10.0f, 1.5f, 2.5f}};
    ch_config_t cfgs[BOARD_CHANNEL_COUNT];
    ch_cal_t cals[BOARD_CHANNEL_COUNT];
    reg_map_holding_view_t view;
    ch_config_t zero_cfg = {0};
    size_t i;

    memset(cfgs, 0, sizeof(cfgs));
    memset(cals, 0, sizeof(cals));
    view.cfg          = cfgs;
    view.cal          = cals;
    view.dev_addr     = REG_MAP_DEFAULT_DEV_ADDR;
    view.cal_unlocked = 0U;

    for ( i = 0U; i < (sizeof(cases) / sizeof(cases[0])); ++i ) {
        ch_config_t decoded;
        uint8_t buf[REG_MAP_CH_CFG_LEN * 2U];
        uint8_t again[REG_MAP_CH_CFG_LEN * 2U];

        cfgs[0] = cases[i];
        CHECK(reg_map_holding_read(&view, 0U, REG_MAP_CH_CFG_LEN, buf)
              == MODBUS_SLAVE_EX_NONE);
        reg_map_ch_merge(&zero_cfg, 0U, buf, REG_MAP_CH_CFG_LEN, &decoded);
        CHECK(memcmp(&cases[i], &decoded, sizeof(decoded)) == 0);

        /* 往返后再次编码仍须保持总线字节不变。 */
        cfgs[0] = decoded;
        CHECK(reg_map_holding_read(&view, 0U, REG_MAP_CH_CFG_LEN, again)
              == MODBUS_SLAVE_EX_NONE);
        CHECK(memcmp(buf, again, sizeof(buf)) == 0);
    }

    /* 验证通道 1 的独立寻址与配置解码。 */
    if ( BOARD_CHANNEL_COUNT >= 2U ) {
        uint8_t all_buf[20U];

        cfgs[0] = cases[0];
        cfgs[1] = cases[4];
        CHECK(reg_map_holding_read(&view, 0U, 20U, all_buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(reg_map_holding_read(&view, REG_MAP_CH_CFG_LEN, REG_MAP_CH_CFG_LEN, all_buf)
              == MODBUS_SLAVE_EX_NONE);
        reg_map_ch_merge(&zero_cfg, 0U, all_buf, REG_MAP_CH_CFG_LEN, &cfgs[0]);
        CHECK(memcmp(&cfgs[0], &cases[4], sizeof(cfgs[0])) == 0);
    }
}

static void test_codec_words(void)
{
    ch_config_t cfg[BOARD_CHANNEL_COUNT];
    ch_cal_t cal[BOARD_CHANNEL_COUNT];
    reg_map_holding_view_t view;
    ch_config_t decoded;
    ch_config_t zero_cfg = {0};
    uint8_t buf[REG_MAP_CH_CFG_LEN * 2U];
    uint16_t code;

    memset(cal, 0, sizeof(cal));
    view.cfg          = cfg;
    view.cal          = cal;
    view.dev_addr     = REG_MAP_DEFAULT_DEV_ADDR;
    view.cal_unlocked = 0U;

    /* 手工拆分的字：类型码、速率码，然后是大端浮点对。 */
    cfg[0] = make_cfg((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 2U,
                      0.0f, 0.0f, 0.0f, 1.0f);
    CHECK(reg_map_holding_read(&view, 0U, REG_MAP_CH_CFG_LEN, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 3U); /* TC 类型 K */
    CHECK(modbus_slave_get_u16(&buf[2]) == 2U);
    CHECK(modbus_slave_get_u16(&buf[4]) == (uint16_t)(float_to_bits(0.0f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[6]) == (uint16_t)(float_to_bits(0.0f) & 0xFFFFU));
    CHECK(modbus_slave_get_u16(&buf[16]) == (uint16_t)(float_to_bits(1.0f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[18]) == (uint16_t)(float_to_bits(1.0f) & 0xFFFFU));

    /* 编码：寄存器编码的复合类型码表。 */
    cfg[0] = make_cfg((uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, 0U, 0.0f, 0.0f, 0.0f, 1.0f);
    CHECK(reg_map_holding_read(&view, 0U, REG_MAP_CH_CFG_LEN, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 8U);
    cfg[0].type = (uint8_t)CH_TYPE_4_20MA;
    CHECK(reg_map_holding_read(&view, 0U, REG_MAP_CH_CFG_LEN, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 9U);
    cfg[0].type = (uint8_t)CH_TYPE_0_10V;
    CHECK(reg_map_holding_read(&view, 0U, REG_MAP_CH_CFG_LEN, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 10U);
    cfg[0].type = (uint8_t)CH_TYPE_MAX; /* 没有这种输入类型 */
    CHECK(reg_map_holding_read(&view, 0U, REG_MAP_CH_CFG_LEN, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 11U);

    /* 解码：码 0..7 是热电偶类型，8..10 是固定类型。 */
    for ( code = 0U; code < 8U; ++code ) {
        uint8_t raw[REG_MAP_CH_CFG_LEN * 2U] = {0};

        modbus_slave_put_u16(&raw[0], code);
        modbus_slave_put_u16(&raw[2], 5U);
        reg_map_ch_merge(&zero_cfg, 0U, raw, REG_MAP_CH_CFG_LEN, &decoded);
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
            reg_map_ch_merge(&zero_cfg, 0U, raw, REG_MAP_CH_CFG_LEN, &decoded);
            CHECK(decoded.type == fixed[i].type);
            CHECK(decoded.tc_type == CH_TC_TYPE_NONE);
        }
    }

    /* 未知复合码解码为无效哨兵值（11 -> type=0xFF, tc_type=CH_TC_TYPE_NONE）。 */
    {
        static const uint16_t unknown[] = {11U, 0x63U, 0xFFFFU};
        size_t i;

        for ( i = 0U; i < (sizeof(unknown) / sizeof(unknown[0])); ++i ) {
            uint8_t raw[REG_MAP_CH_CFG_LEN * 2U] = {0};

            modbus_slave_put_u16(&raw[0], unknown[i]);
            reg_map_ch_merge(&zero_cfg, 0U, raw, REG_MAP_CH_CFG_LEN, &decoded);
            CHECK(decoded.type == 0xFFU);
            CHECK(decoded.tc_type == CH_TC_TYPE_NONE);
        }
    }

    /* 布局层须透传 NaN/Inf，语义校验另行拒绝；NaN 用自比较识别，Inf 按位核对。 */
    cfg[0] = make_cfg((uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U,
                      0.0f, 0.0f, 0.0f, 1.0f);
    {
        uint8_t nan_bytes[4];

        modbus_slave_put_u16(&nan_bytes[0], 0x7FC0U);
        modbus_slave_put_u16(&nan_bytes[2], 0x0000U);
        reg_map_ch_merge(&cfg[0], 2U, nan_bytes, 2U, &decoded);
    }
    CHECK(decoded.linear_min != decoded.linear_min);

    {
        uint8_t inf_pos[4];
        uint8_t inf_neg[4];

        modbus_slave_put_u16(&inf_pos[0], 0x7F80U);
        modbus_slave_put_u16(&inf_pos[2], 0x0000U);
        reg_map_ch_merge(&cfg[0], 6U, inf_pos, 2U, &decoded);
        CHECK(float_to_bits(decoded.offset) == 0x7F800000U);

        modbus_slave_put_u16(&inf_neg[0], 0xFF80U);
        modbus_slave_put_u16(&inf_neg[2], 0x0000U);
        reg_map_ch_merge(&cfg[0], 8U, inf_neg, 2U, &decoded);
        CHECK(float_to_bits(decoded.gain) == 0xFF800000U);

        /* 确认负 Inf 经 holding_read 原样透传。 */
        cfg[0] = decoded;
        CHECK(reg_map_holding_read(&view, 0U, REG_MAP_CH_CFG_LEN, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(modbus_slave_get_u16(&buf[16]) == 0xFF80U);
        CHECK(modbus_slave_get_u16(&buf[18]) == 0x0000U);
    }
}

/*----------------------------------------------------------------------------*/
/* 配置子区间合并                                                             */
/*----------------------------------------------------------------------------*/

static void test_ch_merge(void)
{
    ch_config_t base = make_cfg((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K,
                                2U, 0.0f, 0.0f, 0.0f, 1.0f);
    ch_config_t got;
    ch_config_t want;
    uint8_t word_bytes[2];
    uint8_t float_bytes[4];
    uint8_t cross_bytes[8];
    uint32_t bits;

    /* 单寄存器写入保留每个未触碰的字段。 */
    modbus_slave_put_u16(word_bytes, 7U);
    reg_map_ch_merge(&base, 1U, word_bytes, 1U, &got);
    want           = base;
    want.rate_code = 7U;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    /* 写入类型会同时重映射 tc_type（解码归一化）。 */
    modbus_slave_put_u16(word_bytes, 8U);
    reg_map_ch_merge(&base, 0U, word_bytes, 1U, &got);
    want = make_cfg((uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, 2U,
                    0.0f, 0.0f, 0.0f, 1.0f);
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    /* 写入非法类型码 11 产出哨兵 0xFF，其余字段不变。 */
    modbus_slave_put_u16(word_bytes, 11U);
    reg_map_ch_merge(&base, 0U, word_bytes, 1U, &got);
    want         = base;
    want.type    = 0xFFU;
    want.tc_type = CH_TC_TYPE_NONE;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    bits = float_to_bits(-1.5f);
    modbus_slave_put_u16(&float_bytes[0], (uint16_t)(bits >> 16));
    modbus_slave_put_u16(&float_bytes[2], (uint16_t)(bits & 0xFFFFU));
    reg_map_ch_merge(&base, 6U, float_bytes, 2U, &got);
    want        = base;
    want.offset = -1.5f;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    bits = float_to_bits(2.5f);
    modbus_slave_put_u16(&float_bytes[0], (uint16_t)(bits >> 16));
    modbus_slave_put_u16(&float_bytes[2], (uint16_t)(bits & 0xFFFFU));
    reg_map_ch_merge(&base, 8U, float_bytes, 2U, &got);
    want      = base;
    want.gain = 2.5f;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    base = make_cfg((uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U,
                    4.0f, 20.0f, 0.0f, 1.0f);
    bits = float_to_bits(0.0f);
    modbus_slave_put_u16(&float_bytes[0], (uint16_t)(bits >> 16));
    modbus_slave_put_u16(&float_bytes[2], (uint16_t)(bits & 0xFFFFU));
    reg_map_ch_merge(&base, 2U, float_bytes, 2U, &got);
    want            = base;
    want.linear_min = 0.0f;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    bits = float_to_bits(100.0f);
    modbus_slave_put_u16(&float_bytes[0], (uint16_t)(bits >> 16));
    modbus_slave_put_u16(&float_bytes[2], (uint16_t)(bits & 0xFFFFU));
    reg_map_ch_merge(&base, 4U, float_bytes, 2U, &got);
    want            = base;
    want.linear_max = 100.0f;
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    /* 一个浮点的两半都必须经受住合并。 */
    bits = 0x3FC00000U;
    modbus_slave_put_u16(&float_bytes[0], (uint16_t)(bits >> 16));
    modbus_slave_put_u16(&float_bytes[2], (uint16_t)(bits & 0xFFFFU));
    reg_map_ch_merge(&base, 8U, float_bytes, 2U, &got);
    CHECK(got.gain == 1.5f);
    CHECK(got.offset == 0.0f);
    CHECK(got.linear_min == 4.0f);
    CHECK(got.linear_max == 20.0f);

    /* 跨字段、任意起点合并（offset=1..4）：rate_code、linear_min 全字，
     * 以及 linear_max 高字；未写入的低字必须保留。 */
    modbus_slave_put_u16(&cross_bytes[0], 11U); /* rate_code */
    modbus_slave_put_u16(&cross_bytes[2], (uint16_t)(float_to_bits(1.25f) >> 16));
    modbus_slave_put_u16(&cross_bytes[4], (uint16_t)(float_to_bits(1.25f) & 0xFFFFU));
    modbus_slave_put_u16(&cross_bytes[6], (uint16_t)(float_to_bits(-3.5f) >> 16));
    reg_map_ch_merge(&base, 1U, cross_bytes, 4U, &got);
    want            = base;
    want.rate_code  = 11U;
    want.linear_min = 1.25f;
    want.linear_max = bits_to_float(((uint32_t)(float_to_bits(-3.5f) >> 16) << 16)
                                    | (float_to_bits(base.linear_max) & 0xFFFFU));
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    /* current == out 别名合并必须与非别名结果逐字节一致。 */
    got  = base;
    want = base;
    reg_map_ch_merge(&base, 1U, cross_bytes, 4U, &want);
    reg_map_ch_merge(&got, 1U, cross_bytes, 4U, &got);
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    /* 末尾单字（offset=9，即 gain 低字）。 */
    modbus_slave_put_u16(word_bytes, 0x4000U);
    reg_map_ch_merge(&base, 9U, word_bytes, 1U, &got);
    want      = base;
    want.gain = bits_to_float((float_to_bits(base.gain) & 0xFFFF0000U) | 0x00004000U);
    CHECK(memcmp(&got, &want, sizeof(got)) == 0);

    /* 先合并 offset=0..3，再在别名目标上改写 linear_max 高字。 */
    reg_map_ch_merge(&base, 0U, cross_bytes, 4U, &got);
    CHECK(got.type == 0xFFU);
    CHECK(got.tc_type == CH_TC_TYPE_NONE);
    CHECK(got.rate_code == (uint16_t)(float_to_bits(1.25f) >> 16));
    reg_map_ch_merge(&got, 4U, &cross_bytes[6], 1U, &got);
    CHECK(got.linear_max
          == bits_to_float(((uint32_t)(float_to_bits(-3.5f) >> 16) << 16)
                           | (float_to_bits(base.linear_max) & 0xFFFFU)));
}

/*----------------------------------------------------------------------------*/
/* 工厂校准编解码与子区间合并                                                 */
/*----------------------------------------------------------------------------*/

static void test_cal_codec_and_merge(void)
{
    static const float k[CH_CAL_SLOT_COUNT] = {0.5f, 0.75f, 1.25f, 2.0f};
    static const float b[CH_CAL_SLOT_COUNT] = {1.0f, -2.0f, 3.0f, -4.0f};
    ch_config_t cfgs[BOARD_CHANNEL_COUNT];
    ch_cal_t cals[BOARD_CHANNEL_COUNT];
    reg_map_holding_view_t view;
    ch_cal_t cal;
    ch_cal_t zero_cal;
    ch_cal_t decoded;
    uint8_t buf[REG_MAP_CH_CAL_LEN * 2U];
    uint8_t slot;

    memset(cfgs, 0, sizeof(cfgs));
    memset(&zero_cal, 0, sizeof(zero_cal));
    view.cfg          = cfgs;
    view.cal          = cals;
    view.dev_addr     = REG_MAP_DEFAULT_DEV_ADDR;
    view.cal_unlocked = 1U;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        cal.k[slot] = k[slot];
        cal.b[slot] = b[slot];
    }
    cals[0] = cal;
    CHECK(reg_map_holding_read(&view, REG_MAP_CAL_BASE, REG_MAP_CH_CAL_LEN, buf)
          == MODBUS_SLAVE_EX_NONE);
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
    reg_map_cal_merge(&zero_cal, 0U, buf, REG_MAP_CH_CAL_LEN, &decoded);
    CHECK(memcmp(&cal, &decoded, sizeof(cal)) == 0);

    /* 映射层逐位透传 NaN/Inf；语义限幅由 channel_cal_validate() 在边界执行。 */
    cal.k[0] = bits_to_float(0x7FC00000U);
    cal.b[0] = bits_to_float(0x7F800000U);
    cal.k[1] = bits_to_float(0xFF800000U);
    cals[0]  = cal;
    CHECK(reg_map_holding_read(&view, REG_MAP_CAL_BASE, REG_MAP_CH_CAL_LEN, buf)
          == MODBUS_SLAVE_EX_NONE);
    reg_map_cal_merge(&zero_cal, 0U, buf, REG_MAP_CH_CAL_LEN, &decoded);
    CHECK(float_to_bits(decoded.k[0]) == 0x7FC00000U);
    CHECK(float_to_bits(decoded.b[0]) == 0x7F800000U);
    CHECK(float_to_bits(decoded.k[1]) == 0xFF800000U);

    /* 校准子区间合并：单字、跨槽、任意起点与 current == out 别名。 */
    {
        ch_cal_t base = make_cal(1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        ch_cal_t got;
        ch_cal_t want;
        uint8_t full_orig[REG_MAP_CH_CAL_LEN * 2U];
        uint8_t word_bytes[2];
        uint8_t cross_slot[6];
        uint32_t b0_bits = float_to_bits(0.25f);
        uint32_t k1_bits = float_to_bits(1.75f);

        cals[0] = base;
        CHECK(reg_map_holding_read(&view, REG_MAP_CAL_BASE, REG_MAP_CH_CAL_LEN, full_orig)
              == MODBUS_SLAVE_EX_NONE);

        /* 单字（offset=0，仅改 k[0] 高字）。 */
        modbus_slave_put_u16(word_bytes, 0x4000U); /* 2.0f 高字 */
        reg_map_cal_merge(&base, 0U, word_bytes, 1U, &got);
        want      = base;
        want.k[0] = bits_to_float(0x40000000U);
        CHECK(memcmp(&got, &want, sizeof(got)) == 0);

        /* 末尾单字（offset=15，仅改 b[3] 低字）。 */
        modbus_slave_put_u16(word_bytes, 0x0001U);
        reg_map_cal_merge(&base, 15U, word_bytes, 1U, &got);
        want      = base;
        want.b[3] = bits_to_float(0x00000001U);
        CHECK(memcmp(&got, &want, sizeof(got)) == 0);

        /* 跨槽与任意起点：offset=3, count=3（b[0] 低字 + k[1] 全字 + b[1] 高字）。 */
        modbus_slave_put_u16(&cross_slot[0], (uint16_t)(b0_bits & 0xFFFFU));
        modbus_slave_put_u16(&cross_slot[2], (uint16_t)(k1_bits >> 16));
        modbus_slave_put_u16(&cross_slot[4], (uint16_t)(k1_bits & 0xFFFFU));
        reg_map_cal_merge(&base, 3U, cross_slot, 3U, &got);
        want      = base;
        want.b[0] = bits_to_float((float_to_bits(base.b[0]) & 0xFFFF0000U)
                                  | (uint32_t)(b0_bits & 0xFFFFU));
        want.k[1] = 1.75f;
        CHECK(memcmp(&got, &want, sizeof(got)) == 0);

        /* current == out 别名合并。 */
        got = base;
        reg_map_cal_merge(&got, 3U, cross_slot, 3U, &got);
        CHECK(memcmp(&got, &want, sizeof(got)) == 0);

        /* 整块合并与任意中段（offset=4, count=8，覆盖槽 1 与槽 2）。 */
        {
            uint8_t mid[16];

            memcpy(mid, &full_orig[8], sizeof(mid));
            mid[0] = 0x40U; /* 将 k[1] 从 1.0f (0x3F800000) 改为 4.0f (0x40800000) */
            reg_map_cal_merge(&base, 4U, mid, 8U, &got);
            want      = base;
            want.k[1] = 4.0f;
            want.b[1] = 0.0f;
            want.k[2] = 1.0f;
            want.b[2] = 0.0f;
            CHECK(memcmp(&got, &want, sizeof(got)) == 0);
        }
    }
}

/*----------------------------------------------------------------------------*/
/* 几何常量与写定位身份                                                       */
/*----------------------------------------------------------------------------*/

static void test_geometry_and_write_locate_identity(void)
{
    ch_config_t cfgs[BOARD_CHANNEL_COUNT];
    ch_cal_t cals[BOARD_CHANNEL_COUNT];
    reg_map_holding_view_t view;
    reg_map_write_t target;
    uint8_t dummy[REG_MAP_HOLDING_LEN * 2U];
    uint8_t ch;

    memset(cfgs, 0, sizeof(cfgs));
    memset(cals, 0, sizeof(cals));
    view.cfg          = cfgs;
    view.cal          = cals;
    view.dev_addr     = REG_MAP_DEFAULT_DEV_ADDR;
    view.cal_unlocked = 1U;

    /* 固定地址布局是 Modbus 协议契约。 */
    CHECK(REG_MAP_CH_CFG_LEN == 10U);
    CHECK(REG_MAP_DEV_BASE == 80U);
    CHECK(REG_MAP_UNLOCK_BASE == 81U);
    CHECK(REG_MAP_CAL_BASE == 82U);
    CHECK(REG_MAP_CAL_SLOT_LEN == 4U);
    CHECK(REG_MAP_CH_CAL_LEN == 16U);
    CHECK(REG_MAP_HOLDING_LEN == 210U);
    CHECK(REG_MAP_CH_IN_LEN == 3U);
    CHECK(REG_MAP_CH_IN_STRIDE == 3U);
    CHECK(REG_MAP_SYS_BASE == 24U);
    CHECK(REG_MAP_SYS_LEN == 3U);
    CHECK(REG_MAP_INPUT_LEN == 27U);
    CHECK(REG_MAP_FRONTEND_BASE == 27U);
    CHECK(REG_MAP_FRONTEND_CH_LEN == 2U);
    CHECK(REG_MAP_FRONTEND_END == 43U);
    CHECK(REG_MAP_CH_CAL_BASE(0) == 82U);
    CHECK(REG_MAP_CH_CAL_BASE(7) == 194U);
    CHECK(REG_MAP_CH_FRONTEND_BASE(0) == 27U);
    CHECK(REG_MAP_CH_FRONTEND_BASE(7) == 41U);

    /* CFG 单通道定位。 */
    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        uint16_t cfg_base = (uint16_t)(ch * REG_MAP_CH_CFG_LEN);
        uint16_t cal_base = REG_MAP_CH_CAL_BASE(ch);

        target = sentinel_write();
        CHECK(reg_map_holding_write_locate(cfg_base, REG_MAP_CH_CFG_LEN, false, &target)
              == MODBUS_SLAVE_EX_NONE);
        CHECK(target.kind == REG_MAP_WRITE_CH_CFG);
        CHECK(target.channel == ch);
        CHECK(target.offset == 0U);

        target = sentinel_write();
        CHECK(reg_map_holding_write_locate((uint16_t)(cfg_base + 3U), 4U, false, &target)
              == MODBUS_SLAVE_EX_NONE);
        CHECK(target.kind == REG_MAP_WRITE_CH_CFG);
        CHECK(target.channel == ch);
        CHECK(target.offset == 3U);

        target = sentinel_write();
        CHECK(reg_map_holding_write_locate((uint16_t)(cfg_base + 9U), 1U, false, &target)
              == MODBUS_SLAVE_EX_NONE);
        CHECK(target.kind == REG_MAP_WRITE_CH_CFG);
        CHECK(target.channel == ch);
        CHECK(target.offset == 9U);

        /* CAL 单通道定位（解锁时成功）。 */
        target = sentinel_write();
        CHECK(reg_map_holding_write_locate(cal_base, REG_MAP_CH_CAL_LEN, true, &target)
              == MODBUS_SLAVE_EX_NONE);
        CHECK(target.kind == REG_MAP_WRITE_CH_CAL);
        CHECK(target.channel == ch);
        CHECK(target.offset == 0U);

        target = sentinel_write();
        CHECK(reg_map_holding_write_locate((uint16_t)(cal_base + 5U), 6U, true, &target)
              == MODBUS_SLAVE_EX_NONE);
        CHECK(target.kind == REG_MAP_WRITE_CH_CAL);
        CHECK(target.channel == ch);
        CHECK(target.offset == 5U);

        target = sentinel_write();
        CHECK(reg_map_holding_write_locate((uint16_t)(cal_base + 15U), 1U, true, &target)
              == MODBUS_SLAVE_EX_NONE);
        CHECK(target.kind == REG_MAP_WRITE_CH_CAL);
        CHECK(target.channel == ch);
        CHECK(target.offset == 15U);
    }

    /* DEV 与 UNLOCK 定位。 */
    target = sentinel_write();
    CHECK(reg_map_holding_write_locate(REG_MAP_DEV_BASE, 1U, false, &target)
          == MODBUS_SLAVE_EX_NONE);
    CHECK(target.kind == REG_MAP_WRITE_DEV);
    CHECK(target.channel == 0xFFU);
    CHECK(target.offset == 0U);

    target = sentinel_write();
    CHECK(reg_map_holding_write_locate(REG_MAP_UNLOCK_BASE, 1U, false, &target)
          == MODBUS_SLAVE_EX_NONE);
    CHECK(target.kind == REG_MAP_WRITE_UNLOCK);
    CHECK(target.channel == 0xFFU);
    CHECK(target.offset == 0U);

    target = sentinel_write();
    CHECK(reg_map_holding_write_locate(REG_MAP_UNLOCK_BASE, 1U, true, &target)
          == MODBUS_SLAVE_EX_NONE);
    CHECK(target.kind == REG_MAP_WRITE_UNLOCK);
    CHECK(target.channel == 0xFFU);
    CHECK(target.offset == 0U);

    /* 设备、解锁与相邻区间不得跨写。 */
    target = sentinel_write();
    CHECK(reg_map_holding_write_locate(REG_MAP_DEV_BASE, 2U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(write_equal(&target, &(reg_map_write_t){LOCATE_SENTINEL_KIND,
                                                  LOCATE_SENTINEL_CHANNEL,
                                                  LOCATE_SENTINEL_OFFSET}));
    CHECK(reg_map_holding_write_locate(REG_MAP_UNLOCK_BASE, 2U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_DEV_BASE - 1U, 2U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(0U, REG_MAP_DEV_BASE + 1U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(0U, 80U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_CAL_BASE, 128U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    if ( BOARD_CHANNEL_COUNT >= 2U ) {
        CHECK(reg_map_holding_write_locate(9U, 2U, true, &target)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_write_locate(REG_MAP_CAL_BASE + 14U, 4U, true, &target)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }

    /* 满配时读整段成功，少通道 SKU 触及未装配区须返回 EX02。 */
#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    CHECK(reg_map_holding_read(&view, 0U, 80U, dummy) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read(&view, REG_MAP_CAL_BASE, 128U, dummy)
          == MODBUS_SLAVE_EX_NONE);
#else
    CHECK(reg_map_holding_read(&view, 0U, 80U, dummy)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, REG_MAP_CAL_BASE, 128U, dummy)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
#endif
}

/*----------------------------------------------------------------------------*/
/* 写定位锁定检查、SKU 边界与防溢出                                           */
/*----------------------------------------------------------------------------*/

static void test_write_locate_lock_and_bounds(void)
{
    reg_map_write_t target;
    reg_map_write_t sentinel = sentinel_write();
    uint8_t ch;

    /* 锁定态：仅允许写寄存器 81，任何触及 82..209 的非空请求均返回 EX02。 */
    CHECK(reg_map_holding_write_locate(81U, 1U, false, &target) == MODBUS_SLAVE_EX_NONE);
    CHECK(target.kind == REG_MAP_WRITE_UNLOCK);
    CHECK(target.channel == 0xFFU);
    CHECK(target.offset == 0U);

    target = sentinel_write();
    CHECK(reg_map_holding_write_locate(81U, 2U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(write_equal(&target, &sentinel));
    CHECK(reg_map_holding_write_locate(REG_MAP_CAL_BASE, 1U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(write_equal(&target, &sentinel));
    CHECK(reg_map_holding_write_locate(REG_MAP_CAL_BASE, 16U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_HOLDING_LEN - 1U, 1U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(0U, 82U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(0U, REG_MAP_HOLDING_LEN, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(1U, 65535U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(0U, 65535U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);

    /* 零长度与 16 位溢出边界（解锁态与锁定态均为 EX02，且不改写 out）。 */
    CHECK(reg_map_holding_write_locate(0U, 0U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(0U, 0U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_DEV_BASE, 0U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_UNLOCK_BASE, 0U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_CAL_BASE, 0U, false, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_CAL_BASE, 0U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(209U, 2U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(210U, 1U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_HOLDING_LEN + 4U, 1U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(65535U, 1U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(1U, 65535U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(65535U, 65535U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(0U, 65535U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_write_locate(REG_MAP_CAL_BASE, 65535U, true, &target)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(write_equal(&target, &sentinel));

    /* 未装配通道区域写定位均返回 EX02。 */
    for ( ch = (uint8_t)BOARD_CHANNEL_COUNT; ch < BOARD_POSITION_COUNT; ++ch ) {
        uint16_t cfg_base = (uint16_t)(ch * REG_MAP_CH_CFG_LEN);
        uint16_t cal_base = REG_MAP_CH_CAL_BASE(ch);

        target = sentinel_write();
        CHECK(reg_map_holding_write_locate(cfg_base, 1U, true, &target)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(write_equal(&target, &sentinel));
        CHECK(reg_map_holding_write_locate((uint16_t)(cfg_base + 9U), 1U, true, &target)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_write_locate(cal_base, 1U, true, &target)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_write_locate((uint16_t)(cal_base + 15U), 1U, true, &target)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }

    /* 少通道 SKU 装配边界处跨入未装配区返回 EX02。 */
#if BOARD_CHANNEL_COUNT < BOARD_POSITION_COUNT
    {
        uint16_t cfg_end = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_CFG_LEN);
        uint16_t cal_end = (uint16_t)(REG_MAP_CAL_BASE
                                      + (BOARD_CHANNEL_COUNT * REG_MAP_CH_CAL_LEN));

        CHECK(reg_map_holding_write_locate((uint16_t)(cfg_end - 1U), 2U, true, &target)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_write_locate((uint16_t)(cal_end - 1U), 2U, true, &target)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }
#endif
}

/*----------------------------------------------------------------------------*/
/* 穷举参考模型比对                                                           */
/*----------------------------------------------------------------------------*/

static void test_exhaustive_models(void)
{
    ch_config_t cfgs[BOARD_CHANNEL_COUNT];
    ch_cal_t cals[BOARD_CHANNEL_COUNT];
    float values[BOARD_CHANNEL_COUNT];
    float frontends[BOARD_CHANNEL_COUNT];
    uint16_t statuses[BOARD_CHANNEL_COUNT];
    reg_map_holding_view_t hview;
    reg_map_input_view_t iview;
    uint8_t buf[REG_MAP_HOLDING_LEN * 2U];
    uint32_t start;
    uint32_t count;
    int lock_idx;

    memset(cfgs, 0, sizeof(cfgs));
    memset(cals, 0, sizeof(cals));
    memset(values, 0, sizeof(values));
    memset(frontends, 0, sizeof(frontends));
    memset(statuses, 0, sizeof(statuses));

    hview.cfg          = cfgs;
    hview.cal          = cals;
    hview.dev_addr     = REG_MAP_DEFAULT_DEV_ADDR;
    hview.cal_unlocked = 1U;

    iview.value      = values;
    iview.frontend   = frontends;
    iview.status     = statuses;
    iview.cjc_temp   = 25.0f;
    iview.fault_word = 0x0001U;

    for ( lock_idx = 0; lock_idx < 2; ++lock_idx ) {
        bool unlocked = (lock_idx != 0);

        for ( start = 0U; start < 220U; ++start ) {
            for ( count = 1U; count <= REG_MAP_HOLDING_LEN; ++count ) {
                reg_map_write_t got  = sentinel_write();
                reg_map_write_t want = sentinel_write();
                modbus_slave_exception_t ex_got;
                modbus_slave_exception_t ex_want;

                ex_got  = reg_map_holding_write_locate((uint16_t)start, (uint16_t)count,
                                                       unlocked, &got);
                ex_want = model_write_locate((uint16_t)start, (uint16_t)count,
                                             unlocked, &want);
                if ( (ex_got != ex_want)
                     || ((ex_got == MODBUS_SLAVE_EX_NONE) && !write_equal(&got, &want))
                     || ((ex_got != MODBUS_SLAVE_EX_NONE)
                         && (got.channel != LOCATE_SENTINEL_CHANNEL)) ) {
                    CHECK(0);
                    printf("  locate unlock=%d start=%u count=%u ex=%d/%d\n",
                           (int)unlocked, (unsigned)start, (unsigned)count,
                           (int)ex_got, (int)ex_want);
                } else {
                    CHECK(1);
                }
            }
        }
    }

    for ( start = 0U; start < 215U; ++start ) {
        for ( count = 1U; count <= 215U; ++count ) {
            modbus_slave_exception_t ex_got;
            modbus_slave_exception_t ex_want;

            ex_got  = reg_map_holding_read(&hview, (uint16_t)start, (uint16_t)count, buf);
            ex_want = model_holding_read((uint16_t)start, (uint16_t)count);
            if ( ex_got != ex_want ) {
                CHECK(0);
                printf("  holding_read start=%u count=%u ex=%d/%d\n",
                       (unsigned)start, (unsigned)count, (int)ex_got, (int)ex_want);
            } else {
                CHECK(1);
            }
        }
    }

    for ( start = 0U; start <= (REG_MAP_FRONTEND_END + 7U); ++start ) {
        for ( count = 1U; count <= (REG_MAP_FRONTEND_END + 7U); ++count ) {
            modbus_slave_exception_t ex_got;
            modbus_slave_exception_t ex_want;

            ex_got  = reg_map_input_read(&iview, (uint16_t)start, (uint16_t)count, buf);
            ex_want = model_input_read((uint16_t)start, (uint16_t)count);
            if ( ex_got != ex_want ) {
                CHECK(0);
                printf("  input_read start=%u count=%u ex=%d/%d\n",
                       (unsigned)start, (unsigned)count, (int)ex_got, (int)ex_want);
            } else {
                CHECK(1);
            }
        }
    }
}

/*----------------------------------------------------------------------------*/
/* 保持寄存器读取范围与值编码                                                 */
/*----------------------------------------------------------------------------*/

static uint16_t expect_holding_word(const ch_config_t* cfgs,
                                    const ch_cal_t* cals,
                                    uint16_t dev_addr,
                                    uint8_t cal_unlocked,
                                    uint16_t addr)
{
    uint8_t block[REG_MAP_CH_CAL_LEN * 2U];

    if ( addr < REG_MAP_DEV_BASE ) {
        uint8_t ch  = (uint8_t)(addr / REG_MAP_CH_CFG_LEN);
        uint16_t in = (uint16_t)(addr % REG_MAP_CH_CFG_LEN);
        uint32_t bits;

        if ( in == 0U ) {
            return (uint16_t)cfgs[ch].tc_type; /* 测试用 TC 配置，类型码即 tc_type */
        }
        if ( in == 1U ) {
            return cfgs[ch].rate_code;
        }
        if ( in < 4U ) {
            bits = float_to_bits(cfgs[ch].linear_min);
            return (in == 2U) ? (uint16_t)(bits >> 16) : (uint16_t)(bits & 0xFFFFU);
        }
        if ( in < 6U ) {
            bits = float_to_bits(cfgs[ch].linear_max);
            return (in == 4U) ? (uint16_t)(bits >> 16) : (uint16_t)(bits & 0xFFFFU);
        }
        if ( in < 8U ) {
            bits = float_to_bits(cfgs[ch].offset);
            return (in == 6U) ? (uint16_t)(bits >> 16) : (uint16_t)(bits & 0xFFFFU);
        }
        bits = float_to_bits(cfgs[ch].gain);
        return (in == 8U) ? (uint16_t)(bits >> 16) : (uint16_t)(bits & 0xFFFFU);
    }
    if ( addr == REG_MAP_DEV_BASE ) {
        return dev_addr;
    }
    if ( addr == REG_MAP_UNLOCK_BASE ) {
        return (uint16_t)cal_unlocked;
    }
    {
        uint16_t rel = (uint16_t)(addr - REG_MAP_CAL_BASE);
        uint8_t ch   = (uint8_t)(rel / REG_MAP_CH_CAL_LEN);
        uint16_t in  = (uint16_t)(rel % REG_MAP_CH_CAL_LEN);

        if ( (in % 4U) < 2U ) {
            uint32_t bits = float_to_bits(cals[ch].k[in / 4U]);
            return ((in % 4U) == 0U) ? (uint16_t)(bits >> 16) : (uint16_t)(bits & 0xFFFFU);
        }
        {
            uint32_t bits = float_to_bits(cals[ch].b[in / 4U]);
            return ((in % 4U) == 2U) ? (uint16_t)(bits >> 16) : (uint16_t)(bits & 0xFFFFU);
        }
    }
    (void)block;
}

static void test_holding_read_range_and_values(void)
{
    ch_config_t cfgs[BOARD_CHANNEL_COUNT];
    ch_cal_t cals[BOARD_CHANNEL_COUNT];
    reg_map_holding_view_t view;
    uint8_t buf[REG_MAP_HOLDING_LEN * 2U];
    uint8_t ch;

    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        cfgs[ch] = make_cfg((uint8_t)CH_TYPE_TC, (uint8_t)ch, (uint16_t)(ch + 2U),
                            (float)ch * 0.5f, (float)ch * 1.5f + 1.0f,
                            (float)ch * -0.25f, 1.0f + ((float)ch * 0.1f));
        cals[ch] = make_cal(1.0f + (float)ch, 1.25f, 1.5f, 1.75f,
                            -0.5f * (float)ch, 0.25f, -0.25f, 0.5f);
    }
    view.cfg          = cfgs;
    view.cal          = cals;
    view.dev_addr     = 0x0017U;
    view.cal_unlocked = 0U;

    /* 校验保持寄存器读取的合法跨区与少通道边界。 */
#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    CHECK(reg_map_holding_read(&view, 0U, 82U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read(&view, REG_MAP_CAL_BASE, 128U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read(&view, 0U, 125U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read(&view, 0U, 210U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read(&view, 209U, 1U, buf) == MODBUS_SLAVE_EX_NONE);
#else
    CHECK(reg_map_holding_read(&view, 0U, 82U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, REG_MAP_CAL_BASE, 128U, buf)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 0U, 125U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 0U, 210U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 209U, 1U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
#endif

    CHECK(reg_map_holding_read(&view, REG_MAP_DEV_BASE, 3U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read(&view, 0U, 0U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 209U, 2U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 0U, 211U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 1U, 65535U, buf)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 65535U, 1U, buf)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 65535U, 65535U, buf)
          == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, 210U, 1U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_holding_read(&view, REG_MAP_DEV_BASE, 2U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_holding_read(&view, REG_MAP_UNLOCK_BASE, 2U, buf) == MODBUS_SLAVE_EX_NONE);

#if BOARD_CHANNEL_COUNT < BOARD_POSITION_COUNT
    {
        uint16_t cfg_end = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_CFG_LEN);
        uint16_t cal_end = (uint16_t)(REG_MAP_CAL_BASE
                                      + (BOARD_CHANNEL_COUNT * REG_MAP_CH_CAL_LEN));

        CHECK(reg_map_holding_read(&view, 0U, cfg_end, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(reg_map_holding_read(&view, cfg_end, 1U, buf)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_read(&view, (uint16_t)(cfg_end - 1U), 2U, buf)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_read(&view, cal_end, 1U, buf)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_holding_read(&view, (uint16_t)(cal_end - 1U), 2U, buf)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }
#endif

    /* dev / unlock 读编码（锁定态与解锁态）及锁定下可读校准区。 */
    view.cal_unlocked = 0U;
    CHECK(reg_map_holding_read(&view, REG_MAP_DEV_BASE, 1U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 0x0017U);
    CHECK(reg_map_holding_read(&view, REG_MAP_UNLOCK_BASE, 1U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 0x0000U);
    CHECK(reg_map_holding_read(&view, REG_MAP_DEV_BASE, 2U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 0x0017U);
    CHECK(modbus_slave_get_u16(&buf[2]) == 0x0000U);
    CHECK(reg_map_holding_read(&view, REG_MAP_UNLOCK_BASE, 2U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 0x0000U);
    CHECK(modbus_slave_get_u16(&buf[2])
          == expect_holding_word(cfgs, cals, 0x0017U, 0U, REG_MAP_CAL_BASE));

    view.cal_unlocked = 1U;
    CHECK(reg_map_holding_read(&view, REG_MAP_UNLOCK_BASE, 1U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == 0x0001U);

    /* 已装配通道 cfg/cal 块值逐字核对。 */
    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        uint16_t base;
        uint16_t k;

        base = (uint16_t)(ch * REG_MAP_CH_CFG_LEN);
        CHECK(reg_map_holding_read(&view, base, REG_MAP_CH_CFG_LEN, buf) == MODBUS_SLAVE_EX_NONE);
        for ( k = 0U; k < REG_MAP_CH_CFG_LEN; ++k ) {
            CHECK(modbus_slave_get_u16(&buf[2U * k])
                  == expect_holding_word(cfgs, cals, 0x0017U, 1U, (uint16_t)(base + k)));
        }

        base = REG_MAP_CH_CAL_BASE(ch);
        CHECK(reg_map_holding_read(&view, base, REG_MAP_CH_CAL_LEN, buf) == MODBUS_SLAVE_EX_NONE);
        for ( k = 0U; k < REG_MAP_CH_CAL_LEN; ++k ) {
            CHECK(modbus_slave_get_u16(&buf[2U * k])
                  == expect_holding_word(cfgs, cals, 0x0017U, 1U, (uint16_t)(base + k)));
        }
    }

#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    /* 满配全表 0..209 逐字校验。 */
    {
        uint16_t i;

        CHECK(reg_map_holding_read(&view, 0U, REG_MAP_HOLDING_LEN, buf) == MODBUS_SLAVE_EX_NONE);
        for ( i = 0U; i < REG_MAP_HOLDING_LEN; ++i ) {
            CHECK(modbus_slave_get_u16(&buf[2U * i])
                  == expect_holding_word(cfgs, cals, 0x0017U, 1U, i));
        }
    }
#endif
}

/*----------------------------------------------------------------------------*/
/* 输入寄存器范围、0..42 布局、跨 26/27 读取与 NaN                            */
/*----------------------------------------------------------------------------*/

static uint16_t expect_input_word(const float* value,
                                  const float* frontend,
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
    {
        uint16_t off = (uint16_t)(addr - REG_MAP_FRONTEND_BASE);
        uint16_t ch  = (uint16_t)(off / REG_MAP_FRONTEND_CH_LEN);

        return ((off % REG_MAP_FRONTEND_CH_LEN) == 0U)
                   ? (uint16_t)(float_to_bits(frontend[ch]) >> 16)
                   : (uint16_t)(float_to_bits(frontend[ch]) & 0xFFFFU);
    }
}

static void test_input_read_range_and_layout(void)
{
    float value[BOARD_CHANNEL_COUNT];
    float frontend[BOARD_CHANNEL_COUNT];
    uint16_t status[BOARD_CHANNEL_COUNT];
    reg_map_input_view_t view;
    uint8_t buf[REG_MAP_FRONTEND_END * 2U];
    uint16_t ch;
    uint16_t i;
    uint16_t start;
    uint16_t count;

    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        value[ch]    = (float)(ch + 1U) * 1.5f;
        frontend[ch] = ((float)ch * 3.0f) + 0.25f;
        status[ch]   = (uint16_t)(100U + ch);
    }
    view.value      = value;
    view.frontend   = frontend;
    view.status     = status;
    view.cjc_temp   = -12.5f;
    view.fault_word = 0x000FU;

    /* 校验输入寄存器 0..42 的跨区连续读与未装配区边界。 */
#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    CHECK(reg_map_input_read(&view, 0U, 43U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_input_read(&view, 26U, 2U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_input_read(&view, 26U, 3U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_input_read(&view, 27U, 4U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_input_read(&view, 42U, 1U, buf) == MODBUS_SLAVE_EX_NONE);
#else
    CHECK(reg_map_input_read(&view, 0U, 43U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read(&view, 26U, 2U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(reg_map_input_read(&view, 26U, 3U, buf) == MODBUS_SLAVE_EX_NONE);
#if BOARD_CHANNEL_COUNT >= 2U
    CHECK(reg_map_input_read(&view, 27U, 4U, buf) == MODBUS_SLAVE_EX_NONE);
#else
    CHECK(reg_map_input_read(&view, 27U, 4U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
#endif
    CHECK(reg_map_input_read(&view, 42U, 1U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
#endif

    CHECK(reg_map_input_read(&view, 0U, 0U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read(&view, 43U, 1U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read(&view, 0U, 44U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read(&view, 1U, 65535U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read(&view, 65535U, 1U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    CHECK(reg_map_input_read(&view, 65535U, 65535U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);

#if BOARD_CHANNEL_COUNT < BOARD_POSITION_COUNT
    {
        uint16_t ch_end       = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_IN_STRIDE);
        uint16_t frontend_end = (uint16_t)(REG_MAP_FRONTEND_BASE
                                           + (BOARD_CHANNEL_COUNT * REG_MAP_FRONTEND_CH_LEN));

        CHECK(reg_map_input_read(&view, 0U, ch_end, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(reg_map_input_read(&view, ch_end, 1U, buf) == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_input_read(&view, (uint16_t)(ch_end - 1U), 2U, buf)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_input_read(&view, REG_MAP_FRONTEND_BASE, 2U, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(reg_map_input_read(&view, frontend_end, 1U, buf)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
        CHECK(reg_map_input_read(&view, (uint16_t)(frontend_end - 1U), 2U, buf)
              == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS);
    }
#endif

    /* 逐字核对各通道前端块，并验证 NaN 位型透传。 */
    for ( ch = 0U; ch < BOARD_CHANNEL_COUNT; ++ch ) {
        uint16_t base = REG_MAP_CH_FRONTEND_BASE(ch);
        uint32_t bits = float_to_bits(frontend[ch]);

        CHECK(reg_map_input_read(&view, base, 2U, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(bits >> 16));
        CHECK(modbus_slave_get_u16(&buf[2]) == (uint16_t)(bits & 0xFFFFU));
        CHECK(reg_map_input_read(&view, base, 1U, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(bits >> 16));
        CHECK(reg_map_input_read(&view, (uint16_t)(base + 1U), 1U, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(bits & 0xFFFFU));
    }
    {
        float saved_front0 = frontend[0];

        frontend[0] = float_quiet_nan();
        CHECK(reg_map_input_read(&view, REG_MAP_FRONTEND_BASE, 2U, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(modbus_slave_get_u16(&buf[0]) == 0x7FC0U);
        CHECK(modbus_slave_get_u16(&buf[2]) == 0x0000U);
        frontend[0] = saved_front0;
    }

    /* 系统块 24..26 独立读取。 */
    CHECK(reg_map_input_read(&view, REG_MAP_SYS_BASE, REG_MAP_SYS_LEN, buf)
          == MODBUS_SLAVE_EX_NONE);
    for ( i = REG_MAP_SYS_BASE; i < REG_MAP_INPUT_LEN; ++i ) {
        CHECK(modbus_slave_get_u16(&buf[2U * (i - REG_MAP_SYS_BASE)])
              == expect_input_word(value, frontend, status, view.cjc_temp, view.fault_word, i));
    }

    /* 满配 8 通道时全段 0..42 与 0..26 逐字核对。 */
#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    CHECK(reg_map_input_read(&view, 0U, REG_MAP_FRONTEND_END, buf) == MODBUS_SLAVE_EX_NONE);
    for ( i = 0U; i < REG_MAP_FRONTEND_END; ++i ) {
        CHECK(modbus_slave_get_u16(&buf[2U * i])
              == expect_input_word(value, frontend, status, view.cjc_temp, view.fault_word, i));
    }
    CHECK(reg_map_input_read(&view, 0U, REG_MAP_INPUT_LEN, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(float_to_bits(1.5f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[2]) == (uint16_t)(float_to_bits(1.5f) & 0xFFFFU));
    CHECK(modbus_slave_get_u16(&buf[4]) == 100U);
    CHECK(modbus_slave_get_u16(&buf[5U * 2U]) == 101U);
    CHECK(modbus_slave_get_u16(&buf[23U * 2U]) == 107U);
    CHECK(modbus_slave_get_u16(&buf[24U * 2U]) == (uint16_t)(float_to_bits(-12.5f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[25U * 2U]) == (uint16_t)(float_to_bits(-12.5f) & 0xFFFFU));
    CHECK(modbus_slave_get_u16(&buf[26U * 2U]) == 0x000FU);
#else
    /* 少通道 SKU：已装配前缀 0..ch_end 逐字核对。 */
    CHECK(reg_map_input_read(&view, 0U, (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_IN_STRIDE), buf)
          == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == (uint16_t)(float_to_bits(1.5f) >> 16));
    CHECK(modbus_slave_get_u16(&buf[2]) == (uint16_t)(float_to_bits(1.5f) & 0xFFFFU));
    CHECK(modbus_slave_get_u16(&buf[4]) == 100U);
#endif

    /* 合法连续子区间（含跨通道、系统区与 26/27 边界）逐字验证。 */
    for ( start = 0U; start < REG_MAP_FRONTEND_END; ++start ) {
        for ( count = 1U; (uint16_t)(start + count) <= REG_MAP_FRONTEND_END; ++count ) {
            if ( model_input_read(start, count) == MODBUS_SLAVE_EX_NONE ) {
                uint16_t k;

                CHECK(reg_map_input_read(&view, start, count, buf) == MODBUS_SLAVE_EX_NONE);
                for ( k = 0U; k < count; ++k ) {
                    if ( modbus_slave_get_u16(&buf[2U * k])
                         != expect_input_word(value, frontend, status, view.cjc_temp,
                                              view.fault_word, (uint16_t)(start + k)) ) {
                        CHECK(0);
                    } else {
                        CHECK(1);
                    }
                }
            }
        }
    }

    /* 显式抽查跨通道、通道到系统区与跨 26/27 边界。 */
    if ( BOARD_CHANNEL_COUNT >= 2U ) {
        CHECK(reg_map_input_read(&view, 2U, 2U, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(modbus_slave_get_u16(&buf[0]) == status[0]);
        CHECK(modbus_slave_get_u16(&buf[2]) == (uint16_t)(float_to_bits(value[1]) >> 16));
    }
#if BOARD_CHANNEL_COUNT == BOARD_POSITION_COUNT
    CHECK(reg_map_input_read(&view, 23U, 4U, buf) == MODBUS_SLAVE_EX_NONE);
    for ( i = 23U; i < 27U; ++i ) {
        CHECK(modbus_slave_get_u16(&buf[2U * (i - 23U)])
              == expect_input_word(value, frontend, status, view.cjc_temp, view.fault_word, i));
    }
#endif
    /* 跨 26/27：故障字 + ch0 前端 M（全 SKU 合法），以及跨通道前端连续读。 */
    CHECK(reg_map_input_read(&view, 26U, 2U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == view.fault_word);
    CHECK(modbus_slave_get_u16(&buf[2]) == (uint16_t)(float_to_bits(frontend[0]) >> 16));

    CHECK(reg_map_input_read(&view, 26U, 3U, buf) == MODBUS_SLAVE_EX_NONE);
    CHECK(modbus_slave_get_u16(&buf[0]) == view.fault_word);
    CHECK(modbus_slave_get_u16(&buf[2]) == (uint16_t)(float_to_bits(frontend[0]) >> 16));
    CHECK(modbus_slave_get_u16(&buf[4]) == (uint16_t)(float_to_bits(frontend[0]) & 0xFFFFU));

    if ( BOARD_CHANNEL_COUNT >= 2U ) {
        CHECK(reg_map_input_read(&view, 26U, 5U, buf) == MODBUS_SLAVE_EX_NONE);
        CHECK(modbus_slave_get_u16(&buf[6]) == (uint16_t)(float_to_bits(frontend[1]) >> 16));
        CHECK(modbus_slave_get_u16(&buf[8]) == (uint16_t)(float_to_bits(frontend[1]) & 0xFFFFU));
    }
}

static void test_invalid_measure_nan(void)
{
    float value[BOARD_CHANNEL_COUNT];
    float frontend[BOARD_CHANNEL_COUNT];
    uint16_t status[BOARD_CHANNEL_COUNT];
    reg_map_input_view_t view;
    uint8_t buf[REG_MAP_CH_IN_LEN * 2U];
    float nan_value = float_quiet_nan();
    uint16_t i;

    /* 辅助生成的 NaN 位型精确等于规范值，不依赖 NAN 宏变体。 */
    CHECK(float_to_bits(nan_value) == FLOAT_QUIET_NAN_BITS);
    CHECK(float_to_bits(nan_value) == 0x7FC00000U);

    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        value[i]    = nan_value;
        frontend[i] = nan_value;
        status[i]   = (uint16_t)(i + 1U); /* 覆盖状态 1..8 全部非零码 */
    }
    view.value      = value;
    view.frontend   = frontend;
    view.status     = status;
    view.cjc_temp   = nan_value;
    view.fault_word = 0U;

    /* 故障状态与 NaN 并存：工程值/M 编码为 0x7FC0、0x0000，状态码保持原值。 */
    for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
        uint16_t base = (uint16_t)(i * REG_MAP_CH_IN_STRIDE);

        CHECK(reg_map_input_read(&view, base, REG_MAP_CH_IN_LEN, buf) == MODBUS_SLAVE_EX_NONE);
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

    /* b4..b15 必须被屏蔽；锁存输入中的高位也不得泄漏。 */
    CHECK(reg_map_fault_word(1U, 0xFFFFU) == 0x000EU);
    CHECK(reg_map_fault_word(0U, 0xFFFFU) == 0x000FU);
}

/*----------------------------------------------------------------------------*/
/* 测试入口                                                                   */
/*----------------------------------------------------------------------------*/

int main(void)
{
    test_roundtrip();
    test_codec_words();
    test_ch_merge();
    test_cal_codec_and_merge();
    test_geometry_and_write_locate_identity();
    test_write_locate_lock_and_bounds();
    test_exhaustive_models();
    test_holding_read_range_and_values();
    test_input_read_range_and_layout();
    test_invalid_measure_nan();
    test_fault_word();

    printf("%d checks, %d failures\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}
