/**
 * @file test_channel_filter.c
 * @brief 通道码值软件滤波纯模块（channel_filter）的宿主测试。
 *
 * 同一源文件编译两次：默认（CHANNEL_FILTER_ENABLE=1）验证滤波行为，
 * run_host_tests.ps1 以 -DCHANNEL_FILTER_ENABLE=0 编译的
 * test_channel_filter_disabled 验证直通行为（两变体日志前缀不同，
 * 输出可区分）。对照实现用 double 复算
 * 同一定义的递推（中值窗口 CHANNEL_FILTER_WINDOW（默认 3）+ 一阶 EMA），
 * 毛刺/阶跃/边界另有解析锚点，不与被测实现共享代码。
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "channel_filter.h"

static int checks;
static int failures;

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

/** @brief 播种伪随机序列（全测试共享，确定性）。 */
static void lcg_seed(uint32_t seed)
{
    lcg_state = seed;
}

/** @brief 下一个 24 位有符号码值（SIG24131 码值域）。 */
static int32_t next_code(void)
{
    lcg_state = (lcg_state * 1103515245U) + 12345U;
    return (int32_t)((lcg_state >> 8) & 0xFFFFFFU) - 0x800000;
}

/** @brief 下一个中小幅度码值（±16777，float 递推无漂移）。 */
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

/** @brief 对照实现复位（α 由调用方给定）。 */
static void ref_init(double alpha)
{
    ref_alpha = alpha;
    ref_count = 0U;
    ref_ema   = 0.0;
}

/** @brief 对照实现推入：预填/滑窗 + 中值 + EMA，输出不取整。 */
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
 * @brief 阶跃响应落定样本数对照 τ = 0.2 s 解析值（多速率档）。
 *
 * 中值级使阶跃延后 (CHANNEL_FILTER_WINDOW-1)/2 拍到达 EMA；第 k 个 EMA 阶跃拍
 * 残差 = (1-α)^k，95 % 落定拍数 = ceil(ln 0.05 / ln(1-α))，总落定样本数 =
 * 该值 + (CHANNEL_FILTER_WINDOW-1)/2（窗口 3 时 + 1）。
 * τR ≫ 1 时折算时间 ≈ 3τ = 0.6 s；低速档离散修正显著（已知接受项）。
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
 * @brief 输出与 double 对照递推的偏差 ≤ 0.5 LSB（±0.5 LSB 量化界）。
 *
 * 中小幅度码值下 float 状态无漂移，偏差就是取整本身。满量程处（2^23）
 * float 状态自身粒度约 1 LSB，见 channel_ao.md 滤波小节的接受项。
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
 * @brief 仿射交换性：单调线性映射下先滤码再换算 ≡ 先换算再滤值。
 *
 * 路径 1 = g·push(code) + b（固件路径）；路径 2 = 对 g·code+b 直接走
 * double 对照滤波。中值对增调仿射可交换、EMA 线性，两者差异只来自
 * 码值域取整（|g|·0.5 LSB）与 float 舍入。末尾的敏感性断言要求输出至少
 * 一拍 ≠ 原始码值——恒等实现下 out == code 恒成立、交换性恒过，该断言使
 * 整组用例可证伪恒等实现。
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

/** @brief 总开关关闭：push() 原样返回码值，init/reset 编译为 no-op。 */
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
    /* 变体可区分的日志前缀（run_host_tests.ps1 只看退出码，不受影响）。 */
    printf("test_channel_filter_disabled: %d checks, %d failures\n", checks, failures);
#endif
    return (failures == 0) ? 0 : 1;
}
