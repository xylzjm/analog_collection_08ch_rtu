# reg_map — Modbus 数据空间映射（纯函数无状态）

被动模块（非活动对象）：Modbus 四个数据空间的寻址判定与寄存器编解码
（`app/reg_map.h/.c`），由 `AoModbus` 的数据空间回调内联调用。无状态、无定时器、
不使用 QP 运行时。寄存器数据定义见 `docs/ao/modbus_ao.md`，面向用户的规则见
`docs/manual/modbus_registers.md`；本文只覆盖纯映射本身。

## 1. 数据空间与跨度表

`reg_space_t`、`reg_span_kind_t`（CH_CFG/DEV/UNLOCK/CH_CAL/INPUT/FRONTEND）与
`reg_span_t`（space/base/n/kind/channel）由静态 const 表 `spans[]` 描述：

| 跨度 | 空间 | 基址 | 长度 | channel |
| --- | --- | --- | --- | --- |
| `REG_SPAN_CH_CFG`（1 条） | holding | 0 | `BOARD_POSITION_COUNT*10`，即 0..79 | 0xFF |
| `REG_SPAN_DEV` | holding | 80 | 1 | 0xFF |
| `REG_SPAN_UNLOCK` | holding | 81 | 1 | 0xFF |
| `REG_SPAN_CH_CAL`（1 条） | holding | 82 | `BOARD_POSITION_COUNT*16`，即 82..209 | 0xFF |
| `REG_SPAN_INPUT` | input | 0 | 27，即 0..26 | 0xFF |
| `REG_SPAN_FRONTEND`（每板位 1 条） | input | 27+2n | 2 | n |

coil/discrete 空间没有任何跨度。通道配置与工厂校准各自只有一条覆盖全部板位的连续跨度，
不再每通道一条；只有前端按板位逐条展开，总行数为 `BOARD_POSITION_COUNT+5`，由
`Q_ASSERT_STATIC` 编译期守卫。跨度表只描述映射几何与写路径边界，读取可以跨跨度，
见第 2 节。

- **几何固定**：地址与长度只由 `BOARD_POSITION_COUNT` 决定，不随 SKU 的
  `BOARD_CHANNEL_COUNT` 变化，未装配板位的地址不会前移或压缩。几何常量包括
  `REG_MAP_CH_CFG_LEN`、`REG_MAP_DEV_BASE`、`REG_MAP_UNLOCK_BASE`、
  `REG_MAP_CAL_BASE`、`REG_MAP_CAL_SLOT_LEN`、`REG_MAP_CH_CAL_LEN`、`REG_MAP_HOLDING_LEN`、
  `REG_MAP_CH_IN_LEN/_STRIDE`、`REG_MAP_SYS_BASE/LEN`、`REG_MAP_INPUT_LEN`、
  `REG_MAP_FRONTEND_BASE/CH_LEN/END`、`REG_MAP_DEFAULT_DEV_ADDR` 与
  `REG_MAP_DEV_ADDR_MAX`；基址递推与总长关系由 `Q_ASSERT_STATIC` 与表内长度交叉校验。
- **SKU 装配过滤**：表内不为未装配通道删行，而由 `reg_map_find()` 在命中前过滤，见第 2 节。
- `REG_MAP_CH_CAL_BASE(ch)` 与 `REG_MAP_CH_FRONTEND_BASE(ch)` 是通道地址公式的唯一出处。

## 2. 寻址与异常口径

`reg_map_find(space,start,count)`（文件内 static）要求 `[start,start+count)` 完整落在
单个跨度内，并在命中前做 SKU 过滤；`count==0` 直接返回 NULL，范围末端用 uint32 计算
`end = start + count`，覆盖地址与数量相加的上溢。过滤规则：

- **前端**：`channel >= BOARD_CHANNEL_COUNT` 的 `REG_SPAN_FRONTEND` 行跳过。
- **单一配置/校准跨度**：`REG_SPAN_CH_CFG` 在 `end > BOARD_CHANNEL_COUNT*10` 时跳过，
  `REG_SPAN_CH_CAL` 在 `end > REG_MAP_CAL_BASE + BOARD_CHANNEL_COUNT*16` 时跳过。
  因此未装配通道的地址、以及跨入未装配区的请求都返回 EX 02；几何地址固定，不因 SKU 漂移。
- **原输入区**：`REG_SPAN_INPUT` 保留少通道区间过滤——当 `BOARD_CHANNEL_COUNT*3 < 24`
  且请求起始于 24 之前、末端越过 `BOARD_CHANNEL_COUNT*3` 时返回 NULL，即排除未装配通道
  区间 `[BOARD_CHANNEL_COUNT*3, 24)`；系统区 24..26 固定有效，从 24 起始的请求不受此过滤。
  输入空间的读路径已改由 `reg_map_input_read_check()` 覆盖（含前端未装配区间），本过滤只剩
  `reg_map_check()` 自身的语义。

满配 8 通道下 holding 0..209 与 input 0..42 各自连续铺满，没有未定义空档。
`reg_map_check(space,start,count,out)` 返回异常码及命中跨度：coil/discrete 空间完全没有
跨度，直接返回 EX 01（`MODBUS_SLAVE_EX_ILLEGAL_FUNCTION`）；其余空间经 `reg_map_find()`
命中返回 EX 00 并回填跨度，未命中（含 `count==0`）返回 EX 02。它要求请求完整落在单个
跨度内，是**写路径与跨度定位**的判据：

| 情形 | 码 | 归属 |
| --- | --- | --- |
| coil/discrete 空间（无跨度） | EX 01 | `reg_map_check` |
| `count==0`、越界、写路径跨独立跨度（80/81、81/82）、未装配通道或跨入未装配区 | EX 02 | `reg_map_check`（写路径） |
| 跨通道/跨跨度读（保持 0..209、输入 0..42 的任意合法连续区间） | 合法 | `reg_map_holding_read_check` / `reg_map_input_read_check` |
| 读越出 0..209 / 0..42、未装配通道前缀或跨入未装配区 | EX 02 | `reg_map_holding_read_check` / `reg_map_input_read_check` |
| 跨通道写 | EX 02 | `app/modbus_ao.c::holding_write()` 的 `range_in_one_channel()` |
| 未解锁时写入范围触及 82..209 | EX 02 | `app/modbus_ao.c::holding()` 的写分支 |
| 命中但写值语义非法 | EX 03 | 校验在 `app/config_validate.c`（config/addr）与 `channel_cal`（cal），写入规则与调用在 `holding_write()` |
| 固化/读回失败 | EX 04 | `param_store` 固化/回读失败，AoModbus 写事务映射为 EX 04 |

### 读路径的两个纯范围校验

读取完全放开跨跨度，且不受锁定状态影响，因此读写不再共用 `reg_map_check()`：

- `reg_map_holding_read_check(start,count)`：FC03 读专用的纯范围/SKU 前缀校验。要求
  `[start,start+count)` 完整落在 `0..REG_MAP_HOLDING_LEN`（0..209）内，**允许跨越**
  配置 0..79 / 设备 80 / 解锁 81 / 校准 82..209 的跨度边界；`count==0`、越出 0..209、
  未装配通道前缀或跨入未装配区返回 EX 02。例如一条 FC03 起始 0、数量 82 一次读到配置 +
  设备 + 解锁。
- `reg_map_input_read_check(start,count)`：FC04 读专用的纯范围/SKU 前缀校验。要求
  `[start,start+count)` 完整落在 `0..43` 内，允许跨越系统区 24..26 到前端区 27..42、
  以及各通道前端块；`count==0`、越出 0..42、未装配通道区间 `[3*n,24)` 或未装配前端区间
  `[27+2n,43)`（n 为 `BOARD_CHANNEL_COUNT`）及跨入这些区间的请求返回 EX 02。默认 8 通道下
  起始 0、数量 43 一条命令读完 0..42。

coil/discrete 空间没有读 helper，仍由 `reg_map_check()` 回 EX 01。

两个 helper 都不读取解锁状态，也不做区段切分；命中后由 `modbus_ao.c` 按地址分段拼装：
`holding()` 读依次覆盖配置 / 设备 80 / 解锁 81 / 校准四类寄存器，
`input()` 读在 `start < 27` 时先用 `reg_map_input_encode()` 编码 0..26 部分，剩余部分
（或 `start >= 27` 时的全部）再用 `reg_map_frontend_encode()` 按通道块编码。
`spans[]` 与 `reg_map_check()` 的映射本身保持不变。跨通道写的 EX 02 不由
`reg_map_check()` 保证：配置写与校准写在 `app/modbus_ao.c::holding_write()` 内由
`range_in_one_channel(rel,count,stride)` 检查起止是否落在同一通道块（配置 stride=10、
校准 stride=16），跨通道写返回 EX 02；读-改-写候选生成、整通道校验
（`config_validate()` 在 `app/config_validate.c`、`ch_cal_validate()` 在 `channel_cal`）
与 count 也由 `holding_write()` 调用完成。
81 是单寄存器跨度，写入跨 80/81 或 81/82 的请求为 EX 02，同一范围的读取合法。
`reg_map_cal_touches(space,start,count)` 是纯范围判断，只用于写分支的锁定边界；
它不读取解锁状态，`count==0` 时不触及。

## 3. 编解码

- **字节序**：u16 经 `modbus_slave_get_u16/put_u16`，float32 为 2 寄存器高字在前。
- **通道配置 codec**：`reg_map_ch_encode/decode` 保持原 10 字布局，未知复合码解码为非法哨兵，
  语义归一化由 `config_validate()` 完成：写路径由 AoModbus 调用，KV 加载路径由
  `param_store` 调用。
- **设备/解锁 codec**：`reg_map_dev_encode/decode` 是 u16 直通，也用于 81 的 0/1 状态。
- **工厂校准 codec**：`reg_map_cal_encode/decode` 处理单通道 16 寄存器，槽数由 `CH_CAL_SLOT_COUNT`（=`CH_TYPE_MAX`）派生。每槽占 8 B，
  k 在字节偏移 `8*s`、b 在 `8*s+4`，对应寄存器偏移 `4*s` 与 `4*s+2`。
  映射层逐位透传 NaN/Inf；限幅由 `ch_cal_validate()` 在协议/KV 边界执行。
- **原输入区**：`reg_map_input_encode(...)` 的 0..26 布局不变，仍按测量值/状态/冷端/故障字编码。
- **前端扩展区**：`reg_map_frontend_encode(frontend,start,count,buf)` 按绝对地址编码一个
  或多个相邻通道的 float32 或部分字（27..42 连续），调用前必须经
  `reg_map_input_read_check()` 校验；`input()` 在 start<27 时先编码 0..26，再用它编码剩余
  前端区间；start>=27 时一次调用覆盖全部请求（可跨通道块）。
- 所有浮点寄存器对的高字都位于低地址。

## 4. 故障字与相邻纯模块

`reg_map_fault_word(cjc_valid,latched)` 只合成位域。b0 来自冷端有效性，b1..b3 的锁存/推导
归 `modbus_ao.c`；b2 的校准加载失败（缺键/不可读/损坏）来源由 `config.cal_ok_mask` 对应位为 0 推导，受 `db_ok` 与 SKU 约束。

已迁出：通道状态类型 → `app.h`；线位映射 → `channel_ao.c`；工厂系数恒等/限幅 →
`app/channel_cal.h/.c`（KV 值直接为 32 B `ch_cal_t`，无记录编解码）；配置与地址的边界校验 →
`app/config_validate.h/.c`；KV schema/默认表与读写回读 → `app/param_store.h/.c`；
解锁魔数、RAM 状态与写事务 → `modbus_ao.c`。

验证：`tests/test_reg_map.c` 覆盖跨度穷举、写路径 81/82 边界与 210 越界、SKU 过滤与装配边界、
`reg_map_holding_read_check()`/`reg_map_input_read_check()` 的跨跨度读与越界/未装配拒绝、
锁定范围判断、校准和前端编解码、原 0..26 布局及规范 NaN；`tests/test_channel_cal.c` 覆盖
系数限幅、32 B `ch_cal_t` 布局与事件尺寸；`tests/test_config_validate.c` 覆盖
`config_validate()`/`config_addr_valid()` 的校验、归一化与失败不改入参。上板 `app_test/modbus_ao_test` 的 `caltest`
覆盖锁定下读校准区与前端成功、跨 79..81 / 80..83 等跨跨度读成功、锁定下写校准 EX 02。
