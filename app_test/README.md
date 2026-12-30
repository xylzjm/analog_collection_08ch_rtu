# app_test 应用层逐 AO 隔离测试固件

`app_test` 是 EIDE 的独立构建目标，入口为 `app_test/main.c`。它把应用层活动对象（`AoModbus`、`AoColdJunction`、`AoChannel`）编译进同一个镜像，通过 SEGGER RTT 通道 0 的命令行按上下文逐个测试：启动时只运行菜单对象 `AoTestMenu`，不启动任何被测 AO；进入某个 `*_test` 上下文才构造并启动该上下文对应的被测 AO；`exit`（或 `back`）停止被测 AO 并清理后回到主菜单。

调度保持生产固件原样：原生 `QF_run()` 与 QV 协同内核不修改，SysTick 1 ms 节拍驱动 QP 时间事件。启动顺序遵守生产硬不变量：`log_init()` 先于 `board_init()`，随后 `QF_init()`、订阅表与事件池初始化，再启动 `AoTestMenu`。运行期命令与输出全部为英文 ASCII。

## 日志分层

- **L1 结果层（生产固件编译）**：`channel_ao` 仅在配置生效成功（量程变化在行内 old->new 字段体现）/失败、通道故障状态进入/退出/切换时输出 `elog_*`；`cold_junction_ao` 仅在传感器读失败、连续失败达到无效阈值、恢复时输出；`modbus_ao` 保持既有日志。不输出采样值、统计窗或其他高频观测日志。
- **L2 轨迹层（仅 app_test 编译）**：每次进入上下文都重跑被测 AO 的 ctor；钩子安装在 ctor 之后、`QActive_start()` 之前（`QActive_start()` 不改写 vptr）。钩子捕获原厂虚表指针，复制 `init`/`isIn`/`getStateHandler`，把 `dispatch` 替换为三通函数。三通先取分发前状态，调用原虚表分发，再取分发后状态并打印一行轨迹：
  - 状态变化：`<label>:<短信号>:<from>-><to>`
  - 未变化：`<label>:<短信号>@<state>`

状态名由 `#ifdef APP_TEST` 名表提供（生产编译剔除）；轨迹短名 `CFG=CONFIG_SET_SIG`、
`APPLIED=CFG_APPLIED_SIG`、`BREAK=BREAK_WINDOW_SIG`、`TXDONE=TX_DONE_SIG`、
`TXTIME=TX_TIMEOUT_SIG`、`ABORT=DETECT_ABORT_SIG`，其余为同名去 `_SIG` 形式。
轨迹内容和每次 dispatch 的覆盖不变，仅合并打印调用并缩短文案。

## 主菜单命令

```text
help                         列出主菜单命令
modbus_ao_test               进入 modbus_ao_test（只启动 AoModbus）
cold_junction_ao_test        进入 cold_junction_ao_test（只启动 AoColdJunction）
channel_ao_test              进入 channel_ao_test（零通道启动）
```

通用约定：

- 通道号从 0 开始，范围 `0 .. BOARD_CHANNEL_COUNT-1`（默认 8 个板位）。
- 进入任意 `*_test` 上下文后：`help` 打印该上下文子命令，`exit` 或 `back` 停止全部被测 AO 并返回主菜单。
- 未知命令输出 `unknown: ...`，参数错误输出 `bad args (help)`。
- 行缓冲 128 字节，只接受以 CR/LF 结尾的完整行；超长行整体丢弃并报错。RTT 下行由 `AoTestMenu` 的 10 ms 时间事件轮询（不自建调度循环）。
- 事件注入按 `app.h` 事件契约构造负载：`CONFIG_SET_SIG`/`MEASURE_SIG`/`CJC_SIG`/`CFG_APPLIED_SIG` 从与生产相同的事件池分配并发布，`FRAME_SIG`/`TX_DONE_SIG`/`TX_TIMEOUT_SIG`/`SAMPLE_SIG`/`SETTLE_SIG`/`BREAK_WINDOW_SIG`/`TICK_SIG`/`DETECT_ABORT_SIG` 使用静态事件（其中 `DETECT_ABORT_SIG` 为生产 AO 自投、无手动注入命令）。

## 上下文清理与隔离

每个上下文的 `leave`（由 `exit`/`back` 触发）执行：

1. 停止硬件生产者（`modbus_ao_test` 调用 `modbus_slave_stop()`，关闭从站核心与 USART1/TMR14 线路活动）；
2. 显式撤防该 AO 的全部 `QTimeEvt`，并等待 2 个 SysTick 节拍让 QP 时间事件列表完成摘链（QP 的 `QTimeEvt_disarm()` 只置 `ctr=0`，实际摘链在下一次 tick）；
3. 抽干 AO 事件队列（`QActive_get_()` + `QF_gc()`），回收池事件；
4. 调用 `QActive_stop()`：退订全部信号、清 readySet 位、从活动对象注册表注销并失效状态；
5. 用 `QEQueue_init()` 重置队列存储，确保下一个被测 AO 不受残留污染。

QP 8.1.3 原厂 `QActive_stop()` 的语义只包含退订、清 readySet 位和注销，**不撤防时间事件、也不清空事件队列**；因此上面前三步由 app_test 显式完成。`board/ports/qp/qp_config.h` 无条件定义 `QACTIVE_CAN_STOP`（对所有 target 生效），`board/ports/qp/qv_port.c` 在该宏下补齐了与原厂 QV 端口一致的 `QActive_stop()` 实现；生产固件无正常停止路径，不调用停止 API。上板 stop 清理语义实测待做（bring-up 观察项）。

## channel_ao_test —— 逐通道 AoChannel

进入上下文时不启动任何通道，可用命令逐个或全部启动；`exit` 会停掉当前已启动的全部通道。

| 子命令 | 作用 |
| --- | --- |
| `ao start <n\|all>` | 构造并启动指定通道或全部尚未启动的通道（重复启动报错提示） |
| `ao stop <n\|all>` | 立即撤防定时器、清队列并停止指定通道或全部已启动通道 |
| `ao list` | 列出每个通道的 stopped/started 与当前状态名 |
| `config <ch> <tc\|pt100\|ma\|v> <tc_type> <rate> [lin_min lin_max offset gain]` | 发布 `CONFIG_SET_SIG`；`tc_type` 支持 0..7 或 b/e/j/k/n/r/s/t；`rate` 为 0..12；可选四个浮点字段默认 0 0 0 1 |
| `cjc <temp_c> <valid>` | 向已启动通道发布 `CJC_SIG` |
| `sample <ch>` / `settle <ch>` / `breakwin <ch>` | 向指定通道投递 `SAMPLE_SIG` / `SETTLE_SIG` / `BREAK_WINDOW_SIG` |
| `status <ch>` | 打印该通道当前状态名、故障状态字与生效配置类型/速率 |

`config` 生成的事件负载遵循 `ch_config_t` 归一化契约：非 TC 类型的 `tc_type` 置 `CH_TC_TYPE_NONE`，非线性类型的 `linear_min/max` 清零；`cal` 四槽为恒等系数。

TC/PT100 断线检测位于 Detecting 超状态，叶子状态名为 `checking`（一轮检查）和 `broken`（断线锁存，1 s 重检）；`detecting` 作为超状态名保留。`channel_ao_test` 的 L2 轨迹只打印状态迁移与信号名，不打印 `MEASURE_SIG.value/frontend`；真实通道故障发布的规范 NaN 需由完整应用固件注入真实故障后用 `mbpoll` FC04 读输入寄存器验证，本上下文不能断言发布值。

测试步骤与预期输出（以 0-10 V 线性通道为例，避免依赖传感器断线硬件状态）：

```text
channel_ao_test
channel_ao_test: no channel started (ao start <n|all>)
enter channel_ao_test (type help or exit)
ao start 0
ch0 started
config 0 v 0 2 0 10 0 1
inject CONFIG_SET_SIG ch0
ao list
ch0: started state=unconfigured
```

注入后由 QV 原生派发，轨迹与 L1 日志输出样例：

```text
ch0:CFG@unconfigured
I/channel_ao      ch0: config applied type=0->3 tc=255->255 rate=0->2 linear_min=0.00000->0.00000 linear_max=0.00000->10.00000
ch0:APPLY:unconfigured->settling
ch0:SETTLE:settling->measuring
ch0:SAMPLE@measuring
```

继续观察 3 s 断线窗口或手动注入：

```text
settle 0
posted settle to ch0
ch0:SETTLE@measuring
breakwin 0
ch0:BREAK:measuring->checking
ch0:ABORT:checking->unconfigured
```

示例为 0-10 V 线性通道，检测不被支持，Checking entry 的 `start_detection()` enable 失败后经自投 `DETECT_ABORT_SIG` 降级 `unconfigured`。对 TC/PT100 通道，若检查确认断线，`checking` 检查 OK 且非 NORMAL 后转 `broken` 锁存并每 1 s 重检（不采样、不 disable；`breakwin` 在 `broken` 下触发 `Broken -> Checking` 开始新一轮）；检查错误则先复位 `wire=NORMAL`，再 disable：成功回 `settling`→`measuring`，失败直接降级 `unconfigured`（不经 `DETECT_ABORT_SIG`）；恢复健康走同一 `OK+NORMAL` 路径（disable 失败同样直接降级 `unconfigured`，状态 0 随首拍测量上报）。断线/读失败等故障进入与退出由 L1 结果层在状态变化时打印（例如 `W/channel_ao      ch0: fault entered: tc_break`、`I/channel_ao      ch0: fault cleared: tc_break`），不会在每个采样拍或每次同状态重检重复打印。退出：

```text
exit
ch0 stopped
exit channel_ao_test
```

## modbus_ao_test —— AoModbus

进入上下文时构造 `AoModbus`（经 `param_store_open()` 打开 FlashDB 参数库、启动从站核心）并只启动该 AO。
每次 `enter` 都调用 `dip_switch_read(dip_switch_board_get_device(), &dip_raw)` 重新采样拨码，
失败按码 0，再把 `dip_code` 传入 `modbus_ao_ctor()`；AO 只保存该值，不访问 GPIO。
`board_init()` 在 `i2c_soft_probe` 后、`analog_input_board_ctor_all()` 前构造拨码驱动，
末尾 TMP75 的 300 ms 等待同时覆盖拨码 RC，因此测试进入无需额外 5 ms。
测试固件与生产的差异是：每次 `enter` 重新采样，而生产 `main()` 每次上电只采样一次。
`exit` 先 `modbus_slave_stop()` 再停 AO。

| 子命令 | 作用 |
| --- | --- |
| `frame` / `txdone` / `txtimeout` | 向 AoModbus 投递静态事件 `FRAME_SIG` / `TX_DONE_SIG` / `TX_TIMEOUT_SIG` |
| `measure <ch> <value> <status> [M]` | 发布原始 `MEASURE_SIG`（池 A）；第五参数为未校准前端量 M，省略时 0.0；value 与 M 均按输入原样注入，非 0 状态也可注入任意故障载荷以验证镜像透传；生产 AoChannel 负责非 0 状态规范 NaN；浮点解析不支持 `nan` 字符串 |
| `cjc <temp_c> <valid>` | 发布 `CJC_SIG` |
| `applied <ch> <0\|1>` | 发布 `CFG_APPLIED_SIG`（`0`=运行期降级清记账，`1`=配置已接受） |
| `dump <ch>` | 通过从站核心的保持寄存器回调读回并解码该通道配置块 |
| `input <ch>` | 通过从站核心的输入寄存器回调按新布局读回该通道 3 个寄存器（基址 = `ch*3`，+0..+1 测量值、+2 状态码），打印解码值、float32 位型与状态；本上下文只启动 AoModbus，可靠观察镜像构造初值（`status=1` + `0x7FC00000`）及手工 `measure` 注入后的镜像/寄存器透传，不产生真实 AoChannel 故障事件 |
| `status` | 打印 `db_ok`、`commit_failed`、解锁状态、cal 损坏掩码、地址基址、线上地址与设备故障字 |
| `writetest` | 执行配置写→读回用例并恢复测试前配置 |
| `unlock` | 依次写两个内部解锁魔数并打印两次写结果及 81 状态；不打印魔数 |
| `cal <ch>` | 经保持寄存器回调读取并打印该通道四槽 k/b；锁定与解锁状态都可读 |
| `calwrite <ch> <slot> <k> <b>` | 经保持寄存器回调写该槽的 4 寄存器校准记录（完整落在该通道 16 寄存器块内） |
| `frontend <ch>` | 经输入寄存器回调读取该通道未校准 M 的 float32 与位型；锁定与解锁状态都返回成功 |
| `caltest` | 自动检查锁定下写校准 EX02、锁定/跨跨度读成功、解锁序列、81 状态、四槽写/读回与恢复、错误码、active cal 不变及成功写标志 |

`measure` 发布的事件由 AoModbus 异步处理，而 `app_test` 菜单优先级高于 AoModbus；不要在同一批粘贴里紧跟
`measure` 执行 `input` 或 `frontend`，应逐行等待 `modbus:MEASURE@serving` 轨迹返回后再读，否则可能
读到旧镜像。`measure` 刻意保留原始故障载荷注入能力，不把非 0 状态自动改为 NaN；生产
AoChannel 的“状态非 0 ⇔ 工程值与 M 均为 NaN”仍需在完整应用固件上注入真实故障后，
用 `mbpoll` FC04 同时读取测量值寄存器与状态寄存器验证。原有输入区仍为 0..26（CHn 基址
`3*(n-1)`、冷端 24..25、故障字 26），`mbpoll` 可用一条 FC04 起始 0、数量 27 读完全部原有区；
`input <ch>` 只读单通道 3 个寄存器。`frontend <ch>` 读基址 `27+2*ch` 的 2 寄存器 M，
锁定与解锁状态都返回成功；FC04 读 0..42 的任意合法连续区间（含跨 26/27 系统区到前端区、
跨各前端通道块）同样不受锁定与跨度限制。

`writetest` 的验证项（上板写语义守护）：

1. 写一块合法 TC K / 50 Hz / offset=0.5 / gain=2.0 基线并逐字节读回；
2. 四个浮点校准字段（线性下限、线性上限、偏移、增益）分别注入 NaN、+Inf、-Inf，共 12 个非法候选全部应回 EX 03，且读回配置不变；再验证速率码 13 回 EX 03；
3. 向跨通道块边界（起始 0、数量 11）与单通道块末跨界（起始 9、数量 2）写均应回 EX 02，
   读回配置区不变；配置区 0..79 连续，单通道 10 寄存器块内的任意连续写入合法（整块与
   单寄存器子区间均已覆盖）；
4. 单寄存器写速率码（寄存器 1 写 2，10 Hz）应只改目标寄存器，其余字段逐字节保持；单寄存器写类型码（寄存器 0 写 8，PT100）应只改复合类型寄存器，其余字段逐字节保持；
5. 测试结束把通道 0 恢复为进入测试前的现场配置（以 `cfg_ok_mask` bit0 判断，若原本无有效配置则写回出厂默认 TC K 10 Hz），
   并读回校验；本测试只写通道 0 的配置块，不写其他通道的配置，也不写寄存器 80
   （地址基址不变，线上地址由基址与本次 enter 采样的拨码码合成）。

`caltest` 在数据库可用且 81 初始为 0 时运行，覆盖项如下：

1. 读 81=0；锁定下写校准表返回 EX 02、锁定下写 `81,count=2`（跨 81/82）也 EX 02；
   锁定下读校准表、读 frontend 及跨跨度读（起始 79、数量 3）均成功；解锁后跨跨度读
   （起始 80、数量 4）成功；
2. 第一魔数只记录步骤、错误值重置、第二魔数单独写入不解锁，完整两步后读 81=1；
3. 解锁后读取 frontend，并与当前 `modbus.telemetry.frontend[0]` 的编码一致
   （此前 `measure` 注入值或规范 NaN 均可）；
4. 对 CH0 四槽逐一写合法 k/b、读整块校验、检查成功写后 b1 为 0、CH0 cal_ok_mask bit0 为 1、
   applied_mask bit0 不变，再恢复原槽并读回；
5. 跨通道读取 82..209 校准区（CH0+CH1 共 32 寄存器，逐字节比对；读取不受锁定状态限制，
   锁定阶段的跨跨度读见第 1 条）；
   对 CH0 校准块内的连续子区间写入逐一验证：FC06 单字写、未对齐的 4 寄存器写、count=2 浮点子块写、多槽
   8 寄存器写与整通道 16 寄存器写，每次均校验镜像与线上回读一致，未写到的寄存器由
   读-改-写（RMW）保持原值；
6. 非法候选 k/b 超限、NaN 及单字 NaN 返回 EX 03 且状态不变（镜像、active cal、applied、
   cal_ok_mask 与 b1 均保持）；跨通道写（CH0 块末起 4 寄存器越入 CH1）返回 EX 02 且状态不变，
   解锁后写 `81,count=2` 这一锁定/解锁边界也返回 EX 02（锁定分支见第 1 条），
   错误写不重新锁定、原系数保持不变；
7. 检查四槽写入期间 active cal 快照保持不变，输出检查数与 PASS/FAIL，四槽原系数已恢复。
   本命令不主动注入先前 Flash 写失败或缺键/损坏 KV，因此只验证“成功写后标志为 0”，不声称覆盖
   强制 cal_ok_mask 清零或先前 b1 的故障恢复全过程。按加载契约，cal 缺键、CRC 坏键及可读损坏均会
   清 `config.cal_ok_mask` 对应位并置 b2，成功重写后置位。

若当前已经解锁，命令输出 `caltest: locked entry needed`。本测试固件可先 `exit` 再进入上下文，
重新构造 AO 以检查锁定分支；生产固件只有复位或重新上电才能重新锁定。没有显式重新锁定命令。

`caltest` 只直接检查 `active_cal` 未随校准写入改变，不能自动复位或观察完整 AoChannel 的换算输出。
完整应用固件的上板用例为：记录原 k/b 与工程值 → 解锁并写入非恒等的合法系数 → 改普通配置
（如采样速率或用户 gain）→ 确认未复位时仍按旧 k/b 换算 → 复位 → 确认新 k/b 生效；
另验证原配置同值重试也不会提前使用新系数。代码路径为：AoModbus 的校准写事务只更新
`config.cal[]` 维护镜像（固化经 `param_store_save_cal()`），`publish_cfg()` 的 CONFIG_SET
固定携带 `active_cal[]`；启动 `load_all()`（留在 AoModbus，内部经
`param_store_load_cal()` 读入）才把新加载值同时放入 `config.cal[]` 与 `active_cal[]`。

测试步骤与预期输出样例（逐行输入，待上一条输出/轨迹返回后再发下一条）：

```text
modbus_ao_test
modbus_ao_test: AoModbus started db_ok=1 addr_base=1 addr=1
enter modbus_ao_test
frame
modbus:FRAME@serving
input 0
ch0 in: value=nan bits=0x7FC00000 status=1
measure 0 12.5 0 12.0
modbus:MEASURE@serving
input 0
ch0 in: value=12.500 bits=0x41480000 status=0
cjc 25.0 1
modbus:CJC@serving
writetest
writetest start
writetest: 18 checks,0 failures PASS
caltest
caltest start
caltest: 45 checks,0 failures PASS
measure 0 12.5 0 12.0
modbus:MEASURE@serving
frontend 0
ch0 frontend: M=12.000 bits=0x41400000
dump 0
ch0 cfg type=0 tc=3 rate=2 lin_min=0.000 lin_max=0.000 offset=0.000 gain=1.000
status
modbus: db_ok=1 commit_failed=0 unlock=1 cal_ok=0xFF addr_base=1 addr=1 addr_ok=1 fault=0x0000
exit
exit modbus_ao_test
```

样例假定进入上下文时拨码全断开且采样成功，拨码码为 0，且默认 8 通道全部已固化可用，
因此 `cal_ok=0xFF`；少通道 SKU 的未装配对应位为 0。`addr_base` 是寄存器 80 保存的基址，
`addr` 是调用 Modbus 地址回调得到的线上地址；若本次 enter 采样拨码码为 `n`，则
`addr = addr_base + n`。在已构造的 AoModbus 实例中，运行期拨动拨码不改变 `addr`；
测试固件 `exit` 后再次 `enter` 会重新采样，生产固件每次上电仅由 `main()` 采样一次。
`board_test` 主菜单的 `addr` 属于独立测试固件，可实时查看引脚电平和码，执行时不锁存，
不能直接验证生产固件运行中“拨码不生效”的行为；生产地址需复位或重新上电重新采样。
拨码采样失败时 `addr` 静默退化为 `addr_base`（非法基址为 1），不写存储、不置 b2/b3。

`writetest` 只覆盖通道配置寄存器，不覆盖寄存器 80、地址加载故障恢复或拨码采样失败回退。

`writetest` 的 FlashDB 固化过程会附带既有 L1 日志，例如：

```text
I/modbus_ao       commit ok: cfg/ch0 (fdb 0)
```

## cold_junction_ao_test —— AoColdJunction

进入上下文时用板级 TMP75 设备构造一个带故障注入代理的 `tmp75_t`，启动 `AoColdJunction` 并只运行该 AO。代理默认透传到真实 TMP75；`fault on` 时所有 TMP75 传输返回 `TMP75_ERR_IO`，`fault off` 后恢复透传。

| 子命令 | 作用 |
| --- | --- |
| `tick [n]` | 向 AO 投递 n 次静态 `TICK_SIG`（默认 1，最大 32） |
| `fault on\|off` | 打开/关闭 TMP75 读失败注入 |
| `state` | 打印当前状态名、`err_cnt` 与 `have_reading` |

测试步骤与预期输出样例（真实 1 Hz 定时器仍会按时额外产生一条 `TICK_SIG`，不影响手动注入序列）：

```text
cold_junction_ao_test
cold_junction_ao_test: AoColdJunction started
enter cold_junction_ao_test (type help or exit)
state
cjc: state=sampling err_cnt=0 have_reading=1
tick
posted 1 TICK_SIG
cjc:TICK@sampling
fault on
tmp75 fault injection=on
tick 3
posted 3 TICK_SIG
W/cold_junction_ao sensor read failed (tmp75=-2)
cjc:TICK@sampling
cjc:TICK@sampling
E/cold_junction_ao sensor invalid after 3 consecutive failures
cjc:TICK@sampling
fault off
tmp75 fault injection=off
tick
posted 1 TICK_SIG
I/cold_junction_ao sensor recovered (previous errors=3)
cjc:TICK@sampling
exit
exit cold_junction_ao_test
```

## 典型测试顺序

1. `help` 确认固件运行与 RTT 命令通道正常。
2. `channel_ao_test` -> `ao list` 确认进入时零通道；`ao start 0` -> `config ...` 观察配置生效 L1 日志与 L2 状态轨迹 -> 手动注入 `sample`/`settle`/`breakwin`/`cjc` -> `ao stop 0` -> `exit`。
3. `cold_junction_ao_test` -> `state`/`tick` -> `fault on`/`tick 3` 观察失败与无效日志 -> `fault off`/`tick` 观察恢复日志 -> `exit`。
4. `modbus_ao_test` -> `frame`/`measure`/`cjc` 观察事件与镜像派发（`measure` 后待其轨迹返回再 `input <ch>`） -> `writetest` 验证写语义并恢复现场配置 -> 首次进入时 `caltest` 验证校准与恢复四槽 -> `frontend <ch>` 检查注入的 M -> `status` -> `exit`。
5. 返回主菜单后可直接进入下一个上下文；上一个 AO 已退订、撤防定时器、清空队列并注销。

## 构建与烧录提示

- EIDE 中切换到 `app_test` target 构建，输出位于 `build/app_test/`。该 target 显式注册 `app_test/` 下全部 `.c`，并预定义 `APP_TEST`（状态名表与 L2 轨迹层）；`QACTIVE_CAN_STOP`（QV 端口停止 API）已由 `board/ports/qp/qp_config.h` 对所有 target 无条件定义，不在 target 宏列表中。为保证测试固件装入 60 KB ROM，`app_test` target 单独使用 `level-image-size` 优化（生产 `prod` 仍为 `level-1`）；专属帮助、断言标签与 L2 轨迹已缩短并合并打印，命令与测试覆盖保持不变。
- 烧录时不要执行整片擦除：Flash 最后 4 KB（`0x0800F000..0x0800FFFF`）是 `fdb_kvdb` 参数分区，整片擦除会清掉已保存的参数与校准数据。
