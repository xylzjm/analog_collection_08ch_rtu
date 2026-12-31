# AGENTS.md

面向 AT32F421C8T7 的 8 通道模拟量输入 RTU 固件（4-20 mA、0-10 V、PT100、热电偶）：
Cortex-M4，120 MHz，可用 Flash 60 KB，SRAM 16 KB。C99、armclang（AC6）、microlib、
QP/C 8.1.3（QV 内核）。EIDE 是唯一构建系统——不存在 Makefile、CMake、CI、lint 或类型
检查步骤。

## 先读这些

- `README.md`：板级与构建参考（启动顺序、时钟/中断、引脚、硬件要点、日志、FlashDB/FAL、
  QP 移植与断言）。
- `docs/qp-application-design.md`：应用层总体设计（AO 划分、事件契约、数据模型、容量、启动）。
- `docs/ao/*.md`：各 AO 状态机、事件、日志点与验证要点。
- `docs/component/reg_map.md`、`docs/component/channel_rules.md`：纯模块契约。
- `docs/manual/modbus_registers.md`：用户寄存器手册；`board_test/README.md`：板上测试手册。
- 设计行为变化时同步更新对应文档；源码注释只保留简短 Doxygen `@brief` 行。
- 文档与源码均为 UTF-8 无 BOM。文档使用 CRLF；源码保留各文件原有换行（多数 CRLF，少数
  LF，不要跨文件统一）。这个 Windows shell 会破坏非 ASCII 输出，判断编码要看字节。

## 依赖与工作区

构建读取既不随仓库提供、也不是子模块的兄弟目录：`../library`（sig24131、tmp75、
dip_switch、analog_input、i2c_soft、modbus_slave）与 `../middleware`（qp、SEGGER RTT、
EasyLogger、flashDB/FAL）。多根工作区文件已加入这两个目录；缺少它们无法编译。它们是普通
目录，不是 git 仓库，改动不会被本仓库跟踪。

## 构建与烧录

- 只能通过 EIDE 构建：VS Code 任务 `build`/`rebuild`/`clean`/`flash`/`build and flash`，
  或项目 uid `2b2c107904df4cdb1e97e57d6947db29` 的 EIDE MCP 工具（`rebuild` 是可靠全量
  检查）。
- EIDE 工程有两个 target：`prod`（生产固件）与 `board_test`（板级测试固件）；硬件固定新板
  引脚映射。用 EIDE 切换 target 后构建/烧录，不手工改 `excludeList`；宏与编译集在
  `.eide/eide.yml` 显式定义。
- 体积受 60 KB Flash 与 16 KB SRAM 约束。两个 target 使用 `-O1`；`-O0` 下完整 QP 运行时
  加 FlashDB KV 层会超出 60 KB Flash。ROM 余量稀缺，不维护基线数字，实时占用与余量以
  链接器输出为准，超区由链接器硬门拦截。
- 烧录绝不要整片擦除：最后 4 KB（`0x0800F000..0x0800FFFF`）存放 `fdb_kvdb` 参数分区，
  ROM 只链接到 60 KB（`0xF000`）；整片擦除会清掉已固化配置与工厂校准系数。
- SKU 变体在 EIDE `defineList` 中定义 `BOARD_CHANNEL_COUNT=N`（1..8），未定义默认全部板位，
  范围由 `board/inc/board_config.h` 校验；该宏是“已装配通道数”的唯一名字。两个 target 的
  define 列表都定义 `AT32F421C8T7`，默认均未定义 `BOARD_CHANNEL_COUNT`（全部 8 位置）。
  未焊接位置地址返回 EX 02；KV 键保持 8 位置布局。宿主测试不覆盖 SKU 变体，验证变体要编译
  对应固件 target 并在板上检查未焊接地址。
- `build/` 已 gitignore 且经常过期；不要把 `build/Debug/*.lnp`、`*.map`、`.obj` 当作当前
  文件列表，先重新构建。`build/Debug/compile_commands.json` 每次构建重新生成供 clangd
  使用。手工修改 `.eide/eide.yml` 后必须 `eide_reload` 再构建。

## 添加源文件

- `.eide/eide.yml` 显式列出每个文件（`srcDirs: []`），两个 target 再通过各自
  `excludeList` 选择编译集。新增 `.c` 必须显式注册进工程文件列表（虚拟文件夹）并归入相关
  target，否则会被静默排除；在 EIDE UI（或 YAML）中注册后必须 `eide_reload` 再构建。
- 切换测试/生产固件用 EIDE switch target，不手工改 `excludeList`。
- `incList` 顺序有实际作用：`board/ports/easylogger` 必须排在
  `../middleware/EasyLogger/easylogger/inc` 之前，否则模板 `elog_cfg.h` 遮蔽板级配置。
- `.eide/eide.yml` 把 `board/ports/flashdb` 写成小写，而实际目录是 `board/ports/flashDB`；
  Windows 无害，区分大小写的宿主上会出错。

## 生成代码与厂商代码

- `board/vendor_wk/project/` 由 `board/vendor_wk/vendor_wk.ATWP` 驱动生成，`.pack/` 是
  AT32F421 器件包；保留英文版权声明、生成注释与 MS 风格格式。
- `board/vendor_wk/project/` 下没有手工修改：DE、USART1、TMR14、TMR6 延时基准都在 `.ATWP`
  中，重新生成结构上安全；板级移植层拥有自己的外设前置条件（所有权注释见
  `board/src/modbus_slave_board.c`）。
- 生成代码只初始化 I2C_SDA/SCL 与 USART_DE，不含 COM/CV/nCS/SW_ADDR 宏，也不使能
  GPIOB/C/F 时钟；这些引脚与标签定义在 `board_pinmap`，`board_pinmap_init()` 负责
  GPIOA/B/C/F 时钟及 COM/CV/nCS/地址拨码输入初始化（`board_init()` 与 board_test 的
  `bt_idle_all()` 调用）。`dip_switch_board` 只做驱动适配：`ctor()` 注入 `read_pin()` 并
  构造固定 3 路驱动，不读 GPIO、不校验绑定；需要码时调用方直接 `dip_switch_read()`。
  `board_init()` 在 `i2c_soft_probe` 后、`analog_input_board_ctor_all()` 前调用
  `dip_switch_board_ctor()`，末尾 `TMP75_SETTLE_WAIT_MS` 300 ms 覆盖拨码 RC，随后 `main()`
  首次采样，无需额外 5 ms；board_test 的 `bt_idle_all()` 用局部 `BT_DIP_SETTLE_WAIT_MS`
  等 5 ms，`addr` 实时读码并经 `board_pinmap_addr_switch_level()` 显示电平，不锁存。
  板级固定新板映射；旧板硬件停用，旧引脚定义以 `#if 0` 留档于 `board/src/board_pinmap.c`。
  地址拨码输入 PC13/PB8/PB7。
- 厂商 `main.c` 与 `at32f421_int.c` 不属于构建；入口 `app/main.c`。中断处理函数位于板级：
  `SysTick_Handler` 在 `board/src/board.c`，`USART1_IRQHandler`/`TMR14_GLOBAL_IRQHandler`
  在 `board/src/modbus_slave_board.c`。

## 应用层

- 满载板 10 个活动对象：每个已装配位置一个 AoChannel（优先级 2..9），AoColdJunction 10，
  AoModbus 11；纯模块 `reg_map`、`channel_rules`、`channel_filter` 与持久化模块
  `param_store`。AO 一文件一对 `*_ao.h/.c`，`app.h` 存放共享词汇；`param_store` 不参与事件
  通信。QV 协作：AO 间永不抢占，ISR 只投递事件，SysTick（1 ms）是 QP 时间事件与
  `board_tick_get()` 唯一节拍源。AO 间只经事件，被动模块不回调 AO；`on_frame_received` 经
  `FRAME_SIG` 路由到 `modbus_slave_advance()`。通道索引在应用层与板级 API 都从 0 开始。
- 采样链：`do_sample()` 先经 `channel_filter` 滤码值（`CHANNEL_FILTER_WINDOW` 默认 3、必须
  正奇数否则 `#error`，参数单一出处 `channel_filter.h`），再经 `analog_input_convert()` 完成
  raw→M→工厂 k/b→工程量，AO 再施加用户 `cfg.gain/cfg.offset` 并检查有限；M 由
  `analog_input_convert_frontend()` 单独计算；失败发布状态 8 与规范 NaN。改配复位滤波并
  重算 α。先检后测、改配隔离与状态机细节见 `docs/ao/channel_ao.md`。
- AoModbus 拥有类型化镜像、保持寄存器写事务（校验→带回读验证的同步提交→镜像→发布）、从站
  组装、地址合成与故障字；读取编码/写定位/候选合并委托 `reg_map`，持久化委托
  `param_store`，边界校验由 `channel_rules` 的 `channel_cfg_validate`/
  `channel_cfg_addr_valid`/`channel_cal_identity`/`channel_cal_validate` 完成。镜像即变化
  检查快照。线上地址 = `dev/addr` 基址（1..240）+ 组合根上电采样锁存的 3 位拨码码（0..7）；
  寄存器 80 与 KV 只保存基址。`main()` 在 `board_init()` 后调用 `dip_switch_read()` 一次，
  将 `dip_code` 注入 `modbus_ao_ctor()`（失败传 0）；AO 只保存该值，`address()` 直接合成
  `base + dip_code`，不访问 GPIO；运行期拨动不生效；采样失败按码 0（非法基址按 1），不写
  存储、不置 b2/b3。
- 故障字与校准：b1 锁存写失败；b2/b3 每次读取由加载结果推导（`store.db_ok` 守卫、SKU
  掩码），须保持 `reg_map`/`modbus_ao` 推导语义。出厂校准默认锁定且仅存 RAM，复位自动锁定，
  无自动超时或重新锁定命令；81 读 0/1，单寄存器依次写固定魔数解锁（值见
  `app/modbus_ao.c` 与 `docs/ao/modbus_ao.md`），错误值重置步骤但回 EX 00、不置 b1；写跨
  80/81 或 81/82 回 EX 02，同范围读取合法。82..209 为四槽 k/b；**锁定只限制校准区写入、
  不限制读**（未解锁写触及 82..209 整帧 EX 02；FC03 读 0..209 与 FC04 读 0..42 放开跨跨度，
  仅越界与未装配区回 EX 02）。系数写仅接受解锁后单通道 16 寄存器块内连续子区间，保存
  `cal/chN` 并回读；成功写（含同值）清 b1 并置 `cal_ok_mask` 位，不发布事件、不重配通道；
  cfg/addr 只有实际固化成功才清 b1，同值免写 EX 00 不清。`active_cal[]` 启动加载时初始化，
  校准写只改维护镜像；`CONFIG_SET_SIG` 固定携带 active_cal，普通改配/同值重试不得提前生效，
  复位/重新上电才换新值。`cfg_ok_mask/cal_ok_mask` bit ch=1 表示已固化且可用，`cal_ok_mask`
  位为 0 是 b2 校准来源。限幅与损坏语义以 `docs/manual/modbus_registers.md` 为准。
- `param_store` 是唯一包含 `flashdb.h` 的生产编译单元，拥有 `fdb_kvdb` 单实例、KV schema
  （`cfg/ch0..7`、`dev/addr`、`cal/ch0..7`、`param_defaults` 共 17 行）与
  `param_read`/`param_commit`（写后无条件回读 + 长度/memcmp）；公开 `param_store_open()`、
  `param_store_load_*`、`param_store_save_*`（返回 `PARAM_STORE_COMMIT_OK/NO_CHANGE/ERR`）。
  它只做存储、加载值校验与回读验证，不更新 AO 镜像，不重复写事务已做的校验（收
  `current/current_ok` 快照做同值免写），加载路径复用 `channel_rules`，日志沿用 `modbus_ao`
  标签。`modbus_ao.c` 不包含 FlashDB 头文件，不做地址几何算术与编解码，只保留镜像、写事务
  （`holding_write()` 定位后分派 `write_dev/write_unlock/write_cfg/write_cal`）、启动加载
  （`load_all()` 维护 mask/active_cal）、事件、从站、地址与故障字。cal 随 cfg/dev 进默认表
  并预写 identity，KV 值直接为 32 B `ch_cal_t` 无头字段。持久化写语义无宿主覆盖，需上板
  验证：寄存器 80 的 KV 提交、地址加载故障恢复、拨码采样失败回退、真 Flash 写失败/掉电与
  “写 cal → 改配 → 未复位仍旧值 → 复位后新值”的复位生效；宿主测试不链接 FlashDB，无设备/
  存储假件。
- `CFG_APPLIED_SIG` 由 AoChannel 发布、AoModbus 记账 `config.applied_mask`；原配置写入成功
  直接发布 `CONFIG_SET_SIG{ch,cfg,cal}`；运行期校准写只更新镜像与 KV，复位生效。AO 经构造
  注入获取生命周期型设备对象，不保存板级单例指针或硬件绑定；AO 负责组装配置、构建核心并
  打开参数数据库。启动顺序：通道、AoModbus、AoColdJunction；订阅在各 AO 初始迁移完成，
  启动加载与发布在 `QF_run()` 前于 AoModbus 初始迁移运行（见 `docs/qp-application-design.md`
  §8）。

## 硬性不变量

- `log_init()` 必须先于 `board_init()`，否则其中的 `elog_error()` 诊断丢失。中断上下文不得
  打日志（`elog_port_output_lock` 为空）。
- 日志分层：生产固件只输出 L1 关键事件——`channel_ao` 只允许配置生效/失败、量程变更、
  通道故障进入/清除/切换；`cold_junction_ao` 只允许传感器读失败/连续失败无效/恢复；
  `modbus_ao` 维持既有日志，`param_store` 沿用 `modbus_ao` 标签，不新增标签；`board` 仅
  初始化与故障诊断。严禁采样路径输出采样值、滤波中间量或统计窗等观测日志；未经用户明示
  不得新增观测类日志。
- 参数数据库由 `app/param_store.c` 拥有，在 `modbus_ao_ctor()` 中经 `param_store_open()`
  打开（早于 `QActive_start()`/`QF_run()`）；`main.c` 只移交板级从站存储、平台半配置与
  上电采样 `dip_code`。打开失败令 `store.db_ok=0`（b3），之后提交恒 EX 04。`cal/ch0..7`
  默认表预写 identity；缺键、CRC 坏键及可读损坏回退 identity 并清 `cal_ok_mask` 位，成功
  重写置位；CRC 坏键与缺键同走不可查找路径但均置 b2（详见 `docs/ao/modbus_ao.md`）。
- 临界区只能通过 `board_critical_enter()`/`board_critical_exit()`（`board/inc/board.h`）；
  嵌套计数器与 QP 共享，QP 通过 `board/src/board.c` 强符号
  `QF_crit_entry_`/`QF_crit_exit_` 进入。不要添加 `__disable_irq()`、第二个 QP 移植层或
  本地嵌套计数器；违规在 `Q_onError` 中以 110/111 陷入。临界区用 PRIMASK 屏蔽全部中断
  （未启用 `QF_USE_BASEPRI`），包括软 I2C 位延时。
- 断言使用 `Q_ASSERT`/`Q_onError`；`Q_onError` 直接写 RTT，ISR 中安全。FlashDB 与
  EasyLogger 断言已桥接到它。
- `FDB_WRITE_GRAN`（8）是唯一来源：FAL 移植层由它构造 `fal_flash_dev.write_gran`，手工
  改不一致会静默破坏 KV 布局。
- USART1 9600 8N1；`modbus_slave_board.c` 用 `BOARD_MODBUS_BAUDRATE`（`board_config.h`，
  唯一归属地）给核心提供波特率，生成的 `wk_usart.c` 初始化字面量必须一致。
- USART1 与 TMR14 共享抢占优先级 5，彼此不得互相抢占；Modbus 收/发缓冲各 256 B；TMR14
  以 10 us 计数。
- 地址回调保证线上地址 1..247；生产固件无正常停止路径（QP 未启用活动对象停止 API）。

## 校验纪律（避免过度防御）

- 校验只在真正的边界做一次：外部数据、FlashDB/KV 读入、协议参数与公共回调入参、硬件/驱动
  返回值与初始化错误、测试命令的用户输入。边界已明确处理的同一条件不在下游重复判断。
- 文件内 `static` 函数若可由当前调用点证明不变量成立，应信任调用方，不重复做 NULL、范围或
  状态检查，也不为不可达路径添加“万一”分支。用简短契约或注释说明不变量；编译期关系优先
  `Q_ASSERT_STATIC`，装配缺陷沿用 `Q_ASSERT`/`Q_ERROR`。
- 依赖 IEEE 有序比较判断 NaN/Inf 的代码，在未重新论证比较语义、编译选项和错误码前不得启用
  fast-math/finite-math 优化。
- 若违反不变量必须产生产品定义的异常码或安全降级，保留实际边界处理，不能为了减少检查删除
  恢复路径、故障位或必要日志。例如 `holding_write()` 已由
  `reg_map_holding_write_locate()` 保证范围、单通道块与锁定，四个处理函数只做值语义校验
  （`channel_cfg_validate`/`channel_cfg_addr_valid`/`channel_cal_validate`）与
  `param_store_save_*`，不重复范围检查；写事务已校验地址基址时 `param_store_save_addr()`
  不重复基址校验，但保留数据库不可用时回 EX 04 的路径。
- 影响协议可达性的最终出口安全兜底必须保留：地址回调保证线上地址 1..247，拨码采样失败按
  码 0、非法基址或加载失败按设计回退，b2/b3 与 SKU 掩码语义不变；公共 API 已承诺的
  NULL/越界返回值及 KV 读入校验不得删除。
- 删除任何检查前先核对全部调用点，证明当前路径值/状态已获保证且可观察行为、错误码和故障
  语义不变；无法 100% 证明的检查列为“待定”并报告，不自行删除。

## 验证改动

验证链：EIDE rebuild 成功（链接器超区即失败；不维护 ROM/RAM 基线数字）＋触发表要求时宿主
测试全绿＋改动代码符合 `.clang-format`（见「风格」）。

1. 构建：EIDE 切换到对应 target 后 `rebuild`（`prod`/`board_test` 按改动范围选择；涉及
   `board/` 共享驱动或 `board_pinmap` 时两个 target 都应通过）。
2. 宿主测试：仓库根运行 `pwsh tests/run_host_tests.ps1`（`-Suite fast|full`，默认 `fast`；
   `-KeepExe` 保留可执行文件；`-Clean` 清空共享对象缓存）。gcc 须在 PATH 上，脚本回退
   `C:\Users\HP\mingw64\bin\gcc.exe`，否则抛错。脚本逐个编译运行测试，打印
   `N checks, 0 failures` 与编译/运行耗时；新增测试必须加入 `$tests` 表并标注 `Suite`。
   共享对象只编译一次进 `build/host/obj/`（`-MMD -MP` 按时间戳失效），每个测试只编译自己的
   TU 并链接共享对象。改脚本编译选项、包含路径或 Extra 后必须 `-Clean`（缓存键不含编译
   选项，旧对象/旧 exe 不会自动失效，不清理会假通过）。
   - 分层：`fast` 是全部 6 个纯逻辑可执行，也是日常门禁；`full` 当前与 `fast` 等价（保留
     参数兼容既有调用）。
   - 触发表（多域取并集；拿不准一律 `full`）：

     | 改动路径 | 跑什么 |
     | --- | --- |
     | `app/reg_map.*` | `-Suite fast`（`test_reg_map`） |
     | `app/channel_rules.*` | `-Suite fast`（`test_channel_cal`＋`test_config_validate`） |
     | `app/channel_filter.*` | `-Suite fast`（`test_channel_filter`＋`test_channel_filter_disabled`） |
     | `board/inc/analog_input_convert.h`、`../library` 的 analog_input_math | `-Suite fast`（`test_analog_input_convert`） |
     | `app/**` 其余（AO、`app.h`、`main.c`、`param_store` 等） | EIDE `prod` rebuild＋上板验证；宿主无覆盖 |
     | `board/inc`、`board/src/**`、`board/ports/**`（含 `board_config.h`） | EIDE 相关 target rebuild＋上板验证；宿主无覆盖 |
     | `board_test/**` | EIDE `board_test` rebuild＋上板验证（见 `board_test/README.md`） |
     | `board/vendor_wk/**` 生成代码 | EIDE rebuild |
     | `docs/**`、`README.md`、`AGENTS.md`、纯注释 | 不跑 |
     | `tests/**`、`run_host_tests.ps1` | `-Suite full` |
     | `../middleware/qp/**`、`../library/**` | 对应固件 target rebuild；若触达纯逻辑测试再加 `-Suite full` |
     | 发版/合并前/拿不准 | `-Suite full`＋全部 target rebuild |

   - 一句话纪律：只改纯逻辑模块 → `-Suite fast`；改测试装置/发版/拿不准 → `-Suite full`；
     涉及 `app/`、`board/`、`board_test/` → 对应 target rebuild＋上板验证；只改文档/生成代码
     → 按上表处理。
   - 宿主 6 个纯逻辑可执行全部位于 `tests/`（扁平），均属 `fast`：`test_reg_map`（纯映射、
     读取编码、写定位/候选合并）、`test_config_validate`（配置校验+归一化与基址校验，含失败
     不改入参）、`test_channel_cal`（限幅、KV 布局与事件尺寸）、`test_analog_input_convert`
     （仅头文件纯数学公式与 `corrected` 分派，对照电气锚点，不链接 QP/板级单元）、
     `test_channel_filter`（滤波纯模块：毛刺抹除、阶跃落定、α 边界、量化界、复位重填、仿射
     交换性）、`test_channel_filter_disabled`（同一源以 `-DCHANNEL_FILTER_ENABLE=0` 编译的
     直通变体）。`tests/` 只链接纯逻辑源码，不链接 `param_store`（FlashDB），无 QP 宿主
     端口、设备假件或 FlashDB 桩；不在 EIDE 构建内，不影响 ROM/RAM，也说明不了目标板时序。
   - 板上测试固件只有 `board_test/`（驱动层 RTT 命令树六用例，手册
     `board_test/README.md`），EIDE 独立 target，烧录切换用 switch target，不手改
     `excludeList`。
3. 脚本对每个测试打印 `N checks, 0 failures` 并报告编译/运行耗时。
4. `../library` 中的纯逻辑代码在 `<module>/test/*.c` 下有自包含宿主测试（`main()` 加一个
   `CHECK` 宏，不参与固件构建），不属本仓库测试集，无自动入口；目前有
   `analog_input_math`、`i2c_soft`、`modbus_slave`、`tmp75` 四组，可按需用宿主 gcc 单独
   编译运行。

## 风格

- `.clang-format`：基于 Microsoft，`ColumnLimit: 0`（不自动换行），4 空格缩进，
  `if ( x )`/`while ( x )` 括号内留空格，`int* p`，函数左花括号独占一行。clang-format 不在
  PATH 上，随 VS Code C/C++ 扩展安装（当前为 `ms-vscode.cpptools-1.35.6-win32-x64` 下的
  `LLVM/bin/clang-format.exe`）。
- 由于 `ColumnLimit: 0` 不会自动折行，格式化前必须手工把过长行断开（约 100 列显示宽度）。
- section banner 三行统一 80 列（上、下两条 `/*---...---*/` 与中间标题行均按 80 列对齐）。
- 状态 handler 的 switch case 采用单出口风格：分支内只赋 `status`，不在 if 分支
  early break/return，末尾统一 break（与 QP/QM 示例同形）。
- 空指针统一写 `NULL`，不写 `(void*)0`；需要时显式包含 `<stddef.h>`。
- 格式化范围是 `app/`、`board/inc`、`board/src`、`board/ports` 与 `tests/`；豁免
  `board/ports/qp/`（QP 上游风格）；`board/vendor_wk/`、`RTE_Components.h` 等生成文件保持
  原样。
- 源码注释与文档一律简体中文；许可证/版权声明、厂商生成的代码与 QP 配置向导标记保持英文。
  源码文件 UTF-8 无 BOM，并按文件保留 CRLF/LF。公开函数写 Doxygen
  `@brief`/`@param`/`@return`；结构体成员用 `/**< */`；不使用 `//`。
- 提交标题使用 `type(scope): summary`（如 `feat(board):`、`fix(ports):`）；检出在
  `develop` 分支上。绝不提交 `build/`。
