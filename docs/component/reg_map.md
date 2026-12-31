# reg_map — Modbus 数据空间映射（操作级纯模块）

被动模块（非活动对象）：Modbus 数据空间的读取编码、写入定位与候选合并
（`app/reg_map.h/.c`），
由 `AoModbus` 的读回调与写事务调用。无状态、无定时器、不使用 QP 运行时。
寄存器数据定义见 `docs/ao/modbus_ao.md`，面向用户的规则见
`docs/manual/modbus_registers.md`；本文只覆盖纯映射本身。

公开接口只有常量与三类操作：几何常量 `REG_MAP_*`（含 `REG_MAP_CH_CAL_BASE(ch)` 与
`REG_MAP_CH_FRONTEND_BASE(ch)`）、故障位 `REG_MAP_FAULT_*` 与 `reg_map_fault_word()`、
读取 `reg_map_holding_read()`/`reg_map_input_read()`、写定位
`reg_map_holding_write_locate()`、候选合并 `reg_map_ch_merge()`/`reg_map_cal_merge()`。
跨度表、寻址命中与各块编解码全部是 `reg_map.c` 内部实现，不进头文件。

## 1. 数据空间与跨度表

数据空间（coil/discrete/holding/input）、跨度种类（CH_CFG/DEV/UNLOCK/CH_CAL/INPUT/
FRONTEND）与跨度条目（空间/基址/长度/种类/通道）由 `reg_map.c` 内部的静态 const 表
`spans[]` 描述，类型与表都不再公开：

| 跨度 | 空间 | 基址 | 长度 | channel |
| --- | --- | --- | --- | --- |
| 通道配置（1 条） | holding | 0 | `BOARD_POSITION_COUNT*10`，即 0..79 | 0xFF |
| 设备 | holding | 80 | 1 | 0xFF |
| 解锁 | holding | 81 | 1 | 0xFF |
| 通道校准（1 条） | holding | 82 | `BOARD_POSITION_COUNT*16`，即 82..209 | 0xFF |
| 输入 | input | 0 | 27，即 0..26 | 0xFF |
| 前端（每板位 1 条） | input | 27+2n | 2 | n |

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

## 2. 接口与异常口径

### 内部寻址 `reg_map_find()`（文件内 static）

`reg_map_find(space,start,count)` 要求 `[start,start+count)` 完整落在单个跨度内，
并在命中前做 SKU 过滤；`count==0` 直接返回 NULL，范围末端用 uint32 计算
`end = start + count`，覆盖地址与数量相加的上溢。过滤规则：

- **前端**：`channel >= BOARD_CHANNEL_COUNT` 的前端行跳过。
- **单一配置/校准跨度**：配置跨度在 `end > BOARD_CHANNEL_COUNT*10` 时跳过，
  校准跨度在 `end > REG_MAP_CAL_BASE + BOARD_CHANNEL_COUNT*16` 时跳过。
  因此未装配通道的地址、以及跨入未装配区的请求都返回 EX 02；几何地址固定，不因 SKU 漂移。
- **原输入区**：保留少通道区间过滤——当 `BOARD_CHANNEL_COUNT*3 < 24`
  且请求起始于 24 之前、末端越过 `BOARD_CHANNEL_COUNT*3` 时返回 NULL，即排除未装配通道
  区间 `[BOARD_CHANNEL_COUNT*3, 24)`；系统区 24..26 固定有效，从 24 起始的请求不受此过滤。

满配 8 通道下 holding 0..209 与 input 0..42 各自连续铺满，没有未定义空档。

### 读取：校验与编码一体

- `reg_map_holding_read(view,start,count,buf)`：FC03 读专用。`view` 是 AoModbus 构造的
  只读镜像快照 `reg_map_holding_view_t`（`cfg`/`cal` 各 `BOARD_CHANNEL_COUNT` 项、
  `dev_addr`、`cal_unlocked`）。要求
  `[start,start+count)` 完整落在 `0..REG_MAP_HOLDING_LEN`（0..209）内，**允许跨越**
  配置 0..79 / 设备 80 / 解锁 81 / 校准 82..209 的跨度边界；命中后按地址分段把快照编码进
  `buf` 并返回 `MODBUS_SLAVE_EX_NONE`。`count==0`、越出 0..209、未装配通道前缀或跨入
  未装配区返回 EX 02。例如一条 FC03 起始 0、数量 82 一次读到配置 + 设备 + 解锁。
- `reg_map_input_read(view,start,count,buf)`：FC04 读专用。`view` 是
  `reg_map_input_view_t`（`value`/`frontend`/`status` 各 `BOARD_CHANNEL_COUNT` 项、
  `cjc_temp`、`fault_word`）。要求完整落在 0..43 内，允许跨越系统区
  24..26 到前端区 27..42、以及各通道前端块；`count==0`、越出 0..42、未装配通道区间
  `[3*n,24)` 或未装配前端区间 `[27+2n,43)`（n 为 `BOARD_CHANNEL_COUNT`）及跨入这些区间的
  请求返回 EX 02。默认 8 通道下起始 0、数量 43 一条命令读完 0..42。

范围判定、SKU 过滤与编码在同一次调用内完成，没有独立的读校验接口；两个读接口都不接收
解锁状态，因此未解锁也可读校准维护镜像与前端 M。分段拼装也归本模块：holding 读依次覆盖
配置 / 设备 80 / 解锁 81 / 校准四类寄存器，input 读在 `start < 27` 时先编码 0..26 的原
输入区、剩余部分（或 `start >= 27` 时的全部）按通道块编码前端区。coil/discrete 空间没有
读接口，由 `app/modbus_ao.c` 的 `coils()`/`discrete()` 直接返回
EX 01（`MODBUS_SLAVE_EX_ILLEGAL_FUNCTION`）。

### 写定位 `reg_map_holding_write_locate()`

`reg_map_holding_write_locate(start,count,cal_unlocked,&out)`：FC06/FC16 写专用，
把锁定守卫、单跨度判定、单通道块内判定与 SKU 过滤合并为一次定位。返回
`modbus_slave_exception_t`：命中返回 EX 00，并把结果写入 `reg_map_write_t`
（`kind`/`channel`/`offset`）；不合法返回 EX 02，且不修改 `out`。

| `kind` | 范围 | `channel` / `offset` |
| --- | --- | --- |
| `REG_MAP_WRITE_DEV` | 保持寄存器 80（单字地址基址写，写值为帧内单个 u16） | 0xFF / 0 |
| `REG_MAP_WRITE_UNLOCK` | 保持寄存器 81（解锁控制写，单寄存器跨度） | 0xFF / 0 |
| `REG_MAP_WRITE_CH_CFG` | 单通道配置 10 寄存器块内连续子区间 | 通道号 0..7 / 块内偏移 0..9 |
| `REG_MAP_WRITE_CH_CAL` | 单通道校准 16 寄存器块内连续子区间 | 通道号 0..7 / 块内偏移 0..15 |

EX 02 的全部来源：`count==0`、越界、跨独立跨度（80/81、81/82）、跨通道、未装配通道或
跨入未装配区，以及锁定下触及 82..209 的写入。

- **锁定守卫**在定位内完成，且先于范围检查：`cal_unlocked==0` 时非空请求触及 82..209
  直接 EX 02。读接口不经此处，因此读取始终放行。
- **单通道块内**：配置 stride=10、校准 stride=16，起止不同块即 EX 02；`modbus_ao.c`
  不再做地址几何算术。
- 81 是单寄存器跨度，写入跨 80/81 或 81/82 的请求为 EX 02，同一范围的读取合法。

### 候选合并 `reg_map_ch_merge()` / `reg_map_cal_merge()`

配置块与校准块共用同一算法：把当前块编码成寄存器 → 用写入的连续子区间 `bytes` 覆盖 →
再解码出整块候选 `out`（`current` 与 `out` 允许指向同一对象）；未写入的寄存器保持现值
（允许跨槽、半字或非对齐的连续子区间）。`offset`/`count` 的合法性由
`reg_map_holding_write_locate()` 保证，helper 不重复校验，也只做布局合并、不做语义校验。
定位成功后由 `app/modbus_ao.c::holding_write()` 分派的 `write_cfg()`/`write_cal()` 调用，
候选随即交给 `config_validate()` /
`ch_cal_validate()` 整块校验（非法回 EX 03），校验通过才 `param_store_save_*` 固化。
设备/解锁是单寄存器直通写，不走合并。

### 异常码归属

| 情形 | 码 | 归属 |
| --- | --- | --- |
| coil/discrete 空间（无跨度） | EX 01 | `app/modbus_ao.c::coils()`/`discrete()` 直接返回 |
| `count==0`、越界、写路径跨独立跨度（80/81、81/82）、未解锁触及 82..209、跨通道、未装配通道或跨入未装配区 | EX 02 | `reg_map_holding_write_locate()`（写路径） |
| 跨通道/跨跨度读（保持 0..209、输入 0..42 的任意合法连续区间） | 合法并编码 | `reg_map_holding_read()` / `reg_map_input_read()` |
| 读越出 0..209 / 0..42、未装配通道前缀或跨入未装配区 | EX 02 | `reg_map_holding_read()` / `reg_map_input_read()` |
| 命中但写值语义非法 | EX 03 | 校验在 `app/config_validate.c`（config/addr）与 `channel_cal`（cal），写入规则与调用在 `holding_write()` |
| 固化/读回失败 | EX 04 | `param_store` 固化/回读失败，AoModbus 写事务映射为 EX 04 |

## 3. 编解码布局（`reg_map.c` 内部 static）

各块编解码 helper 只被读接口与合并 helper 调用，不再公开；这里保留布局规格：

- **字节序**：u16 经 `modbus_slave_get_u16/put_u16`，float32 为 2 寄存器高字在前。
- **通道配置块**：保持原 10 字布局，未知复合码解码为非法哨兵，语义归一化由
  `config_validate()` 完成：写路径由 AoModbus 调用，KV 加载路径由 `param_store` 调用。
- **设备/解锁**：u16 直通，也用于 81 的 0/1 状态。
- **工厂校准块**：单通道 16 寄存器，槽数由 `CH_CAL_SLOT_COUNT`（=`CH_TYPE_MAX`）派生。
  每槽占 8 B，k 在字节偏移 `8*s`、b 在 `8*s+4`，对应寄存器偏移 `4*s` 与 `4*s+2`。
  映射层逐位透传 NaN/Inf；限幅由 `ch_cal_validate()` 在协议/KV 边界执行。
- **原输入区**：0..26 布局不变，仍按测量值/状态/冷端/故障字编码。
- **前端扩展区**：27..42 按绝对地址编码一个或多个相邻通道的 float32 或部分字
  （可跨通道块）。
- 所有浮点寄存器对的高字都位于低地址。

## 4. 故障字与相邻纯模块

`reg_map_fault_word(cjc_valid,latched)` 只合成位域。b0 来自冷端有效性，b1..b3 的锁存/推导
归 `modbus_ao.c`；b2 的校准加载失败（缺键/不可读/损坏）来源由 `config.cal_ok_mask` 对应位为 0 推导，受 `db_ok` 与 SKU 约束。

已迁出：通道状态类型 → `app.h`；线位映射 → `channel_ao.c`；工厂系数恒等/限幅 →
`app/channel_cal.h/.c`（KV 值直接为 32 B `ch_cal_t`，无记录编解码）；配置与地址的边界校验 →
`app/config_validate.h/.c`；KV schema/默认表与读写回读 → `app/param_store.h/.c`；
解锁魔数、RAM 状态与写事务 → `modbus_ao.c`。

验证：`tests/test_reg_map.c` 覆盖跨度穷举、写定位的 81/82 边界与 210 越界、SKU 过滤与
装配边界、跨跨度读与越界/未装配拒绝、锁定范围判断、候选合并与各块布局及规范 NaN；
`tests/test_channel_cal.c` 覆盖系数限幅、32 B `ch_cal_t` 布局与事件尺寸；
`tests/test_config_validate.c` 覆盖 `config_validate()`/`config_addr_valid()` 的校验、
归一化与失败不改入参。上板 `app_test/modbus_ao_test` 的 `caltest` 覆盖锁定下读校准区与
前端成功、跨 79..81 / 80..83 等跨跨度读成功、锁定下写校准 EX 02。
