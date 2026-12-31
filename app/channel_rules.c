/**
 * @file channel_rules.c
 * @brief 配置校验与归一化、从站地址基址范围、工厂校准规则的纯逻辑实现。
 */

#include "channel_rules.h"

#include "float_util.h"
#include "modbus_slave.h"
#include "reg_map.h"

/*----------------------------------------------------------------------------*/
/* 编译期约束与限幅                                                           */
/*----------------------------------------------------------------------------*/

Q_ASSERT_STATIC((REG_MAP_DEV_ADDR_MAX + BOARD_ADDR_SWITCH_CODE_MAX)
                == MODBUS_SLAVE_ADDRESS_MAX);
Q_ASSERT_STATIC((REG_MAP_DEFAULT_DEV_ADDR >= MODBUS_SLAVE_ADDRESS_MIN)
                && (REG_MAP_DEFAULT_DEV_ADDR <= REG_MAP_DEV_ADDR_MAX));

/** @brief 按 TC/PT100/4-20 mA/0-10 V 槽序排列的偏置绝对值上限。 */
static const float b_limit[CH_CAL_SLOT_COUNT] = {
    CH_CAL_TC_B_LIMIT_MV,
    CH_CAL_PT100_B_LIMIT_OHM,
    CH_CAL_CURRENT_B_LIMIT_MA,
    CH_CAL_VOLTAGE_B_LIMIT_V,
};

/*----------------------------------------------------------------------------*/
/* 公开接口                                                                   */
/*----------------------------------------------------------------------------*/

void channel_cal_identity(ch_cal_t* cal)
{
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        cal->k[slot] = 1.0f;
        cal->b[slot] = 0.0f;
    }
}

bool channel_cal_validate(const ch_cal_t* cal)
{
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        if ( !float_is_finite(cal->k[slot])
             || !float_is_finite(cal->b[slot])
             || (cal->k[slot] < CH_CAL_K_MIN)
             || (cal->k[slot] > CH_CAL_K_MAX)
             || (cal->b[slot] < -b_limit[slot])
             || (cal->b[slot] > b_limit[slot]) ) {
            return false;
        }
    }
    return true;
}

bool channel_cfg_validate(ch_config_t* cfg)
{
    ch_config_t norm;

    norm = *cfg;

    if ( norm.type >= (uint8_t)CH_TYPE_MAX ) {
        return false;
    }

    if ( norm.type == (uint8_t)CH_TYPE_TC ) {
        if ( norm.tc_type > (uint8_t)CH_TC_TYPE_T ) {
            return false;
        }
    } else {
        norm.tc_type = CH_TC_TYPE_NONE;
    }

    if ( norm.rate_code > CH_CONFIG_RATE_CODE_MAX ) {
        return false;
    }

    if ( !float_is_finite(norm.linear_min)
         || !float_is_finite(norm.linear_max)
         || !float_is_finite(norm.offset)
         || !float_is_finite(norm.gain) ) {
        return false;
    }

    if ( norm.type != (uint8_t)CH_TYPE_4_20MA
         && norm.type != (uint8_t)CH_TYPE_0_10V ) {
        norm.linear_min = 0.0f;
        norm.linear_max = 0.0f;
    }

    *cfg = norm;
    return true;
}

bool channel_cfg_addr_valid(uint16_t addr)
{
    return (addr >= MODBUS_SLAVE_ADDRESS_MIN) && (addr <= REG_MAP_DEV_ADDR_MAX);
}
