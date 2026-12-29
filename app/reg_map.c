/**
 * @file reg_map.c
 * @brief Modbus 数据空间映射：跨度表、寻址与寄存器编解码。
 */

#include "reg_map.h"

#include <stdbool.h>
#include <string.h>

/*
 * 唯一的寄存器映射。保持寄存器含 0..79 的连续通道配置、80 设备、81 解锁与
 * 82..209 的连续校准表；输入寄存器保留紧凑布局 0..26，并为每通道单独建立
 * 未校准前端物理量 2 寄存器跨度。地址几何固定，SKU 只过滤未装配通道。
 */
/** @brief 非单通道跨度的通道字段。 */
#define SPAN_NO_CHANNEL 0xFFU

static const reg_span_t spans[] = {
    {REG_SPACE_HOLDING, 0U, (uint16_t)(BOARD_POSITION_COUNT * REG_MAP_CH_CFG_LEN),
     REG_SPAN_CH_CFG, SPAN_NO_CHANNEL},
    {REG_SPACE_HOLDING, REG_MAP_DEV_BASE, 1U, REG_SPAN_DEV, SPAN_NO_CHANNEL},
    {REG_SPACE_HOLDING, REG_MAP_UNLOCK_BASE, 1U, REG_SPAN_UNLOCK, SPAN_NO_CHANNEL},
    {REG_SPACE_HOLDING, REG_MAP_CAL_BASE,
     (uint16_t)(BOARD_POSITION_COUNT * REG_MAP_CH_CAL_LEN),
     REG_SPAN_CH_CAL, SPAN_NO_CHANNEL},
    {REG_SPACE_INPUT, 0U, REG_MAP_INPUT_LEN, REG_SPAN_INPUT, SPAN_NO_CHANNEL},
#define X(pos)                                                                \
    {REG_SPACE_INPUT, REG_MAP_CH_FRONTEND_BASE(pos), REG_MAP_FRONTEND_CH_LEN, \
     REG_SPAN_FRONTEND, (uint8_t)(pos)},
    BOARD_POSITIONS(X)
#undef X
};

/* 编译期守卫：配置、设备、解锁、校准与输入各一行，再加每位置一个前端跨度。 */
Q_ASSERT_STATIC((sizeof(spans) / sizeof(spans[0])) == (BOARD_POSITION_COUNT + 5U));
Q_ASSERT_STATIC(REG_MAP_DEV_BASE == BOARD_POSITION_COUNT * REG_MAP_CH_CFG_LEN);
Q_ASSERT_STATIC(REG_MAP_UNLOCK_BASE == REG_MAP_DEV_BASE + 1U);
Q_ASSERT_STATIC(REG_MAP_CAL_BASE == REG_MAP_UNLOCK_BASE + 1U);
Q_ASSERT_STATIC(REG_MAP_SYS_BASE == (BOARD_POSITION_COUNT * REG_MAP_CH_IN_STRIDE));
Q_ASSERT_STATIC(REG_MAP_INPUT_LEN == (REG_MAP_SYS_BASE + REG_MAP_SYS_LEN));
Q_ASSERT_STATIC(REG_MAP_HOLDING_LEN
                == REG_MAP_CAL_BASE + BOARD_POSITION_COUNT * REG_MAP_CH_CAL_LEN);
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
        /* 前端按通道号过滤；配置与校准单跨度按已装配通道的前缀过滤。 */
        if ( (span->kind == REG_SPAN_FRONTEND)
             && (span->channel >= BOARD_CHANNEL_COUNT) ) {
            continue;
        }
        if ( span->kind == REG_SPAN_CH_CFG ) {
            if ( end > ((uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_CFG_LEN) ) {
                continue;
            }
        } else if ( span->kind == REG_SPAN_CH_CAL ) {
            if ( end > ((uint32_t)REG_MAP_CAL_BASE
                        + ((uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_CAL_LEN)) ) {
                continue;
            }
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

/** @brief 判断半开地址区间是否触及受保护的非空半开区间。 */
static bool range_touches(uint16_t start,
                          uint16_t count,
                          uint16_t base,
                          uint16_t end)
{
    uint32_t request_end = (uint32_t)start + (uint32_t)count;

    return (base < end) && (count != 0U) && ((uint32_t)start < (uint32_t)end)
           && (request_end > (uint32_t)base);
}

modbus_slave_exception_t reg_map_holding_read_check(uint16_t start,
                                                    uint16_t count)
{
    uint16_t cfg_end = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_CFG_LEN);
    uint16_t cal_end = (uint16_t)(REG_MAP_CAL_BASE
                                  + (BOARD_CHANNEL_COUNT * REG_MAP_CH_CAL_LEN));

    if ( (count == 0U) || (((uint32_t)start + count) > REG_MAP_HOLDING_LEN) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( range_touches(start, count, cfg_end, REG_MAP_DEV_BASE)
         || range_touches(start, count, cal_end, REG_MAP_HOLDING_LEN) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    return MODBUS_SLAVE_EX_NONE;
}

modbus_slave_exception_t reg_map_input_read_check(uint16_t start,
                                                  uint16_t count)
{
    uint16_t ch_end       = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_IN_STRIDE);
    uint16_t frontend_end = (uint16_t)(REG_MAP_FRONTEND_BASE
                                       + (BOARD_CHANNEL_COUNT * REG_MAP_FRONTEND_CH_LEN));

    if ( (count == 0U) || (((uint32_t)start + count) > REG_MAP_FRONTEND_END) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( range_touches(start, count, ch_end, REG_MAP_SYS_BASE)
         || range_touches(start, count, frontend_end, REG_MAP_FRONTEND_END) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    return MODBUS_SLAVE_EX_NONE;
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
            word = 0U; /* 防御：调用方已校验地址位于输入区 0..26 */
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
