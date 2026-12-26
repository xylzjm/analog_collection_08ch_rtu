# AoModbus — Modbus 从站活动对象

协议终结者：拥有 `modbus_slave` 实例（USART1/TMR14 经板级端口）、数据空间类型化
镜像、保持寄存器写事务与参数持久化（FlashDB `fdb_kvdb` 直连）；
`reg_map` 是它调用的纯映射。
一个 AO 一个文件（`app/modbus_ao.h/.c`）。总体设计见
`docs/qp-application-design.md`。

## 1. 基线与范围

| 项目 | 内容 |
| --- | --- |
| 需求 | 配置写、遥测读、地址合成与故障位域；详见 §2–§5 |
| 协议 | Modbus RTU 9600 8N1；FC03/06/16、FC04、FC17 |
| 数值编码 | **float32（IEEE-754），2 寄存器，大端字序（高字在低地址）**；u16 单寄存器 |
| 独占资源 | 从站核心、板级端口、RX/TX 缓冲与参数分区 |
| 镜像 | `config`/`telemetry`/`store`；基址在 `config.addr/addr_ok` |
| 构造输入 | `dip_code`：上电采样并注入的拨码码，独立于镜像与 KV |
| 只读输入 | 构造时接收 `dip_code`；AO 不包含 board/dip_switch 头，不访问 GPIO |
| 假设 | 基址 1..240（KV `dev/addr`，默认 1）+ 3 位拨码码 0..7 |

镜像包含 `config.cfg[]/cfg_ok[]/applied[]`、`config.addr/addr_ok`、
`telemetry.value[]/status[]/cjc_temp/cjc_valid` 与 `store.db_ok/commit_failed`。
`config.cfg[]` 是已固化配置兼变化检查基准，故障时测量值为规范 NaN。
`dip_code` 在 AO 内保存，但不是镜像或持久化字段，也不是 AO 独占的硬件资源。
FC01/02/05/15 无数据空间，回 EX 01；冷端+设备故障由输入寄存器 26 上报。
波特率可配置列为扩展（届时在设备级块新增定义）。

## 2. 职责与不变量

1. **写入语义（同步固化，整帧拒绝）**：一次 FC06/FC16 = 一次"写入动作"；通道块按
   16 寄存器步进分隔（块间空档未映射），跨通道写命中空档天然回 02——每帧恰作用于
   一个通道块或设备寄存器。整帧先全量校验，任一字段非法整帧拒绝（03，无部分生效）；
   合法则在回调内**同步固化 + 写后读回校验**（应答以存储实际状态为准：读回=下发值
   才算成功）：成功才更新镜像、发布 `CONFIG_SET_SIG` 并回 00；固化失败整笔拒绝——
   镜像不动、不发布、回 04 并置 b1。变化检查命中有效镜像中的同值时免写回 00；有效标志
   为 0 时，即使字节相同也必须重新固化。通道以 `cfg_ok[ch]`、地址以 `addr_ok` 守卫：
   地址加载失败后 `addr_ok=0`，即使镜像已是默认基址 1，写入 1 仍走 `save_addr()`
   同步固化，成功后置 `addr_ok=1`，由此清除地址加载故障。完整分支见 §6。
2. **固化失败不做兜底**：固化失败无自动重试/补写/延迟合并；操作人员重写寄存器即重试。
   多通道配置请上位机分帧（每帧一个通道块），同时保证帧级原子性与写回调 RTC ≤ 30 ms。
   地址合成不属于持久化：组合根采样拨码失败时按码 0，线上地址自然退化为基址，
   基址非法时退化为 1。不写存储、不置 b2/b3，b2/b3 不一定指示，但地址发生用户可见变化。
3. **从站地址语义**：最终线上地址 = 寄存器 128 中的基址 + 组合根上电采样一次的拨码码。
   基址合法范围 1..240，写入同路径同步固化；成功后的本帧仍按原地址应答，后续帧使用新基址，
   失败回 04 且基址不变。library `modbus_slave` 的 `callbacks.address` 在帧通过长度与
   CRC 校验后于 `advance()` 内询问且不缓存；本 AO 的 `address()` 直接使用
   `base + me->dip_code`。拨码码在构造时注入并保存，回调不访问 GPIO，不调用板级驱动。
   生产 `main()` 在 `board_init()` 返回后调用 `dip_switch_read(dip_switch_board_get_device(),
   &dip_raw)` 一次，成功取 0..7，失败按 0，再以 `dip_code` 传入 `modbus_ao_ctor()`。
   合法基址 1..240 与拨码码 0..7 由构造契约和驱动固定 3 路位宽保证。
   `board_init()` 在 `i2c_soft_probe` 后、`analog_input_board_ctor_all()` 前调用
   `dip_switch_board_ctor()`；构造不读 GPIO。末尾 TMP75 的 300 ms 等待覆盖拨码 RC
   （τ=4.7 kΩ×100 nF=0.47 ms），随后 `main()` 首次采样，无需额外 5 ms。
   board_test 的 `bt_idle_all()` 用文件内局部常量 `BT_DIP_SETTLE_WAIT_MS` 等待 5 ms
   后构造驱动，为 `addr` 实时诊断采样等 RC 稳定；该诊断不锁存拨码。
   运行中拨动拨码不改变线上地址，必须复位或重新上电重新采样。采样失败按码 0，
   自然退化为仅使用基址；镜像基址非法时使用默认 1，保证线上地址始终为 1..247。
4. **镜像不变量**：保持寄存器镜像 = 当前**已固化**配置（地址区保存基址，仅固化成功后更新）；同时它
   就是变化检查快照（总体设计 §1 理由 3），不再另存 snapshot。`config.applied[]` 记录通道
   是否已接受：apply 成功置 1；运行期断线检测写失败降级时通道发布
   `CFG_APPLIED_SIG{applied=0}` 清回 0，使上位机同值重写触发重试；输入寄存器镜像 =
   各事件最近状态；故障锁存随镜像维护（§5）。构造函数把 `telemetry.value[ch]` 初始化为
   规范静默 NaN（对应 `status[ch] = 1` 未配置）；`MEASURE_SIG` 无条件覆盖写
   `value/status`，故障事件已携带规范 NaN，本 AO 不做二次转换。
5. **同步可读**：寄存器回调在 `modbus_slave_advance()`（本 AO RTC）内同步执行，
   事件之外无共享数据旁路。帧事件用静态事件（核心 CAPTURED 期丢弃字节，至多一条
   在途）。
6. **单步构造（消除装配环）**：`modbus_ao_ctor(me, slave, slave_cfg, dip_code)`
   接收板级从站实例、平台半配置（端口表、收发缓冲、波特率）与组合根已采样的拨码码。
   平台半配置来自 `modbus_slave_board_config()`，拨码码来自 `main()` 上电采样一次的结果，
   失败时传 0；AO 保存 `dip_code` 后补齐自己的回调 ctx=me、身份，再调用
   `modbus_slave_ctor()` 并安装事件端口。回调/身份单源在本模块，配置组装不绕组合根。
   `dip_switch_board` 只提供驱动对象，板级 `board_init()` 不采样或锁存拨码，也不参与从站核心组装。
   事件端口安装是构造的内部细节（此时核心必处停止态），启动仍在 Serving entry 的
   `modbus_slave_start()`。

## 3. 事件契约（本 AO 相关行）

| 信号 | 参数 | 来源 | 处理 |
| --- | --- | --- | --- |
| `FRAME_SIG` | 无 | TMR14 T3.5 ISR | `modbus_slave_advance()`（NONE/HANDLED/SENDING 均安全） |
| `TX_DONE_SIG`/`TX_TIMEOUT_SIG` | 无 | TX ISR | 诊断计数，核心已自行恢复 |
| `MEASURE_SIG` | `{ch,value,status}` | 发布（AoChannel） | `telemetry.value/status[ch]` 无条件覆盖写；`status` 非 0 时事件 `value` 为规范 NaN（0x7FC00000），原样入镜像 |
| `CJC_SIG` | `{temp_c,valid}` | 发布（AoColdJunction） | `telemetry.cjc_temp/cjc_valid` 覆盖写 + b0 判定；兼诊断节拍 |
| `CFG_APPLIED_SIG` | `{ch, applied}` | 发布（AoChannel） | `config.applied[ch] = applied ? 1 : 0`：apply 成功记 1；运行期写失败降级记 0（清记账，供同值重写重试） |
| `CONFIG_SET_SIG` | `{ch,cfg}` | **输出**：本 AO（启动加载 / 写帧提交成功）→ 8×`AoChannel` | 每通道一条；仅提交成功后发布 |

## 4. 寄存器映射（0 基线地址）

实现形态（跨度表、寻址判定、编解码接口）见 `docs/component/reg_map.md`。
面向用户的寄存器说明（产品说明书口径：码表、写入规则、异常码、出厂默认）见
`docs/manual/modbus_registers.md`——同一契约的对外口径，码表与写语义改动须两处同步。

### 保持寄存器（FC03 读 / FC06、FC16 写）

通道配置 8 块 × 10 寄存器，按 **16 寄存器步进**分隔，通道 n（**0 基**，与事件 `ch`、
KV `cfg/chN` 同基）基址 = `n*16`；
块内 +10..+15 为空档（不在映射内，访问回 02）。有效地址：0..9、16..25、32..41、
48..57、64..73、80..89、96..105、112..121、128（设备寄存器），其余一律回 02。

| 偏移 | 名称 | 编码 | 写校验 |
| --- | --- | --- | --- |
| +0 | 输入类型（合成码） | u16：0..7=热电偶分度 B/E/J/K/N/R/S/T；8=PT100；9=4-20 mA；10=0-10 V | 0..10 |
| +1 | 采样速率 | u16 枚举码 `rate_code_t` | 0..12 |
| +2..+3 | 线性下限工程值 | float32 | 有限浮点；非线性型归一 0.0 |
| +4..+5 | 线性上限工程值 | float32 | 同上 |
| +6..+7 | 校准偏移 | float32 | 有限浮点（出厂 0.0） |
| +8..+9 | 校准增益 | float32 | 有限浮点（出厂 1.0） |

速率码 0..12 = 2.5/5/10（出厂默认）/12.5/15/20/25/30/40/50/60/80/100 Hz。

设备级寄存器（128，与通道区之间 122..127 空档）：

| 偏移 | 名称 | 编码 | 写校验 |
| --- | --- | --- | --- |
| 128 | 从站地址基址 | u16 | 1..240，非法整帧回 ILLEGAL_DATA_VALUE(03) |

地址写语义见 §2.3；寄存器 128 的读写值均为基址，最终线上地址 = 基址 + 上电采样锁存
并注入的拨码码（0..7）。基址写入成功后的本帧仍按原地址应答，后续帧使用新基址。
运行中拨动拨码不改变线上地址，必须复位或重新上电重新采样。
`board_test` 的 `addr` 实时显示当前引脚电平和码：重新初始化 GPIO，等 5 ms 后构造驱动，
再直接调用 `dip_switch_read()` 并读取各路电平，不锁存拨码状态。它属于需经 SWD 烧写的
独立 `board_test` 测试固件，不属于 `prod` 固件命令，也不是生产上电采样锁存的替代。
生产固件只在 `main()` 每次上电采样一次；若基址也未知，只能经 SWD 找回。
129 以上未实现，访问回 02。

### 输入寄存器（FC04 读）：0..26

输入区为紧凑连续的 27 个寄存器（地址 0..26，无保留占位）。一条 FC04 读
`start=0, count=27`（不超过协议上限 125）可一次读完全部输入寄存器；任意连续
子区间（跨通道边界、通道到系统区）均可读，地址 27 及以上返回 EX 02。

通道块 3 寄存器，通道 n（**0 基**）基址 = `n*3`：+0..+1 工程量测量值（**滤波后
工程值**：码值经软件滤波后校准换算 `raw×gain+offset`，float32，滤波见
`channel_ao.md` §5）；+2 通道状态 u16（0..8 码表见 `channel_ao.md` §3）。通道
状态码为 0 时输出有效工程值，通道状态码非 0 时固定为规范静默 NaN（float32 位型
`0x7FC00000`，高字 `0x7FC0`、低字 `0x0000`），包括状态 1 未配置（构造函数镜像初值
即 NaN）；`reg_map` 原样透传，不在映射层改写。通道故障不占用设备故障位域：状态
寄存器是通道健康度唯一上报点。

系统区固定位于 24..26：24..25 冷端温度 float32（高字 24、低字 25），26 **设备
故障位域** u16（§5）。冷端有效性不在寄存器层单列，由故障位 b0 表达。SKU 少
通道装配时未装配通道地址（`BOARD_CHANNEL_COUNT * 3` 到 23）仍返回 EX 02，系统区
24..26 固定有效；整段 0..26 全读仅在 8 通道全装配时有效。

## 5. 设备故障位域（u16，输入寄存器 26）

| 位 | 含义 | 置位/清除语义 |
| --- | --- | --- |
| b0 | 冷端故障 | 实时：冷端无效（`!telemetry.cjc_valid`，含未就绪/传感器失效）——冷端有效性唯一上报点 |
| b1 | 参数写入失败 | 锁存（写侧）：写回调固化失败（EX 04 路径）置位；下一次成功固化清除 |
| b2 | 参数加载失败 | 锁存（读侧）：启动加载失败置位；对应参数随后成功固化后清除；通道参数不下发、通道不投入运行，地址基址回默认 1（见下） |
| b3 | FlashDB 初始化失败 | 锁存，复位前不清除；无配置下发，基址 1+注入拨码码；采样失败仅基址 1 |
| b4..b15 | 保留 | 恒 0 |

**b1 显式锁存、b2/b3 推导**（总体设计 §1 理由 4）：读回调现算

```text
load_failed = (!config.addr_ok) || (任一已装配通道 config.cfg_ok[ch] == 0)
latched = (store.commit_failed        ? REG_MAP_FAULT_PARAM_WRITE)
        | (store.db_ok && load_failed ? REG_MAP_FAULT_PARAM_LOAD)
        | (!store.db_ok               ? REG_MAP_FAULT_FDB_INIT)
```

两道守卫：b2 仅在 `store.db_ok` 时存在——存储没打开时只报 b3，不把"没加载"误报成
"加载失败"；`load_failed` 扫描只看 `ch < BOARD_CHANNEL_COUNT`（SKU 掩码，
未装配位置不报故障）。b0 实时、b1..b3 锁存，合成经 `reg_map_fault_word()`（纯函数）。

三类 flash 故障语义：

- **写入失败（b1）**：EX 04 整笔拒绝（既不生效也未固化）+ 锁存；无兜底；重写即重试，
  成功清 b1。
- **加载失败（b2）**：与初始化失败同级严重——**绝不私自以默认参数让产品运行**。部分
  成功部分启动；失败参数不下发、通道保持未配置态（状态 1）等上位机下发。唯一例外：
  `dev/addr` 加载失败 → 默认基址 1（拨码采样成功时，线上地址 = 1 + `dip_code`，
  保证上位机可达），照常报 b2。三种成因：键缺失（异常擦除/写中断）、KV 损坏（CRC 失败被
  跳过）、范围非法/长度不符（`addr_valid` 与长度检查拒绝；旧值大于 240 也走此路径）。
- **初始化失败（b3）**：无任何参数可加载 → 无通道投入运行；按默认基址 1 加注入拨码码
  运行（拨码采样失败时仅使用基址 1），并把情况反映给上位机。
- **升级迁移（不同于加载失败）**：旧固件线上地址就是基址，新固件 = 基址 + 上电采样锁存的
  拨码码。已部署设备若拨码非 0，升级后地址整体偏移（例：基址 200、拨码 3，旧 200、新 203）；
  即使新地址合法也不会置 b2/b3。升级前需同步更新上位机地址配置，这与旧值 241..247 的加载失败
  无关。

## 6. 写事务、持久化与状态机

### 状态机

```text
AoModbus (top, 初始 → Serving)
└── Serving         （modbus_slave_start 后的常驻服务态，全部内部转换）
```

初始转换（`QActive_start` 上下文，`QF_run` 之前）：订阅 `MEASURE_SIG`/`CJC_SIG`/
`CFG_APPLIED_SIG` → 启动加载（`load_all`：逐键读取+校验入镜像，失败如实记 `config.cfg_ok`
清零，绝不顶替）→ 为 `config.cfg_ok` 通道逐个发布 `CONFIG_SET_SIG` → `Q_TRAN(Serving)`
（entry `modbus_slave_start()`，失败=断言）。地址基址在开接收前已加载。
生产 `board_init()` 在 `i2c_soft_probe` 后、`analog_input_board_ctor_all()` 前构造拨码驱动，
不读 GPIO、不锁存；末尾 TMP75 的 300 ms 等待覆盖拨码 RC，无需额外 5 ms。
`main()` 随后调用 `dip_switch_read()` 一次，把 `dip_code`（失败为 0）注入 `modbus_ao_ctor()`。
AoModbus 在构造时保存该值，线上地址不在从站核心内缓存，AO 每次库询问均用当前基址与
`dip_code` 合成；回调内不访问 GPIO，也不引入 ISR 与 AO 的共享地址状态。
Serving：`FRAME_SIG`→`advance()`；`TX_*`→计数；`MEASURE/CJC`→镜像覆盖写（CJC 兼
诊断节拍，每 60 个心跳上报各 AO 队列低水位）；`CFG_APPLIED_SIG`→按 `applied` 字段
记 `config.applied[ch]=1/0`（通道运行期写失败降级时 `applied=0` 清回，不改变已固化
镜像；上位机同值重写命中"无变化且 applied=0"分支重新发布 `CONFIG_SET_SIG` 重试，
configure 失败路径仍不发布、applied 维持 0）。

### 保持寄存器写事务（FC06/FC16 同路径，原子性全部所在）

```text
reg_map_check                        缺席/空档/跨块 → EX 02
CH_CFG：encode(config.cfg[ch]) → 帧覆盖 → decode（读-改-写，单寄存器写天然正确）
        → config_validate（含归一化）；非法 → EX 03（整帧拒绝）
DEV：  addr_valid（基址 1..240）；非法 → EX 03
变化检查 vs me->config.cfg[]/me->config.addr（= 变化检查快照）：
    CH_CFG：
        cfg_ok[ch]=1 且字节相同 → 免写：
            applied[ch]=1 → EX 00（不写 flash、不通知）
            applied[ch]=0 → EX 00（重新发布 CONFIG_SET_SIG，让通道重试 apply）
        cfg_ok[ch]=0 → 即使字节相同也走 save_cfg
        字节不同 → 走 save_cfg
    DEV：
        addr_ok=1 且基址相同 → EX 00（不写 flash、不通知）
        addr_ok=0 → 即使镜像已是默认基址 1 且写入 1，也走 save_addr；
                    固化成功后置 addr_ok=1，恢复地址加载故障状态
        基址不同 → 走 save_addr
    save_cfg/save_addr 同步固化（param_commit：写入 + 读回 memcmp）：
        CH_CFG 读回=下发值 → 更新镜像、cfg_ok[ch]=1、applied[ch]=0；
                              发布 CONFIG_SET_SIG，清 b1 → EX 00
        DEV 读回=下发值 → 更新基址、addr_ok=1，清 b1（不发布）→ EX 00
        读回≠下发值 → 镜像不动、不发布、b1 置位 → EX 04（SLAVE_DEVICE_FAILURE）
```

因此“同值免写”同时受 `cfg_ok[ch]` 与 `addr_ok` 守卫，并非所有相同字节都跳过 Flash；
有效标志为 0 的输入是显式恢复路径。地址加载失败后，向寄存器 128 写入默认基址 1
同样会执行固化并置 `addr_ok=1`，这正是地址加载故障的恢复机制。

**EX 00 = 已固化**（不承诺通道已接受——apply 结果经 `CFG_APPLIED_SIG` 记账，失败
用状态 7 表达，同值重写即重试）；**EX 04 = 本次写入未固化**。应答以读回为准，不依赖
存储库返回码——"EX 04 但已固化"的分歧角被读回校验收口，残余仅为写与读回双重误判
（报废级故障域）。设备寄存器写不触发 CONFIG_SET（地址变更不通知通道）。
发布在回调内完成（`publish_cfg()`，启动加载与写事务共用）。

### 持久化（本 AO 私有 static，FlashDB 直连）

| 键 | 值 | 说明 |
| --- | --- | --- |
| `cfg/ch0`..`cfg/ch7` | `ch_config_t` 本体（无版本头） | 每通道独立键，单通道写不牵动他通道 |
| `dev/addr` | u16 本体（2 B） | 从站地址基址 1..240（出厂 1） |

- **KV 布局单源**：键名与出厂默认值在 `modbus_ao.c` 的默认表（由
  `BOARD_POSITIONS` 展开 + `dev/addr` 行，行数编译期守卫）；键集是底板 8 位置
  布局，少通道 SKU 的未装配键在出厂首启随默认表一并物化，但不加载/不使用。
- **加载语义（绝不顶替）**：键缺失/损坏/语义非法 = 加载失败——通道不下发、不顶替、报
  b2（§5）；地址基址例外按 §5 回默认基址 1。空 flash 首启由默认表物化（FlashDB
  `fdb_kv_set_default`），加载即有效值，
  **出厂首启不报故障**。`FDB_KV_AUTO_UPDATE` 保持关闭：它会静默补写缺失键，把 CRC
  坏键掩盖成"从未损坏"。
- **变化检查 + 读回**：变化检查基准就是镜像（§2.4），语义等价配置字节相等由
  `config_validate` 归一化保证；固化 = `param_commit()`（`fdb_kv_set_blob` 写入
  + `fdb_kv_get_blob` 读回 memcmp），成败以读回
  为准。**不做任何兜底**（无自动重试/补写/延迟合并）。
- **边界面**：`modbus_ao.c` 直接调用四个 FlashDB 入口（`fdb_kvdb_init`/`fdb_kv_get_blob`/
  `fdb_kv_set_blob`/`fdb_blob_make`；modbus_ao.c 是唯一包含 flashdb.h 的生产 TU）；
  `fdb_kvdb` 分区名单源 `BOARD_PARAM_PARTITION`（`fal_cfg.h` 与 `fdb_kvdb_init()` 共同
  消费）。持久化写语义由板上 `app_test` 的 `modbus_ao_test`（`writetest`）在目标板上
  覆盖。
- 固化为**同步**执行是协议决策（EX 04 语义要求固化在写回调返回前完成）；异步方案
  否决理由：先生效后固化会掉电静默回退，先应答后生效破坏"应答即提交"语义。

## 7. 容量与时序

| 项目 | 数值 | 依据 |
| --- | --- | --- |
| 队列 | 16 | QV 抽干性质 + 发布收敛（本 AO 最高优先级），论证见总体设计 §7；水位经 `QActive_getQueueMin()` 取证 |
| RTC（写帧，含同步固化） | ≤30 ms | advance + 校验 + 1 次 KV 固化 + 读回校验（写帧限单块）——本 AO 最长 RTC |
| RTC（普通帧/遥测事件） | ≤0.5 ms | advance + 镜像覆盖写 |
| 应答延迟 | ≤30 ms 最坏 | 仅写帧含固化；读帧 ≤1 ms（端到端应答延迟，含排队等待，区别于上方单步 RTC） |
| 静态事件 | 3（FRAME/TX_DONE/TX_TIMEOUT） | 在途 ≤1 的互斥已证 |

## 8. 故障路径与验证要点

| 故障 | 分类 | 处理 |
| --- | --- | --- |
| 非法配置写 | 合法异常（主站错误） | EX 03 整帧拒绝 |
| 寄存器地址越界/空档/跨块 | 合法异常 | EX 02 |
| 固化失败 | 合法异常（不可恢复） | EX 04 整笔拒绝 + b1 锁存；无兜底；重写寄存器重试 |
| 通道运行期断线检测写失败降级 | 合法异常 | 通道状态 7 + `CFG_APPLIED_SIG{applied=0}` 清 `applied[ch]`；镜像与固化不动；上位机同值重写即重试 |
| `modbus_slave_start()` 失败 | Bug | `Q_ERROR()`（断言） |
| TX 看门狗超时 | 合法异常 | 核心 resync + `TX_TIMEOUT_SIG`，诊断计数 |

板上 `app_test` 的 `modbus_ao_test` 覆盖写事务与持久化：`writetest` 验证合法基线
写回、NaN/±Inf 校准值与速率码 13 被 EX 03 拒绝、空档/跨块写返回 EX 02、寄存器
读-改-写只改目标字段并恢复现场配置；`frame`/`txdone`/`txtimeout` 与 `measure`/
`cjc`/`applied` 注入覆盖镜像派发（`measure` 为原始事件注入，不做状态/值归一化）；
`input <ch>` 按新布局读该通道 3 个输入寄存器（基址 `ch*3`），只验证镜像构造初值
（`status=1` + `0x7FC00000`）与注入后的输入寄存器透传——本上下文只启动 AoModbus，
不启动 AoChannel，真实通道故障发布的规范 NaN 需在完整固件上注入真实故障后经
`mbpoll` FC04 读取输入寄存器验证（详见 `app_test/README.md`）。`writetest` 只覆盖通道
配置寄存器，不覆盖寄存器 128、地址加载故障恢复或拨码采样失败回退。上板验证要点（尚未
在硬件收口）：读写回环、掉电循环（写入瞬间反复断电，旧值或新值）、设备故障位
b0..b3 组合实验、基址 1/240 边界与 0/241 的 EX 03、旧基址大于 240 的加载失败路径、
拨码 0..7 组合、生产 300 ms 复用等待与 board_test 5 ms 等待后构造驱动及 addr 实时诊断。
验证组合根上电采样一次与 `dip_code` 注入、运行中拨动不改变地址、复位/重新上电后新码生效、
采样失败按码 0 退化基址、board_test 实时诊断不锁存及与生产差异、升级地址偏移、应答时序。
