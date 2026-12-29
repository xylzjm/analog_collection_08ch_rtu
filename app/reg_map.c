/**
 * @file reg_map.c
 * @brief Modbus 数据空间映射：跨度表、寻址与寄存器编解码。
 */

#include "reg_map.h"

#include <stdbool.h>
#include <string.h>

/*
 * 唯一的寄存器映射。保持寄存器含通道配置 16n、设备 128、解锁 129 与
 * 每通道 16 寄存器的校准表；输入寄存器保留紧凑布局 0..26，并为每通道
 * 单独建立未校准前端物理量 2 寄存器跨度。通道行由 board_config.h 派生。
 */
/** @brief 不属于任何通道的跨度的通道字段。 */
#define SPAN_NO_CHANNEL 0xFFU

/** @brief 通道配置块之间的地址步进（保持寄存器）。 */
#define SPAN_HOLDING_STRIDE 16U

static const reg_span_t spans[] = {
#define X(pos)                                                   \
    {REG_SPACE_HOLDING, (uint16_t)((pos) * SPAN_HOLDING_STRIDE), \
     REG_MAP_CH_CFG_LEN, REG_SPAN_CH_CFG, (uint8_t)(pos)},
    BOARD_POSITIONS(X)
#undef X
        {REG_SPACE_HOLDING, REG_MAP_DEV_BASE, 1U, REG_SPAN_DEV, SPAN_NO_CHANNEL},
    {REG_SPACE_HOLDING, REG_MAP_UNLOCK_BASE, 1U, REG_SPAN_UNLOCK, SPAN_NO_CHANNEL},
#define X(pos)                                                        \
    {REG_SPACE_HOLDING, REG_MAP_CH_CAL_BASE(pos), REG_MAP_CH_CAL_LEN, \
     REG_SPAN_CH_CAL, (uint8_t)(pos)},
    BOARD_POSITIONS(X)
#undef X
        {REG_SPACE_INPUT, 0U, REG_MAP_INPUT_LEN, REG_SPAN_INPUT, SPAN_NO_CHANNEL},
#define X(pos)                                                                \
    {REG_SPACE_INPUT, REG_MAP_CH_FRONTEND_BASE(pos), REG_MAP_FRONTEND_CH_LEN, \
     REG_SPAN_FRONTEND, (uint8_t)(pos)},
    BOARD_POSITIONS(X)
#undef X
};

/* 编译期守卫：每位置有配置/校准/前端三行，再加设备、解锁与原输入区。 */
Q_ASSERT_STATIC((sizeof(spans) / sizeof(spans[0]))
                == ((BOARD_POSITION_COUNT * 3U) + 3U));
Q_ASSERT_STATIC(REG_MAP_SYS_BASE == (BOARD_POSITION_COUNT * REG_MAP_CH_IN_STRIDE));
Q_ASSERT_STATIC(REG_MAP_INPUT_LEN == (REG_MAP_SYS_BASE + REG_MAP_SYS_LEN));
Q_ASSERT_STATIC(REG_MAP_CH_CAL_LEN == SPAN_HOLDING_STRIDE);
Q_ASSERT_STATIC(REG_MAP_HOLDING_LEN
                == (REG_MAP_CAL_BASE + (BOARD_POSITION_COUNT * REG_MAP_CH_CAL_LEN)));
Q_ASSERT_STATIC(REG_MAP_FRONTEND_BASE == REG_MAP_INPUT_LEN);
Q_ASSERT_STATIC(REG_MAP_FRONTEND_END
                == (REG_MAP_FRONTEND_BASE + (BOARD_POSITION_COUNT * REG_MAP_FRONTEND_CH_LEN)));

/**
 * @brief 把一个大端 float32 写成两个寄存器（高字在前）。
 */
static void put_float(uint8_t* buf, float value)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    modbus_slave_put_u16(&buf[0], (uint16_t)(bits >> 16));
    modbus_slave_put_u16(&buf[2], (uint16_t)(bits & 0xFFFFU));
}

/**
 * @brief 从两个寄存器读出一个大端 float32（高字在前）。
 */
static float get_float(const uint8_t* buf)
{
    uint32_t bits;
    float value;

    bits = ((uint32_t)modbus_slave_get_u16(&buf[0]) << 16)
           | (uint32_t)modbus_slave_get_u16(&buf[2]);
    memcpy(&value, &bits, sizeof(value));
    return value;
}

/**
 * @brief 查找完整包含某个地址范围的跨度。
 *
 * @param space 要搜索的数据空间。
 * @param start 首地址（0 基）。
 * @param count 寄存器或位的数量；必须 >= 1。
 * @return 包含该范围的跨度；范围为空、跨越块边界、落入未映射空档或超出
 *         数据空间时返回 NULL。
 */
static const reg_span_t* reg_map_find(reg_space_t space,
                                      uint16_t start,
                                      uint16_t count)
{
    uint32_t end;
    size_t i;

    if ( count == 0U ) {
        return NULL;
    }
    end = (uint32_t)start + (uint32_t)count;

    for ( i = 0U; i < (sizeof(spans) / sizeof(spans[0])); ++i ) {
        const reg_span_t* span = &spans[i];

        if ( span->space != space ) {
            continue;
        }
        /* 未装配的通道位置不属于映射：表描述的是 8 位置板级布局，由 SKU
         * 装配情况过滤。 */
        if ( ((span->kind == REG_SPAN_CH_CFG)
              || (span->kind == REG_SPAN_CH_CAL)
              || (span->kind == REG_SPAN_FRONTEND))
             && (span->channel >= BOARD_CHANNEL_COUNT) ) {
            continue;
        }
        if ( span->kind == REG_SPAN_INPUT ) {
            /* 输入区单跨度：少通道 SKU 的未装配通道区间不属于映射，系统区
             * 24..26 固定有效。 */
            uint32_t ch_end = (uint32_t)BOARD_CHANNEL_COUNT
                              * (uint32_t)REG_MAP_CH_IN_STRIDE;

            if ( (ch_end < (uint32_t)REG_MAP_SYS_BASE)
                 && ((uint32_t)start < (uint32_t)REG_MAP_SYS_BASE)
                 && (end > ch_end) ) {
                return NULL;
            }
        }
        if ( ((uint32_t)span->base <= (uint32_t)start)
             && (end <= ((uint32_t)span->base + (uint32_t)span->n)) ) {
            return span;
        }
    }
    return NULL;
}

modbus_slave_exception_t reg_map_check(reg_space_t space,
                                       uint16_t start,
                                       uint16_t count,
                                       const reg_span_t** out)
{
    const reg_span_t* span;
    bool space_mapped = false;
    size_t i;

    for ( i = 0U; i < (sizeof(spans) / sizeof(spans[0])); ++i ) {
        if ( spans[i].space == space ) {
            space_mapped = true;
            break;
        }
    }
    if ( !space_mapped ) {
        return MODBUS_SLAVE_EX_ILLEGAL_FUNCTION;
    }

    span = reg_map_find(space, start, count);
    if ( span == NULL ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( out != NULL ) {
        *out = span;
    }
    return MODBUS_SLAVE_EX_NONE;
}

/** @brief 判断半开地址区间是否触及受保护的半开区间。 */
static bool range_touches(uint16_t start,
                          uint16_t count,
                          uint16_t base,
                          uint16_t end)
{
    uint32_t request_end = (uint32_t)start + (uint32_t)count;

    return (count != 0U) && ((uint32_t)start < (uint32_t)end)
           && (request_end > (uint32_t)base);
}

bool reg_map_cal_touches(reg_space_t space,
                         uint16_t start,
                         uint16_t count)
{
    if ( space == REG_SPACE_HOLDING ) {
        return range_touches(start, count, REG_MAP_CAL_BASE, REG_MAP_HOLDING_LEN);
    }
    if ( space == REG_SPACE_INPUT ) {
        return range_touches(start, count, REG_MAP_FRONTEND_BASE, REG_MAP_FRONTEND_END);
    }
    return false;
}

bool reg_map_cal_write_valid(uint16_t start,
                             uint16_t count)
{
    if ( (count != REG_MAP_CAL_SLOT_LEN) || (start < REG_MAP_CAL_BASE) ) {
        return false;
    }
    if ( ((uint32_t)start + (uint32_t)count) > REG_MAP_HOLDING_LEN ) {
        return false;
    }
    return (((uint32_t)start - (uint32_t)REG_MAP_CAL_BASE) % REG_MAP_CAL_SLOT_LEN) == 0U;
}

void reg_map_ch_encode(const ch_config_t* cfg,
                       uint8_t* buf)
{
    uint16_t code;

    switch ( cfg->type ) {
        case (uint8_t)CH_TYPE_TC:
            code = (uint16_t)cfg->tc_type;
            break;
        case (uint8_t)CH_TYPE_PT100:
            code = 8U;
            break;
        case (uint8_t)CH_TYPE_4_20MA:
            code = 9U;
            break;
        case (uint8_t)CH_TYPE_0_10V:
            code = 10U;
            break;
        default:
            code = 11U; /* 有意越界；回读为非法值 */
            break;
    }

    modbus_slave_put_u16(&buf[0], code);
    modbus_slave_put_u16(&buf[2], cfg->rate_code);
    put_float(&buf[4], cfg->linear_min);
    put_float(&buf[8], cfg->linear_max);
    put_float(&buf[12], cfg->offset);
    put_float(&buf[16], cfg->gain);
}

void reg_map_ch_decode(const uint8_t* buf,
                       ch_config_t* cfg)
{
    uint16_t code = modbus_slave_get_u16(&buf[0]);

    cfg->rate_code  = modbus_slave_get_u16(&buf[2]);
    cfg->linear_min = get_float(&buf[4]);
    cfg->linear_max = get_float(&buf[8]);
    cfg->offset     = get_float(&buf[12]);
    cfg->gain       = get_float(&buf[16]);

    if ( code < 8U ) {
        cfg->type    = (uint8_t)CH_TYPE_TC;
        cfg->tc_type = (uint8_t)code;
    } else if ( code == 8U ) {
        cfg->type    = (uint8_t)CH_TYPE_PT100;
        cfg->tc_type = CH_TC_TYPE_NONE;
    } else if ( code == 9U ) {
        cfg->type    = (uint8_t)CH_TYPE_4_20MA;
        cfg->tc_type = CH_TC_TYPE_NONE;
    } else if ( code == 10U ) {
        cfg->type    = (uint8_t)CH_TYPE_0_10V;
        cfg->tc_type = CH_TC_TYPE_NONE;
    } else {
        /* 只做布局：未知码变为校验器会拒绝的哨兵值。 */
        cfg->type    = 0xFFU;
        cfg->tc_type = CH_TC_TYPE_NONE;
    }
}

void reg_map_dev_encode(uint16_t addr,
                        uint8_t* buf)
{
    modbus_slave_put_u16(&buf[0], addr);
}

uint16_t reg_map_dev_decode(const uint8_t* buf)
{
    return modbus_slave_get_u16(&buf[0]);
}

void reg_map_cal_encode(const ch_cal_t* cal,
                        uint8_t* buf)
{
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        put_float(&buf[8U * (uint16_t)slot], cal->k[slot]);
        put_float(&buf[8U * (uint16_t)slot + 4U], cal->b[slot]);
    }
}

void reg_map_cal_decode(const uint8_t* buf,
                        ch_cal_t* cal)
{
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        cal->k[slot] = get_float(&buf[8U * (uint16_t)slot]);
        cal->b[slot] = get_float(&buf[8U * (uint16_t)slot + 4U]);
    }
}

/**
 * @brief 返回大端 float32 寄存器对中的一个字。
 *
 * @param value 待拆分的值。
 * @param index 0 为高字，1 为低字。
 */
static uint16_t float_word(float value,
                           uint16_t index)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    return (uint16_t)((index == 0U) ? (bits >> 16) : (bits & 0xFFFFU));
}

void reg_map_input_encode(const float* value,
                          const uint16_t* status,
                          float cjc_temp,
                          uint16_t fault_word,
                          uint16_t start,
                          uint16_t count,
                          uint8_t* buf)
{
    uint16_t i;

    for ( i = 0U; i < count; ++i ) {
        uint16_t addr = (uint16_t)(start + i);
        uint16_t word;

        if ( addr < REG_MAP_SYS_BASE ) {
            uint16_t ch  = (uint16_t)(addr / REG_MAP_CH_IN_STRIDE);
            uint16_t off = (uint16_t)(addr % REG_MAP_CH_IN_STRIDE);

            if ( off == 0U ) {
                word = float_word(value[ch], 0U);
            } else if ( off == 1U ) {
                word = float_word(value[ch], 1U);
            } else {
                word = status[ch];
            }
        } else if ( addr == REG_MAP_SYS_BASE ) {
            word = float_word(cjc_temp, 0U);
        } else if ( addr == (REG_MAP_SYS_BASE + 1U) ) {
            word = float_word(cjc_temp, 1U);
        } else if ( addr == (REG_MAP_SYS_BASE + 2U) ) {
            word = fault_word;
        } else {
            word = 0U; /* 防御：越界地址不会来自 reg_map_check() */
        }
        modbus_slave_put_u16(&buf[2U * i], word);
    }
}

void reg_map_frontend_encode(const float* frontend,
                             uint16_t start,
                             uint16_t count,
                             uint8_t* buf)
{
    uint16_t i;

    for ( i = 0U; i < count; ++i ) {
        uint16_t addr = (uint16_t)(start + i);
        uint16_t off  = (uint16_t)(addr - REG_MAP_FRONTEND_BASE);
        uint16_t ch   = (uint16_t)(off / REG_MAP_FRONTEND_CH_LEN);
        uint16_t word = float_word(frontend[ch], (uint16_t)(off % REG_MAP_FRONTEND_CH_LEN));

        modbus_slave_put_u16(&buf[2U * i], word);
    }
}

uint16_t reg_map_fault_word(uint8_t cjc_valid,
                            uint16_t latched)
{
    uint16_t word = (uint16_t)(latched & REG_MAP_FAULT_LATCHED_MASK);

    if ( cjc_valid == 0U ) {
        word |= REG_MAP_FAULT_CJC;
    }
    return word;
}
