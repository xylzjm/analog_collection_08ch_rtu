/* app/config_validate.c */

/**
 * @file config_validate.c
 * @brief 配置校验与归一化、从站地址基址范围的纯逻辑实现。
 */

#include "config_validate.h"

#include "float_util.h"
#include "modbus_slave.h"
#include "reg_map.h"

Q_ASSERT_STATIC((REG_MAP_DEV_ADDR_MAX + BOARD_ADDR_SWITCH_CODE_MAX)
                == MODBUS_SLAVE_ADDRESS_MAX);
Q_ASSERT_STATIC((REG_MAP_DEFAULT_DEV_ADDR >= MODBUS_SLAVE_ADDRESS_MIN)
                && (REG_MAP_DEFAULT_DEV_ADDR <= REG_MAP_DEV_ADDR_MAX));

bool config_validate(ch_config_t* cfg)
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

bool config_addr_valid(uint16_t addr)
{
    return (addr >= MODBUS_SLAVE_ADDRESS_MIN) && (addr <= REG_MAP_DEV_ADDR_MAX);
}
