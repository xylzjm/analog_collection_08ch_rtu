# AoModbus — Modbus 从站活动对象

协议终结者：拥有 `modbus_slave` 实例（USART1/TMR14 经板级端口）、数据空间类型化镜像与
保持寄存器写事务（校验 → 固化 → 镜像/发布）；参数持久化委托 `app/param_store.*`（FlashDB
`fdb_kvdb` 归它所有），配置、地址与校准规则委托 `app/channel_rules.*`，`reg_map` 是它调用的
操作级纯模块（读取编码、写定位与候选合并）。一个 AO 一个文件（`app/modbus_ao.h/.c`）。
总体设计见 `docs/qp-application-design.md`。

## 1. 基线与范围

| 项目 | 内容 |
| --- | --- |
| 需求 | 配置写、遥测读、地址合成、故障位域与默认锁定的出厂两点校准；详见 §2–§6 |
| 协议 | Modbus RTU 9600 8N1；FC03/06/16、FC04、FC17 |
| 数值编码 | float32（IEEE-754），2 寄存器，大端字序（高字在低地址）；u16 单寄存器 |
| 独占资源 | 从站核心、板级端口、RX/TX 缓冲；参数分区经 `param_store` 访问 |
| 镜像 | `config`/`telemetry`/`store`；基址在 `config.addr/addr_ok` |
| 构造输入 | `dip_code`：上电采样并注入的拨码码，独立于镜像与 KV |
| 只读输入 | 构造时接收 `dip_code`；AO 不包含 board/dip_switch 头，不访问 GPIO |
| 假设 | 基址 1..240（KV `dev/addr`，默认 1）+ 3 位拨码码 0..7 |

镜像包含 `config.cfg[]/cal[]/cfg_ok_mask/cal_ok_mask/applied_mask`、`config.addr/addr_ok`、
`telemetry.value[]/frontend[]/status[]/cjc_temp/cjc_valid` 与
`store.db_ok/commit_failed`；`cfg_ok_mask/cal_ok_mask` 的 bit ch=1 表示已固化且可用，
`active_cal[]` 是本次启动已下发/生效的工厂系数快照。
镜像本身就是变化检查快照，`active_cal[]` 则只由启动加载初始化、由 CONFIG_SET 发布读取。
`cal_unlocked/unlock_step` 只存在于 AO RAM，不属于配置镜像或 KV，复位自动回到锁定。
FC01/02/05/15 无数据空间，`coils()`/`discrete()` 回调直接返回 EX 01；冷端+设备故障由
输入寄存器 26 上报。

## 2. 职责与不变量

1. **原有配置写入语义**：通道配置与地址整帧校验（`channel_cfg_validate`/`channel_cfg_addr_valid`），
   合法后同步固化并回读（`param_store_save_cfg/save_addr`），成功才更新镜像。
   配置成功发布 `CONFIG_SET_SIG`，地址成功不发布。固化失败回 EX 04、置 b1、镜像不动；
   cfg/addr 仅实际固化成功才清 b1，有效镜像同值 EX 00 免写不清 b1；`cfg_ok_mask` 对应位或 `addr_ok=0` 时即使同值也必须重新固化。
2. **校准维护语义**：校准默认锁定，解锁只存在于 RAM。**锁定只限制校准区 82..209 的写入，
   读取始终放行**：未解锁时 FC03 读 82..209、FC04 读 27..42 都成功并返回当前镜像值。
   未解锁时任何写入范围触及 82..209 的整帧返回 EX 02。解锁后校准写入才进入事务；
   写入先经 `reg_map_holding_write_locate()` 定位到单通道 16 寄存器块内的连续子区间
   （锁定守卫、单跨度判定与 SKU 过滤都在定位内），再由 `reg_map_cal_merge()` 在当前
   `config.cal[ch]` 上读-改-写生成整通道四槽候选，交给 `channel_cal_validate()` 校验；
   保存并回读成功后更新维护镜像，未写入的寄存器保持现值（允许跨槽、半字或非对齐的
   连续子区间）。跨通道写由写定位直接返回 EX 02。校准写不更新 `active_cal[]`，
   不发布 `CONFIG_SET_SIG`、不重配通道。普通改配和同值
   重试也携带旧 `active_cal[]`，需复位或重新上电后启动加载才把新已固化值同时写入
   `config.cal[]` 与 `active_cal[]`。
3. **地址合成**：最终线上地址 = 寄存器 80 的基址 + 组合根上电采样一次的拨码码。
   基址非法时回默认 1，采样失败按码 0；不写存储、不置 b2/b3。运行中拨动拨码不改变地址，
   复位或重新上电重新采样。`callbacks.address` 保证线上地址 1..247。
4. **镜像不变量**：保持寄存器镜像 = 最近一次成功固化的配置、地址与校准系数。
   输入镜像 = 各事件最近状态；`value/frontend` 均由事件生产者按状态契约提供，本 AO 原样复制。
   构造时 `value/frontend` 为规范 NaN、`status=1`；`MEASURE_SIG` 更新三者，CJC 更新冷端。
5. **同步可读**：寄存器回调在 `modbus_slave_advance()`（本 AO RTC）内同步执行，
   事件之外无共享数据旁路。帧事件用静态事件，核心捕获期间至多一条在途。
6. **单步构造**：`modbus_ao_ctor(me, slave, slave_cfg, dip_code)` 接收板级从站实例、
   平台半配置与上电采样拨码码，补齐回调/身份、构建核心并经 `param_store_open()`
   打开参数数据库。
   启动仍在 Serving entry 的 `modbus_slave_start()`。

模块边界：AoModbus 仍拥有镜像、写事务（校验 → 固化 → 更新镜像/发布的顺序不变）、事件、
从站、地址合成与故障字；`reg_map` 提供读取编码（`reg_map_holding_read()`/
`reg_map_input_read()`）、写定位（`reg_map_holding_write_locate()`）与候选合并
（`reg_map_ch_merge()`/`reg_map_cal_merge()`），不含 AO 状态；`channel_rules`
（`channel_cfg_validate`/`channel_cfg_addr_valid`/`channel_cal_validate`）是纯校验（写路径由 AO 在事务内调用，KV 加载路径由 `param_store`
在键边界调用），`param_store` 负责 KV 读写、同值免写与写后回读验证（不更新镜像），
三者都不持有 AO 状态、不回调活动对象：唯一的调用方向是 AoModbus 调它们，
`param_store` 加载时再调用 `channel_rules`。

## 3. 事件契约（本 AO 相关行）

| 信号 | 参数 | 来源 | 处理 |
| --- | --- | --- | --- |
| `FRAME_SIG` | 无 | T3.5 ISR | `modbus_slave_advance()` |
| `TX_DONE_SIG`/`TX_TIMEOUT_SIG` | 无 | TX ISR | 诊断计数，核心自行恢复 |
| `MEASURE_SIG` | `{ch,value,frontend,status}` | AoChannel | `telemetry.value/frontend/status[ch]` 覆盖写；非 0 时两个 float 均为规范 NaN |
| `CJC_SIG` | `{temp_c,valid}` | AoColdJunction | 冷端镜像 + b0 判定，兼诊断节拍 |
| `CFG_APPLIED_SIG` | `{ch,applied}` | AoChannel | `config.applied_mask` 对应位置位/清位 |
| `CONFIG_SET_SIG` | `{ch,cfg,cal}` | 本 AO（启动 / 原配置写成功） | 每通道一条，cfg 为新配置，cal 固定取本次启动 `active_cal[]`；校准写本身不发布 |

`MEASURE_SIG.frontend` 是未校准前端物理量 M；工程值由 `analog_input_convert()` 完成
工厂校正与传感器/量程换算，AoChannel 再施加用户 gain/offset。前端值 M 在工厂 k/b 校正之前取得。

## 4. 寄存器映射（0 基线地址）

纯映射的几何布局、读取编码、写定位与编解码布局见 `docs/component/reg_map.md`；
面向用户的地址、码表、
异常与操作说明见 `docs/manual/modbus_registers.md`。两处契约必须同步。

### 保持寄存器（FC03 读 / FC06、FC16 写）

总地址 0..209。CHn（n=1..8）配置基址 = `10*(n-1)`，每块 10 寄存器，0..79 连续无空档：

| 偏移 | 名称 | 编码 | 写校验 |
| --- | --- | --- | --- |
| +0 | 输入类型（合成码） | u16：0..7=TC B/E/J/K/N/R/S/T，8=PT100，9=4-20 mA，10=0-10 V | 0..10 |
| +1 | 采样速率 | u16 枚举码 `rate_code_t` | 0..12 |
| +2..+3 | 线性下限工程值 | float32 | 有限浮点；非线性型归一 0.0 |
| +4..+5 | 线性上限工程值 | float32 | 同上 |
| +6..+7 | 用户偏移 | float32 | 有限浮点（出厂 0.0） |
| +8..+9 | 用户增益 | float32 | 有限浮点（出厂 1.0） |

0..79 可跨通道连续读（例如一条 FC03 起始 0、数量 80 读完整个配置区）；写入必须完整落在
单个通道 10 寄存器块内，跨通道写或写入跨入寄存器 80、81 等另一跨度回 EX 02；
未装配通道的配置地址及跨装配边界的读写请求回 EX 02。

设备区与校准维护区：

| 地址 | 名称 | 语义 |
| --- | --- | --- |
| 80 | 从站地址基址 | u16，1..240；KV 与本寄存器只保存基址，线上地址另加 `dip_code` |
| 81 | 出厂校准解锁控制/状态 | 单寄存器；读 0=锁定、1=解锁；写只接受单寄存器写进入序列判定 |
| 82..209 | 每通道 16 寄存器工厂系数表 | CHn 基址 `82+16*(n-1)`，4 槽 × (k float32 + b float32) |

校准槽 0/1/2/3 = TC / PT100 / 4-20 mA / 0-10 V，槽 s 的 k 在通道基址 `+4*s`、
b 在 `+4*s+2`，均为高字在前。81 不进入 KV/镜像，82..209 的系数进入 `config.cal[]`。
FC03 可读 0..209 内任意合法连续区间，锁定与解锁状态完全相同：允许跨配置/设备/解锁/校准
边界与通道块（例如起始 79、数量 5 或起始 0、数量 82），单帧 ≤125，128 个校准寄存器分两帧
读取，越出 0..209 回 EX 02。**未解锁时任何写入范围触及 82..209 整帧回 EX 02（读取不报错）**；
解锁后写入限单通道 16 寄存器块内的连续子区间（FC06/FC16，1..16 个寄存器、任意起点），
跨通道写回 EX 02，候选四槽系数非法回 EX 03。

### 输入寄存器（FC04 读）

原有 0..26 紧凑布局不变：CHn 基址 `n*3`（此处 n 为 0 基）为 3 寄存器，24..25 为冷端温度，
26 为设备故障字。新增 27..42 为未校准前端 M：CHn（n=1..8）基址 `27+2*(n-1)`，
每通道 1 个 float32，高字在前。默认 8 通道下 0..42 连续无空档，任意合法连续区间都能用一条
FC04 读取：允许跨 26/27 的系统区到前端区边界，也允许跨各通道前端块（例如起始 0、
数量 43 一次读完 0..42）。锁定状态不限制输入读取，27..42 始终可读。未装配 SKU 的通道区间
`[3*n,24)`、前端区间 `[27+2n,43)`（n 为已装配通道数）及跨入这些区间的读取回 EX 02。
镜像在锁定与解锁状态都持续更新。

工程值经板级工厂校正与传感器/量程换算，再由 AoChannel 施加用户 gain/offset；
前端 M 只经过既有码值滤波，位于工厂 k/b 之前。
通道状态非 0 时两个 float 均为规范 NaN `0x7FC00000`。FC03/FC04 的单帧 125 上限由协议核心执行；
保持寄存器整表 0..209 与输入整表 0..42 都按该上限分帧。

### 读路径

```text
FC03 → holding(): 构造 reg_map_holding_view_t（配置 / 地址 / 校准 / 解锁的镜像快照）
        → reg_map_holding_read(view,start,count,buf) 校验 + 分段编码一体
        → 可跨 0..79 / 80 / 81 / 82..209 任一边界，锁定状态不参与判定，单帧 ≤125
FC04 → input(): 构造 reg_map_input_view_t（测量值 / 状态 / 冷端 / 故障字 / 前端 M 快照）
        → reg_map_input_read(view,start,count,buf) 校验 + 分段编码一体
        → 可跨 26/27 与各前端块，锁定状态不参与判定
coils() / discrete(): 无数据空间，直接返回 MODBUS_SLAVE_EX_ILLEGAL_FUNCTION（EX 01）
```

读取不写镜像、不改解锁状态、不触发 KV/Flash；越界、`count==0`、未装配通道前缀、未装配
前端区间或跨入这些区间的请求回 EX 02。范围判定、SKU 过滤与分段编码都在 `reg_map` 内的
同一次调用完成，`modbus_ao.c` 不再做地址几何算术或块编解码。

## 5. 解锁、故障字与存储边界

### 解锁

`modbus_ao.c` 内定义两个带 `@brief` 的固定魔数常量，当前产线约定先写第一值 `0x4341`，
再写第二值 `0x4C31`。它们不写入用户说明书正文，也不进入 KV。

- 第一魔数记录 `unlock_step=1`，读 81 仍为 0；
- 第二魔数仅在步骤 1 时置 `cal_unlocked=1`；
- 其他单寄存器写值把步骤清 0，返回 EX 00、不置 b1；
- 已解锁后任何 81 写值都保持解锁，读 81 始终返回 0/1；
- 81 为独立单寄存器跨度，写入跨 80/81 或 81/82 回 EX 02，锁定与解锁相同；同一范围的读取合法；
- 复位/重新上电通过重新构造 AO 回锁定，无自动超时，无显式重新锁定命令。

**锁定只限制校准区 82..209 的写入，不限制读**：未解锁时任何写入范围触及 82..209 的整帧
EX 02，而读取 82..209 与输入 27..42 始终放行并返回当前镜像值。锁定守卫并入
`reg_map_holding_write_locate(start,count,cal_unlocked,&out)`：定位时发现未解锁且范围触及
82..209 即整帧 EX 02；读接口不接收解锁状态，因此始终放行。

### 设备故障位域（输入寄存器 26）

| 位 | 含义 | 置位/清除语义 |
| --- | --- | --- |
| b0 | 冷端故障 | 实时 `!telemetry.cjc_valid` |
| b1 | 参数写入失败 | 显式锁存；失败置位。cfg/addr 实际固化成功才清，同值免写不清；校准成功写（含同值）清 |
| b2 | 参数加载失败 | 含校准缺键/不可读/损坏；cal_ok_mask 对应位为 0 是校准来源，受 `db_ok` 与 SKU 约束 |
| b3 | FlashDB 初始化失败 | `!store.db_ok`，复位前不清除 |
| b4..b15 | 保留 | 恒 0 |

```text
load_failed = (!config.addr_ok)
           || (任一已装配通道 (config.cfg_ok_mask & (1<<ch)) == 0)
           || (任一已装配通道 (config.cal_ok_mask & (1<<ch)) == 0)
latched = (store.commit_failed ? PARAM_WRITE)
        | (store.db_ok && load_failed ? PARAM_LOAD)
        | (!store.db_ok ? FDB_INIT)
```

空盘首次启动由 `param_store` 的默认表（`param_defaults`）预写 `cal/ch0..7` 为四槽 identity。
校准缺键、不可读（含 CRC 坏键）及
可读损坏均回退 identity 并清 `cal_ok_mask` 对应位（b2），不阻止已有配置发布；
成功重写该通道校准后置位。数据库不可用时只报 b3，后续所有提交仍安全回 EX 04。

**FlashDB CRC 边界的已知限制**：当前中间件的 `find_kv_cb()` 会跳过 CRC 失败的键，
因此 `param_store` 的读键路径（内部 `param_read()`）对 CRC 坏键得到的 `saved.len=0` 与真正缺键相同。二者同走不可查找路径，
均回退 identity 并清 `cal_ok_mask` 对应位（b2），不再静默；可读内容的长度、非有限值或限幅损坏也清位。
若产品要求区分 CRC 坏键与真正缺键，需要另行批准存储读取策略，
本实现未修改 `../middleware`。

地址升级迁移与 `dev/addr` 旧值 241..247 的加载失败语义保持不变。

## 6. 写事务、持久化与状态机

```text
AoModbus (top, 初始 → Serving)
└── Serving（modbus_slave_start 后的常驻服务态，全部内部转换）
```

初始转换在 `QF_run()` 前订阅 `MEASURE_SIG/CJC_SIG/CFG_APPLIED_SIG`，调用 `load_all()`：
`load_all()` 留在 `modbus_ao.c`，内部经 `param_store_load_cfg/load_cal/load_addr` 读入，
键存在性、长度与值的校验在 `param_store` 内完成，AO 只按返回值维护
`cfg_ok_mask/cal_ok_mask/addr_ok`、地址回退默认 1 与 `active_cal[]`。
每个已装配通道加载 cfg/cal 后，`active_cal[ch]=config.cal[ch]`；为 `cfg_ok_mask` 对应位为 1 的通道发布
`CONFIG_SET_SIG{ch,cfg,cal}` 时 cal 取自 active_cal，再进 Serving。
Serving 处理 FRAME/TX 事件与三类镜像/记账事件，校准写事务不形成新状态。

### 写路径分派

写路径统一收在 `holding_write()`：先调 `reg_map_holding_write_locate()` 定位（含锁定守卫、
单跨度、单通道块内与 SKU 过滤），再按定位结果分派四个文件内静态处理函数
`write_dev()`/`write_unlock()`/`write_cfg()`/`write_cal()`，各自完成全量校验、
`param_store_save_*`、镜像更新与发布；`holding()` 只构造视图调读接口，`input()`/`holding()`
都不含地址几何算术与块编解码细节。

### 原有配置/地址写

```text
reg_map_holding_write_locate() → REG_MAP_WRITE_CH_CFG（通道块内子区间）
                               或 REG_MAP_WRITE_DEV（单字）
→ 全量校验（channel_cfg_validate / channel_cfg_addr_valid）
→ param_store_save_cfg/save_addr（收 current/current_ok 镜像快照）：
  同值免写比较、写入 + 无条件读回 + 长度/memcmp 都在 param_store 内完成
→ OK：更新镜像、清 b1；配置另清 applied 位并发布 CONFIG_SET_SIG（cal=active_cal），地址不发布
→ NO_CHANGE：有效镜像同值且标志有效，免写 EX 00，不实际固化、不清 b1
→ ERR：镜像不动、不发布、置 b1、EX 04
```

`EX 00 = 已固化`，配置是否被硬件接受由 `CFG_APPLIED_SIG` 记账；同值重写可在 applied=0 时重试。
全量校验即 `channel_cfg_validate()`（校验+归一化是同一次操作，失败不改入参）与基址的
`channel_cfg_addr_valid()`（1..240，模块内带 `REG_MAP_DEV_ADDR_MAX` 上限与拨码偏移断言）；
写事务与 KV 读入共用这同一处边界校验。
地址成功后的本帧仍按旧地址应答。

### 校准写事务

```text
reg_map_holding_write_locate(..., cal_unlocked, ...)：锁定守卫 + 单跨度 + 单通道块内
+ SKU 过滤（仅写，读不经此处）→ REG_MAP_WRITE_CH_CAL；锁定、跨通道/跨跨度先回 EX 02
→ reg_map_cal_merge() 按写入子区间在 config.cal[ch] 现值上读-改-写生成整通道候选
  （未写入的寄存器保持现值）
→ channel_cal_validate() 校验整通道四槽候选（全部有限且在 k/b 限幅内），非法回 EX 03，不改镜像/Flash
→ param_store_save_cal（收 current/current_ok 镜像快照）：有效镜像同值且 cal_ok_mask
  对应位为 1 时同值免写，否则以 32 B ch_cal_t 提交并回读验证
  （cal_ok_mask 位为 0 时即使 identity 候选也强制提交）
→ OK：更新 config.cal[ch]、置 cal_ok_mask 对应位并清 b1，返回 EX 00；
  NO_CHANGE：免写、同样清 b1 并返回 EX 00（cal_ok_mask 对应位此时已为 1）
→ ERR：镜像不动、置 b1、返回 EX 04
→ 全程不更新 active_cal、不发布 CONFIG_SET_SIG、不重配通道
```

cal 写入不是运行期换型或换系数事件，普通改配和同值重试也使用旧 active_cal，复位前通道继续
使用原系数。校准成功写（含同值）清 b1，cfg/addr 同值免写 EX 00 则不清 b1。

### 持久化

存储本身归 `app/param_store.c`：KV schema、默认表与写后回读验证都在那个模块，本 AO 只
按通道/地址调用 `param_store_save_*`/`param_store_load_*` 并据返回值更新镜像与标志。

| 键 | 值 | 说明 |
| --- | --- | --- |
| `cfg/ch0`..`cfg/ch7` | 原 `ch_config_t` 本体 20 B | 布局不变 |
| `cal/ch0`..`cal/ch7` | `ch_cal_t` 32 B | 四槽 k/b；加入 `param_store` 的 `param_defaults` 并预写 identity 默认 |
| `dev/addr` | u16 2 B | 原布局不变 |

校准 KV 值直接为 32 B `ch_cal_t`：`float k[4]`、`float b[4]`，无头字段或版本字段。
`param_store` 的 `param_defaults` 行序为 `cfg/ch0..7`、`dev/addr`、`cal/ch0..7`，共 17 行；
cal 行均指向 `default_ch_cal` identity 系数。提交路径的验证缓冲为 `sizeof(ch_cal_t)`；
配置和地址提交仍分别验证
实际长度 20 B、2 B。键名由 `BOARD_POSITIONS` 展开，少通道 SKU 不加载/不使用未装配键。

### 容量与故障

队列深度不变：AoModbus 16、AoChannel 13、AoColdJunction 4；没有新增校准事件或信号。
`config_set_evt_t=64 B`、`measure_evt_t=24 B`，池块由 `QF_MPOOL_EL()` 自动取齐；
池 A 为 16×24 B，池 B 为 16×64 B，数量不变。镜像新增每通道 32 B cal 与 4 B frontend，
另加本次启动 active_cal 32 B/通道；RAM 增量以编译器输出为准。
同步校准写入 RTC 仍按既有写帧 ≤30 ms 设计口径，需目标板实测。

板上 `app_test/modbus_ao_test` 保留原 `writetest`，新增 `caltest` 覆盖锁定下写校准 EX02、
解锁步骤、81 状态、四槽写/读回与恢复、非法系数/跨 81/82、active cal 不变及成功写标志；
`caltest` 另覆盖锁定下读校准区与前端成功、跨 79..81 / 80..83 等跨跨度读成功、
跨通道读、FC06 单字写、未对齐写、count=2 浮点子块写、多槽写、整通道写、非法候选与
跨通道写 EX 02；`unlock`、`cal`、`calwrite`、`frontend` 提供交互维护路径。
`frontend` 在锁定与解锁状态都能读取。
`caltest` 只检查成功写后标志为 0，不强制注入先前写失败或损坏 KV；
完整“写 cal → 改配 → 未复位仍旧值 → 复位后新值”步骤见 `app_test/README.md`。
宿主 `test_reg_map`、`test_config_validate` 与 `test_channel_cal` 覆盖纯映射、边界校验与限幅，不链接 FlashDB。
真 Flash 断电、EX 04、b2 损坏回退、复位生效和 SKU 地址仍需上板验证。
