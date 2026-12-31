/**
 * @file reg_map.c
 * @brief Modbus 数据空间映射：寻址、校验与寄存器编解码。
 *
 * 地址几何固定，SKU 只过滤未装配通道；完整布局见 docs/component/reg_map.md。
 */

#include "reg_map.h"

#include <stdbool.h>
#include <string.h>

/*----------------------------------------------------------------------------*/
/* 编译期几何守卫                                                             */
/*----------------------------------------------------------------------------*/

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

/*----------------------------------------------------------------------------*/
/* 内部编解码与范围判定                                                       */
/*----------------------------------------------------------------------------*/

/** @brief 把一个大端 float32 写成两个寄存器（高字在前）。 */
static void put_float(uint8_t* buf,
                      float value)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    modbus_slave_put_u16(&buf[0], (uint16_t)(bits >> 16));
    modbus_slave_put_u16(&buf[2], (uint16_t)(bits & 0xFFFFU));
}

/** @brief 从两个寄存器读出一个大端 float32（高字在前）。 */
static float get_float(const uint8_t* buf)
{
    uint32_t bits;
    float value;

    bits = ((uint32_t)modbus_slave_get_u16(&buf[0]) << 16)
           | (uint32_t)modbus_slave_get_u16(&buf[2]);
    memcpy(&value, &bits, sizeof(value));
    return value;
}

/** @brief 返回大端 float32 寄存器对中的一个字（0 为高字，1 为低字）。 */
static uint16_t float_word(float value,
                           uint16_t index)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    return (uint16_t)((index == 0U) ? (bits >> 16) : (bits & 0xFFFFU));
}

/** @brief 把类型化通道配置编码为 10 个大端寄存器。 */
static void ch_encode(const ch_config_t* cfg,
                      uint8_t* buf)
{
    ch_type_t type = (ch_type_t)cfg->type;
    uint16_t code;

    switch ( type ) {
        case CH_TYPE_TC:
            code = (uint16_t)cfg->tc_type;
            break;
        case CH_TYPE_PT100:
            code = 8U;
            break;
        case CH_TYPE_4_20MA:
            code = 9U;
            break;
        case CH_TYPE_0_10V:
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

/** @brief 把 10 个大端寄存器解码为类型化通道配置（未知类型码映射为 0xFF）。 */
static void ch_decode(const uint8_t* buf,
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

/** @brief 编码单寄存器无符号 16 位值（大端）。 */
static void dev_encode(uint16_t addr,
                       uint8_t* buf)
{
    modbus_slave_put_u16(&buf[0], addr);
}

/** @brief 把通道 4 槽校准系数编码为 16 个大端寄存器。 */
static void cal_encode(const ch_cal_t* cal,
                       uint8_t* buf)
{
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        put_float(&buf[8U * (uint16_t)slot], cal->k[slot]);
        put_float(&buf[8U * (uint16_t)slot + 4U], cal->b[slot]);
    }
}

/** @brief 把 16 个大端寄存器解码为通道 4 槽校准系数。 */
static void cal_decode(const uint8_t* buf,
                       ch_cal_t* cal)
{
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        cal->k[slot] = get_float(&buf[8U * (uint16_t)slot]);
        cal->b[slot] = get_float(&buf[8U * (uint16_t)slot + 4U]);
    }
}

/** @brief 判断半开地址区间是否触及受保护的非空半开区间（32 位防溢出）。 */
static bool range_touches(uint16_t start,
                          uint16_t count,
                          uint16_t base,
                          uint16_t end)
{
    uint32_t request_end = (uint32_t)start + (uint32_t)count;

    return (base < end) && (count != 0U) && ((uint32_t)start < (uint32_t)end)
           && (request_end > (uint32_t)base);
}

/*----------------------------------------------------------------------------*/
/* 公开接口                                                                   */
/*----------------------------------------------------------------------------*/

modbus_slave_exception_t reg_map_holding_read(const reg_map_holding_view_t* view,
                                              uint16_t start,
                                              uint16_t count,
                                              uint8_t* buf)
{
    uint16_t cfg_end = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_CFG_LEN);
    uint16_t cal_end = (uint16_t)(REG_MAP_CAL_BASE
                                  + (BOARD_CHANNEL_COUNT * REG_MAP_CH_CAL_LEN));
    uint16_t pos     = 0U;
    uint8_t block[REG_MAP_CH_CAL_LEN * 2U];

    if ( (count == 0U) || (((uint32_t)start + (uint32_t)count) > (uint32_t)REG_MAP_HOLDING_LEN) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( range_touches(start, count, cfg_end, REG_MAP_DEV_BASE)
         || range_touches(start, count, cal_end, REG_MAP_HOLDING_LEN) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }

    while ( pos < count ) {
        uint16_t addr = (uint16_t)(start + pos);
        uint16_t left = (uint16_t)(count - pos);
        uint16_t n;
        const uint8_t* src;

        if ( addr < REG_MAP_DEV_BASE ) {
            uint8_t ch  = (uint8_t)(addr / REG_MAP_CH_CFG_LEN);
            uint16_t in = (uint16_t)(addr % REG_MAP_CH_CFG_LEN);

            n = (uint16_t)(REG_MAP_CH_CFG_LEN - in);
            if ( n > left ) {
                n = left;
            }
            ch_encode(&view->cfg[ch], block);
            src = &block[2U * in];
        } else if ( addr == REG_MAP_DEV_BASE ) {
            dev_encode(view->dev_addr, block);
            n   = 1U;
            src = block;
        } else if ( addr == REG_MAP_UNLOCK_BASE ) {
            dev_encode((uint16_t)view->cal_unlocked, block);
            n   = 1U;
            src = block;
        } else {
            uint16_t rel = (uint16_t)(addr - REG_MAP_CAL_BASE);
            uint8_t ch   = (uint8_t)(rel / REG_MAP_CH_CAL_LEN);
            uint16_t in  = (uint16_t)(rel % REG_MAP_CH_CAL_LEN);

            n = (uint16_t)(REG_MAP_CH_CAL_LEN - in);
            if ( n > left ) {
                n = left;
            }
            cal_encode(&view->cal[ch], block);
            src = &block[2U * in];
        }
        memcpy(&buf[2U * pos], src, 2U * n);
        pos = (uint16_t)(pos + n);
    }
    return MODBUS_SLAVE_EX_NONE;
}

modbus_slave_exception_t reg_map_input_read(const reg_map_input_view_t* view,
                                            uint16_t start,
                                            uint16_t count,
                                            uint8_t* buf)
{
    uint16_t ch_end       = (uint16_t)(BOARD_CHANNEL_COUNT * REG_MAP_CH_IN_STRIDE);
    uint16_t frontend_end = (uint16_t)(REG_MAP_FRONTEND_BASE
                                       + (BOARD_CHANNEL_COUNT * REG_MAP_FRONTEND_CH_LEN));

    if ( (count == 0U) || (((uint32_t)start + (uint32_t)count) > (uint32_t)REG_MAP_FRONTEND_END) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }
    if ( range_touches(start, count, ch_end, REG_MAP_SYS_BASE)
         || range_touches(start, count, frontend_end, REG_MAP_FRONTEND_END) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }

    for ( uint16_t i = 0U; i < count; ++i ) {
        uint16_t addr = (uint16_t)(start + i);
        uint16_t word;

        if ( addr < REG_MAP_SYS_BASE ) {
            uint16_t ch  = (uint16_t)(addr / REG_MAP_CH_IN_STRIDE);
            uint16_t off = (uint16_t)(addr % REG_MAP_CH_IN_STRIDE);

            if ( off == 0U ) {
                word = float_word(view->value[ch], 0U);
            } else if ( off == 1U ) {
                word = float_word(view->value[ch], 1U);
            } else {
                word = view->status[ch];
            }
        } else if ( addr == REG_MAP_SYS_BASE ) {
            word = float_word(view->cjc_temp, 0U);
        } else if ( addr == (REG_MAP_SYS_BASE + 1U) ) {
            word = float_word(view->cjc_temp, 1U);
        } else if ( addr == (REG_MAP_SYS_BASE + 2U) ) {
            word = view->fault_word;
        } else {
            uint16_t off = (uint16_t)(addr - REG_MAP_FRONTEND_BASE);
            uint16_t ch  = (uint16_t)(off / REG_MAP_FRONTEND_CH_LEN);

            word = float_word(view->frontend[ch], (uint16_t)(off % REG_MAP_FRONTEND_CH_LEN));
        }
        modbus_slave_put_u16(&buf[2U * i], word);
    }
    return MODBUS_SLAVE_EX_NONE;
}

modbus_slave_exception_t reg_map_holding_write_locate(uint16_t start,
                                                      uint16_t count,
                                                      bool cal_unlocked,
                                                      reg_map_write_t* out)
{
    uint32_t start32 = (uint32_t)start;
    uint32_t count32 = (uint32_t)count;
    uint32_t end32   = start32 + count32;
    uint32_t cfg_end = (uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_CFG_LEN;
    uint32_t cal_end = (uint32_t)REG_MAP_CAL_BASE
                       + ((uint32_t)BOARD_CHANNEL_COUNT * (uint32_t)REG_MAP_CH_CAL_LEN);

    if ( !cal_unlocked
         && range_touches(start, count, REG_MAP_CAL_BASE, REG_MAP_HOLDING_LEN) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }

    if ( (count == 0U) || (end32 > (uint32_t)REG_MAP_HOLDING_LEN) ) {
        return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
    }

    if ( start32 < (uint32_t)REG_MAP_DEV_BASE ) {
        if ( (end32 > cfg_end)
             || ((start32 / REG_MAP_CH_CFG_LEN) != ((end32 - 1U) / REG_MAP_CH_CFG_LEN)) ) {
            return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
        }
        out->kind    = REG_MAP_WRITE_CH_CFG;
        out->channel = (uint8_t)(start32 / REG_MAP_CH_CFG_LEN);
        out->offset  = (uint16_t)(start32 % REG_MAP_CH_CFG_LEN);
        return MODBUS_SLAVE_EX_NONE;
    }

    if ( (start32 == (uint32_t)REG_MAP_DEV_BASE) && (count32 == 1U) ) {
        out->kind    = REG_MAP_WRITE_DEV;
        out->channel = 0xFFU;
        out->offset  = 0U;
        return MODBUS_SLAVE_EX_NONE;
    }

    if ( (start32 == (uint32_t)REG_MAP_UNLOCK_BASE) && (count32 == 1U) ) {
        out->kind    = REG_MAP_WRITE_UNLOCK;
        out->channel = 0xFFU;
        out->offset  = 0U;
        return MODBUS_SLAVE_EX_NONE;
    }

    if ( start32 >= (uint32_t)REG_MAP_CAL_BASE ) {
        uint32_t rel = start32 - (uint32_t)REG_MAP_CAL_BASE;

        if ( (end32 > cal_end)
             || ((rel / REG_MAP_CH_CAL_LEN) != ((rel + count32 - 1U) / REG_MAP_CH_CAL_LEN)) ) {
            return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
        }
        out->kind    = REG_MAP_WRITE_CH_CAL;
        out->channel = (uint8_t)(rel / REG_MAP_CH_CAL_LEN);
        out->offset  = (uint16_t)(rel % REG_MAP_CH_CAL_LEN);
        return MODBUS_SLAVE_EX_NONE;
    }

    return MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS;
}

void reg_map_ch_merge(const ch_config_t* current,
                      uint16_t offset,
                      const uint8_t* bytes,
                      uint16_t count,
                      ch_config_t* out)
{
    uint8_t block[REG_MAP_CH_CFG_LEN * 2U];

    ch_encode(current, block);
    memcpy(&block[2U * offset], bytes, 2U * count);
    ch_decode(block, out);
}

void reg_map_cal_merge(const ch_cal_t* current,
                       uint16_t offset,
                       const uint8_t* bytes,
                       uint16_t count,
                       ch_cal_t* out)
{
    uint8_t block[REG_MAP_CH_CAL_LEN * 2U];

    cal_encode(current, block);
    memcpy(&block[2U * offset], bytes, 2U * count);
    cal_decode(block, out);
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
