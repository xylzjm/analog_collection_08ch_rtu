# AoModbus — Modbus 从站活动对象

协议终结者：拥有 `modbus_slave` 实例（USART1/TMR14 经板级端口）、类型化镜像与保持寄存器
写事务（校验 → 固化 → 镜像/发布）；持久化委托 `app/param_store.*`（FlashDB `fdb_kvdb` 归其
所有），规则校验委托 `app/channel_rules.*`，`reg_map` 提供读取编码、写定位与候选合并。
一 AO 一文件（`app/modbus_ao.h/.c`）。总体设计见 `docs/qp-application-design.md`，映射细节见
`docs/component/reg_map.md`，用户协议见 `docs/manual/modbus_registers.md`。

## 1. 基线与范围

| 项目 | 内容 |
| --- | --- |
| 需求 | 配置写、遥测读、地址合成、故障字与默认锁定的出厂两点校准 |
| 协议 | Modbus RTU 9600 8N1；FC03/06/16、FC04、FC17；FC01/02/05/15 无数据空间，`coils()`/`discrete()` 返回 EX 01 |
| 数值编码 | float32（IEEE-754）2 寄存器大端（高字在低地址）；u16 单寄存器 |
| 独占资源 | 从站核心、板级端口、RX/TX 缓冲；参数分区经 `param_store` 访问 |
| 镜像/输入 | `config`/`telemetry`/`store`；构造输入 `dip_code` 独立于镜像与 KV；AO 不包含 board/dip_switch 头，不访问 GPIO |
| 假设 | 基址 1..240（KV `dev/addr`，默认 1）+ 3 位拨码码 0..7，合成线上地址 1..247 |

镜像含 `config.cfg[]/cal[]/cfg_ok_mask/cal_ok_mask/applied_mask`、`config.addr/addr_ok`、
`telemetry.value[]/frontend[]/status[]/cjc_temp/cjc_valid`、`store.db_ok/commit_failed`；
mask bit ch=1 表示已固化且可用；`active_cal[]` 是本次启动生效的工厂系数快照，只由启动加载
初始化、由 `CONFIG_SET` 发布读取。`cal_unlocked/unlock_step` 只在 AO RAM，不属于镜像或 KV，
复位自动锁定。冷端+设备故障由输入寄存器 26 上报。

## 2. 职责与不变量

1. **配置/地址写入**：整帧校验（`channel_cfg_validate`/`channel_cfg_addr_valid`），合法后
   同步固化并回读（`param_store_save_cfg/save_addr`），成功才更新镜像。配置成功发布
   `CONFIG_SET_SIG`，地址成功不发布。固化失败回 EX 04、置 b1、镜像不动；cfg/addr 仅实际固化
   成功才清 b1，有效镜像同值 EX 00 免写不清；`cfg_ok_mask` 位或 `addr_ok=0` 时同值也必须
   重新固化。
2. **校准维护**：默认锁定，解锁只在 RAM。**锁定只限制校准区 82..209 的写入，不限制读**
   （FC03 读 82..209、FC04 读 27..42 始终成功）。未解锁时任何写入范围触及 82..209 整帧
   EX 02。解锁后写入先经 `reg_map_holding_write_locate()` 定位到单通道 16 寄存器块内连续
   子区间，再由 `reg_map_cal_merge()` 在当前 `config.cal[ch]` 上读-改-写生成整通道四槽
   候选，交 `channel_cal_validate()` 校验；保存并回读成功后更新维护镜像，未写寄存器保持
   现值（允许跨槽/半字/非对齐子区间），跨通道写直接 EX 02。校准写不更新 `active_cal[]`、
   不发布 `CONFIG_SET_SIG`、不重配通道；普通改配和同值重试也携带旧 `active_cal[]`，需复位
   或重新上电后启动加载才把新固化值同时写入 `config.cal[]` 与 `active_cal[]`。
3. **地址合成**：线上地址 = 寄存器 80 基址 + 组合根上电采样一次的 `dip_code`。基址非法回
   默认 1，采样失败按码 0；不写存储、不置 b2/b3。运行中拨动拨码不改变地址，复位/重新上电
   重新采样。`callbacks.address` 保证线上地址 1..247；基址写入成功后的本帧仍按旧地址应答。
4. **镜像不变量**：保持寄存器镜像 = 最近一次成功固化的配置、地址与校准系数；输入镜像 =
   各事件最近状态（生产者按状态契约提供，原样复制）。构造时 `value/frontend` 为规范 NaN、
   `status=1`；`MEASURE_SIG` 更新三者，CJC 更新冷端。
5. **同步可读/单步构造**：寄存器回调在 `modbus_slave_advance()`（本 AO RTC）内同步执行，
   无事件外共享旁路；帧事件静态，核心捕获期至多一条在途。`modbus_ao_ctor(me, slave,
   slave_cfg, dip_code)` 补齐回调/身份、构建核心并经 `param_store_open()` 打开数据库；
   `modbus_slave_start()` 在 Serving entry 执行。

模块边界：`reg_map` 提供读取编码/写定位/合并，`channel_rules` 提供纯边界校验（写路径由 AO
调用，KV 加载由 `param_store` 调用），`param_store` 负责 KV 读写、同值免写与写后回读验证
（不更新镜像）；三者都不持有 AO 状态、不回调活动对象，调用方向只有 AoModbus→模块
（`param_store` 加载时调用 `channel_rules`）。

## 3. 事件契约

| 信号 | 参数 | 来源 | 处理 |
| --- | --- | --- | --- |
| `FRAME_SIG` | 无 | T3.5 ISR | `modbus_slave_advance()` |
| `TX_DONE_SIG`/`TX_TIMEOUT_SIG` | 无 | TX ISR | 诊断计数，核心自行恢复 |
| `MEASURE_SIG` | `{ch,value,frontend,status}` | AoChannel | 覆盖写 `telemetry.value/frontend/status[ch]`；非 0 时两个 float 均为规范 NaN |
| `CJC_SIG` | `{temp_c,valid}` | AoColdJunction | 冷端镜像 + b0 判定，兼每 60 心跳输出队列水位诊断的节拍 |
| `CFG_APPLIED_SIG` | `{ch,applied}` | AoChannel | 置/清 `config.applied_mask` 对应位 |
| `CONFIG_SET_SIG` | `{ch,cfg,cal}` | 本 AO（启动 / 原配置写成功/同值重试） | 每通道一条；cfg 为新配置，cal 固定取 `active_cal[]`；校准写不发布 |

`MEASURE_SIG.frontend` 是未校准 M（工厂 k/b 校正前）；工程值经工厂校正与传感器/量程换算后
再由 AoChannel 施加用户 gain/offset。

## 4. 寄存器映射（0 基地址）

完整布局/读写编码/合并见 `docs/component/reg_map.md`，用户码表/异常/操作见
`docs/manual/modbus_registers.md`，两处契约须同步。

- **保持寄存器 0..209**（FC03 读 / FC06、FC16 写）：0..79 配置区，CHn 基址 `10*(n-1)`，
  每块 10 字（+0 合成类型码 0..7=TC B..T / 8=PT100 / 9=4-20 mA / 10=0-10 V，+1 速率码
  0..12，+2..+3 线性下限，+4..+5 线性上限，+6..+7 用户 offset，+8..+9 用户 gain）；
  80 从站地址基址（u16 1..240）；81 校准解锁控制/状态（单字，读 0/1）；82..209 工厂系数表
  （CHn 基址 `82+16*(n-1)`，槽 s 的 k 在 `+4*s`、b 在 `+4*s+2`）。
- **输入寄存器 0..42**（FC04 读）：0..23 通道遥测（CHn 基址 `3*(n-1)`：2 字 float 工程值 +
  1 字状态）；24..25 冷端 float；26 设备故障字；27..42 未校准 M（CHn 基址 `27+2*(n-1)`，
  每通道 1 个 float）。
- 读写规则：FC03/FC04 可读各自全范围内任意合法连续区间，锁定/解锁相同，允许跨配置/设备/
  解锁/校准、跨 24..26/27 与各前端块；单帧 ≤125（保持整表 210 与 128 个校准寄存器分帧）。
  越界、未装配通道区间（配置 `[10*n,80)`、遥测 `[3*n,24)`、校准 `[82+16*n,210)`、前端
  `[27+2*n,43)`，n=`BOARD_CHANNEL_COUNT`）或跨入这些区间回 EX 02。
- 写入必须完整落在单通道 10 字配置块、单字 80、单字 81 或（解锁后）单通道 16 字校准块内，
  跨通道/跨 80/81/81/82 回 EX 02；未解锁写触及 82..209 整帧 EX 02；配置字段或校准候选非法
  回 EX 03。通道状态非 0 时工程值与前端 M 均为规范 NaN `0x7FC00000`。
- 读路径：`holding()` 构造 `reg_map_holding_view_t` 调 `reg_map_holding_read()`，`input()`
  构造 `reg_map_input_view_t` 调 `reg_map_input_read()`；读不写镜像、不改解锁状态、不触发
  KV/Flash；`modbus_ao.c` 不做地址几何算术或块编解码。

## 5. 解锁、故障字与存储边界

### 解锁

`modbus_ao.c` 的两个固定魔数常量（不写入用户说明书，不进入 KV）：先写 `0x4341` 记
`unlock_step=1`（读 81 仍 0），再写 `0x4C31` 且步骤为 1 才置 `cal_unlocked=1` 并清步骤；
其他单寄存器写值清步骤、回 EX 00、不置 b1；已解锁后任何 81 写值保持解锁，读始终 0/1。
81 为独立单寄存器跨度，写跨 80/81 或 81/82 回 EX 02，同范围读取合法；复位/重新上电回锁定，
无自动超时或显式重新锁定命令。锁定守卫并入 `reg_map_holding_write_locate()`：未解锁且非空
请求触及 82..209 即整帧 EX 02；读接口不接收解锁状态，始终放行。

### 设备故障位域（输入寄存器 26）

| 位 | 含义 | 语义 |
| --- | --- | --- |
| b0 | 冷端故障 | 实时 `!telemetry.cjc_valid` |
| b1 | 参数写入失败 | 显式锁存；失败置位。cfg/addr 实际固化成功才清（同值免写不清），校准成功写（含同值）清 |
| b2 | 参数加载失败 | 含校准缺键/不可读/损坏；`cal_ok_mask` 位为 0 是校准来源，受 `db_ok` 与 SKU 约束 |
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

空盘首启由 `param_defaults` 预写 `cal/ch0..7` 四槽 identity；校准缺键、不可读（含 CRC 坏
键）及可读损坏回退 identity 并清 `cal_ok_mask` 位（b2），不阻止已有配置发布，成功重写置位。
数据库不可用只报 b3，后续提交安全回 EX 04。FlashDB 的 `find_kv_cb()` 跳过 CRC 失败键，
`param_read()` 对 CRC 坏键得到 `saved.len=0`，与真正缺键相同，二者同走不可查找路径并均置
b2；不修改 `../middleware`。地址旧值 241..247（或其他非法值）按加载失败处理：基址回默认 1、
置 b2，拨码成功时线上地址 `1+dip_code`，重写寄存器 80（含镜像已是 1）即固化并恢复；升级
迁移见 `docs/manual/modbus_registers.md` §4.5。

## 6. 写事务、持久化与状态机

```text
AoModbus (top, 初始 → Serving)
└── Serving（modbus_slave_start 后的常驻服务态，全部内部转换）
```

初始转换在 `QF_run()` 前订阅 `MEASURE_SIG/CJC_SIG/CFG_APPLIED_SIG` 并调 `load_all()`：
经 `param_store_load_cfg/load_cal/load_addr` 读入（键存在性、长度与值校验在 `param_store`
内），AO 据返回值维护 `cfg_ok_mask/cal_ok_mask/addr_ok`、地址回退默认 1 与 `active_cal[]`；
每通道 `active_cal[ch]=config.cal[ch]`，对 `cfg_ok_mask` 位为 1 的通道发布
`CONFIG_SET_SIG{ch,cfg,cal}`（cal 取 `active_cal`），再进 Serving。Serving entry 调
`modbus_slave_start()`，之后处理 FRAME/TX 与镜像/记账事件，校准写不形成新状态。

`holding_write()` 先调 `reg_map_holding_write_locate()` 定位（锁定守卫、单跨度、单通道块、
SKU 过滤），再分派静态处理函数 `write_dev()`/`write_unlock()`/`write_cfg()`/`write_cal()`；
`holding()`/`input()` 只构造视图调读接口。

### 配置/地址写

```text
定位到 REG_MAP_WRITE_CH_CFG（通道块内子区间）或 REG_MAP_WRITE_DEV（单字）
→ 全量校验（channel_cfg_validate / channel_cfg_addr_valid）
→ param_store_save_cfg/save_addr（收 current/current_ok 快照）：同值免写、写入+读回+校验
→ OK：更新镜像、清 b1；配置清 applied 位并发布 CONFIG_SET_SIG（cal=active_cal），地址不发布
→ NO_CHANGE：有效镜像同值且标志有效，免写 EX 00，不固化、不清 b1；
  配置在 applied_mask 位为 0 时重新发布 CONFIG_SET_SIG 重试
→ ERR：镜像不动、不发布、置 b1、EX 04
```

`EX 00 = 已固化`；配置是否被硬件接受由 `CFG_APPLIED_SIG` 记账，同值重写可在 applied=0 时
重试。地址成功后的本帧仍按旧地址应答。全量校验与 KV 读入共用 `channel_rules`。

### 校准写事务

```text
reg_map_holding_write_locate(..., cal_unlocked, ...) → REG_MAP_WRITE_CH_CAL
  （锁定、跨通道/跨跨度先回 EX 02）
→ reg_map_cal_merge() 在 config.cal[ch] 现值上读-改-写生成整通道候选
→ channel_cal_validate() 校验四槽（有限且在限幅内），非法回 EX 03，不改镜像/Flash
→ param_store_save_cal：有效镜像同值且 cal_ok_mask 位为 1 时免写（NO_CHANGE），
  否则以 32 B ch_cal_t 提交并回读验证（cal_ok_mask 位为 0 时 identity 也强制提交）
→ OK：更新 config.cal[ch]、置 cal_ok_mask 位并清 b1，EX 00；
  NO_CHANGE：免写、清 b1 并回 EX 00；ERR：镜像不动、置 b1、EX 04
→ 全程不更新 active_cal、不发布 CONFIG_SET_SIG、不重配通道
```

普通改配和同值重试也使用旧 `active_cal`，复位前通道继续使用原系数。

### 持久化与验证

KV schema/默认表/回读验证归 `app/param_store.c`；本 AO 按通道/地址调用
`param_store_save_*`/`param_store_load_*` 并据返回值更新镜像与标志。

| 键 | 值 | 说明 |
| --- | --- | --- |
| `cfg/ch0`..`cfg/ch7` | `ch_config_t` 本体 20 B | 布局固定 |
| `cal/ch0`..`cal/ch7` | `ch_cal_t` 32 B | 四槽 k/b；`param_defaults` 预写 identity |
| `dev/addr` | u16 2 B | 基址默认 1，范围 1..240 |

`param_defaults` 行序 `cfg/ch0..7`、`dev/addr`、`cal/ch0..7` 共 17 行，由 `BOARD_POSITIONS`
展开；提交验证缓冲为 `sizeof(ch_cal_t)`，cfg/addr 按 20 B/2 B；少通道 SKU 不使用未装配键。
队列/事件池与 `channel_ao` 一致（Modbus 队列 16，池A 16×24 B、池B 16×64 B）；同步校准写
RTC 仍按写帧 ≤30 ms 设计口径，需目标板实测。写语义无宿主覆盖，需上板验证：锁定下写校准
EX02、解锁步骤与 81 状态、四槽写/读回与恢复、非法系数/跨 81/82、active cal 不变、成功写
标志、锁定下读校准区与前端、跨 79..81/80..83 与跨通道读、FC06 单字写、未对齐/半字/多槽/
整通道写、跨通道写 EX02、写 cal→改配→未复位仍旧值→复位后新值、前端扩展块读取、寄存器
80 的 KV 提交、真 Flash 断电/EX04、b2 损坏回退与 SKU 地址。
