# reg_map — Modbus 数据空间映射（操作级纯模块）

`app/reg_map.h/.c` 是无状态、无定时器、不使用 QP 运行时的纯模块，供 `AoModbus` 的寄存器
回调与写事务调用：读取编码、写入定位与候选合并。寄存器语义与用户规则见
`docs/ao/modbus_ao.md` §4 与 `docs/manual/modbus_registers.md`。

公开接口：几何常量 `REG_MAP_*`（含 `REG_MAP_CH_CAL_BASE(ch)`、`REG_MAP_CH_FRONTEND_BASE(ch)`）、
故障位 `REG_MAP_FAULT_*`、`reg_map_fault_word()`、读视图/写定位类型、读取
`reg_map_holding_read()`/`reg_map_input_read()`、写定位 `reg_map_holding_write_locate()`、
合并 `reg_map_ch_merge()`/`reg_map_cal_merge()`。内部 static helper 只有浮点/块编解码
（`put_float/get_float/float_word`、`ch_encode/ch_decode`、`dev_encode`、`cal_encode/cal_decode`）
与 32 位防溢出的半开区间相交判定 `range_touches(start,count,base,end)`；没有跨度表或通用
寻址器，范围与 SKU 过滤直接在各接口内完成。

## 1. 地址几何

几何固定由 `BOARD_POSITION_COUNT`（8 板位）与 `BOARD_CHANNEL_COUNT`（已装配通道数）决定：
未装配通道地址不前移、不压缩，只在校验时拒绝。

| 区域 | 空间 | 地址 | 公式/长度 |
| --- | --- | --- | --- |
| 通道配置 | holding | 0..79 | CHn 基址 `10*(n-1)`，每通道 10 字，共 `BOARD_POSITION_COUNT*10` |
| 地址基址 | holding | 80 | `REG_MAP_DEV_BASE`，1 字 |
| 校准解锁 | holding | 81 | `REG_MAP_UNLOCK_BASE`，1 字 |
| 工厂校准 | holding | 82..209 | 每通道 16 字（4 槽），总长 `REG_MAP_HOLDING_LEN`=210 |
| 通道遥测 | input | 0..23 | 每通道 3 字（float32 值 + u16 状态），stride 3 |
| 系统区 | input | 24..26 | 冷端温度 24..25 + 故障字 26，`REG_MAP_SYS_LEN`=3 |
| 未校准前端 M | input | 27..42 | 每通道 2 字，`REG_MAP_FRONTEND_BASE`=27，`REG_MAP_FRONTEND_END`=43 |

coil/discrete 无映射，读回调由 `modbus_ao.c` 返回 EX 01。基址递推、总长与板位计数由
`Q_ASSERT_STATIC` 守卫；`REG_MAP_CH_CAL_BASE(ch)`/`REG_MAP_CH_FRONTEND_BASE(ch)` 是地址
公式唯一出处。`REG_MAP_DEV_ADDR_MAX = MODBUS_SLAVE_ADDRESS_MAX -
BOARD_ADDR_SWITCH_CODE_MAX`（240），默认基址 `REG_MAP_DEFAULT_DEV_ADDR`（1）。

## 2. 读接口（校验与编码一体）

两接口在同一次调用内完成范围检查、SKU 过滤与分段编码；不接收解锁状态（锁定下同样可读
校准镜像与前端 M），不访问 Flash、不改镜像。`view` 中数组均至少 `BOARD_CHANNEL_COUNT` 项。

### `reg_map_holding_read(view,start,count,buf)`

`view` 含 `cfg`/`cal`、`dev_addr`、`cal_unlocked`。设 `cfg_end = BOARD_CHANNEL_COUNT*10`、
`cal_end = 82 + BOARD_CHANNEL_COUNT*16`：

- `count==0`、`start+count > 210`（32 位计算）、请求触及未装配配置区 `[cfg_end, 80)` 或
  未装配校准区 `[cal_end, 210)` 返回 EX 02；
- 否则按地址分段编码：0..79 按通道块取 `view->cfg[ch]`，80 编码 `dev_addr`，81 编码
  `cal_unlocked`（0/1），82..209 按通道块取 `view->cal[ch]`；允许跨任意区段边界（如 FC03
  起始 0、数量 82 读到配置+设备+解锁；起始 79、数量 5 跨配置/设备/解锁/校准；满配可读
  整表 0..209（起始 0、数量 210））。返回 EX 00。

### `reg_map_input_read(view,start,count,buf)`

`view` 含 `value`/`frontend`/`status`、`cjc_temp`、`fault_word`。设 `ch_end =
BOARD_CHANNEL_COUNT*3`、`frontend_end = 27 + BOARD_CHANNEL_COUNT*2`：

- `count==0`、`start+count > 43`、请求触及未装配通道区 `[ch_end, 24)` 或未装配前端区
  `[frontend_end, 43)` 返回 EX 02；
- 逐寄存器编码：`<24` 时 `ch=addr/3`、`off=addr%3`（0/1 为 `value[ch]` 高/低字，2 为
  `status[ch]`）；24/25 为 `cjc_temp` 高/低字；26 为 `fault_word`；`>=27` 时
  `ch=(addr-27)/2` 取 `frontend[ch]` 高/低字。允许跨 24..26/27 与各前端通道块（如 FC04
  起始 0、数量 43 读完 0..42）；系统区 24..26 固定有效。

## 3. 写定位 `reg_map_holding_write_locate(start,count,cal_unlocked,&out)`

FC06/FC16 写专用，把锁定守卫、范围、单跨度、单通道块与 SKU 过滤合并为一次定位。成功返回
EX 00 并填写 `reg_map_write_t`（`kind`/`channel`/`offset`）；失败返回 EX 02 且不修改 `out`：

1. **锁定守卫先于范围检查**：`cal_unlocked==0` 且非空请求触及 82..209 即 EX 02；
2. `count==0` 或 `start+count > 210` → EX 02；
3. `start < 80`：必须 `end <= BOARD_CHANNEL_COUNT*10` 且起止同一通道 10 字块
   （`start/10 == (end-1)/10`），否则 EX 02；`REG_MAP_WRITE_CH_CFG`，
   `channel=start/10`、`offset=start%10`（块内连续 1..10 字）；
4. `start==80 && count==1` → `REG_MAP_WRITE_DEV`（channel 0xFF、offset 0）；
5. `start==81 && count==1` → `REG_MAP_WRITE_UNLOCK`（channel 0xFF、offset 0）；
6. `start >= 82`：`rel=start-82`，必须 `end <= 82+BOARD_CHANNEL_COUNT*16` 且
   `rel/16 == (rel+count-1)/16`，否则 EX 02；`REG_MAP_WRITE_CH_CAL`，
   `channel=rel/16`、`offset=rel%16`（1..16 字，任意起点，可跨槽/半字/非对齐）；
7. 其余（80/81 的多字写、跨 80/81 或 81/82）→ EX 02。

读接口不经此处，故跨 80/81、81/82 与跨区读取合法；81 为独立单寄存器跨度。

## 4. 候选合并与编解码布局

`reg_map_ch_merge(current,offset,bytes,count,out)`：`ch_encode(current)` 成 10 字块 →
用 `bytes` 覆盖 `[2*offset, 2*(offset+count))` → `ch_decode` 到 `out`；
`reg_map_cal_merge` 同理，块长 16 字。两者允许 `current` 与 `out` 同址；只做布局合并、不做
语义校验；`offset`/`count` 合法性由写定位保证，helper 不重复检查。`modbus_ao.c` 的
`write_cfg()`/`write_cal()` 调用后交 `channel_cfg_validate()`/`channel_cal_validate()`
（非法回 EX 03），再交 `param_store_save_*()` 固化；设备/解锁为单寄存器直通写，不合并。

编解码布局（内部 static）：

- u16 经 `modbus_slave_get_u16/put_u16`，float32 占 2 寄存器、高字在低地址；`memcpy` 透传
  位型，NaN/Inf 原样通过，有限性/限幅由 `channel_rules` 在协议/KV 边界检查。
- 通道配置 10 字：+0 合成类型码（0..7=TC B..T、8=PT100、9=4-20 mA、10=0-10 V；编码端未知
  内部类型有意写 11），+1 `rate_code`，+2..+3 `linear_min`，+4..+5 `linear_max`，+6..+7
  `offset`，+8..+9 `gain`。解码未知码（>10）映射 `type=0xFF`、`tc_type=CH_TC_TYPE_NONE`
  （0xFF），语义归一化由 `channel_cfg_validate()` 完成。
- 设备/解锁：u16 直通（解锁 0/1）。
- 工厂校准 16 字：槽 `s`（0..3）的 k 在块内字偏移 `4*s`，b 在 `4*s+2`。
- 输入区 0..26 保持紧凑布局（测量值/状态/冷端/故障字）；27..42 按绝对地址编码未校准 M 的
  float32 或单个字，可跨通道块。所有浮点高字位于低地址。
- 故障位：`REG_MAP_FAULT_CJC` b0、`REG_MAP_FAULT_PARAM_WRITE` b1、
  `REG_MAP_FAULT_PARAM_LOAD` b2、`REG_MAP_FAULT_FDB_INIT` b3；
  `reg_map_fault_word(cjc_valid,latched)` 返回 `latched & REG_MAP_FAULT_LATCHED_MASK`，
  `cjc_valid==0` 时或上 b0。b1..b3 锁存/推导归 `modbus_ao.c`，b2 校准来源由
  `cal_ok_mask` 位为 0 推导并受 `db_ok` 与 SKU 约束。

## 5. 异常码归属与验证

| 情形 | 码 | 归属 |
| --- | --- | --- |
| coil/discrete 或非读模式 `input()` | EX 01 | `app/modbus_ao.c` |
| 读：`count==0`、越界 0..209/0..42、触及未装配区 | EX 02 | 读接口 |
| 写：`count==0`、越界、锁定触及 82..209、跨跨度/跨通道（80/81、81/82、跨块）、未装配区 | EX 02 | `reg_map_holding_write_locate()` |
| 读跨区段/跨通道块（合法连续区间） | EX 00 并编码 | 读接口 |
| 命中但写值或候选系数非法 | EX 03 | `channel_rules`（`holding_write()` 调用） |
| 固化或回读失败 | EX 04 | `param_store` 提交失败，AoModbus 映射并置 b1 |

职责归属：通道状态类型在 `app.h`，线位映射在 `channel_ao.c`，校验在
`app/channel_rules.*`，KV schema/默认表与回读在 `app/param_store.*`，解锁魔数、RAM 状态与
写事务在 `modbus_ao.c`。

验证：`tests/test_reg_map.c` 覆盖几何常量、读/写定位对穷举参考模型的比对（含防溢出、锁定、
未装配区）、跨区读、块编解码（未知类型、NaN/Inf 透传）与候选合并；
`test_config_validate.c`/`test_channel_cal.c` 覆盖校验与限幅。锁定下读校准区/前端的端到端
Modbus 帧与 Flash 行为需上板验证；少通道 SKU 分支需编译对应 `BOARD_CHANNEL_COUNT` 固件并
在板上核对。
