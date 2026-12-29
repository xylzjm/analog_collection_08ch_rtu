# reg_map — Modbus 数据空间映射（纯函数无状态）

被动模块（非活动对象）：Modbus 四个数据空间的寻址判定与寄存器编解码
（`app/reg_map.h/.c`），由 `AoModbus` 的数据空间回调内联调用。无状态、无定时器、
不使用 QP 运行时。寄存器数据定义见 `docs/ao/modbus_ao.md`，面向用户的规则见
`docs/manual/modbus_registers.md`；本文只覆盖纯映射本身。

## 1. 数据空间与跨度表

`reg_space_t`、`reg_span_kind_t`（CH_CFG/DEV/UNLOCK/CH_CAL/INPUT/FRONTEND）与
`reg_span_t`（space/base/n/kind/channel）由一张静态 const 表描述。holding 段为
8×`CH_CFG` @ 16n、`DEV` @ 128、`UNLOCK` @ 129 与 8×`CH_CAL` @ 130+16n；
input 段为原紧凑 `INPUT` @ 0..26 与 8×`FRONTEND` @ 27+2n。coil/discrete 为空。

- **8 位置单源**：通道配置、校准与前端行均由 `board_config.h` 的 `BOARD_POSITIONS` 展开，
  编译期守卫总行数为 `BOARD_POSITION_COUNT*3+3`。
- **SKU 装配过滤**：CH_CFG、CH_CAL、FRONTEND 的 `channel >= BOARD_CHANNEL_COUNT` 行不参与映射，
  返回 EX 02。原输入区仍排除 `[BOARD_CHANNEL_COUNT*3,24)` 的未装配通道区间，系统区 24..26 固定有效。
- 几何常量包括 `REG_MAP_CH_CFG_LEN`、`REG_MAP_DEV_BASE`、`REG_MAP_UNLOCK_BASE`、
  `REG_MAP_CAL_BASE`、`REG_MAP_CAL_SLOT_LEN`、`REG_MAP_CH_CAL_LEN`、`REG_MAP_HOLDING_LEN`、
  `REG_MAP_CH_IN_LEN/_STRIDE`、`REG_MAP_SYS_BASE/LEN`、`REG_MAP_INPUT_LEN`、
  `REG_MAP_FRONTEND_BASE/CH_LEN/END`、`REG_MAP_DEFAULT_DEV_ADDR` 与 `REG_MAP_DEV_ADDR_MAX`。
- `REG_MAP_CH_CAL_BASE(ch)` 与 `REG_MAP_CH_FRONTEND_BASE(ch)` 是通道地址公式的唯一出处。

## 2. 寻址与异常口径

`reg_map_find(space,start,count)`（文件内 static）要求 `[start,start+count)` 完整落在
单个跨度内；空请求、跨独立块、空档、越界与未装配通道均返回 NULL。
`reg_map_check(...)` 返回异常码及命中跨度：

| 情形 | 码 | 归属 |
| --- | --- | --- |
| coil/discrete 空间 | EX 01 | `reg_map_check` |
| 越界/空档/跨 span/未装配通道 | EX 02 | `reg_map_check` |
| 锁定状态访问 130..257 或 27..42 | EX 02 | `modbus_ao.c` 协议边界 |
| 命中但写值语义非法 | EX 03 | `modbus_ao.c` 的 config/cal/addr 校验与写入规则 |
| 固化/读回失败 | EX 04 | `modbus_ao.c` 写事务 |

129 是单寄存器跨度，128/129 或 129/130 跨 span 请求均为 EX 02，不受锁定状态影响。
`reg_map_cal_touches(space,start,count)` 是纯范围判断，用于锁定边界；它不读取解锁状态。
`reg_map_cal_write_valid(start,count)` 判断完整 4 寄存器、总范围与槽对齐，供写事务返回 EX 03；
SKU 装配与跨 span 仍由寻址边界处理。范围末端用 uint32 计算，覆盖地址与数量相加的边界，
count=0 返回 false 并由寻址入口拒绝。

## 3. 编解码

- **字节序**：u16 经 `modbus_slave_get_u16/put_u16`，float32 为 2 寄存器高字在前。
- **通道配置 codec**：`reg_map_ch_encode/decode` 保持原 10 字布局，未知复合码解码为非法哨兵，
  语义归一化仍由 AoModbus 完成。
- **设备/解锁 codec**：`reg_map_dev_encode/decode` 是 u16 直通，也用于 129 的 0/1 状态。
- **工厂校准 codec**：`reg_map_cal_encode/decode` 处理单通道 16 寄存器，槽数由 `CH_CAL_SLOT_COUNT`（=`CH_TYPE_MAX`）派生。每槽占 8 B，
  k 在字节偏移 `8*s`、b 在 `8*s+4`，对应寄存器偏移 `4*s` 与 `4*s+2`。
  映射层逐位透传 NaN/Inf；限幅由 `ch_cal_validate()` 在协议/KV 边界执行。
- **原输入区**：`reg_map_input_encode(...)` 的 0..26 布局不变，仍按测量值/状态/冷端/故障字编码。
- **前端扩展区**：`reg_map_frontend_encode(frontend,start,count,buf)` 按绝对地址编码一个
  单通道 float32 或部分字，调用前必须经 `reg_map_check()` 命中 FRONTEND 跨度。
- 所有浮点寄存器对的高字都位于低地址。

## 4. 故障字与相邻纯模块

`reg_map_fault_word(cjc_valid,latched)` 只合成位域。b0 来自冷端有效性，b1..b3 的锁存/推导
归 `modbus_ao.c`；b2 的校准加载失败（缺键/不可读/损坏）来源由 `config.cal_ok_mask` 对应位为 0 推导，受 `db_ok` 与 SKU 约束。

已迁出：通道状态类型 → `app.h`；线位映射 → `channel_ao.c`；工厂系数恒等/限幅 →
`app/channel_cal.h/.c`（KV 值直接为 32 B `ch_cal_t`，无记录编解码）；解锁魔数、RAM 状态与写事务 → `modbus_ao.c`。

验证：`tests/test_reg_map.c` 覆盖跨度穷举、129/130 与 262 越界、SKU 过滤、校准写入对齐、
校准和前端编解码、原 0..26 布局及规范 NaN；`tests/test_channel_cal.c` 覆盖系数限幅、
32 B `ch_cal_t` 布局与事件尺寸。
