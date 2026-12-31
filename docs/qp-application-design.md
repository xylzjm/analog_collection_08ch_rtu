# QP 应用层总体设计（8 通道模拟量采集 RTU）

本文是 `app/` 层总体设计：模块地图、事件契约、数据/配置模型、容量与启动。AO 细节见
`docs/ao/`，纯模块契约见 `docs/component/`，寄存器协议见 `docs/manual/modbus_registers.md`。

| 文档 | 对象 |
| --- | --- |
| `docs/ao/channel_ao.md` | `AoChannel` 通道采集 AO（同类 ×8，`app/channel_ao.h/.c`） |
| `docs/ao/cold_junction_ao.md` | `AoColdJunction` 冷端温度 AO（TMP75，`app/cold_junction_ao.h/.c`） |
| `docs/ao/modbus_ao.md` | `AoModbus` Modbus 从站 AO（镜像/写事务/故障字，`app/modbus_ao.h/.c`） |
| `docs/component/reg_map.md` | `reg_map` 数据空间映射（无状态，`app/reg_map.h/.c`） |
| `docs/component/channel_rules.md` | `channel_rules` 配置与校准规则纯逻辑（`app/channel_rules.h/.c`） |

支持模块：`channel_filter`（`app/channel_filter.h/.c`，码值中值+EMA 滤波，见 `docs/ao/channel_ao.md`
滤波小节）；`param_store`（`app/param_store.h/.c`，FlashDB 参数库、KV schema/默认表与写后
回读验证，见 §3 与 `docs/ao/modbus_ao.md` §6）。

## 1. 基线与关键设计决策

| 项目 | 内容 |
| --- | --- |
| 需求 | 8 路独立模拟输入（TC/PT100/4-20 mA/0-10 V），冷端单片 TMP75；TC/PT100 断线检测与测量互斥、正常测量期 3 s 检查、确认断线后锁存检测态并 1 s 重检、先检后测；Modbus 按通道配置、设备地址与默认锁定的出厂两点校准（4 槽 k/b，复位生效）；通道故障经状态寄存器独立上报，冷端+设备故障合为设备故障位域；配置/校准写经变化检查后同步固化 |
| 平台/执行 | AT32F421C8T7（120 MHz，60 KB ROM/16 KB SRAM）；`prod` 用 armclang -O1 + microlib（-O0 超 ROM）；QP/C 8.1.3 QV 协作内核；QHsm 手写状态处理函数；SysTick 1 ms 唯一 tick 源 |
| 构建/测试 | EIDE（uid `2b2c107904df4cdb1e97e57d6947db29`，target `prod`/`board_test`，固定新板引脚）；断言统一 `Q_ASSERT`/`Q_onError`；宿主纯逻辑测试 6 个可执行（`-Suite fast|full`，默认 `fast`），板上测试固件 `board_test` |

1. **一 AO 一文件**：`channel_ao.*`/`cold_junction_ao.*`/`modbus_ao.*` 各自独立成对，
   `app.h` 只留共享词汇（通道模型、信号、载荷），状态机、定时器与事件接口集中。
2. **AO 之间只经事件通信**：被动模块不回调 AO；apply 结果走 `CFG_APPLIED_SIG`（AoChannel
   发布，AoModbus 记账 `applied_mask`），配置提交成功直接发布 `CONFIG_SET_SIG{ch,cfg,cal}`。
   `applied` 标志区分成功（1）与运行期断线检测写失败降级（0，清 `applied_mask` 位以允许同值
   重写重试）；configure 失败不发布（提交时 applied 已为 0）。`active_cal[]` 启动加载时初始
   化，校准写只改维护镜像，所有 `CONFIG_SET_SIG` 携带 `active_cal`，复位后换新值。
3. **镜像即变化检查快照**：类型化镜像 `config.cfg[]/cal[]` 只在固化成功后更新并兼作“同值
   免写”基准，变化检查为 `memcmp`（`cfg_ok_mask` 标记有效性）；写事务“先固化、后动镜像”
   保证镜像等于已固化配置。
4. **故障位 b2/b3 推导**：b1（写失败）锁存；b2（加载失败，含校准缺键/不可读/损坏）与 b3
   （存储初始化失败）每帧现算；b2 仅在 `store.db_ok` 时存在（否则只报 b3），且只看已装配
   通道（SKU 掩码）。
5. **纯逻辑与 IO 边界分离**：`reg_map`（几何、读取编码、写定位与异常口径）无状态、可宿主
   测试；`channel_rules` 校验配置+归一化、基址与工厂系数（写事务与 KV 读入共用）；
   `channel_filter` 码值滤波；`param_store` 收敛全部 `fdb_*`、KV schema/默认表与回读验证。
   四者不持有 AO 状态、不回调活动对象，调用方向只有 AO→模块（`param_store` 加载调用
   `channel_rules`）。`param_store_save_*` 返回 `PARAM_STORE_COMMIT_*`，同值免写下沉在提交
   路径（OK→EX 00、NO_CHANGE→免写、ERR→EX 04），读回一致判定在 `param_commit` 内。
6. **速率 tick 按表现算、板位表单一来源**：`APP_RATE_LIST` 一个 X 宏生成枚举与 mHz 表，
   tick = `ceil(1e6/mHz)` 在 Measuring entry 现算；`BOARD_POSITIONS` 是唯一 8 位置清单，
   寄存器几何与 KV 默认表都由它展开。

## 2. 需求与可度量约束

| 类别 | 要求 |
| --- | --- |
| 外部输入 | Modbus RTU 帧（9600 8N1，USART1 ISR）；TMP75（软 I2C）；8 通道 SIG24131 采样（SPI1） |
| 周期/响应 | 每通道 2.5~100 Hz（13 档 `rate_code_t`）；冷端 1 Hz；正常测量期 3 s 断线检查，确认断线后锁存 Broken 并 1 s 重检（不采样、不 disable）；稳定 2 个转换（`ANALOG_INPUT_BOARD_SETTLE_CONVERSIONS`=2）；断线检查 `enable`→`check` PENDING 循环→`disable` 三步非阻塞；检测相固定 100 Hz，PT100 每相 settle=20 ms（约 40 ms），TC 150 ms；`disable` 后按原速率等 2 转换周期（默认 10 Hz 为 200 ms）；进入检测到首个测量值 PT100 = 40 ms + settle、TC = 150 ms + settle（100 Hz 时 60/170 ms，10 Hz 时 240/350 ms）；Modbus 应答 ≤ 一个最长他人 RTC（目标 ≤ 40 ms） |
| 最坏突发 | 启动 ≤8×`CONFIG_SET_SIG`；写帧限单通道块（1 帧 1 条配置事件）；测量发布 8×100 Hz = 800 事件/s |
| 最长 RTC | 通道采样步 ≤ 1 ms；冷端步 ≤ 3 ms；Modbus 读帧 ≤ 0.5 ms；写帧（含同步固化）≤ 30 ms |
| 资源约束 | ROM 链接 60 KB、SRAM 16 KB 硬门；实时占用与余量以链接器输出为准 |
| 故障与安全 | 加载失败不下发不顶替（b2；基址回默认 1）；固化失败 EX 04+b1 |
| 地址与断言 | 拨码采样失败按码 0、非法基址按 1，不置 b2/b3；断言 fail-safe 停机 |

## 3. 活动对象划分与职责

```text
USART1/TMR14 → AoModbus (prio 11)  ← MEASURE_SIG ← AoChannel ×8 (prio 2..9) ← SPI1(共享)
   (板级端口)    镜像/写事务/故障字   ← CJC_SIG ───── AoColdJunction (prio 10) ← 软 I2C/TMP75
                 └ 发布 CONFIG_SET_SIG，订阅 CFG_APPLIED_SIG
                 └ 普通调用 → param_store → FlashDB 参数分区
```

| 对象 | 职责/不变量 | 独占资源 | 优先级 | 最长 RTC | 选择理由 |
| --- | --- | --- | --- | --- | --- |
| `AoChannel` ×8 | 本通道采集全生命周期：配置与工厂系数应用、采样滤波、未校准 M、工厂 k/b、传感器/量程与用户校准、断线检测循环、通道状态；结果必须有限否则状态 8；测量/检测硬件模式互斥 | 本通道 `analog_input_t` | 2..9 | ≤ 1 ms | 8 路各有速率/模式/故障生命周期 |
| `AoColdJunction` | 冷端温度供给与有效性；`CJC_SIG` 每 1 s 心跳（含失败 invalid） | TMP75 + 软 I2C | 10 | ≤ 3 ms | 整板唯一 TMP75/I2C 主，多 TC 共享冷端源 |
| `AoModbus` | 协议、写事务（校验→固化→镜像/发布）、地址/故障、默认锁定校准维护；持久化经 `param_store`，校验经 `channel_rules` | 从站核心、参数分区 | 11 | 见 §2 | ISR 队列；同步固化 |

支持模块 `reg_map`/`channel_rules`/`channel_filter`/`param_store` 都不持有 AO 状态、不回调
活动对象；类型化镜像与写事务留在 `modbus_ao.c`。地址合成用 KV 基址与构造注入的 `dip_code`
（组合根上电采样一次，AoModbus 只保存该值、不访问 GPIO）。

## 4. 事件契约总表

| 信号/事件类型 | 参数布局 | 生产者 → 消费者 | 路由/存储 | 顺序/过期与最坏产生率 |
| --- | --- | --- | --- | --- |
| `FRAME_SIG` | 无参 | TMR14/USART ISR（`on_frame_received`）→ `AoModbus` | 直接 FIFO / 静态 | 每帧一次，≤1 在途（CAPTURED 期丢弃字节） |
| `TX_DONE_SIG`/`TX_TIMEOUT_SIG` | 无参 | TX ISR → `AoModbus` | 直接 FIFO / 静态 | 仅诊断计数，≤1 在途 |
| `CONFIG_SET_SIG` | `{ch, cfg, cal}`（`ch` 0 基） | `AoModbus`（启动 / 原配置写帧提交成功）→ 8×`AoChannel` | 发布—订阅 / 动态 池B | 仅提交成功后发布；cal 取 `active_cal`；接收者按 `ch` 过滤复制；命中→改配隔离；校准写不发布；启动 ≤8、写帧 1 |
| `APPLY_SIG` | 无 | `applyEvt` 自投（8 通道共用） | 自投 FIFO / 静态 | 仅 Unconfigured 响应；每次改配 1 |
| `CFG_APPLIED_SIG` | `{ch, applied}` | `AoChannel` → `AoModbus` | 发布—订阅 / 动态 池A | 成功 1 置位；降级 0 清位；configure 失败不发布 |
| `MEASURE_SIG` | `{ch, value, frontend, status}` | `AoChannel` → `AoModbus` | 发布—订阅 / 动态 池A | `status==0` 时 value 为滤波后校准工程值、frontend 为未校准 M；`status!=0` 时均规范 NaN `0x7FC00000`；每次采样、断线检查揭示与每 1 s 重检完成各一条；镜像覆盖写，只留最新；≤800/s |
| `CJC_SIG` | `{temp_c, valid}` | `AoColdJunction` → 8×`AoChannel`、`AoModbus` | 发布—订阅 / 动态 池A | 心跳 1 Hz，通道缓存最近一条 |
| `SAMPLE_SIG`/`SETTLE_SIG`/`BREAK_WINDOW_SIG`/`TICK_SIG` | 无参 | 各 AO 时间事件自投 | 自投 FIFO / 静态 `QTimeEvt` | 迟到事件经改配隔离落 Unconfigured（`docs/ao/channel_ao.md` §6） |
| `DETECT_ABORT_SIG` | 无参 | `AoChannel` 仅 `start_detection()` 失败（Checking entry 或 Broken→Checking 重检 enable 失败）时自投；检查/disable 失败不投递 | 自投 FIFO / 静态 | 仅 Detecting 超状态响应→Unconfigured；失败时 1 |

断线检查三步契约（`analog_input.h`）：`enable_break_detection(&delay)` 返建立延迟 → 到期后
反复 `check_wire_break(&wire,&wait)`（`PENDING` 表示推进一相，按 `wait` 再调；`OK` 返最终
结果且 `wait=0`；TC 一次 OK，PT100 P 相后 PENDING、N 相后 OK）→ `disable_break_detection
(&delay)` 写回测量并返测量建立延迟。AoChannel 的 Detecting 含 Checking 与 Broken：确认断线
转 Broken、不 disable，`te_break` 1 s 到期转 Checking 重检；检查错误（非 OK/非 PENDING，含
check 读失败与 check 写 N 相失败）发状态 7 并复位 `wire=NORMAL`，disable 成功回 Settling
（下窗口再检）、失败直接降级 Unconfigured（不经 `DETECT_ABORT_SIG`）；OK+NORMAL 后 disable
失败补发状态 7 + applied=0 并降级，不经 `DETECT_ABORT_SIG`。

动态事件由生产者 `Q_NEW` 填完移交，发布后不得再访问；无订阅者时框架回收。两类池 A
（`MEASURE`/`CFG_APPLIED`/`CJC`）与 B（`CONFIG_SET`），容量在 `main.c`、尺寸守卫在
`app.h`；不使用 defer/recall。已知良性差异：同值重写在 `CFG_APPLIED` 排空前到达可能多触发
一次重通知（配置相同，EX 00 不变）。

## 5. 数据与配置模型

### 通道配置 `ch_config_t`（`app.h`）

| 字段 | 类型 | 语义 | 校验/归一化 |
| --- | --- | --- | --- |
| `type` | `uint8_t` | 0=TC 1=PT100 2=4-20 mA 3=0-10 V；`CH_TYPE_MAX=4` 为类型数且无效 | 0..`CH_TYPE_MAX-1` |
| `tc_type` | `uint8_t` | 0=B 1=E 2=J 3=K 4=N 5=R 6=S 7=T | TC 时 0..7；非 TC 归一 0xFF |
| `rate_code` | `uint16_t` | 速率枚举码（0..12，2=10 Hz 默认） | 0..12 |
| `linear_min`/`linear_max` | `float` | 线性输入上下限工程值（仅 2/3 型） | 有限浮点；非线性型归一 0.0 |
| `offset`/`gain` | `float` | 用户校准：`换算工程值 × gain + offset`，在工厂 k/b 之后 | 有限浮点 |

结构本体即 KV 值格式与寄存器块编解码源，布局不得变动（加载按运行时 `sizeof`）。校验+归一化
同一次操作（`channel_cfg_validate`，失败不改入参；写事务与 KV 加载共用），语义等价配置必须
字节相等（memcmp 依赖）。寄存器层类型/分度合成单码（0..7=TC B..T，8=PT100，9=4-20 mA，
10=0-10 V），由 `reg_map` 编解码。速率 13 档（2.5..100 Hz，`ANALOG_INPUT_BOARD_RATE_*`），
采样 tick = `ceil(1e6/mHz)`（15/30/60/80 Hz 向上取整，误差 ≤3.8%）；8 位置布局由
`BOARD_POSITIONS` 展开，`reg_map` 几何与 KV 默认表共 17 行（`cfg/ch0..7`、`dev/addr`、
`cal/ch0..7` = `param_store.c` 的 `param_defaults`）。

### 工厂校准模型 `ch_cal_t`（`app.h`）

固定 32 B：`float k[4]`、`float b[4]` 各 16 B；槽 0/1/2/3 = TC/PT100/4-20 mA/0-10 V，与
`ch_type_t` 同序，`CH_CAL_SLOT_COUNT` 由 `CH_TYPE_MAX` 派生，TC 八分型共用槽 0。
`analog_input_convert()` 是 raw→工程量唯一入口，经 `ops->convert` 完成 raw→M→`M'=M*k+b`→
传感器/量程换算，`context.gain/offset` 承载工厂 k/b（恒等 1/0）；AoChannel 返回后施加用户
`cfg.gain/cfg.offset` 并检查有限；M 由 `analog_input_convert_frontend()` 单独计算。
AoChannel 每实例保存 32 B 本地 cal（构造 identity，仅在命中 `CONFIG_SET_SIG` 时复制）。
校准规则（identity、有限、k=0.5..2.0、b 按槽限幅 TC ±10 mV/PT100 ±50 ohm/4-20 mA ±10 mA/
0-10 V ±5 V）见 `docs/component/channel_rules.md`，协议写入与 KV 读入在边界调用 `channel_cal_validate()`。

### 持久化格式

KV 键：`cfg/ch0..7`（`ch_config_t` 20 B）、`cal/ch0..7`（32 B `ch_cal_t`，无头/版本字段）、
`dev/addr`（u16，出厂默认 1，基址 1..240）。cal 随 cfg/dev 进 `param_defaults` 并预写
identity；cfg 缺失/损坏/非法一律加载失败（不下发不顶替、报 b2）；cal 缺键/不可读（含 CRC
坏键）/损坏回退 identity、清 `cal_ok_mask` 对应位并报 b2，不阻止合法配置发布；地址失败回
默认 1 并保留加载失败标志。空 flash 首启由默认表物化、不报故障；`FDB_KV_AUTO_UPDATE`
保持关闭。线上地址 = 基址 + 上电采样锁存的拨码码（0..7）；CRC 坏键与缺键同走不可查找路径
但均置 b2，详见 `docs/ao/modbus_ao.md` §5。

## 6. 定时与过期（总表）

| 时间事件 | 所有者 | 一次性/周期 | arm 时点 | 迟到防护 |
| --- | --- | --- | --- | --- |
| `te_sample` | AoChannel[ch] | 周期（tick=ceil(1e6/mHz)） | Measuring entry | 仅 Measuring 处理 |
| `te_settle` | AoChannel[ch] | one-shot | Checking entry（`start_detection`）；Settling entry；Checking `PENDING` 续 arm；Broken→Checking entry | 改配隔离（`docs/ao/channel_ao.md` §6） |
| `te_break` | AoChannel[ch] | Measuring 周期 3000 ms / Broken one-shot 1000 ms | Measuring entry（可检测型）；Broken entry | 同 `te_sample` |
| `te_tick` | AoColdJunction | 周期 1000 ms | Starting entry | 无切换场景 |

tick 分辨率 1 ms；0 延迟至少 arm 1 拍；非整毫秒周期向上取整。迟到事件规避：改配先撤防三个
定时器，再缓存 pending + post `APPLY_SIG` + 转 Unconfigured，FIFO 全序保证迟到事件先于
`APPLY_SIG` 派发并落 Unconfigured 被忽略（零守卫定理见 `docs/ao/channel_ao.md` §6）。

## 7. 并发与容量预算（总表）

QV 协作内核：任一 AO 的响应窗口 = 他人最长 RTC（写回调同步固化 ≤ 30 ms）+ 在途积压。队列
安全依赖两条调度性质：QV 每次激活只派发一条事件；AoModbus 优先级 11 高于全部发布者
（2..10），发布事件一入队即被激活并抽干。**改优先级或新增高于 11 的发布者会使论证失效，
须重新核算**。`QActive_getQueueMin()` 低水位由 AoModbus 每 60 个 CJC 心跳输出一次全部 AO
水位。

| 队列 | 深度 | 依据 | RAM |
| --- | --- | --- | --- |
| AoChannel[ch] ×8 | 13 | 启动 8×CONFIG_SET + 1×CJC + ≤3 tick + 1×APPLY = 13，无显式余量；安全来自抽干性质（四项不同时出现） | 416 B |
| AoColdJunction | 4 | 1 Hz tick + 裕量 | 16 B |
| AoModbus | 16 | 峰值 ≈ 单次 RTC 扇出（≤8×MEASURE+1×CJC）+ 1×FRAME ≈ 10 + 裕量 | 64 B |

| 事件池 | 块 | 块数 | 依据 | RAM |
| --- | --- | --- | --- | --- |
| 池A（MEASURE/CFG_APPLIED/CJC） | 24 B | 16 | 一轮 8×MEASURE+1×CJC + 裕量 | 384 B |
| 池B（CONFIG_SET） | 64 B | 16 | 含 32 B cal，启动 ≤8 实例 + 裕量 | 1024 B |

静态事件 5 个（`applyEvt`、`detectAbortEvt`、`frameEvt`、`txDoneEvt`、`txTimeoutEvt`）；
QTimeEvt 25 个内嵌 AO（每通道 3 + 冷端 1）。镜像另含每通道 32 B cal、4 B frontend 与本次
启动 `active_cal` 32 B/通道。CPU 预算待实测（-O1）：8 通道全开 100 Hz 约 64% 估算；超预算
处置顺序：限 Σ 采样率 → `analog_input_math` 单独 -O1 → 降最大档位，不得丢样本。

## 8. 启动、停止与故障安全

```c
log_init(); board_init();            /* log 必须先于 board；board 末尾等 300 ms */
QF_init(); QActive_psInit(...); QF_poolInit(...);
dip_code = 0U;
if ( dip_switch_read(dip_switch_board_get_device(), &dip_raw) == DIP_SWITCH_OK ) {
    dip_code = (uint8_t)dip_raw;
}
modbus_ao_ctor(&modbus, modbus_slave_board_get(),
               modbus_slave_board_config(), dip_code);  /* 打开参数数据库 */
for ( i = 0U; i < BOARD_CHANNEL_COUNT; ++i ) {
    channel_ao_ctor(&channels[i], i, analog_input_board_get(i));
}
cold_junction_ao_ctor(&cold_junction, tmp75_board_get_device());
QActive_start(channels...);  /* prio 2..9，先完成订阅 */
QActive_start(&modbus);      /* prio 11：初始转换内 load_all + 发布 CONFIG_SET_SIG */
QActive_start(&cold_junction); /* prio 10：首拍 CJC 晚于全部订阅者 */
QF_run();
```

1. **订阅者先于发布者**：AoModbus 初始转换（`QActive_start` 内、`QF_run` 前）加载并发布
   `CONFIG_SET_SIG{ch,cfg,cal}`；8 通道先启动并在各自初始转换订阅。向未启动对象投递由
   `QActive_post_` 断言兜底。
2. **参数库在构造内打开**：`param_store_open()`（内部 `fdb_kvdb_init()`）失败令
   `store.db_ok=0` → b3、后续提交恒 EX 04。
3. prioSpec 一律 `Q_PRIO(prio, 0U)`（QV 无抢占阈值，共享主栈）；SysTick 1 ms 经
   `QTIMEEVT_TICK_X` 接入（`board/src/board.c`）。
4. `modbus_slave_start()` 在 Serving entry 执行；启动前基址已加载。板级构造、拨码 300 ms
   等待/单次采样与 `dip_code` 注入见 `README.md`；`callbacks.address` 合成 `base + dip_code`，
   不访问 GPIO；运行中拨动拨码不生效。
5. 停止与故障安全：生产固件无正常停止路径（QP 未启用活动对象停止 API）。断言
   `Q_onError` RTT 直写后停机；合法外部异常（Flash 写失败、TMP75
   失效、SIG24131 IO 错、断线）走状态机恢复。掉电安全由 FlashDB 分阶段写 + CRC + 上电恢复
   托管（`docs/ao/modbus_ao.md` §6）：配置写任意时刻断电只可能得到旧值或完整新值。

## 9. 可观测性与验证

- 日志只输出 L1 关键事件，严禁采样值/滤波中间量/统计窗观测日志；异常现场 `Q_onError`
  RTT 直写（ISR 安全），不使用 QS/QSpy；日志点见 `docs/ao/*.md`，链路见 `README.md`。
- 宿主测试 6 个纯逻辑可执行（`tests/run_host_tests.ps1`，默认 `fast`，两层等价）：
  `test_reg_map`、`test_config_validate`、`test_analog_input_convert`、`test_channel_cal`、
  `test_channel_filter`、`test_channel_filter_disabled`；只链接纯逻辑源码，不链接 QP/C 或
  FlashDB（详见 `AGENTS.md` 验证改动）。
- 板上测试固件 `board_test`（独立 target，switch target 构建/烧录）：驱动层 RTT 命令树
  六用例 + 主菜单 `addr` 诊断，手册 `board_test/README.md`。
- 上板验证清单（细节见各 AO 文档与 `docs/manual/modbus_registers.md`）：
  - Modbus 写事务全路径（含寄存器 80；EX 00=已固化 / 03 整帧拒绝 / 04+b1）、掉电循环
    （旧值或新值）、8×100 Hz 压测低水位与应答时序；
  - 断线注入（TC 2 / PT100 3、4、5）与恢复、冷端失效 ≤3 s（3 拍）内 b0 与恢复；
  - 拨码 0..7 与基址合成/边界/旧值 >240 加载失败、采样失败按码 0、运行期拨动不变及复位
    生效、`board_test addr` 实时诊断、升级地址偏移；
  - 校准：解锁/复位锁定、四槽写回与复位生效、frontend 读数、锁定下写校准 EX02、锁定下读
    校准/前端成功（含 0..209、0..42 跨跨度读）、校准损坏 b2、返修单通道写与未装配 SKU 的
    EX02、写 cal → 改配 → 未复位仍旧值 → 复位后新值。
