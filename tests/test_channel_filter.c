/**
 * @file test_channel_filter.c
 * @brief 中值+EMA 码值滤波的宿主测试（启用与直通双变体）。
 *
 * 同一源以 CHANNEL_FILTER_ENABLE=1/0 分别验证滤波与直通；独立 double 对照
 * 与解析锚点验证同一递推契约，设计依据见 docs/ao/channel_ao.md 的滤波小节。
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "channel_filter.h"

/*----------------------------------------------------------------------------*/
/* 测试断言                                                                   */
/*----------------------------------------------------------------------------*/

static int checks;
static int failures;

/** @brief 累计断言结果，失败时打印表达式与源码位置。 */
#define CHECK(cond)                                                \
    do {                                                           \
        ++checks;                                                  \
        if ( !(cond) ) {                                           \
            ++failures;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while ( 0 )

#if ( CHANNEL_FILTER_ENABLE != 0 )

/*----------------------------------------------------------------------------*/
/* 确定性激励                                                                 */
/*----------------------------------------------------------------------------*/

static uint32_t lcg_state;

/** @brief 为共享激励序列播种，保证可复现。 */
static void lcg_seed(uint32_t seed)
{
    lcg_state = seed;
}

/** @brief 生成 SIG24131 的 24 位有符号域激励码值。 */
static int32_t next_code(void)
{
    lcg_state = (lcg_state * 1103515245U) + 12345U;
    return (int32_t)((lcg_state >> 8) & 0xFFFFFFU) - 0x800000;
}

/** @brief 生成中小幅度激励（±16777），降低 float 状态舍入影响。 */
static int32_t next_small(void)
{
    return next_code() / 500;
}

/*----------------------------------------------------------------------------*/
/* double 对照实现（同一递推定义，无取整）                                    */
/*----------------------------------------------------------------------------*/

static double ref_window[CHANNEL_FILTER_WINDOW];
static double ref_ema;
static double ref_alpha;
static uint8_t ref_count;

/** @brief 对照实现的通用中值（拷贝后插入排序）。 */
static double mediand(const double* values)
{
    double sorted[CHANNEL_FILTER_WINDOW];
    double key;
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

/** @brief 复位 double 对照状态，α 由调用方给定。 */
static void ref_init(double alpha)
{
    ref_alpha = alpha;
    ref_count = 0U;
    ref_ema   = 0.0;
}

/** @brief 对照递推不取整，避免共享被测实现的取整行为。 */
static double ref_push(double x)
{
    double med;
    uint16_t i;
    const uint16_t window_len = (uint16_t)CHANNEL_FILTER_WINDOW;

    if ( ref_count == 0U ) {
        for ( i = 0U; i < window_len; ++i ) {
            ref_window[i] = x;
        }
        ref_count = 1U;
        ref_ema   = x;
        return x;
    }
    for ( i = 0U; i < (uint16_t)(window_len - 1U); ++i ) {
        ref_window[i] = ref_window[i + 1U];
    }
    ref_window[window_len - 1U] = x;
    med                         = mediand(ref_window);
    ref_ema += ref_alpha * (med - ref_ema);
    return ref_ema;
}

/*----------------------------------------------------------------------------*/
/* 毛刺与预填                                                                 */
/*----------------------------------------------------------------------------*/

/** @brief 首值预填立即有效；单样点大毛刺被中值级完全抹除。 */
static void test_spike_rejected(void)
{
    channel_filter_t f;
    uint16_t i;

    channel_filter_init(&f, 10000U);              /* 10 Hz：α = 1/3 */
    CHECK(channel_filter_push(&f, 1000) == 1000); /* 预填，无暖机跳变 */
    CHECK(f.count == CHANNEL_FILTER_WINDOW);
    for ( i = 0U; i < (uint16_t)CHANNEL_FILTER_WINDOW; ++i ) {
        CHECK(channel_filter_push(&f, 1000) == 1000);
    }

    /* 两个反向大毛刺（×100 / ×-50）逐拍被抹除，输出不动。 */
    CHECK(channel_filter_push(&f, 100000) == 1000);
    CHECK(channel_filter_push(&f, -50000) == 1000);
    CHECK(channel_filter_push(&f, 1000) == 1000);
}

/*----------------------------------------------------------------------------*/
/* α 边界与阶跃响应                                                           */
/*----------------------------------------------------------------------------*/

/** @brief α = 1/(1+τ·R) 的速率档边界值（τ = 0.2 s）。 */
static void test_alpha_bounds(void)
{
    channel_filter_t f;

    channel_filter_init(&f, 2500U); /* 2.5 Hz：τ·R = 0.5 */
    CHECK(fabsf(f.alpha - (1.0f / 1.5f)) < 0.000001f);
    channel_filter_init(&f, 100000U); /* 100 Hz：τ·R = 20 */
    CHECK(fabsf(f.alpha - (1.0f / 21.0f)) < 0.000001f);
    channel_filter_init(&f, 0U); /* 非法速率：关闭 EMA 平滑 */
    CHECK(f.alpha == 1.0f);
}

/**
 * @brief 阶跃 95 % 落定样本数对照解析值（τ = 0.2 s，多速率档）。
 *
 * 解析值计入中值延迟 (CHANNEL_FILTER_WINDOW-1)/2 拍及低速档离散修正；
 * τR ≫ 1 时另核对 3τ = 0.6 s，设计依据见 docs/ao/channel_ao.md 的滤波小节。
 */
static void test_step_settle(void)
{
    static const uint32_t rates[] = {2500U, 10000U, 50000U, 100000U};
    uint16_t r;

    for ( r = 0U; r < (sizeof(rates) / sizeof(rates[0])); ++r ) {
        channel_filter_t f;
        uint32_t rate  = rates[r];
        double rate_hz = (double)rate / 1000.0;
        double alpha   = 1.0 / (1.0 + (0.2 * rate_hz));
        double expect  = ceil(log(0.05) / log(1.0 - alpha))
                         + (double)((CHANNEL_FILTER_WINDOW - 1U) / 2U);
        uint32_t n     = 0U;
        int32_t out    = 0;

        channel_filter_init(&f, rate);
        (void)channel_filter_push(&f, 0); /* 预填 + 稳态 */
        (void)channel_filter_push(&f, 0);
        while ( (out < 950) && (n < 1000U) ) {
            out = channel_filter_push(&f, 1000);
            ++n;
        }
        CHECK(n < 1000U);
        CHECK(fabs((double)n - expect) <= 1.0);

        /* τR ≫ 1 的档位：落定时间对照 3τ = 0.6 s（±0.1 s）。 */
        if ( rate >= 50000U ) {
            CHECK(fabs(((double)n / rate_hz) - 0.6) <= 0.1);
        }
    }
}

/*----------------------------------------------------------------------------*/
/* 极值与量化界                                                               */
/*----------------------------------------------------------------------------*/

/**
 * @brief 输出恒落在已推入码值的极值范围内（中值级与 EMA 凸组合 + 取整）。
 */
static void test_output_within_extremes(void)
{
    channel_filter_t f;
    int32_t lo = 0;
    int32_t hi = 0;
    uint16_t i;

    lcg_seed(20261127U);
    channel_filter_init(&f, 10000U);
    for ( i = 0U; i < 200U; ++i ) {
        int32_t code = next_code();
        int32_t out  = channel_filter_push(&f, code);

        if ( i == 0U ) {
            lo = code;
            hi = code;
        } else {
            if ( code < lo ) {
                lo = code;
            }
            if ( code > hi ) {
                hi = code;
            }
        }
        CHECK((out >= lo) && (out <= hi));
    }
}

/**
 * @brief 输出与 double 对照递推的量化偏差界限。
 *
 * 中小幅度下偏差来自取整（0.5 LSB），断言另留 0.01 LSB 容差。满量程（2^23）
 * 处 float 状态粒度约 1 LSB，接受项见 docs/ao/channel_ao.md 的“软件滤波”。
 */
static void test_quantization_bound(void)
{
    channel_filter_t f;
    uint16_t i;

    lcg_seed(1U);
    ref_init(1.0 / (1.0 + (0.2 * 10.0))); /* 10 Hz 的 α */
    channel_filter_init(&f, 10000U);
    for ( i = 0U; i < 200U; ++i ) {
        int32_t code = next_small();
        int32_t out  = channel_filter_push(&f, code);
        double ref   = ref_push((double)code);

        CHECK(fabs((double)out - ref) <= 0.51);
    }

    /* 满量程恒值：预填后逐拍精确（码值 ≤ 2^24 可精确表达）。 */
    channel_filter_init(&f, 10000U);
    CHECK(channel_filter_push(&f, 8388607) == 8388607);
    CHECK(channel_filter_push(&f, 8388607) == 8388607);
    CHECK(channel_filter_push(&f, -8388608) != -8388608); /* 中值钳制 */
}

/*----------------------------------------------------------------------------*/
/* 复位与仿射交换性                                                           */
/*----------------------------------------------------------------------------*/

/** @brief 复位后首推重填窗口与 EMA，立即有效。 */
static void test_reset_refill(void)
{
    channel_filter_t f;

    channel_filter_init(&f, 10000U);
    (void)channel_filter_push(&f, 111);
    (void)channel_filter_push(&f, 222);
    (void)channel_filter_push(&f, 333);
    channel_filter_reset(&f);
    CHECK(f.count == 0U);

    CHECK(channel_filter_push(&f, 4242) == 4242);
    CHECK(channel_filter_push(&f, 4242) == 4242);
    CHECK(channel_filter_push(&f, 4243) == 4242); /* 中值钳制单点偏移 */
}

/**
 * @brief 验证正向仿射下的滤波交换性：先滤码再换算与先换算再 double 滤波。
 *
 * 中值对增调仿射可交换、EMA 线性；断言计入码值域取整（|g|·0.5 LSB）
 * 与 float 舍入，末尾变化计数防止恒等实现使检查空过。
 */
static void test_affine_commutativity(void)
{
    const double g = 2.5;
    const double b = -7.0;
    channel_filter_t f;
    uint16_t i;
    uint16_t filt_changed = 0U;

    lcg_seed(2U);
    ref_init(1.0 / (1.0 + (0.2 * 10.0)));
    channel_filter_init(&f, 10000U);
    for ( i = 0U; i < 200U; ++i ) {
        int32_t code = next_small();
        int32_t out  = channel_filter_push(&f, code);
        double v1    = (g * (double)out) + b;
        double v2    = ref_push((g * (double)code) + b);

        if ( out != code ) {
            ++filt_changed;
        }
        CHECK(fabs(v1 - v2) <= (0.5 * g) + 0.01);
    }

    /* 敏感性：滤波确实生效（恒等实现下 filt_changed 恒为 0，此处失败）。 */
    CHECK(filt_changed > 0U);
}

#else /* CHANNEL_FILTER_ENABLE == 0 */

/*----------------------------------------------------------------------------*/
/* 直通                                                                       */
/*----------------------------------------------------------------------------*/

/** @brief 总开关关闭时 push() 直通，init/reset 为 no-op。 */
static void test_pass_through(void)
{
    channel_filter_t f;
    uint16_t i;

    /* 哨兵值：no-op 的 init/reset 不得改动任何字段。 */
    for ( i = 0U; i < (uint16_t)CHANNEL_FILTER_WINDOW; ++i ) {
        f.window[i] = (int32_t)(i + 1U);
    }
    f.count     = 7U;
    f.ema_state = 9.0f;
    f.alpha     = 0.5f;

    channel_filter_init(&f, 10000U);
    CHECK(f.count == 7U);
    CHECK(f.ema_state == 9.0f);
    CHECK(f.alpha == 0.5f);

    CHECK(channel_filter_push(&f, 0) == 0);
    CHECK(channel_filter_push(&f, 123456) == 123456);
    CHECK(channel_filter_push(&f, -123456) == -123456);
    CHECK(channel_filter_push(&f, 8388607) == 8388607);
    channel_filter_reset(&f);
    CHECK(f.count == 7U);
    CHECK(f.ema_state == 9.0f);
    CHECK(channel_filter_push(&f, -1) == -1);
}

#endif

/*----------------------------------------------------------------------------*/
/* 测试入口                                                                   */
/*----------------------------------------------------------------------------*/

int main(void)
{
#if ( CHANNEL_FILTER_ENABLE != 0 )
    test_spike_rejected();
    test_alpha_bounds();
    test_step_settle();
    test_output_within_extremes();
    test_quantization_bound();
    test_reset_refill();
    test_affine_commutativity();
#else
    test_pass_through();
#endif

#if ( CHANNEL_FILTER_ENABLE != 0 )
    printf("test_channel_filter: %d checks, %d failures\n", checks, failures);
#else
    /* 日志前缀区分两个编译变体。 */
    printf("test_channel_filter_disabled: %d checks, %d failures\n", checks, failures);
#endif
    return (failures == 0) ? 0 : 1;
}
