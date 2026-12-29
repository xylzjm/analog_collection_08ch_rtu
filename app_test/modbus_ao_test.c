/**
 * @file modbus_ao_test.c
 * @brief modbus_ao_test 上下文：只启动 AoModbus，注入事件并做写语义用例。
 */

#include "app_test.h"

#include <string.h>

#include "SEGGER_RTT.h"

#include "app_test_trace.h"
#include "channel_cal.h"
#include "dip_switch_board.h"
#include "float_util.h"
#include "modbus_ao.h"
#include "modbus_slave.h"
#include "modbus_slave_board.h"
#include "reg_map.h"

static modbus_ao_t modbus;
static QEvtPtr modbus_queue[MODBUS_AO_QUEUE_LEN];
static app_test_trace_hook_t hook;
static uint8_t started;

static QEvt const frameEvt     = QEVT_INITIALIZER(FRAME_SIG);
static QEvt const txDoneEvt    = QEVT_INITIALIZER(TX_DONE_SIG);
static QEvt const txTimeoutEvt = QEVT_INITIALIZER(TX_TIMEOUT_SIG);

static uint16_t wt_checks;
static uint16_t wt_failures;

static void wt_check(uint8_t ok, char const* what)
{
    ++wt_checks;
    if ( ok == 0U ) {
        ++wt_failures;
        (void)SEGGER_RTT_printf(0U, "F%u:%s\r\n", (unsigned)wt_checks, what);
    }
}

static void wt_report(char const* name)
{
    (void)SEGGER_RTT_printf(0U, "%s: %u checks,%u failures %s\r\n", name,
                            (unsigned)wt_checks, (unsigned)wt_failures,
                            (wt_failures == 0U) ? "PASS" : "FAIL");
}

static modbus_slave_exception_t read_regs(uint16_t start,
                                          uint16_t count,
                                          uint8_t* bytes)
{
    const modbus_slave_callbacks_t* cb;

    cb = &modbus_slave_board_get()->callbacks;
    return cb->holding_registers(cb->ctx, start, count, bytes,
                                 MODBUS_SLAVE_REG_READ);
}

static modbus_slave_exception_t write_regs(uint16_t start,
                                           uint16_t count,
                                           const uint8_t* bytes)
{
    const modbus_slave_callbacks_t* cb;

    cb = &modbus_slave_board_get()->callbacks;
    return cb->holding_registers(cb->ctx, start, count, (uint8_t*)bytes,
                                 MODBUS_SLAVE_REG_WRITE);
}

static modbus_slave_exception_t read_input_regs(uint16_t start,
                                                uint16_t count,
                                                uint8_t* bytes)
{
    const modbus_slave_callbacks_t* cb;

    cb = &modbus_slave_board_get()->callbacks;
    return cb->input_registers(cb->ctx, start, count, bytes,
                               MODBUS_SLAVE_REG_READ);
}

static modbus_slave_exception_t read_unlock_state(uint16_t* word)
{
    uint8_t bytes[2];
    modbus_slave_exception_t ex;

    ex    = read_regs(REG_MAP_UNLOCK_BASE, 1U, bytes);
    *word = (ex == MODBUS_SLAVE_EX_NONE) ? modbus_slave_get_u16(bytes) : 0U;
    return ex;
}

static modbus_slave_exception_t write_unlock_word(uint16_t word)
{
    uint8_t bytes[2];

    modbus_slave_put_u16(bytes, word);
    return write_regs(REG_MAP_UNLOCK_BASE, 1U, bytes);
}

static void unlock_sequence(modbus_slave_exception_t* first,
                            modbus_slave_exception_t* second)
{
    *first  = write_unlock_word(modbus_ao_cal_unlock_word(0U));
    *second = write_unlock_word(modbus_ao_cal_unlock_word(1U));
}

static uint8_t read_matches(uint16_t start,
                            uint16_t count,
                            const uint8_t* expected)
{
    uint8_t bytes[REG_MAP_CH_CAL_LEN * 2U];

    return (read_regs(start, count, bytes) == MODBUS_SLAVE_EX_NONE)
           && (memcmp(bytes, expected, 2U * count) == 0);
}

static void make_block(uint8_t type,
                       uint8_t tc_type,
                       uint16_t rate_code,
                       float linear_min,
                       float linear_max,
                       float offset,
                       float gain,
                       uint8_t* block)
{
    ch_config_t cfg;

    cfg.type       = type;
    cfg.tc_type    = tc_type;
    cfg.rate_code  = rate_code;
    cfg.linear_min = linear_min;
    cfg.linear_max = linear_max;
    cfg.offset     = offset;
    cfg.gain       = gain;
    reg_map_ch_encode(&cfg, block);
}

static void dump_channel(uint8_t ch)
{
    uint8_t block[REG_MAP_CH_CFG_LEN * 2U];
    ch_config_t cfg;

    if ( (read_regs((uint16_t)(ch * REG_MAP_CH_CFG_LEN), REG_MAP_CH_CFG_LEN, block)
          != MODBUS_SLAVE_EX_NONE) ) {
        (void)SEGGER_RTT_printf(0U, "ch%u read failed\r\n", (unsigned)ch);
        return;
    }
    reg_map_ch_decode(block, &cfg);
    (void)SEGGER_RTT_printf(0U,
                            "ch%u cfg type=%u tc=%u rate=%u lin_min=",
                            (unsigned)ch, (unsigned)cfg.type,
                            (unsigned)cfg.tc_type, (unsigned)cfg.rate_code);
    app_test_fixed3_print(cfg.linear_min);
    (void)SEGGER_RTT_printf(0U, " lin_max=");
    app_test_fixed3_print(cfg.linear_max);
    (void)SEGGER_RTT_printf(0U, " offset=");
    app_test_fixed3_print(cfg.offset);
    (void)SEGGER_RTT_printf(0U, " gain=");
    app_test_fixed3_print(cfg.gain);
    (void)SEGGER_RTT_printf(0U, "\r\n");
}

static void input_channel(uint8_t ch)
{
    const modbus_slave_callbacks_t* cb;
    uint16_t base = (uint16_t)(ch * REG_MAP_CH_IN_STRIDE);
    uint8_t reg[3U * 2U];
    uint16_t hi;
    uint16_t lo;
    uint16_t status;
    uint32_t bits;
    float value;

    cb = &modbus_slave_board_get()->callbacks;
    if ( cb->input_registers(cb->ctx, base, 3U, reg,
                             MODBUS_SLAVE_REG_READ)
         != MODBUS_SLAVE_EX_NONE ) {
        (void)SEGGER_RTT_printf(0U, "ch%u input read failed\r\n",
                                (unsigned)ch);
        return;
    }
    hi     = modbus_slave_get_u16(&reg[0]);
    lo     = modbus_slave_get_u16(&reg[2]);
    status = modbus_slave_get_u16(&reg[4]);
    bits   = ((uint32_t)hi << 16) | (uint32_t)lo;
    memcpy(&value, &bits, sizeof(value));
    (void)SEGGER_RTT_printf(0U, "ch%u in: value=", (unsigned)ch);
    app_test_fixed3_print(value);
    (void)SEGGER_RTT_printf(0U, " bits=0x%04X%04X status=%u\r\n",
                            (unsigned)hi, (unsigned)lo, (unsigned)status);
}

static void writetest_exec(void)
{
    uint8_t baseline[REG_MAP_CH_CFG_LEN * 2U];
    uint8_t expected[REG_MAP_CH_CFG_LEN * 2U];
    uint8_t buf[REG_MAP_CH_CFG_LEN * 2U + 2U];
    uint8_t one[2];
    ch_config_t orig_cfg;
    uint8_t orig_ok;
    uint16_t fi;
    uint16_t vi;
    static const uint8_t bad_regs[4] = {2U, 4U, 6U, 8U};
    static const uint16_t bad_hi[3]  = {0x7FC0U, 0x7F80U, 0xFF80U};
    static const uint16_t bad_lo[3]  = {0x0000U, 0x0000U, 0x0000U};

    wt_checks   = 0U;
    wt_failures = 0U;
    orig_cfg    = modbus.config.cfg[0];
    orig_ok     = ((modbus.config.cfg_ok_mask & 1U) != 0U) ? 1U : 0U;

    if ( modbus.store.db_ok == 0U ) {
        (void)SEGGER_RTT_printf(0U, "writetest: no db\r\n");
        return;
    }

    (void)SEGGER_RTT_WriteString(0U, "writetest start\r\n");

    /* 1. 合法基线写入并读回。 */
    make_block((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 9U, 0.0f, 0.0f,
               0.5f, 2.0f, baseline);
    wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN, baseline) == MODBUS_SLAVE_EX_NONE, "cfg w");
    wt_check(read_matches(0U, REG_MAP_CH_CFG_LEN, baseline), "cfg r");

    /* 2. NaN / +Inf / -Inf 在四个浮点配置字段上全部被 EX 03 拒绝。 */
    for ( fi = 0U; fi < 4U; ++fi ) {
        for ( vi = 0U; vi < 3U; ++vi ) {
            memcpy(buf, baseline, sizeof(baseline));
            modbus_slave_put_u16(&buf[2U * bad_regs[fi]], bad_hi[vi]);
            modbus_slave_put_u16(&buf[2U * bad_regs[fi] + 2U], bad_lo[vi]);
            wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN, buf)
                         == MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE,
                     "float03");
        }
    }
    wt_check(read_matches(0U, REG_MAP_CH_CFG_LEN, baseline), "float keep");

    modbus_slave_put_u16(one, 13U);
    wt_check(write_regs(1U, 1U, one) == MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE, "rate03");

    /* 3. 配置区连续，但写入不能跨通道，拒绝时镜像不变。 */
    memset(buf, 0, sizeof(buf));
    wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN + 1U, buf)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "cross02");
    wt_check(write_regs(REG_MAP_CH_CFG_LEN - 1U, 2U, buf)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "edge02");
    if ( BOARD_CHANNEL_COUNT >= 2U ) {
        wt_check(read_regs(REG_MAP_CH_CFG_LEN, 1U, one) == MODBUS_SLAVE_EX_NONE, "ch2 r");
    } else {
        wt_check(read_regs(REG_MAP_CH_CFG_LEN, 1U, one)
                     == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
                 "ch2 sku02");
    }
    wt_check(read_matches(0U, REG_MAP_CH_CFG_LEN, baseline), "02 keep");

    /* 4. 单寄存器读-改-写只改目标字段。 */
    modbus_slave_put_u16(one, 2U);
    wt_check(write_regs(1U, 1U, one) == MODBUS_SLAVE_EX_NONE, "rate w");
    memcpy(expected, baseline, sizeof(expected));
    modbus_slave_put_u16(&expected[2U], 2U);
    wt_check(read_matches(0U, REG_MAP_CH_CFG_LEN, expected), "rate r");
    wt_check((modbus.config.cfg[0].type == (uint8_t)CH_TYPE_TC)
                 && (modbus.config.cfg[0].tc_type == (uint8_t)CH_TC_TYPE_K)
                 && (modbus.config.cfg[0].rate_code == 2U)
                 && (modbus.config.cfg[0].offset == 0.5f)
                 && (modbus.config.cfg[0].gain == 2.0f),
             "cfg keep");

    modbus_slave_put_u16(one, 8U);
    wt_check(write_regs(0U, 1U, one) == MODBUS_SLAVE_EX_NONE, "type w");
    modbus_slave_put_u16(&expected[0U], 8U);
    wt_check(read_matches(0U, REG_MAP_CH_CFG_LEN, expected), "type r");
    wt_check((modbus.config.cfg[0].type == (uint8_t)CH_TYPE_PT100)
                 && (modbus.config.cfg[0].tc_type == CH_TC_TYPE_NONE)
                 && (modbus.config.cfg[0].rate_code == 2U)
                 && (modbus.config.cfg[0].offset == 0.5f)
                 && (modbus.config.cfg[0].gain == 2.0f),
             "type norm");

    /* 5. 恢复测试前的现场配置（无效时写回出厂默认）。 */
    if ( orig_ok != 0U ) {
        reg_map_ch_encode(&orig_cfg, expected);
        wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN, expected) == MODBUS_SLAVE_EX_NONE, "restore");
    } else {
        make_block((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 2U, 0.0f, 0.0f,
                   0.0f, 1.0f, expected);
        wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN, expected) == MODBUS_SLAVE_EX_NONE, "default");
    }
    wt_check(read_matches(0U, REG_MAP_CH_CFG_LEN, expected), "restore r");

    wt_report("writetest");
}

static void dump_cal(uint8_t ch)
{
    uint8_t block[REG_MAP_CH_CAL_LEN * 2U];
    ch_cal_t cal;
    uint8_t slot;
    modbus_slave_exception_t ex;

    ex = read_regs(REG_MAP_CH_CAL_BASE(ch), REG_MAP_CH_CAL_LEN, block);
    if ( ex != MODBUS_SLAVE_EX_NONE ) {
        (void)SEGGER_RTT_printf(0U, "ch%u cal: EX=%u\r\n", (unsigned)ch, (unsigned)ex);
        return;
    }
    reg_map_cal_decode(block, &cal);
    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        (void)SEGGER_RTT_printf(0U, "ch%u cal%u k=", (unsigned)ch, (unsigned)slot);
        app_test_fixed3_print(cal.k[slot]);
        (void)SEGGER_RTT_printf(0U, " b=");
        app_test_fixed3_print(cal.b[slot]);
        (void)SEGGER_RTT_printf(0U, "\r\n");
    }
}

static void frontend_channel(uint8_t ch)
{
    uint8_t bytes[REG_MAP_FRONTEND_CH_LEN * 2U];
    uint16_t hi;
    uint16_t lo;
    uint32_t bits;
    float value;
    modbus_slave_exception_t ex;

    ex = read_input_regs(REG_MAP_CH_FRONTEND_BASE(ch), REG_MAP_FRONTEND_CH_LEN, bytes);
    if ( ex != MODBUS_SLAVE_EX_NONE ) {
        (void)SEGGER_RTT_printf(0U, "ch%u frontend: EX=%u\r\n",
                                (unsigned)ch, (unsigned)ex);
        return;
    }
    hi   = modbus_slave_get_u16(&bytes[0]);
    lo   = modbus_slave_get_u16(&bytes[2]);
    bits = ((uint32_t)hi << 16) | (uint32_t)lo;
    memcpy(&value, &bits, sizeof(value));
    (void)SEGGER_RTT_printf(0U, "ch%u frontend: M=", (unsigned)ch);
    app_test_fixed3_print(value);
    (void)SEGGER_RTT_printf(0U, " bits=0x%04X%04X\r\n", (unsigned)hi, (unsigned)lo);
}

/** @brief 比较通道校准镜像与线上回读。 */
static uint8_t cal_matches(uint8_t ch,
                           const ch_cal_t* expected,
                           const uint8_t* expected_block)
{
    return (memcmp(&modbus.config.cal[ch], expected, sizeof(*expected)) == 0)
           && read_matches(REG_MAP_CH_CAL_BASE(ch), REG_MAP_CH_CAL_LEN, expected_block);
}

/** @brief 校准写不改变生效系数、应用标志及其他通道的持久化状态。 */
static uint8_t cal_state_matches(const ch_cal_t* active_orig,
                                 const ch_cal_t* next_orig,
                                 const ch_cal_t* next_active_orig,
                                 uint8_t orig_applied,
                                 uint8_t orig_cal_ok_mask)
{
    uint8_t ok = (memcmp(&modbus.active_cal[0], active_orig, sizeof(*active_orig)) == 0)
                 && ((modbus.config.applied_mask & 1U) == orig_applied)
                 && ((modbus.config.cal_ok_mask & (uint8_t)~1U)
                     == (orig_cal_ok_mask & (uint8_t)~1U));

#if BOARD_CHANNEL_COUNT >= 2U
    ok = ok && (memcmp(&modbus.config.cal[1], next_orig, sizeof(*next_orig)) == 0)
         && (memcmp(&modbus.active_cal[1], next_active_orig, sizeof(*next_active_orig)) == 0);
#else
    (void)next_orig;
    (void)next_active_orig;
#endif
    return ok;
}

/** @brief 成功校准写清 b1、置 cal_ok 位，且不改变其他运行期状态。 */
static uint8_t cal_write_state_matches(const ch_cal_t* active_orig,
                                       const ch_cal_t* next_orig,
                                       const ch_cal_t* next_active_orig,
                                       uint8_t orig_applied,
                                       uint8_t orig_cal_ok_mask)
{
    return (modbus.store.commit_failed == 0U)
           && ((modbus.config.cal_ok_mask & 1U) != 0U)
           && cal_state_matches(active_orig, next_orig, next_active_orig,
                                orig_applied, orig_cal_ok_mask);
}

/** @brief 写入校准子区间，并校验镜像、回读与成功写状态。 */
static uint8_t cal_case_ok(uint16_t addr,
                           uint16_t count,
                           const uint8_t* data,
                           const ch_cal_t* expected,
                           const uint8_t* expected_block,
                           const ch_cal_t* active_orig,
                           const ch_cal_t* next_orig,
                           const ch_cal_t* next_active_orig,
                           uint8_t orig_applied,
                           uint8_t orig_cal_ok_mask)
{
    return (write_regs(addr, count, data) == MODBUS_SLAVE_EX_NONE)
           && cal_matches(0U, expected, expected_block)
           && cal_write_state_matches(active_orig, next_orig, next_active_orig,
                                      orig_applied, orig_cal_ok_mask);
}

/** @brief 写回整块原系数，并校验镜像、回读与成功写状态。 */
static uint8_t cal_restore_ok(const ch_cal_t* orig,
                              const uint8_t* orig_block,
                              const ch_cal_t* active_orig,
                              const ch_cal_t* next_orig,
                              const ch_cal_t* next_active_orig,
                              uint8_t orig_applied,
                              uint8_t orig_cal_ok_mask)
{
    return cal_case_ok(REG_MAP_CAL_BASE, REG_MAP_CH_CAL_LEN, orig_block,
                        orig, orig_block, active_orig, next_orig, next_active_orig,
                        orig_applied, orig_cal_ok_mask);
}

static void caltest_exec(void)
{
    ch_cal_t orig;
    ch_cal_t active_orig;
    ch_cal_t cand;
    ch_cal_t next_orig;
    ch_cal_t next_active_orig;
    uint8_t orig_block[REG_MAP_CH_CAL_LEN * 2U];
    uint8_t cand_block[REG_MAP_CH_CAL_LEN * 2U];
    uint8_t next_orig_block[REG_MAP_CH_CAL_LEN * 2U];
    uint8_t expected[REG_MAP_CH_CAL_LEN * 4U];
    uint8_t bytes[REG_MAP_CH_CAL_LEN * 4U];
    uint8_t front_bytes[4];
    uint8_t one[2];
    uint8_t slot;
    uint8_t scenario;
    uint8_t* data;
    const char* case_tag;
    const char* restore_tag;
    uint16_t addr;
    uint16_t count;
    uint8_t orig_applied;
    uint8_t orig_cal_ok_mask;
    uint8_t pre_invalid_cal_ok;
    uint8_t pre_invalid_commit;
    uint8_t cross_ok;
    uint16_t word;
    uint32_t frontend_bits;
    modbus_slave_exception_t first;
    modbus_slave_exception_t second;
    static const float test_b[CH_CAL_SLOT_COUNT] = {0.125f, 0.25f, 0.375f, 0.5f};

    wt_checks        = 0U;
    wt_failures      = 0U;
    orig             = modbus.config.cal[0];
    active_orig      = modbus.active_cal[0];
    orig_applied     = modbus.config.applied_mask & 1U;
    orig_cal_ok_mask = modbus.config.cal_ok_mask;
    reg_map_cal_encode(&orig, orig_block);
    ch_cal_identity(&next_orig);
    ch_cal_identity(&next_active_orig);
#if BOARD_CHANNEL_COUNT >= 2U
    next_orig       = modbus.config.cal[1];
    next_active_orig = modbus.active_cal[1];
#endif
    reg_map_cal_encode(&next_orig, next_orig_block);
#if BOARD_CHANNEL_COUNT >= 2U
    memcpy(expected, orig_block, sizeof(orig_block));
    memcpy(&expected[REG_MAP_CH_CAL_LEN * 2U], next_orig_block, sizeof(next_orig_block));
#else
    (void)expected;
#endif
    if ( modbus.store.db_ok == 0U ) {
        (void)SEGGER_RTT_printf(0U, "caltest: no db\r\n");
        return;
    }
    first = read_unlock_state(&word);
    if ( (first != MODBUS_SLAVE_EX_NONE) || (word != 0U) ) {
        (void)SEGGER_RTT_WriteString(0U, "caltest: locked entry needed\r\n");
        return;
    }

    (void)SEGGER_RTT_WriteString(0U, "caltest start\r\n");
    wt_check(read_unlock_state(&word) == MODBUS_SLAVE_EX_NONE && word == 0U, "81=0");
    wt_check(read_regs(REG_MAP_CAL_BASE, REG_MAP_CH_CAL_LEN, bytes)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "cal02r");
    wt_check(read_input_regs(REG_MAP_FRONTEND_BASE, 2U, front_bytes)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "M02r");
    wt_check(write_regs(REG_MAP_CAL_BASE, 4U, orig_block)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "cal02w");
    wt_check(write_regs(REG_MAP_UNLOCK_BASE, 2U, orig_block)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "81/8202w lock");
#if BOARD_CHANNEL_COUNT >= 2U
    wt_check(read_regs(REG_MAP_CAL_BASE, 32U, bytes)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "cal cross02r lock");
    wt_check(write_regs(REG_MAP_CAL_BASE, 32U, expected)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "cal cross02w lock");
#endif

    wt_check(write_unlock_word(modbus_ao_cal_unlock_word(0U)) == MODBUS_SLAVE_EX_NONE, "unlock 0");
    (void)read_unlock_state(&word);
    wt_check(word == 0U, "step0");
    wt_check(write_unlock_word(0x1234U) == MODBUS_SLAVE_EX_NONE, "wrong 00");
    (void)read_unlock_state(&word);
    wt_check(word == 0U, "reset");
    (void)write_unlock_word(modbus_ao_cal_unlock_word(1U));
    (void)read_unlock_state(&word);
    wt_check(word == 0U, "step1");
    unlock_sequence(&first, &second);
    wt_check((first == MODBUS_SLAVE_EX_NONE) && (second == MODBUS_SLAVE_EX_NONE), "unlock 00");
    wt_check((read_unlock_state(&word) == MODBUS_SLAVE_EX_NONE) && (word == 1U), "81=1");
    memcpy(&frontend_bits, &modbus.telemetry.frontend[0], sizeof(frontend_bits));
    wt_check((read_input_regs(REG_MAP_FRONTEND_BASE, 2U, front_bytes)
              == MODBUS_SLAVE_EX_NONE)
                 && (modbus_slave_get_u16(&front_bytes[0]) == (uint16_t)(frontend_bits >> 16))
                 && (modbus_slave_get_u16(&front_bytes[2]) == (uint16_t)(frontend_bits & 0xFFFFU)),
             "M read");

#if BOARD_CHANNEL_COUNT >= 2U
    wt_check(read_regs(REG_MAP_CAL_BASE, 32U, bytes) == MODBUS_SLAVE_EX_NONE, "cal cross r");
    wt_check(memcmp(bytes, expected, sizeof(expected)) == 0, "cal cross data");
#else
    wt_check(read_regs(REG_MAP_CAL_BASE, 32U, bytes)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "cal sku02r");
#endif
    wt_check(read_regs(REG_MAP_UNLOCK_BASE, 2U, bytes)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "81/8202r pre");

    for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
        addr         = (uint16_t)(REG_MAP_CAL_BASE + REG_MAP_CAL_SLOT_LEN * slot);
        cand         = orig;
        cand.k[slot] = 1.25f;
        cand.b[slot] = test_b[slot];
        reg_map_cal_encode(&cand, cand_block);
        wt_check(cal_case_ok(addr, 4U, &cand_block[8U * slot], &cand, cand_block,
                              &active_orig, &next_orig, &next_active_orig,
                              orig_applied, orig_cal_ok_mask),
                 "slot");
        wt_check(cal_restore_ok(&orig, orig_block, &active_orig, &next_orig,
                                 &next_active_orig, orig_applied, orig_cal_ok_mask),
                 "slot rt");
    }

    /* 先用 FC16 count=2 写完整 float，建立 k=1.0 基线；随后用 FC06 单字写改为 2.0。 */
    cand      = orig;
    cand.k[0] = 1.0f;
    reg_map_cal_encode(&cand, cand_block);
    wt_check(cal_case_ok(REG_MAP_CAL_BASE, 2U, cand_block, &cand, cand_block,
                          &active_orig, &next_orig, &next_active_orig,
                          orig_applied, orig_cal_ok_mask),
             "k1");
    modbus_slave_put_u16(one, 0x4000U);
    memcpy(&cand_block[0], one, sizeof(one));
    reg_map_cal_decode(cand_block, &cand);
    wt_check((cand.k[0] == 2.0f)
                 && cal_case_ok(REG_MAP_CAL_BASE, 1U, one, &cand, cand_block,
                                 &active_orig, &next_orig, &next_active_orig,
                                 orig_applied, orig_cal_ok_mask),
             "fc06 k");
    wt_check(cal_restore_ok(&orig, orig_block, &active_orig, &next_orig,
                             &next_active_orig, orig_applied, orig_cal_ok_mask),
             "fc06 rt");

    /* 四个可变布局用例共用写、读回、状态与恢复序列。 */
    for ( scenario = 0U; scenario < 4U; ++scenario ) {
        cand = orig;
        switch ( scenario ) {
            case 0U:
                /* 未对齐的 4 寄存器写：其他字段由 RMW 保留。 */
                cand.b[0]   = (orig.b[0] == 0.0f) ? 0.125f : 0.0f;
                addr        = REG_MAP_CAL_BASE + 1U;
                count       = 4U;
                data        = &cand_block[2];
                case_tag    = "unalign";
                restore_tag = "unalign rt";
                break;
            case 1U:
                /* 非 4 数量的浮点子块写，只替换 b0 的两个寄存器。 */
                cand.b[0]   = (orig.b[0] == -0.125f) ? 0.125f : -0.125f;
                addr        = REG_MAP_CAL_BASE + 2U;
                count       = 2U;
                data        = &cand_block[4];
                case_tag    = "count2";
                restore_tag = "count2 rt";
                break;
            case 2U:
                /* 多槽写覆盖槽 0/1，槽 2/3 及另一通道保持原值。 */
                cand.k[0] = 1.25f;
                cand.b[0] = 0.125f;
                cand.k[1] = 1.5f;
                cand.b[1] = 0.25f;
                if ( memcmp(&cand, &orig, sizeof(cand)) == 0 ) {
                    cand.b[0] = -0.125f;
                }
                addr        = REG_MAP_CAL_BASE;
                count       = 8U;
                data        = cand_block;
                case_tag    = "multi";
                restore_tag = "multi rt";
                break;
            default:
                /* 整通道 16 寄存器写，全部候选值仍在四个槽的合法范围内。 */
                for ( slot = 0U; slot < CH_CAL_SLOT_COUNT; ++slot ) {
                    cand.k[slot] = 1.25f;
                    cand.b[slot] = test_b[slot];
                }
                if ( memcmp(&cand, &orig, sizeof(cand)) == 0 ) {
                    cand.b[0] = -0.125f;
                }
                addr        = REG_MAP_CAL_BASE;
                count       = REG_MAP_CH_CAL_LEN;
                data        = cand_block;
                case_tag    = "whole";
                restore_tag = "whole rt";
                break;
        }
        reg_map_cal_encode(&cand, cand_block);
        wt_check(cal_case_ok(addr, count, data, &cand, cand_block,
                              &active_orig, &next_orig, &next_active_orig,
                              orig_applied, orig_cal_ok_mask),
                 case_tag);
        wt_check(cal_restore_ok(&orig, orig_block, &active_orig, &next_orig,
                                 &next_active_orig, orig_applied, orig_cal_ok_mask),
                 restore_tag);
    }

    pre_invalid_cal_ok = modbus.config.cal_ok_mask;
    pre_invalid_commit = modbus.store.commit_failed;
    cand               = orig;
    cand.k[0]          = 0.49f;
    reg_map_cal_encode(&cand, cand_block);
    wt_check(write_regs(REG_MAP_CAL_BASE, 4U, cand_block) == MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE,
             "k03");
    cand      = orig;
    cand.b[0] = CH_CAL_TC_B_LIMIT_MV + 0.01f;
    reg_map_cal_encode(&cand, cand_block);
    wt_check(write_regs(REG_MAP_CAL_BASE, 4U, cand_block) == MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE,
             "b03");
    cand      = orig;
    cand.k[0] = float_quiet_nan();
    reg_map_cal_encode(&cand, cand_block);
    wt_check(write_regs(REG_MAP_CAL_BASE, 4U, cand_block) == MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE,
             "nan03");
    modbus_slave_put_u16(one, 0x7FC0U);
    wt_check(write_regs(REG_MAP_CAL_BASE, 1U, one) == MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE,
             "nan word03");
    wt_check(cal_matches(0U, &orig, orig_block)
                 && cal_state_matches(&active_orig, &next_orig, &next_active_orig,
                                      orig_applied, orig_cal_ok_mask)
                 && (modbus.config.cal_ok_mask == pre_invalid_cal_ok)
                 && (modbus.store.commit_failed == pre_invalid_commit),
             "invalid keep");

    cross_ok = (write_regs(REG_MAP_CAL_BASE + 14U, 4U, orig_block)
                == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS)
               && cal_matches(0U, &orig, orig_block)
               && cal_state_matches(&active_orig, &next_orig, &next_active_orig,
                                    orig_applied, orig_cal_ok_mask)
               && (modbus.config.cal_ok_mask == pre_invalid_cal_ok)
               && (modbus.store.commit_failed == pre_invalid_commit);
#if BOARD_CHANNEL_COUNT >= 2U
    cross_ok = cross_ok && cal_matches(1U, &next_orig, next_orig_block);
#endif
    wt_check(cross_ok, "cal cross02w unlock");
    wt_check(write_regs(REG_MAP_UNLOCK_BASE, 2U, orig_block)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "81/8202w unlock");
    wt_check(read_regs(REG_MAP_UNLOCK_BASE, 2U, bytes)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "81/8202r post");
    (void)write_unlock_word(0x1234U);
    wt_check((read_unlock_state(&word) == MODBUS_SLAVE_EX_NONE) && (word == 1U), "u keep");
    wt_report("caltest");
}

static void event_exec(char* tok[], uint8_t argc)
{
    uint32_t ch;
    uint32_t value;
    float temp;
    float frontend;
    uint32_t valid;
    uint32_t applied;

    if ( (app_test_str_eq(tok[0], "frame") != 0U)
         || (app_test_str_eq(tok[0], "txdone") != 0U)
         || (app_test_str_eq(tok[0], "txtimeout") != 0U) ) {
        if ( argc != 1U ) {
            app_test_error_print();
            return;
        }
        if ( app_test_str_eq(tok[0], "frame") != 0U ) {
            QACTIVE_POST(Q_ACTIVE_UPCAST(&modbus), &frameEvt, (void*)0);
        } else if ( app_test_str_eq(tok[0], "txdone") != 0U ) {
            QACTIVE_POST(Q_ACTIVE_UPCAST(&modbus), &txDoneEvt, (void*)0);
        } else {
            QACTIVE_POST(Q_ACTIVE_UPCAST(&modbus), &txTimeoutEvt, (void*)0);
        }
        return;
    }
    if ( app_test_str_eq(tok[0], "measure") != 0U ) {
        measure_evt_t* evt;

        frontend = 0.0f;
        if ( ((argc != 4U) && (argc != 5U))
             || (app_test_u32_parse(tok[1], &ch) == 0U)
             || (ch >= BOARD_CHANNEL_COUNT)
             || (app_test_float_parse(tok[2], &temp) == 0U)
             || (app_test_u32_parse(tok[3], &value) == 0U)
             || (value > (uint32_t)CH_STATUS_OUT_OF_RANGE)
             || ((argc == 5U) && (app_test_float_parse(tok[4], &frontend) == 0U)) ) {
            app_test_error_print();
            return;
        }
        evt           = Q_NEW(measure_evt_t, MEASURE_SIG);
        evt->ch       = (uint8_t)ch;
        evt->value    = temp;
        evt->frontend = frontend;
        evt->status   = (uint16_t)value;
        /* 保留原始故障载荷注入；生产 AoChannel 负责非 OK 规范 NaN。 */
        QACTIVE_PUBLISH(&evt->super, (void*)0);
        return;
    }
    if ( app_test_str_eq(tok[0], "cjc") != 0U ) {
        cjc_evt_t* evt;

        if ( (argc != 3U) || (app_test_float_parse(tok[1], &temp) == 0U)
             || (app_test_u32_parse(tok[2], &valid) == 0U) || (valid > 1U) ) {
            app_test_error_print();
            return;
        }
        evt         = Q_NEW(cjc_evt_t, CJC_SIG);
        evt->temp_c = temp;
        evt->valid  = (uint8_t)valid;
        QACTIVE_PUBLISH(&evt->super, (void*)0);
        return;
    }
    if ( app_test_str_eq(tok[0], "applied") != 0U ) {
        cfg_applied_evt_t* evt;

        if ( (argc != 3U) || (app_test_u32_parse(tok[1], &ch) == 0U)
             || (ch >= BOARD_CHANNEL_COUNT)
             || (app_test_u32_parse(tok[2], &applied) == 0U)
             || (applied > 1U) ) {
            app_test_error_print();
            return;
        }
        evt          = Q_NEW(cfg_applied_evt_t, CFG_APPLIED_SIG);
        evt->ch      = (uint8_t)ch;
        evt->applied = (uint8_t)applied;
        QACTIVE_PUBLISH(&evt->super, (void*)0);
        return;
    }
    app_test_unknown_print(tok[0]);
}

static void unlock_exec(uint8_t argc)
{
    uint16_t word;
    modbus_slave_exception_t first;
    modbus_slave_exception_t second;
    modbus_slave_exception_t state_ex;

    if ( argc != 1U ) {
        app_test_error_print();
        return;
    }
    unlock_sequence(&first, &second);
    state_ex = read_unlock_state(&word);
    (void)SEGGER_RTT_printf(0U, "unlock: write EX=%u,%u read EX=%u state=%u\r\n",
                            (unsigned)first, (unsigned)second,
                            (unsigned)state_ex, (unsigned)word);
}

static void calwrite_exec(char* tok[], uint8_t argc)
{
    uint32_t ch;
    uint32_t slot;
    float k;
    float b;
    ch_cal_t cand;
    uint8_t block[REG_MAP_CH_CAL_LEN * 2U];
    modbus_slave_exception_t ex;

    if ( (argc != 5U)
         || (app_test_u32_parse(tok[1], &ch) == 0U)
         || (ch >= BOARD_CHANNEL_COUNT)
         || (app_test_u32_parse(tok[2], &slot) == 0U)
         || (slot >= CH_CAL_SLOT_COUNT)
         || (app_test_float_parse(tok[3], &k) == 0U)
         || (app_test_float_parse(tok[4], &b) == 0U) ) {
        app_test_error_print();
        return;
    }
    cand         = modbus.config.cal[ch];
    cand.k[slot] = k;
    cand.b[slot] = b;
    reg_map_cal_encode(&cand, block);
    ex = write_regs((uint16_t)(REG_MAP_CH_CAL_BASE(ch) + REG_MAP_CAL_SLOT_LEN * slot),
                    REG_MAP_CAL_SLOT_LEN, &block[8U * slot]);
    (void)SEGGER_RTT_printf(0U, "calwrite: EX=%u\r\n", (unsigned)ex);
}

static void status_exec(char* tok[], uint8_t argc)
{
    const modbus_slave_callbacks_t* cb;
    uint8_t reg[2];
    uint16_t fault;
    uint8_t current_addr;

    if ( argc != 1U ) {
        app_test_error_print();
        return;
    }
    cb    = &modbus_slave_board_get()->callbacks;
    fault = 0U;
    if ( cb->input_registers(cb->ctx, (uint16_t)(REG_MAP_SYS_BASE + 2U), 1U,
                             reg, MODBUS_SLAVE_REG_READ)
         == MODBUS_SLAVE_EX_NONE ) {
        fault = modbus_slave_get_u16(reg);
    }
    current_addr = modbus_slave_get_address(modbus.slave);
    (void)SEGGER_RTT_printf(
        0U,
        "modbus: db_ok=%u commit_failed=%u unlock=%u cal_ok=0x%02X addr_base=%u addr=%u "
        "addr_ok=%u fault=0x%04X\r\n",
        (unsigned)modbus.store.db_ok, (unsigned)modbus.store.commit_failed,
        (unsigned)modbus.cal_unlocked, (unsigned)modbus.config.cal_ok_mask,
        (unsigned)modbus.config.addr, (unsigned)current_addr,
        (unsigned)modbus.config.addr_ok, (unsigned)fault);
    (void)tok;
}

void modbus_ao_test_help(void)
{
    (void)SEGGER_RTT_WriteString(0U,
                                 "modbus_ao_test:\r\n"
                                 "  help | exit | back\r\n"
                                 "  frame | txdone | txtimeout\r\n"
                                 "  measure <ch> <val> <status> [M]\r\n"
                                 "  cjc <temp_c> <valid> | applied <ch> <0|1>\r\n"
                                 "  dump <ch> | input <ch> | status\r\n"
                                 "  writetest | caltest | unlock\r\n"
                                 "  cal <ch> | frontend <ch>\r\n"
                                 "  calwrite <ch> <slot> <k> <b>\r\n");
}

void modbus_ao_test_exec(char* tok[], uint8_t argc)
{
    if ( (app_test_str_eq(tok[0], "frame") != 0U)
         || (app_test_str_eq(tok[0], "txdone") != 0U)
         || (app_test_str_eq(tok[0], "txtimeout") != 0U)
         || (app_test_str_eq(tok[0], "measure") != 0U)
         || (app_test_str_eq(tok[0], "cjc") != 0U)
         || (app_test_str_eq(tok[0], "applied") != 0U) ) {
        event_exec(tok, argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "dump") != 0U ) {
        uint32_t ch;

        if ( (argc != 2U) || (app_test_u32_parse(tok[1], &ch) == 0U)
             || (ch >= BOARD_CHANNEL_COUNT) ) {
            app_test_error_print();
            return;
        }
        dump_channel((uint8_t)ch);
        return;
    }
    if ( (app_test_str_eq(tok[0], "input") != 0U)
         || (app_test_str_eq(tok[0], "frontend") != 0U)
         || (app_test_str_eq(tok[0], "cal") != 0U) ) {
        uint32_t ch;

        if ( (argc != 2U) || (app_test_u32_parse(tok[1], &ch) == 0U)
             || (ch >= BOARD_CHANNEL_COUNT) ) {
            app_test_error_print();
            return;
        }
        if ( app_test_str_eq(tok[0], "input") != 0U ) {
            input_channel((uint8_t)ch);
        } else if ( app_test_str_eq(tok[0], "frontend") != 0U ) {
            frontend_channel((uint8_t)ch);
        } else {
            dump_cal((uint8_t)ch);
        }
        return;
    }
    if ( app_test_str_eq(tok[0], "unlock") != 0U ) {
        unlock_exec(argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "calwrite") != 0U ) {
        calwrite_exec(tok, argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "caltest") != 0U ) {
        if ( argc != 1U ) {
            app_test_error_print();
            return;
        }
        caltest_exec();
        return;
    }
    if ( app_test_str_eq(tok[0], "status") != 0U ) {
        status_exec(tok, argc);
        return;
    }
    if ( app_test_str_eq(tok[0], "writetest") != 0U ) {
        if ( argc != 1U ) {
            app_test_error_print();
            return;
        }
        writetest_exec();
        return;
    }
    app_test_unknown_print(tok[0]);
}

/** @brief 重新构造并启动 AoModbus；每次进入上下文重新采样一次拨码。 */
void modbus_ao_test_enter(void)
{
    uint8_t dip_code;
    uint16_t dip_raw;

    /* 板上测试每次进入重新采样；生产组合根仅在每次上电时采样一次。 */
    dip_code = 0U;
    dip_raw  = 0U;
    if ( dip_switch_read(dip_switch_board_get_device(), &dip_raw) == DIP_SWITCH_OK ) {
        dip_code = (uint8_t)dip_raw;
    }
    modbus_ao_ctor(&modbus, modbus_slave_board_get(),
                   modbus_slave_board_config(), dip_code);
    app_test_trace_install(&modbus.super, &hook, "modbus", NULL, "serving");
    QActive_start(&modbus.super, Q_PRIO(APP_PRIO_MODBUS, 0U),
                  modbus_queue, MODBUS_AO_QUEUE_LEN,
                  (void*)0, 0U, (void*)0);
    started = 1U;
    (void)SEGGER_RTT_printf(
        0U,
        "modbus_ao_test: AoModbus started db_ok=%u addr_base=%u addr=%u\r\n",
        (unsigned)modbus.store.db_ok, (unsigned)modbus.config.addr,
        (unsigned)modbus_slave_get_address(modbus.slave));
}

void modbus_ao_test_leave(void)
{
    if ( started == 0U ) {
        return;
    }
    (void)modbus_slave_stop(modbus.slave);
    app_test_ao_stop(&modbus.super, modbus_queue, MODBUS_AO_QUEUE_LEN);
    app_test_trace_remove(&hook);
    started = 0U;
}
