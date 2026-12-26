/**
 * @file modbus_ao_test.c
 * @brief modbus_ao_test 上下文：只启动 AoModbus，注入事件并做写语义用例。
 */

#include "app_test.h"

#include <string.h>

#include "SEGGER_RTT.h"

#include "app_test_trace.h"
#include "dip_switch_board.h"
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
        (void)SEGGER_RTT_printf(0U, "  fail: %s\r\n", what);
    }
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
                                           uint8_t* bytes)
{
    const modbus_slave_callbacks_t* cb;

    cb = &modbus_slave_board_get()->callbacks;
    return cb->holding_registers(cb->ctx, start, count, bytes,
                                 MODBUS_SLAVE_REG_WRITE);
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

    if ( (read_regs((uint16_t)(ch * 16U), REG_MAP_CH_CFG_LEN, block)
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
    orig_ok     = modbus.config.cfg_ok[0];

    if ( modbus.store.db_ok == 0U ) {
        (void)SEGGER_RTT_printf(0U, "writetest: database not ready\r\n");
        return;
    }

    (void)SEGGER_RTT_printf(0U, "modbus writetest start\r\n");

    /* 1. 合法基线写入并读回。 */
    make_block((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 9U, 0.0f, 0.0f,
               0.5f, 2.0f, baseline);
    wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN, baseline)
                 == MODBUS_SLAVE_EX_NONE,
             "baseline write returns EX 00");
    wt_check((read_regs(0U, REG_MAP_CH_CFG_LEN, buf)
              == MODBUS_SLAVE_EX_NONE)
                 && (memcmp(buf, baseline, sizeof(baseline)) == 0),
             "baseline readback matches");

    /* 2. NaN / +Inf / -Inf 在四个校准字段上全部被 EX 03 拒绝。 */
    for ( fi = 0U; fi < 4U; ++fi ) {
        for ( vi = 0U; vi < 3U; ++vi ) {
            memcpy(buf, baseline, sizeof(baseline));
            modbus_slave_put_u16(&buf[2U * bad_regs[fi]], bad_hi[vi]);
            modbus_slave_put_u16(&buf[2U * bad_regs[fi] + 2U], bad_lo[vi]);
            wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN, buf)
                         == MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE,
                     "NaN/Inf rejected with EX 03");
        }
    }
    wt_check((read_regs(0U, REG_MAP_CH_CFG_LEN, buf)
              == MODBUS_SLAVE_EX_NONE)
                 && (memcmp(buf, baseline, sizeof(baseline)) == 0),
             "rejected float writes leave config unchanged");

    modbus_slave_put_u16(one, 13U);
    wt_check(write_regs(1U, 1U, one) == MODBUS_SLAVE_EX_ILLEGAL_DATA_VALUE,
             "rate code 13 rejected with EX 03");

    /* 3. 跨块/跨段写入回 EX 02，且镜像不变。 */
    memset(buf, 0, sizeof(buf));
    wt_check(write_regs(REG_MAP_CH_CFG_LEN, 1U, buf)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "write into block gap returns EX 02");
    wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN + 1U, buf)
                 == MODBUS_SLAVE_EX_ILLEGAL_DATA_ADDRESS,
             "write across ch0 block boundary returns EX 02");
    wt_check(read_regs(0U, REG_MAP_CH_CFG_LEN, buf) == MODBUS_SLAVE_EX_NONE,
             "post-EX02 read succeeds");
    wt_check(memcmp(buf, baseline, sizeof(baseline)) == 0,
             "post-EX02 readback unchanged");

    /* 4. 单寄存器读-改-写只改目标字段。 */
    modbus_slave_put_u16(one, 2U);
    wt_check(write_regs(1U, 1U, one) == MODBUS_SLAVE_EX_NONE,
             "single-register rate write returns EX 00");
    memcpy(expected, baseline, sizeof(expected));
    modbus_slave_put_u16(&expected[2U], 2U);
    wt_check((read_regs(0U, REG_MAP_CH_CFG_LEN, buf)
              == MODBUS_SLAVE_EX_NONE)
                 && (memcmp(buf, expected, sizeof(expected)) == 0),
             "single-register write changes only target register");
    wt_check((modbus.config.cfg[0].type == (uint8_t)CH_TYPE_TC)
                 && (modbus.config.cfg[0].tc_type == (uint8_t)CH_TC_TYPE_K)
                 && (modbus.config.cfg[0].rate_code == 2U)
                 && (modbus.config.cfg[0].offset == 0.5f)
                 && (modbus.config.cfg[0].gain == 2.0f),
             "RMW preserves other config fields");

    modbus_slave_put_u16(one, 8U);
    wt_check(write_regs(0U, 1U, one) == MODBUS_SLAVE_EX_NONE,
             "single-register type write returns EX 00");
    modbus_slave_put_u16(&expected[0U], 8U);
    wt_check((read_regs(0U, REG_MAP_CH_CFG_LEN, buf)
              == MODBUS_SLAVE_EX_NONE)
                 && (memcmp(buf, expected, sizeof(expected)) == 0),
             "type write changes only composite type register");
    wt_check((modbus.config.cfg[0].type == (uint8_t)CH_TYPE_PT100)
                 && (modbus.config.cfg[0].tc_type == CH_TC_TYPE_NONE)
                 && (modbus.config.cfg[0].rate_code == 2U)
                 && (modbus.config.cfg[0].offset == 0.5f)
                 && (modbus.config.cfg[0].gain == 2.0f),
             "type change normalizes tc_type only");

    /* 5. 恢复测试前的现场配置（无效时写回出厂默认）。 */
    if ( orig_ok != 0U ) {
        reg_map_ch_encode(&orig_cfg, expected);
        wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN, expected)
                     == MODBUS_SLAVE_EX_NONE,
                 "restore original ch0 config");
    } else {
        make_block((uint8_t)CH_TYPE_TC, (uint8_t)CH_TC_TYPE_K, 2U, 0.0f, 0.0f,
                   0.0f, 1.0f, expected);
        wt_check(write_regs(0U, REG_MAP_CH_CFG_LEN, expected)
                     == MODBUS_SLAVE_EX_NONE,
                 "restore factory default ch0 config");
    }
    wt_check((read_regs(0U, REG_MAP_CH_CFG_LEN, buf)
              == MODBUS_SLAVE_EX_NONE)
                 && (memcmp(buf, expected, sizeof(expected)) == 0),
             "restore readback matches");

    (void)SEGGER_RTT_printf(0U, "writetest: %u checks, %u failures: %s\r\n",
                            (unsigned)wt_checks, (unsigned)wt_failures,
                            (wt_failures == 0U) ? "PASS" : "FAIL");
}

static void event_exec(char* tok[], uint8_t argc)
{
    uint32_t ch;
    uint32_t value;
    float temp;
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

        if ( (argc != 4U) || (app_test_u32_parse(tok[1], &ch) == 0U)
             || (ch >= BOARD_CHANNEL_COUNT)
             || (app_test_float_parse(tok[2], &temp) == 0U)
             || (app_test_u32_parse(tok[3], &value) == 0U)
             || (value > (uint32_t)CH_STATUS_OUT_OF_RANGE) ) {
            app_test_error_print();
            return;
        }
        evt         = Q_NEW(measure_evt_t, MEASURE_SIG);
        evt->ch     = (uint8_t)ch;
        evt->value  = temp;
        evt->status = (uint16_t)value;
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
        "modbus: db_ok=%u commit_failed=%u addr_base=%u addr=%u "
        "addr_ok=%u fault=0x%04X\r\n",
        (unsigned)modbus.store.db_ok, (unsigned)modbus.store.commit_failed,
        (unsigned)modbus.config.addr, (unsigned)current_addr,
        (unsigned)modbus.config.addr_ok, (unsigned)fault);
    (void)tok;
}

void modbus_ao_test_help(void)
{
    (void)SEGGER_RTT_printf(0U, "modbus_ao_test: AoModbus isolation\r\n");
    (void)SEGGER_RTT_printf(0U, "  help                  this list\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  exit | back           stop AO and return\r\n");
    (void)SEGGER_RTT_printf(0U, "  frame                 post FRAME_SIG\r\n");
    (void)SEGGER_RTT_printf(0U, "  txdone                post TX_DONE_SIG\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  txtimeout             post TX_TIMEOUT_SIG\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  measure <ch> <val> <status>  publish MEASURE_SIG\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  cjc <temp_c> <valid>  publish CJC_SIG\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  applied <ch> <0|1>    publish CFG_APPLIED_SIG\r\n");
    (void)SEGGER_RTT_printf(0U,
                            "  dump <ch>             read/print channel config\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  input <ch>            read/print channel input registers\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  status                print status, address base and online address\r\n");
    (void)SEGGER_RTT_printf(
        0U, "  writetest             config write/readback checks + restore\r\n");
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
    if ( app_test_str_eq(tok[0], "input") != 0U ) {
        uint32_t ch;

        if ( (argc != 2U) || (app_test_u32_parse(tok[1], &ch) == 0U)
             || (ch >= BOARD_CHANNEL_COUNT) ) {
            app_test_error_print();
            return;
        }
        input_channel((uint8_t)ch);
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
