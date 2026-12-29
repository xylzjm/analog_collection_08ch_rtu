/**
 * @file channel_cal.c
 * @brief 出厂两点校准的纯逻辑实现。
 */

#include "channel_cal.h"
#include "float_util.h"

/** @brief 各校准槽的偏置绝对值上限。 */
static const float b_limit[CH_CAL_SLOT_COUNT] = {
    CH_CAL_TC_B_LIMIT_MV,
    CH_CAL_PT100_B_LIMIT_OHM,
    CH_CAL_CURRENT_B_LIMIT_MA,
    CH_CAL_VOLTAGE_B_LIMIT_V,
};

void ch_cal_identity(ch_cal_t* cal)
{
    uint8_t slot;

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        cal->k[slot] = 1.0f;
        cal->b[slot] = 0.0f;
    }
}

bool ch_cal_validate(const ch_cal_t* cal)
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
