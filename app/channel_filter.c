/**
 * @file channel_filter.c
 * @brief 通道码值软件滤波实现（docs/ao/channel_ao.md 滤波小节）。
 *
 * 纯整数/浮点算术，不依赖 libm；状态 24 B/实例，每 AO 独占。
 */

#include "channel_filter.h"

#if ( CHANNEL_FILTER_ENABLE != 0 )

/**
 * @brief 三个整数的中值（排序网络，三次比较交换）。
 */
static int32_t median3(int32_t a,
                       int32_t b,
                       int32_t c)
{
    int32_t t;

    if ( a > b ) {
        t = a;
        a = b;
        b = t;
    }
    if ( b > c ) {
        t = b;
        b = c;
        c = t;
    }
    if ( a > b ) {
        t = a;
        a = b;
        b = t;
    }
    return b;
}

/**
 * @brief 向最近整数取整（半值远离零）。
 *
 * float→int32 转换依赖 24 位码值契约：推入值与滤波状态恒在 24 位有符号域
 * 内（中值与 EMA 凸组合不外溢），转换结果必然可表达；状态越出 int32 时
 * 该转换为未定义行为（契约下不可达）。
 */
static int32_t round_to_int(float x)
{
    return (int32_t)((x >= 0.0f) ? (x + 0.5f) : (x - 0.5f));
}

#endif

void channel_filter_init(channel_filter_t* f,
                         uint32_t rate_millihz)
{
#if ( CHANNEL_FILTER_ENABLE != 0 )
    float rate_hz = (float)rate_millihz / 1000.0f;

    /* α = 1/(1+τ·R)；速率 0 视为关闭 EMA 平滑（仅剩中值级）。 */
    f->alpha = (rate_hz > 0.0f)
                   ? (1.0f / (1.0f + (CHANNEL_FILTER_TAU_SEC * rate_hz)))
                   : 1.0f;
    channel_filter_reset(f);
#else
    (void)f;
    (void)rate_millihz;
#endif
}

void channel_filter_reset(channel_filter_t* f)
{
#if ( CHANNEL_FILTER_ENABLE != 0 )
    f->count     = 0U;
    f->ema_state = 0.0f;
#else
    (void)f;
#endif
}

int32_t channel_filter_push(channel_filter_t* f,
                            int32_t code)
{
#if ( CHANNEL_FILTER_ENABLE != 0 )
    int32_t med;
    float input;

    if ( f->count == 0U ) {
        /* 首值预填整个窗口与 EMA 状态：立即有效，无暖机跳变。 */
        f->window[0] = code;
        f->window[1] = code;
        f->window[2] = code;
        f->count     = CHANNEL_FILTER_WINDOW;
        f->ema_state = (float)code;
        return code;
    }

    f->window[0] = f->window[1];
    f->window[1] = f->window[2];
    f->window[2] = code;

    med          = median3(f->window[0], f->window[1], f->window[2]);
    input        = (float)med;
    f->ema_state = f->ema_state + (f->alpha * (input - f->ema_state));
    return round_to_int(f->ema_state);
#else
    (void)f;
    return code;
#endif
}
