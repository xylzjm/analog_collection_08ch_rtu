/**
 * @file test_channel_ao_log.c
 * @brief channel_ao 应用层日志的宿主捕获测试（级别/标签/格式串逐字断言）。
 *
 * 把 app/channel_ao.c 以 #include 编进本翻译单元，并在 include 之前把 elog_*
 * 重定向到捕获函数（tests/stubs/elog.h 以 ELOG_H_ 屏蔽），于是每条输出行的
 * 级别、标签与文本都可逐字断言，日志状态 ao.log 也直接可见。调度循环与夹具
 * 仿 tests/test_channel_ao.c：真实 QP dispatch（QActive_get_ -> QASM_DISPATCH
 * -> QF_gc）与事件/tick 注入，假件只在模拟量输入边界。
 *
 * 节流档是编译期的 CHANNEL_AO_LOG_MEAS_N，因此本源注册两次：默认 N=1
 * （每样点全量）与 -DCHANNEL_AO_LOG_MEAS_N=3（节流边界）。两个构建的掩码都
 * 取 0x1（-DCHANNEL_AO_LOG_MASK）：ch0 输出、ch1 屏蔽，掩码门控用例走 ch1。
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "qpc.h"

#include "analog_input_board.h"
#include "analog_input_fake.h"
#include "app.h"
#include "host_support.h"

/*----------------------------------------------------------------------------*/
/* 日志捕获层                                                                 */
/*----------------------------------------------------------------------------*/

/* 屏蔽宿主空操作日志桩；下方宏把 channel_ao.c 的日志调用接到捕获函数上。 */
#define ELOG_H_

/** @brief 捕获行的级别，与 EasyLogger 的四档对应。 */
enum {
    LVL_DEBUG = 0,
    LVL_INFO,
    LVL_WARN,
    LVL_ERROR
};

/** @brief 一条被捕获的日志行。 */
typedef struct {
    int level;      /**< elog_* 档位。 */
    char tag[16];   /**< 标签。 */
    char text[160]; /**< 格式化后的文本（不含标签与换行）。 */
} log_line_t;

/** @brief 捕获容量；用例以小场景为主，满档压测约 300 行留有余量。 */
#define LOG_CAP_MAX 1024U

static log_line_t log_lines[LOG_CAP_MAX];
static unsigned log_n;
static unsigned log_overflow;

/**
 * @brief 追加一条捕获行；容量溢出即为测试缺陷（置位 log_overflow）。
 */
static void log_cap(int level, const char* tag, const char* fmt, ...)
{
    va_list ap;

    if ( log_n >= LOG_CAP_MAX ) {
        log_overflow = 1U;
        return;
    }

    log_lines[log_n].level = level;
    (void)snprintf(log_lines[log_n].tag, sizeof(log_lines[log_n].tag),
                   "%s", tag);
    va_start(ap, fmt);
    (void)vsnprintf(log_lines[log_n].text, sizeof(log_lines[log_n].text),
                    fmt, ap);
    va_end(ap);
    ++log_n;
}

#define elog_debug(...) log_cap(LVL_DEBUG, __VA_ARGS__)
#define elog_info(...)  log_cap(LVL_INFO, __VA_ARGS__)
#define elog_warn(...)  log_cap(LVL_WARN, __VA_ARGS__)
#define elog_error(...) log_cap(LVL_ERROR, __VA_ARGS__)
#define elog_raw(...)   ((void)0)

#include "channel_ao.c"

/*----------------------------------------------------------------------------*/
/* 断言与捕获查询                                                             */
/*----------------------------------------------------------------------------*/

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

/** @brief 清空捕获缓冲。 */
static void log_reset(void)
{
    log_n        = 0U;
    log_overflow = 0U;
}

/** @brief 文本完全等于期望的捕获行数。 */
static unsigned count_text(const char* text)
{
    unsigned n = 0U;
    unsigned i;

    for ( i = 0U; i < log_n; ++i ) {
        if ( strcmp(log_lines[i].text, text) == 0 ) {
            ++n;
        }
    }
    return n;
}

/** @brief 某标签的捕获行数。 */
static unsigned count_tag(const char* tag)
{
    unsigned n = 0U;
    unsigned i;

    for ( i = 0U; i < log_n; ++i ) {
        if ( strcmp(log_lines[i].tag, tag) == 0 ) {
            ++n;
        }
    }
    return n;
}

/**
 * @brief 断言某文本恰好出现一次，且级别与标签等于期望。
 */
static void check_one(int level, const char* tag, const char* text)
{
    unsigned i;
    unsigned seen = 0U;

    for ( i = 0U; i < log_n; ++i ) {
        if ( strcmp(log_lines[i].text, text) == 0 ) {
            ++seen;
            CHECK(log_lines[i].level == level);
            CHECK(strcmp(log_lines[i].tag, tag) == 0);
        }
    }
    CHECK(seen == 1U);
}

/** @brief 断言某文本出现 n 次。 */
static void check_count(const char* text, unsigned n)
{
    CHECK(count_text(text) == n);
}

/**
 * @brief 按实现同公式构造统计窗期望行（avg = (double)sum/(double)n）。
 */
static void window_text(char* buf,
                        size_t cap,
                        unsigned win_n,
                        int32_t raw_min,
                        int32_t raw_max,
                        int32_t raw_sum,
                        int32_t filt_min,
                        int32_t filt_max,
                        int32_t filt_sum)
{
    (void)snprintf(buf, cap,
                   "ch%u n=%u raw[%d..%d] pp=%d raw_avg=%.5f"
                   " filt[%d..%d] filt_avg=%.5f",
                   0U, win_n, raw_min, raw_max, raw_max - raw_min,
                   (double)raw_sum / (double)win_n,
                   filt_min, filt_max,
                   (double)filt_sum / (double)win_n);
}

/*----------------------------------------------------------------------------*/
/* 测试夹具                                                                   */
/*----------------------------------------------------------------------------*/

static channel_ao_t ao;
static analog_input_fake_t fake;
static QEvtPtr ao_queue[CHANNEL_AO_QUEUE_LEN];
static QSubscrList subscr[MAX_SIG];
static QF_MPOOL_EL(measure_evt_t) pool_a[APP_POOL_A_BLOCK_NUM];
static QF_MPOOL_EL(config_set_evt_t) pool_b[APP_POOL_B_BLOCK_NUM];
static uint8_t ao_started;

static void tick(uint32_t n)
{
    while ( n != 0U ) {
        QTIMEEVT_TICK_X(0U, (void*)0);
        ++g_test_tick;
        --n;
    }
}

static void dispatch_one(void)
{
    QEvt const* e = QActive_get_(Q_ACTIVE_UPCAST(&ao));

    QASM_DISPATCH(Q_ACTIVE_UPCAST(&ao), e, 0U);
    QF_gc(e);
}

static void drain(void)
{
    while ( !QEQueue_isEmpty(&ao.super.eQueue) ) {
        dispatch_one();
    }
}

/** @brief 推过恰好一个采样拍（10 Hz 档：period = 100 ms）。 */
static void sample_beat(void)
{
    tick(100U);
    drain();
}

/**
 * @brief 连续推 n 个采样拍，逐拍清空假件调用日志。
 *
 * 假件调用日志定长 64 条（满则丢弃），长压拍数（300+）逐拍清空以免日志
 * 滚掉证据；这些用例不消费调用轨迹，清空无损。
 */
static void beat_many(unsigned n)
{
    while ( n != 0U ) {
        analog_input_fake_reset_log(&fake);
        sample_beat();
        --n;
    }
}

/**
 * @brief 以指定通道索引启动 AO（初始迁移在 QActive_start 内运行）。
 */
static void scenario_begin_ch(uint8_t ch)
{
    if ( ao_started != 0U ) {
        (void)QTimeEvt_disarm(&ao.te_sample);
        (void)QTimeEvt_disarm(&ao.te_settle);
        (void)QTimeEvt_disarm(&ao.te_break);
        /* QP 的撤防只清计数、不摘链（摘链只发生在 QTimeEvt_tick_()），而
         * channel_ao_ctor() 内的 QTimeEvt_ctorX 会清掉链接标志与 next 指针。
         * 重用对象前先推一拍把链摘干净，否则同一节拍内重 arm 同一定时器会把
         * “freshly armed”暂存链串成自环，QTimeEvt_tick_() 从此死循环。 */
        tick(1U);
        QActive_unregister_(Q_ACTIVE_UPCAST(&ao));
    }

    /* 清除所有订阅，使重复场景不会造成重复投递。 */
    memset(subscr, 0, sizeof(subscr));
    QActive_psInit(subscr, MAX_SIG);

    analog_input_fake_init(&fake);
    analog_input_fake_reset_log(&fake);
    log_reset();

    channel_ao_ctor(&ao, ch, &fake.base);
    QActive_start(Q_ACTIVE_UPCAST(&ao), Q_PRIO(APP_PRIO_CH_FIRST, 0U),
                  ao_queue, CHANNEL_AO_QUEUE_LEN, (void*)0, 0U, (void*)0);
    ao_started = 1U;
}

/** @brief 为指定通道发布一份配置。 */
static void publish_config(uint8_t ch,
                           uint8_t type,
                           uint8_t tc_type,
                           uint16_t rate_code)
{
    config_set_evt_t* e = Q_NEW(config_set_evt_t, CONFIG_SET_SIG);

    e->ch             = ch;
    e->cfg.type       = type;
    e->cfg.tc_type    = tc_type;
    e->cfg.rate_code  = rate_code;
    e->cfg.linear_min = 0.0f;
    e->cfg.linear_max = 0.0f;
    e->cfg.offset     = 0.0f;
    e->cfg.gain       = 1.0f;
    QACTIVE_PUBLISH(&e->super, (void*)0);
}

/** @brief 发布一次冷端心跳。 */
static void publish_cjc(float temp_c,
                        uint8_t valid)
{
    cjc_evt_t* e = Q_NEW(cjc_evt_t, CJC_SIG);

    e->temp_c = temp_c;
    e->valid  = valid;
    QACTIVE_PUBLISH(&e->super, (void*)0);
}

/**
 * @brief 送入一份配置并让 AO 跑到 Measuring（首拍即 s1，进窗）。
 */
static void drive_to_measuring(uint8_t ch,
                               uint8_t type,
                               uint8_t tc_type,
                               uint16_t rate_code)
{
    publish_config(ch, type, tc_type, rate_code);
    drain(); /* CONFIG_SET 派发即投递 APPLY_SIG，同一轮排空连 APPLY 一并
              * 派发：configure、Working 初始化、稳定/检测定时器起拍。 */
    drain(); /* 防御性再排空：上一轮已清空，通常为空。 */
    tick(fake.enable_delay_ms + 1U);
    drain(); /* 检测型：断线检查完成；线性型：稳定拍未到，无事 */
    tick(fake.disable_delay_ms + 1U);
    drain(); /* 稳定期满：首拍 do_sample，Measuring 入口 arm te_sample */
}

/*----------------------------------------------------------------------------*/
/* 批次 1：每样点输出与节流边界                                               */
/*----------------------------------------------------------------------------*/

/**
 * @brief 样点 i（1 基）恰在 i 为 N 的倍数时输出一行（N=1 即每样点全量）。
 *
 * raw 恒 1000（滤波后恒 1000），val 随拍变化，因此输出行能反推它出自哪一拍。
 */
static void test_sample_lines_throttle(void)
{
    char text[160];
    unsigned i;

    scenario_begin_ch(0U);
    fake.sample_code       = 1000;
    fake.convert_from_code = 0U;
    fake.convert_raw       = 1.0f;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);

    for ( i = 2U; i <= 7U; ++i ) {
        fake.convert_raw = (float)i;
        sample_beat();
    }

    for ( i = 1U; i <= 7U; ++i ) {
        (void)snprintf(text, sizeof(text), "ch0 raw=1000 filt=1000 val=%.5f",
                       (double)(float)i);
        check_count(text, ((i % (unsigned)CHANNEL_AO_LOG_MEAS_N) == 0U) ? 1U : 0U);
    }

    /* 采样类输出共 floor(7/N) 行，节流计数停在 7 mod N。 */
    CHECK(count_tag("ch_meas") == (7U / (unsigned)CHANNEL_AO_LOG_MEAS_N));
    CHECK(ao.log.tick_n == (7U % (unsigned)CHANNEL_AO_LOG_MEAS_N));

    /* 抽查一行的级别与标签（首个节流槽）。 */
    (void)snprintf(text, sizeof(text), "ch0 raw=1000 filt=1000 val=%.5f",
                   (double)(float)CHANNEL_AO_LOG_MEAS_N);
    check_one(LVL_DEBUG, "ch_meas", text);
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 2：统计窗算术                                                         */
/*----------------------------------------------------------------------------*/

/**
 * @brief 统计窗 min/max/pp/avg 算术与打完清零。
 *
 * 码值轨迹 3000,3000,6000,6000,6000,6000（10 Hz，α = 1/3）解析滤波输出：
 * 3000,3000,3000,4000,4667,5111（首拍预填，中值-3 + EMA，向最近整数取整）。
 */
static void test_window_stats(void)
{
    char win_text[160];

    scenario_begin_ch(0U);
    fake.convert_from_code = 1U;
    fake.sample_code       = 3000;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);

    fake.sample_code = 3000;
    sample_beat();
    fake.sample_code = 6000;
    sample_beat();
    sample_beat();
    sample_beat();
    sample_beat();

    /* 窗内记账：极值播种、峰峰值与和/均值的算术。 */
    CHECK(ao.log.win_n == 6U);
    CHECK(ao.log.raw_min == 3000);
    CHECK(ao.log.raw_max == 6000);
    CHECK(ao.log.raw_sum == 30000);
    CHECK(ao.log.filt_min == 3000);
    CHECK(ao.log.filt_max == 5111);
    CHECK(ao.log.filt_sum == 22778);

    window_text(win_text, sizeof(win_text), 6U,
                3000, 6000, 30000, 3000, 5111, 22778);
    publish_cjc(25.0f, 1U);
    drain();
    check_one(LVL_INFO, "ch_meas", win_text);
    CHECK(ao.log.win_n == 0U);
    CHECK(ao.log.raw_sum == 0);
    CHECK(ao.log.filt_sum == 0);

    /* 窗空不出行（CJC 状态未变，也没有状态行）。 */
    publish_cjc(25.0f, 1U);
    drain();
    check_count(win_text, 1U);
    CHECK(count_tag("ch_meas") == (1U + (6U / (unsigned)CHANNEL_AO_LOG_MEAS_N)));
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 3：改配清窗                                                           */
/*----------------------------------------------------------------------------*/

/**
 * @brief 改配隔离整体清零日志状态，新代次的统计窗不含旧量程样点。
 */
static void test_reconfig_clears(void)
{
    char win_text[160];

    scenario_begin_ch(0U);
    fake.convert_from_code = 1U;
    fake.sample_code       = 9000;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
    sample_beat();
    sample_beat();
    CHECK(ao.log.win_n == 3U);
    CHECK(ao.log.raw_sum == 27000);

    publish_config(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
    drain(); /* 改配隔离：撤防 + 转 Unconfigured；APPLY_SIG 同一轮排空内
              * 一并派发（新代次 configure、Settling 起拍）。 */
    check_one(LVL_DEBUG, "channel_ao", "ch0 reconfig isolated");
    CHECK(ao.log.win_n == 0U);
    CHECK(ao.log.raw_min == 0);
    CHECK(ao.log.raw_max == 0);
    CHECK(ao.log.raw_sum == 0);
    CHECK(ao.log.filt_sum == 0);
    CHECK(ao.log.tick_n == 0U);
    CHECK(ao.log.read_streak == 0U);
    CHECK(ao.log.cjc_mc == INT32_MIN);
    CHECK(ao.log.cjc_valid == 0U);

    drain(); /* 防御性再排空：APPLY 已在隔离轮派发完，通常为空。 */
    fake.sample_code = 1000;
    tick(fake.configure_delay_ms + 1U);
    drain(); /* 稳定期满：新代次首拍 */
    sample_beat();
    sample_beat();

    window_text(win_text, sizeof(win_text), 3U,
                1000, 1000, 3000, 1000, 1000, 3000);
    publish_cjc(25.0f, 1U);
    drain();
    check_one(LVL_INFO, "ch_meas", win_text);
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 4：read_streak 计数与饱和                                             */
/*----------------------------------------------------------------------------*/

/**
 * @brief 读失败逐拍计数、成功清零、饱和 255 封顶。
 */
static void test_read_streak(void)
{
    scenario_begin_ch(0U);
    fake.convert_from_code = 1U;
    fake.sample_code       = 1000;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);

    fake.read_status = ANALOG_INPUT_ERR_IO;
    sample_beat();
    sample_beat();
    sample_beat();
    check_one(LVL_WARN, "channel_ao", "ch0 read fail st=-4 streak=1");
    check_one(LVL_WARN, "channel_ao", "ch0 read fail st=-4 streak=2");
    check_one(LVL_WARN, "channel_ao", "ch0 read fail st=-4 streak=3");
    CHECK(ao.log.read_streak == 3U);

    fake.read_status = ANALOG_INPUT_OK;
    sample_beat();
    CHECK(ao.log.read_streak == 0U);

    /* 饱和段：300 拍失败，streak 到 255 后不再增长；清零后首拍重新从 1 起数。 */
    fake.read_status = ANALOG_INPUT_ERR_IO;
    beat_many(300U);
    CHECK(ao.log.read_streak == 255U);
    check_count("ch0 read fail st=-4 streak=255", 300U - 255U + 1U);
    check_count("ch0 read fail st=-4 streak=1", 2U);
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 5：val %.5f 直打                                                       */
/*----------------------------------------------------------------------------*/

/**
 * @brief val 以 %.5f 直打浮点工程值：不 UB、不截断，舍入按 printf 语义。
 *
 * 期望串全部由同公式（(double)value + %.5f）生成并全长比对；宽量程样值的
 * 整数部分约 31 位，逐字相等即 256 B 行缓冲内不截断的证明。
 */
static void test_val_direct_float(void)
{
    static const float cases[] = {
        25.0f,   /* 二进制精确 */
        1000.5f, /* 二进制精确 */
        -10.0f,  /* 二进制精确 */
        1000.7f, /* 非精确：1000.7f = 1000.70001220703125，钉 %.5f 舍入 */
        1.0e30f, /* 宽量程 */
        -1.0e30f /* 宽量程 */
    };
    char text[160];
    size_t k;
    unsigned j;

    scenario_begin_ch(0U);
    fake.sample_code       = 1000;
    fake.convert_from_code = 0U;

    for ( k = 0U; k < (sizeof(cases) / sizeof(cases[0])); ++k ) {
        fake.convert_raw = cases[k];
        if ( k == 0U ) {
            /* 首拍在 drive 内：凑满 N 拍出一行。 */
            drive_to_measuring(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
            for ( j = 1U; j < (unsigned)CHANNEL_AO_LOG_MEAS_N; ++j ) {
                sample_beat();
            }
        } else {
            for ( j = 0U; j < (unsigned)CHANNEL_AO_LOG_MEAS_N; ++j ) {
                sample_beat();
            }
        }
    }

    for ( k = 0U; k < (sizeof(cases) / sizeof(cases[0])); ++k ) {
        (void)snprintf(text, sizeof(text), "ch0 raw=1000 filt=1000 val=%.5f",
                       (double)cases[k]);
        check_count(text, 1U);
    }

    /* 舍入语义锚点：1000.7f 经 %.5f 得 1000.70001。 */
    (void)snprintf(text, sizeof(text), "ch0 raw=1000 filt=1000 val=%.5f",
                   (double)1000.7f);
    CHECK(strcmp(text, "ch0 raw=1000 filt=1000 val=1000.70001") == 0);

    /* 宽量程行约 64 字节：低于 EasyLogger 256 B 行缓冲，不截断。 */
    (void)snprintf(text, sizeof(text), "ch0 raw=1000 filt=1000 val=%.5f",
                   (double)1.0e30f);
    CHECK(strlen(text) < 256U);
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 6：掩码门控                                                           */
/*----------------------------------------------------------------------------*/

/**
 * @brief CHANNEL_AO_LOG_MASK 为 0 的通道：全静默、不做记账，采样照常。
 */
static void test_mask_gating(void)
{
    unsigned i;

    /* 测试构建的掩码是 0x1：ch1 被屏蔽。 */
    CHECK((CHANNEL_AO_LOG_MASK & 0x2U) == 0U);

    scenario_begin_ch(1U);
    fake.convert_from_code = 1U;
    fake.sample_code       = 1000;
    publish_config(1U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
    drain();
    drain();
    tick(fake.configure_delay_ms + 1U);
    drain();

    for ( i = 0U; i < 3U; ++i ) {
        sample_beat();
    }
    publish_cjc(25.0f, 1U);
    drain();

    fake.read_status = ANALOG_INPUT_ERR_IO;
    sample_beat();
    fake.read_status = ANALOG_INPUT_OK;

    publish_config(1U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
    drain();
    drain();

    CHECK(log_n == 0U);
    CHECK(ao.log.win_n == 0U);
    CHECK(ao.log.tick_n == 0U);
    CHECK(ao.log.read_streak == 0U);
    CHECK(ao.log.raw_sum == 0);

    /* 静默但仍在采样。 */
    CHECK(analog_input_fake_count(&fake, (uint8_t)ANALOG_INPUT_FAKE_READ_SAMPLE)
          >= 4U);
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 7：LSB 标尺与状态行                                                   */
/*----------------------------------------------------------------------------*/

/**
 * @brief 配置生效行、LSB 标尺（四类型锚点）与进测量行。
 */
static void test_lsb_table(void)
{
    static const struct {
        uint8_t type;
        uint8_t tc_type;
        const char* lsb;
    } cases[] = {
        {(uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, "ch0 LSB=9313 pV/cnt"},
        {(uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, "ch0 LSB=37253 pV/cnt"},
        {(uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, "ch0 LSB=745058 pV/cnt"},
        {(uint8_t)CH_TYPE_0_10V, CH_TC_TYPE_NONE, "ch0 LSB=1490116 pV/cnt"}};
    char text[160];
    size_t k;

    for ( k = 0U; k < (sizeof(cases) / sizeof(cases[0])); ++k ) {
        scenario_begin_ch(0U);
        drive_to_measuring(0U, cases[k].type, cases[k].tc_type, 2U);

        (void)snprintf(text, sizeof(text), "ch0 configured: type=%u rate=2",
                       (unsigned)cases[k].type);
        check_one(LVL_DEBUG, "channel_ao", text);
        check_one(LVL_INFO, "channel_ao", cases[k].lsb);
        check_one(LVL_INFO, "channel_ao", "ch0 measuring: period=100 ms");
    }
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 8：错误与断线行                                                       */
/*----------------------------------------------------------------------------*/

/** @brief configure 失败：配置失败行。 */
static void test_config_fail_line(void)
{
    scenario_begin_ch(0U);
    fake.configure_status = ANALOG_INPUT_ERR_IO;
    publish_config(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
    drain();
    drain();

    check_one(LVL_WARN, "channel_ao", "ch0 config fail st=-4 type=2 rate=2");
    CHECK(log_overflow == 0U);
}

/** @brief check_wire_break 失败：断线检查失败行。 */
static void test_wire_check_fail_line(void)
{
    scenario_begin_ch(0U);
    fake.check_status = ANALOG_INPUT_ERR_IO;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, 2U);

    check_one(LVL_WARN, "channel_ao", "ch0 wire check fail st=-4");
    CHECK(log_overflow == 0U);
}

/** @brief 断线揭示行（迁移行：文本与级别都不变）。 */
static void test_wire_break_line(void)
{
    scenario_begin_ch(0U);
    fake.check_wire = ANALOG_INPUT_WIRE_BROKEN_LEAD;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_PT100, CH_TC_TYPE_NONE, 2U);

    check_one(LVL_DEBUG, "channel_ao", "ch0 wire break: 3");
    CHECK(log_overflow == 0U);
}

/**
 * @brief convert 失败行（code = 滤波后码）；失败样点照样进统计窗。
 */
static void test_convert_fail_line(void)
{
    scenario_begin_ch(0U);
    fake.convert_status    = ANALOG_INPUT_ERR_CONVERSION;
    fake.sample_code       = 1000;
    fake.convert_from_code = 1U;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
    sample_beat();
    sample_beat();

    check_count("ch0 convert fail code=1000", 3U);
    CHECK(ao.log.win_n == 3U);
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 9：CJC 状态变化                                                       */
/*----------------------------------------------------------------------------*/

/**
 * @brief 只在 valid 或温度（1 mC 量化）相对上次记录变化时输出。
 *
 * 变更检测初值是哨兵（构造/改配清零后）：首拍必出行，冷端恒坏、温度 0
 * 的状态也不例外。期望串由同公式（(double)temp + %.5f）生成。
 */
static void test_cjc_change(void)
{
    char text[160];

    /* 哨兵盲区：valid=0 且温度 0 的首拍必须出行。 */
    scenario_begin_ch(0U);
    publish_cjc(0.0f, 0U);
    drain();
    (void)snprintf(text, sizeof(text), "ch0 cjc valid=%u temp=%.5f",
                   0U, (double)0.0f);
    check_one(LVL_INFO, "channel_ao", text);

    scenario_begin_ch(0U);
    publish_cjc(25.0f, 1U);
    drain();
    (void)snprintf(text, sizeof(text), "ch0 cjc valid=%u temp=%.5f",
                   1U, (double)25.0f);
    check_one(LVL_INFO, "channel_ao", text);

    publish_cjc(25.0f, 1U);
    drain();
    (void)snprintf(text, sizeof(text), "ch0 cjc valid=%u temp=%.5f",
                   1U, (double)25.0f);
    check_count(text, 1U);

    publish_cjc(25.5f, 1U);
    drain();
    (void)snprintf(text, sizeof(text), "ch0 cjc valid=%u temp=%.5f",
                   1U, (double)25.5f);
    check_one(LVL_INFO, "channel_ao", text);

    publish_cjc(25.5f, 0U);
    drain();
    (void)snprintf(text, sizeof(text), "ch0 cjc valid=%u temp=%.5f",
                   0U, (double)25.5f);
    check_one(LVL_INFO, "channel_ao", text);

    /* 负温直打有符号小数。 */
    publish_cjc(-10.0f, 1U);
    drain();
    (void)snprintf(text, sizeof(text), "ch0 cjc valid=%u temp=%.5f",
                   1U, (double)-10.0f);
    check_one(LVL_INFO, "channel_ao", text);
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/
/* 批次 10：win_n 封顶不溢出                                                  */
/*----------------------------------------------------------------------------*/

/**
 * @brief 满量程码值下 win_n 封顶 255，累加和与计数绝不回绕。
 *
 * 正负满量程各占一个独立场景：统计窗清零不动滤波状态，跨场景续跑会让
 * filt 轨迹带上 EMA 收敛段，无法逐字断言。
 */
static void test_win_cap(void)
{
    char win_pos[160];
    char win_neg[160];

    window_text(win_pos, sizeof(win_pos), 255U,
                8388607, 8388607, 2139094785, 8388607, 8388607, 2139094785);
    window_text(win_neg, sizeof(win_neg), 255U,
                -8388608, -8388608, -2139095040,
                -8388608, -8388608, -2139095040);

    scenario_begin_ch(0U);
    fake.convert_from_code = 0U;
    fake.convert_raw       = 1.0f;
    fake.sample_code       = 8388607;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
    beat_many(299U);

    /* 300 拍只入窗 255：255 × 8388607 = 2139094785 < 2^31-1。 */
    CHECK(ao.log.win_n == CHANNEL_AO_LOG_WIN_MAX);
    CHECK(ao.log.raw_min == 8388607);
    CHECK(ao.log.raw_max == 8388607);
    CHECK(ao.log.raw_sum == 2139094785);
    CHECK(ao.log.filt_sum == 2139094785);

    publish_cjc(25.0f, 1U);
    drain();
    check_one(LVL_INFO, "ch_meas", win_pos);

    /* 负满量程：255 × -8388608 = -2139095040 > INT32_MIN。 */
    scenario_begin_ch(0U);
    fake.convert_from_code = 0U;
    fake.convert_raw       = 1.0f;
    fake.sample_code       = -8388608;
    drive_to_measuring(0U, (uint8_t)CH_TYPE_4_20MA, CH_TC_TYPE_NONE, 2U);
    beat_many(299U);
    CHECK(ao.log.win_n == CHANNEL_AO_LOG_WIN_MAX);
    CHECK(ao.log.raw_sum == -2139095040);
    CHECK(ao.log.filt_sum == -2139095040);

    publish_cjc(25.0f, 1U);
    drain();
    check_one(LVL_INFO, "ch_meas", win_neg);
    CHECK(log_overflow == 0U);
}

/*----------------------------------------------------------------------------*/

int main(void)
{
    QF_init();
    QF_poolInit(pool_a, sizeof(pool_a), sizeof(pool_a[0]));
    QF_poolInit(pool_b, sizeof(pool_b), sizeof(pool_b[0]));

    test_sample_lines_throttle();
    test_window_stats();
    test_reconfig_clears();
    test_read_streak();
    test_val_direct_float();
    test_mask_gating();
    test_lsb_table();
    test_config_fail_line();
    test_wire_check_fail_line();
    test_wire_break_line();
    test_convert_fail_line();
    test_cjc_change();
    test_win_cap();

    printf("test_channel_ao_log: %d checks, %d failures\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}
