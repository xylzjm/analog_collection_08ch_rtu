/**
 * @file channel_filter.c
 * @brief 通道码值软件滤波实现（docs/ao/channel_ao.md 滤波小节）。
 */

#include "channel_filter.h"

#if ( CHANNEL_FILTER_ENABLE != 0 )

/*----------------------------------------------------------------------------*/
/* 内部辅助函数                                                               */
/*----------------------------------------------------------------------------*/

/** @brief 计算正奇数长度窗口的中位数（局部插入排序）。 */
static int32_t median(const int32_t* values)
{
    int32_t sorted[CHANNEL_FILTER_WINDOW];
    int32_t key;
    uint16_t i;
    uint16_t j;
    const uint16_t window_len = (uint16_t)CHANNEL_FILTER_WINDOW;

    for ( i = 0U; i < window_len; ++i ) {
        sorted[i] = values[i];
    }
    for ( i = 1U; i < window_len; ++i ) {
        key = sorted[i];
        j   = i;
        while ( (j > 0U) && (sorted[j - 1U] > key) ) {
            sorted[j] = sorted[j - 1U];
            --j;
        }
        sorted[j] = key;
    }
    return sorted[CHANNEL_FILTER_WINDOW / 2U];
}

/**
 * @brief 向最近整数取整（半值远离零）。
 *
 * float→int32 转换依赖 24 位有符号域契约；中值与 EMA 凸组合不外溢。
 * 状态超出 int32 时转换为未定义行为，该路径在契约下不可达。
 */
static int32_t round_to_int(float x)
{
    return (int32_t)((x >= 0.0f) ? (x + 0.5f) : (x - 0.5f));
}

/*----------------------------------------------------------------------------*/
/* 公开接口                                                                   */
/*----------------------------------------------------------------------------*/

void channel_filter_init(channel_filter_t* f,
                         uint32_t rate_millihz)
{
    float rate_hz = (float)rate_millihz / 1000.0f;

    /* α = 1/(1+τ·R)；速率 0 视为关闭 EMA 平滑（仅剩中值级）。 */
    f->alpha = (rate_hz > 0.0f)
                   ? (1.0f / (1.0f + (CHANNEL_FILTER_TAU_SEC * rate_hz)))
                   : 1.0f;
    channel_filter_reset(f);
}

void channel_filter_reset(channel_filter_t* f)
{
    f->count     = 0U;
    f->ema_state = 0.0f;
}

int32_t channel_filter_push(channel_filter_t* f,
                            int32_t code)
{
    int32_t med;
    float input;
    uint16_t i;
    const uint16_t window_len = (uint16_t)CHANNEL_FILTER_WINDOW;

    if ( f->count == 0U ) {
        /* 首值预填窗口与 EMA，返回原码值，立即有效、无暖机跳变。 */
        for ( i = 0U; i < window_len; ++i ) {
            f->window[i] = code;
        }
        f->count     = (uint8_t)CHANNEL_FILTER_WINDOW;
        f->ema_state = (float)code;
        return code;
    }

    for ( i = 0U; i < (uint16_t)(window_len - 1U); ++i ) {
        f->window[i] = f->window[i + 1U];
    }
    f->window[window_len - 1U] = code;

    med          = median(f->window);
    input        = (float)med;
    f->ema_state = f->ema_state + (f->alpha * (input - f->ema_state));
    return round_to_int(f->ema_state);
}

#else /* CHANNEL_FILTER_ENABLE == 0 */

/*----------------------------------------------------------------------------*/
/* 滤波关闭（直通）                                                           */
/*----------------------------------------------------------------------------*/

void channel_filter_init(channel_filter_t* f,
                         uint32_t rate_millihz)
{
    (void)f;
    (void)rate_millihz;
}

void channel_filter_reset(channel_filter_t* f)
{
    (void)f;
}

int32_t channel_filter_push(channel_filter_t* f,
                            int32_t code)
{
    (void)f;
    return code;
}

#endif
