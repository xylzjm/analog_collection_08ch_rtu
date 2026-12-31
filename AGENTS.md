# AGENTS.md

面向 AT32F421C8T7 的 8 通道模拟量输入 RTU 固件（4-20 mA、0-10 V、PT100、热电偶）：
Cortex-M4，120 MHz，可用 Flash 60 KB，SRAM 16 KB。C99、armclang（AC6）、microlib、
QP/C 8.1.3（QV 内核）。EIDE 是唯一的构建系统——不存在 Makefile、CMake、CI、lint
或类型检查步骤。

## 先读这些

- `README.md` 是板级设计参考：启动顺序、时钟与中断优先级、引脚复用、
  SIG24131/TMP75/I2C/Modbus 资源、日志链路、Flash 分区、QP 移植层与断言策略。
- 应用设计位于 `docs/`：`qp-application-design.md`（活动对象划分、事件契约、
  容量、设计理由）、`docs/ao/*.md`（每个活动对象一篇）、
  `docs/component/reg_map.md`（数据空间映射与写定位）以及
  `docs/component/channel_rules.md`（配置与校准规则纯逻辑）。
- 设计行为发生变化时，同步更新文档；源码注释只保留简短的 Doxygen `@brief` 行。
- 文档与源码均为 UTF-8 无 BOM。文档使用 CRLF；源码保留各文件原有换行（多数为
  CRLF，少数为 LF，不要跨文件统一）。这个 Windows shell 会破坏非 ASCII 输出，
  所以判断编码要看字节，而不是看打印出来的文本。

## 依赖与工作区

构建会读取既不随仓库提供、也不是子模块的兄弟目录：`../library`（sig24131、
tmp75、dip_switch、analog_input、i2c_soft、modbus_slave）与 `../middleware`（qp、
SEGGER RTT、EasyLogger、flashDB/FAL）。多根工作区文件把这两个目录都加了进来；缺少它们什么
都编译不了。它们只是普通目录，不是 git 仓库，因此那里的改动不会被本仓库跟踪。

## 构建与烧录

- 只能通过 EIDE 构建：VS Code 任务 `build`、`rebuild`、`clean`、`flash`、
  `build and flash`，或使用项目 uid `2b2c107904df4cdb1e97e57d6947db29` 的 EIDE MCP
  工具（`rebuild` 是可靠的全量检查）。
- EIDE 工程有三个 target：`prod`（生产固件）、`board_test`（板级驱动测试固件）、
  `app_test`（应用层逐 AO 隔离测试固件），硬件固定使用新板引脚映射。在 EIDE 中切换
  target 后构建/烧录，不再手工改 `excludeList` 切换测试与生产固件；各 target 的宏和
  编译集在 `.eide/eide.yml` 中显式定义。
- 构建体积受 60 KB Flash 与 16 KB SRAM 约束。`prod` 与 `board_test` 选择 `-O1`，`app_test` 选择
  `-Oz`（EIDE `level-image-size`）；`-O0` 下完整 QP 运行时加上 FlashDB KV 层会超出
  60 KB Flash。ROM 余量是稀缺资源；文档不再维护 ROM/RAM 基线数字，实时占用与余量以
  链接器输出为准，超区由链接器硬门拦截。
- 烧录时绝不要整片擦除：最后 4 KB（`0x0800F000..0x0800FFFF`）存放 `fdb_kvdb`
  参数分区，而 ROM 只链接到 60 KB（`0xF000`）。
- SKU 变体在编译期固定通道数：在 EIDE 预处理器宏（`.eide/eide.yml` 的
  `defineList`）中定义 `BOARD_CHANNEL_COUNT=N`（1..8）；未定义时默认
  全部板位，范围由 `board/inc/board_config.h` 校验。该宏是“已装配通道数”的
  唯一名字，板级与应用代码共用。三个 target 的 define 列表都定义 `AT32F421C8T7`，
  `app_test` 另加 `APP_TEST`；`QACTIVE_CAN_STOP` 由 `board/ports/qp/qp_config.h` 无条件定义（对所有
  target 生效）。三个 target 均未定义 `BOARD_CHANNEL_COUNT`，所以默认都是全部 8 个
  位置。未焊接的位置返回
  EX 02（ILLEGAL_DATA_ADDRESS）；KV 键保持
  8 位置布局。宿主纯逻辑测试不覆盖 SKU 变体；验证变体要编译对应固件 target 并在
  目标板上检查未焊接地址。
- `build/` 已被 gitignore 且经常是过期的。绝不要把 `build/Debug/*.lnp`、`*.map`
  或 `.obj` 当作当前文件列表——先重新构建。
  `build/Debug/compile_commands.json` 每次构建都会重新生成，供 clangd 使用。
- 手工修改 `.eide/eide.yml` 后必须调用 `eide_reload` 重新加载工程，再构建。

## 添加源文件

- `.eide/eide.yml` 显式列出每个文件（`srcDirs: []`），三个 target（`prod`/
  `board_test`/`app_test`）再通过各自的 `excludeList` 选择编译集。
  新增的 `.c` 必须显式注册进工程文件列表（虚拟文件夹）并归入相关 target；否则会被
  静默地排除在构建之外。在 EIDE UI（或 YAML）中注册后，必须 `eide_reload` 再重新
  构建。
- 切换测试/生产固件用 EIDE 的 switch target，不手工改 `excludeList`。
- `incList` 中的包含顺序是有实际作用的：`board/ports/easylogger` 必须排在
  `../middleware/EasyLogger/easylogger/inc` 之前，否则模板 `elog_cfg.h` 会遮蔽
  `board/ports/easylogger/elog_cfg.h`。
- `.eide/eide.yml` 把 `board/ports/flashdb` 写成小写，而实际目录是
  `board/ports/flashDB`。在 Windows 上无害，在区分大小写的宿主上会出错。

## 生成代码与厂商代码

- `board/vendor_wk/project/` 是由 `board/vendor_wk/vendor_wk.ATWP` 驱动的 AT32
  WorkBench 输出；`.pack/` 是 AT32F421 器件包。保留它们原有的英文版权声明与生成
  注释，以及 MS 风格格式。
- `board/vendor_wk/project/` 下没有任何文件带有手工修改：DE 引脚、USART1、TMR14
  以及 TMR6 延时基准都保存在 `.ATWP` 中，因此从它重新生成在结构上就是安全的。无论
  生成的初始化状态如何，板级移植层都拥有自己的外设前置条件（所有权注释见
  `board/src/modbus_slave_board.c`）。
- 生成代码只拥有 I2C_SDA/SCL 与 USART_DE 初始化，不再包含 COM/CV/nCS/SW_ADDR 宏，
  也不使能 GPIOB/C/F 时钟；这些引脚的绑定及对应标签字符串定义在 `board_pinmap`，
  `board_pinmap_init()` 负责 GPIOA/B/C/F 时钟及 COM/CV/nCS/地址拨码输入初始化
  （`board_init()` 与 board_test 的 `bt_idle_all()` 调用），并提供地址拨码绑定与实际
  电平访问接口；`dip_switch_board` 只做驱动适配：`ctor()` 注入 `read_pin()` 并构造固定 3 路驱动，
  不访问 GPIO、不校验绑定；`get_device()` 返回驱动对象，需要码时调用方直接 `dip_switch_read()`。
  `board_init()` 在 `i2c_soft_probe` 之后、`analog_input_board_ctor_all()` 之前调用
  `dip_switch_board_ctor()`；末尾 `TMP75_SETTLE_WAIT_MS` 的 300 ms 等待同时覆盖拨码 RC，
  随后 `main()` 首次采样，无需额外 5 ms。board_test 的 `bt_idle_all()` 用文件内局部常量
  `BT_DIP_SETTLE_WAIT_MS` 等 5 ms（为 addr 实时诊断采样等 RC 稳定）再构造驱动；
  `addr` 实时读取码并经 `board_pinmap_addr_switch_level()` 显示电平，不锁存。
  板级 COM/CV/nCS 固定使用新板映射；旧板硬件已停用，原旧板引脚定义以 `#if 0`
  保留在 `board/src/board_pinmap.c` 中供参考，不参与编译。地址拨码输入为 PC13/PB8/PB7。
- 厂商的 `main.c` 与 `at32f421_int.c` 不属于构建的一部分。入口点是 `app/main.c`；
  中断处理函数位于板级模块中（`SysTick_Handler` 在 `board/src/board.c`，
  `USART1_IRQHandler` / `TMR14_GLOBAL_IRQHandler` 在
  `board/src/modbus_slave_board.c`）。

## 应用层

- 满载板：10 个活动对象，每个已焊接位置一个 AoChannel，优先级 2..9，
  AoColdJunction 10，AoModbus 11，外加纯模块 `reg_map`（读取编码、写定位与候选合并）、
  `channel_rules`（`app/channel_rules.*`，配置校验+归一化、从站基址校验与工厂系数恒等/限幅/32 B `ch_cal_t`）、
  `channel_filter`（码值中值+EMA 滤波，中值窗口由 `CHANNEL_FILTER_WINDOW` 编译期配置
  （默认 3、必须为正奇数，否则 `#error`），参数单一出处
  `channel_filter.h`；`do_sample()` 内先滤码值，`analog_input_convert()` 经 `ops->convert`
  完成 raw→M→工厂 k/b→工程量，`context.gain/offset` 承载工厂 k/b，恒等 1/0。AO 随后施加
  用户 cfg.gain/cfg.offset 并检查有限，M 由纯 `analog_input_convert_frontend()` 单独计算；
  失败发布状态 8，不发布 Inf/NaN 成功结果；改配复位窗口并重算 α）。每个 AO 一个文件，QP/C
  示例风格：`app/channel_ao.*`、`app/cold_junction_ao.*`、`app/modbus_ao.*`；
  `app/app.h` 存放共享词汇（`ch_config_t`、信号、事件负载）。非纯的持久化模块
  `param_store`（`app/param_store.*`，持有 FlashDB 参数库与 KV 读写回读）也单列成对文件，
  不参与事件通信；“一文件一 AO”只约束活动对象。QV 是协作式的：
  活动对象之间永不抢占；ISR 只向各自的队列投递事件。SysTick（1 ms）是 QP 时间事件
  和 `board_tick_get()` 的唯一节拍源。
- AoModbus 拥有带类型的 Modbus 镜像、保持寄存器写事务（校验 -> 带回读验证的同步
  提交 -> 镜像 -> 发布）、从站组装、地址合成与故障字；读取编码、写定位与候选合并委托
  `reg_map`，持久化委托 `param_store`，边界校验
  委托 `channel_cfg_validate`/`channel_cal_validate`。镜像本身就是变更检查快照（没有独立的快照）。
  线上从站地址 = `dev/addr` 基址（1..240）+ 组合根上电采样并锁存的 3 位拨码码（0..7）；寄存器 80
  与 KV 只保存基址。`main()` 在 `board_init()` 返回后调用 `dip_switch_read()` 一次，将 0..7 的
  `dip_code` 注入 `modbus_ao_ctor()`，采样失败传 0；AO 只保存该值，`address()` 直接用
  `base + dip_code`，不包含 board 头、不访问 GPIO。运行期拨动拨码不生效，必须复位或重新上电。
  采样失败等效码 0，仅用基址（非法基址为 1），不写存储、不置 b2/b3。故障字：b1 是锁存的写失败；
  b2/b3 每次读取时由加载结果推导（`store.db_ok` 守卫、SKU 掩码）。
- 出厂校准是焊接后/返修后的工位维护能力，默认锁定且仅存 RAM，复位自动锁定，无自动超时或
  显式重新锁定命令。保持寄存器 81 读 0/1 表示锁定/解锁，单寄存器依次写固定魔数
  `0x4341`、`0x4C31` 解锁，错误值重置步骤但回 EX 00、不置 b1；写入跨 80/81 或 81/82 回 EX 02，
  同一范围的读取合法。
  `CH_TYPE_MAX=4` 标记四种输入类别数（非有效类型码），`CH_CAL_SLOT_COUNT` 由它派生。
  保持寄存器 82..209 为 CHn 基址 `82+16*(n-1)` 的四槽 k/b（TC/PT100/4-20mA/0-10V），
  输入寄存器 0..26 不变，27..42 为未校准前端 M。**锁定只限制校准区写入、不限制读**：
  未解锁时任何写入范围触及 82..209 整帧 EX 02；FC03 读 0..209 与 FC04 读 0..42 完全放开
  跨跨度（可跨配置/设备/解锁/校准边界、26/27 系统区与前端区及各前端块），锁定下同样放行，
  仅越界与未装配区回 EX 02。系数写仅接受解锁后
  单通道 16 寄存器块内的连续子区间（FC06/FC16、1..16 个寄存器、任意起点），保存 `cal/chN` 并回读，
  校准成功写（含同值）清 b1 并置 cal_ok_mask 位，
  不发布事件、不重配通道。`config.cfg_ok_mask/cal_ok_mask` 的 bit ch=1 表示已固化且可用，
  加载失败清位；cal_ok_mask 位为 0 是 b2 校准来源，成功重写置位。
  `active_cal[]` 在启动加载时与 `config.cal[]` 一起初始化，校准写只改维护镜像；
  CONFIG_SET 固定携带 active_cal，普通改配和同值重试也不得提前生效，复位/重新上电才换为新值。
  cfg/addr 只有实际固化成功才清 b1，同值免写 EX 00 不清。限幅与损坏语义以
  `docs/manual/modbus_registers.md` 为准。
- 持久化由 `app/param_store.*` 承担，它是唯一包含 `flashdb.h` 的生产编译单元，拥有
  `fdb_kvdb` 单实例、KV schema（键 `cfg/ch0..7`/`dev/addr`/`cal/ch0..7`、`param_defaults`
  默认表共 17 行）与 `param_read`/`param_commit`（写后无条件回读 + 长度/memcmp）。公开
  `param_store_open()`、`param_store_load_cfg/load_cal/load_addr` 与
  `param_store_save_cfg/save_cal/save_addr`（返回 `PARAM_STORE_COMMIT_OK/NO_CHANGE/ERR`）；
  它只做存储、加载值校验与回读验证，不更新 AO 镜像：保存路径不重复写事务已做的校验
  （收 `current/current_ok` 镜像快照做同值免写），加载路径在键边界复用
  `channel_cfg_validate`/`channel_cal_validate`/`channel_cfg_addr_valid`，日志仍用 `modbus_ao`
  标签。`modbus_ao.c` 不再包含 FlashDB 代码/头文件，也不做地址几何算术与块编解码细节，
  只保留镜像、写事务（`holding_write()` 先经 `reg_map_holding_write_locate()` 定位，
  再分派静态 `write_dev/write_unlock/write_cfg/write_cal` 调 `channel_cfg_validate`/
  `channel_cfg_addr_valid` 与 `param_store_save_*` 后更新镜像）、启动加载
  （`load_all()` 调 `param_store_load_*` 并维护 mask/active_cal）、事件、从站、地址与故障字。
  cal 随 cfg/dev 进入默认表并预写 identity，KV 值直接为 32 B `ch_cal_t`，无头字段。持久化
  写语义由板上 `app_test` 的 `modbus_ao_test`（`writetest`/`caltest`）在目标板上覆盖，但不模拟
  真 Flash 写失败/掉电，也不覆盖寄存器 80、地址加载故障恢复或拨码采样失败回退；
  `caltest` 只检查成功写后标志为 0 与 active_cal 不变，不强制先前写失败或损坏 KV，
  完整复位生效用例见 `app_test/README.md`。宿主纯逻辑测试不链接 FlashDB，也不再保留设备/存储假件。
- 应用结果以 `CFG_APPLIED_SIG` 传递（AoChannel 发布，AoModbus 记录
  `config.applied_mask`），提交成功的原配置写入直接发布 `CONFIG_SET_SIG{ch,cfg,cal}`：任何被动模块都
  不会回调活动对象；运行期校准写只更新镜像与 KV，需复位后生效。
- 活动对象通过构造函数注入获取各自的生命周期型设备对象：`main.c` 把板级单例传给通道和
  冷端构造函数，并把板级的从站存储与平台配置交给 `modbus_ao_ctor()`
  （`modbus_slave_board_get()` / `modbus_slave_board_config()`）。地址拨码由组合根上电采样
  一次，经 `dip_code` 构造参数注入 AoModbus；AO 只保存该值，`callbacks.address` 直接
  合成 `base + dip_code`，不访问 GPIO；AO 内不保存板级单例指针或硬件绑定。板级提供驱动
  对象与平台配置；AO 负责组装完整配置、构建核心并打开参数数据库。
- 启动顺序：通道、AoModbus、AoColdJunction。每个需要订阅的 AO 都在自己的初始迁移
  中完成订阅（QP/C 示例风格；`QActive_start()` 在运行 AO 之前完成注册），而启动
  加载（load_all + 发布）在 `QF_run()` 之前、于 AoModbus 的初始迁移内运行。
- 通道索引在应用层和板级 API 中都从 0 开始（事件、`cfg/ch0`..`cfg/ch7` KV 键）：
  `analog_input_board_get()` 接受 `i`，与 `main.c` 的做法一致。
- `on_frame_received` 通过 `FRAME_SIG` 路由到 `modbus_slave_advance()`。目标板上
  的行为（时序、Flash 提交、断线码）尚未在硬件上验证。

## 硬性不变量

- `log_init()` 必须在 `board_init()` 之前运行，否则该函数里的 `elog_error()`
  诊断信息会丢失。中断上下文中不得打日志：`elog_port_output_lock` 是空的。
- 日志分层（用户定）：L1 结果层进生产固件——`channel_ao` 只允许配置生效/失败、
  量程变更、通道故障进入/清除/切换等关键事件（tag `channel_ao`）；
  `cold_junction_ao` 只允许传感器读失败/连续失败无效/恢复三点（tag
  `cold_junction_ao`）；`modbus_ao` 维持既有日志，持久化日志仍用 `modbus_ao` 标签
  （`param_store` 沿用该标签，不新增标签）。严禁在采样路径输出采样值、
  滤波中间量或统计窗等观测类日志。L2 状态机轨迹层仅 `app_test` 编译（虚表三通
  钩子）。未经用户明示不得新增观测类日志。
- 参数数据库由 `app/param_store.c` 拥有。它在单步的 `modbus_ao_ctor()` 中经
  `param_store_open()`（内部 `fdb_kvdb_init()`）打开，时点仍在
  `QActive_start()`/`QF_run()` 之前；`main.c` 只移交
  板级从站存储、平台半配置与上电采样的 `dip_code`。打开失败会让 `store.db_ok = 0`（故障字 b3），之后
  每次提交都以 EX 04 安全失败。cal/ch0..7 默认表（`param_defaults`）预写 identity；
  缺键、CRC 坏键及可读损坏均
  回退 identity 并清 `cal_ok_mask` 对应位，成功重写置位。现有 FlashDB 无法区分 CRC 坏键与真正缺键，
  二者同走不可查找路径但均置 b2，详见 `docs/ao/modbus_ao.md`。
- 临界区只能通过 `board_critical_enter()` / `board_critical_exit()`
  （`board/inc/board.h`）。嵌套计数器与 QP 共享，QP 通过 `board/src/board.c` 中的
  强符号 `QF_crit_entry_`/`QF_crit_exit_` 覆盖进入它。不要添加 `__disable_irq()`、
  第二个 QP 移植层或本地嵌套计数器；违反契约会在 `Q_onError` 中以 110/111 陷入。
  该临界区通过 PRIMASK 屏蔽所有中断（`QF_USE_BASEPRI` 未启用），包括软 I2C 的位
  延时。
- 断言使用 `Q_ASSERT`/`Q_onError`；`Q_onError` 写原始 RTT，并且在 ISR 中也是安全
  的。FlashDB 和 EasyLogger 的断言已经桥接到它。
- `FDB_WRITE_GRAN`（8）是唯一来源：FAL 移植层由它构建
  `fal_flash_dev.write_gran`；手工改成不一致的值会静默破坏 KV 布局。
- USART1 运行在 9600 8N1。`modbus_slave_board.c` 用 `BOARD_MODBUS_BAUDRATE`
  （`board_config.h`，核心波特率的唯一归属地）给核心提供波特率；生成的
  `wk_usart.c` 初始化字面量必须与之保持一致。
- USART1 与 TMR14 共享抢占优先级 5，彼此不得互相抢占。Modbus 收/发缓冲区各
  256 B；TMR14 以 10 us 计数。

## 校验纪律（避免过度防御）

- 校验只在真正的边界做一次：外部数据、FlashDB/KV 读入、协议参数与公共回调入参、
  硬件/驱动返回值与初始化错误、测试命令的用户输入。边界已明确处理的同一条件，不在
  下游重复判断。
- 文件内部的 `static` 函数若可由当前调用点证明不变量成立，应信任调用方，不重复做
  NULL、范围或状态检查，也不为不可达路径添加“万一”分支。用简短契约或注释说明该不变量；
  编译期关系优先用 `Q_ASSERT_STATIC`，装配缺陷沿用 `Q_ASSERT`/`Q_ERROR`。
- 依赖 IEEE 有序比较判断 NaN/Inf 的代码，在未重新论证比较语义、编译选项和错误码前，
  不得启用 fast-math/finite-math 优化。
- 若违反不变量必须产生产品定义的异常码或安全降级，则保留实际边界的处理，不能为了减少
  检查而删除恢复路径、故障位或必要日志。例如 AO 的 `holding_write()` 已由
  `reg_map_holding_write_locate()` 保证范围、单通道块与锁定，四个处理函数只做值语义校验
  （`channel_cfg_validate`/`channel_cfg_addr_valid`/`channel_cal_validate`）与 `param_store_save_*`，
  不重复范围检查；写事务已用 `channel_cfg_addr_valid()` 校验地址基址范围时，
  `param_store_save_addr()` 不再重复基址校验，
  但仍保留数据库不可用时由写事务回 EX 04 的路径。
- 影响协议可达性的最终出口安全兜底必须保留：地址回调保证线上地址为 1..247，组合根拨码采样
  失败按码 0、非法基址或加载失败按设计回退，b2/b3 与 SKU 掩码语义不变；公共 API 已承诺的
  NULL/越界返回值及 KV 读入校验也不得删除。
- 删除任何检查前，先核对全部调用点，证明当前代码路径的值/状态已获保证，且可观察行为、
  错误码和故障语义不变；无法 100% 证明的检查列为“待定”并报告，不自行删除。

## 验证改动

验证链：EIDE rebuild 成功（链接器超区即失败；ROM/RAM 不再维护基线数字对比）＋
触发表要求时宿主测试全绿＋改动代码符合 `.clang-format`（见「风格」）。

1. 构建：在 EIDE 中切换到对应 target 后 `rebuild`（`prod`/`board_test`/`app_test`
   按改动范围选择；涉及 `board/` 共享驱动或 `board_pinmap` 时，三个 target 都应构建通过）。
2. 宿主测试：在仓库根目录运行 `pwsh tests/run_host_tests.ps1`
   （`-Suite fast|full` 选层，默认 `fast`；`-KeepExe` 保留可执行文件；`-Clean`
   清空共享对象缓存）。gcc 须在 PATH 上；脚本会回退到
   `C:\Users\HP\mingw64\bin\gcc.exe`，否则抛错。脚本逐个编译并运行选中的每个
   测试，打印 `N checks, 0 failures` 与编译/运行耗时；新增测试必须加入它的
   `$tests` 表并标注 `Suite` 归属。共享对象只编译一次，进 `build/host/obj/`
   （`-MMD -MP` 依赖文件按时间戳失效）：每个测试只编译自己的测试 TU 并链接共享
   对象。改脚本的编译选项、包含路径或 Extra 后必须 `-Clean`：缓存键不含编译选项，
   旧对象/旧 exe 不会自动失效，不清理会假通过。
   - 分层含义：`fast` 是全部 6 个纯逻辑可执行，也是日常门禁；`full` 当前与
     `fast` 等价（保留该参数以兼容既有调用）。
   - 触发表（多域取并集；拿不准一律 `full`）：

     | 改动路径 | 跑什么 |
     | --- | --- |
     | `app/reg_map.*` | `-Suite fast`（`test_reg_map`） |
     | `app/channel_rules.*` | `-Suite fast`（`test_channel_cal`＋`test_config_validate`） |
     | `app/channel_filter.*` | `-Suite fast`（`test_channel_filter`＋`test_channel_filter_disabled`） |
     | `board/inc/analog_input_convert.h`、`../library` 的 analog_input_math | `-Suite fast`（`test_analog_input_convert`） |
     | `app/**` 其余（AO、`app.h`、`main.c`、不进宿主的 `param_store` 等） | EIDE 对应 target（`prod`/`app_test`）rebuild＋上板验证；宿主无覆盖 |
     | `board/inc`、`board/src/**`、`board/ports/**`（含 `board_config.h`） | EIDE 相关 target rebuild＋上板验证；宿主无覆盖 |
     | `board_test/**` | EIDE `board_test` target rebuild＋上板验证（见 `board_test/README.md`） |
     | `app_test/**` | EIDE `app_test` target rebuild＋上板验证（见 `app_test/README.md`） |
     | `board/vendor_wk/**` 生成代码 | EIDE rebuild |
     | `docs/**`、`README.md`、`AGENTS.md`、纯注释 | 不跑 |
     | `tests/**`、`run_host_tests.ps1` | `-Suite full` |
     | `../middleware/qp/**`、`../library/**` | 对应固件 target rebuild；若触达纯逻辑测试再加 `-Suite full` |
     | 发版/合并前/拿不准 | `-Suite full`＋全部 target rebuild |

   - 一句话纪律：只改纯逻辑模块 → `-Suite fast`；改测试装置/发版/拿不准 →
     `-Suite full`；涉及 `app/`、`board/`、`board_test/`、`app_test/` → 对应 target
     rebuild＋上板验证（宿主无覆盖）；只改文档/生成代码 → 按上表处理。
   - 宿主只有 6 个纯逻辑可执行，全部位于 `tests/`（扁平），均归属 `fast`：
     `test_reg_map`（纯映射、读取编码与写定位/候选合并）、`test_config_validate`（`channel_cfg_validate`
     的配置校验+归一化与从站基址校验，含失败不改入参）、`test_channel_cal`（限幅、KV 布局与事件尺寸）、
     `test_analog_input_convert`
     （`board/inc/analog_input_convert.h` 中仅头文件的纯数学转换公式与 `corrected`
     分派，对照手工推导的电气锚点，不链接 QP，不含板级编译单元）、`test_channel_filter`（`channel_filter`
     纯模块：毛刺抹除、阶跃落定、α 边界、量化界、复位重填、仿射交换性）、
     `test_channel_filter_disabled`（同一源以 `-DCHANNEL_FILTER_ENABLE=0` 编译的
     直通变体）。`tests/` 只链接纯逻辑源码，不链接 `param_store`（FlashDB），也不再有 QP 宿主端口、设备假件或
     FlashDB 桩；`tests/` 不在 EIDE 构建内，不影响 ROM/RAM，也说明不了目标板时序。
   - 板上测试固件两个：`board_test/`（驱动层 RTT 命令树，六个用例，手册
     `board_test/README.md`）与 `app_test/`（应用层逐 AO 隔离状态机测试，手册
     `app_test/README.md`）；两者都是 EIDE 独立 target，烧录切换用 switch target，
     不手改 `excludeList`。
3. 脚本对每个测试打印 `N checks, 0 failures` 并报告编译/运行耗时。
4. `../library` 中的纯逻辑代码在 `<module>/test/*.c` 下有自包含宿主测试
   （`main()` 加一个 `CHECK` 宏，不参与固件构建），不属本仓库测试集，无自动入口；
   目前有 `analog_input_math`、`i2c_soft`、`modbus_slave`、`tmp75` 四组，可按需用
   宿主 gcc 单独编译运行。

## 风格

- `.clang-format`：基于 Microsoft，`ColumnLimit: 0`（不自动换行），4 空格缩进，
  `if ( x )` / `while ( x )` 括号内留空格，`int* p`，函数左花括号独占一行。
  clang-format 不在 PATH 上；它随 VS Code C/C++ 扩展安装（当前为
  `ms-vscode.cpptools-1.35.6-win32-x64` 下的 `LLVM/bin/clang-format.exe`）。
- 由于 `ColumnLimit: 0` 不会自动折行，执行格式化之前必须手工把过长的行断开
  （按显示宽度约 100 列）。
- 状态 handler 的 switch case 采用单出口风格：分支内只赋 `status`，不在 if 分支
  early break/return，末尾统一 break（与 QP/QM 示例同形）。
- 空指针统一写 `NULL`，不写 `(void*)0`；需要时显式包含 `<stddef.h>`。
- 格式化范围是 `app/`、`board/inc`、`board/src`、`board/ports` 与 `tests/`；
  豁免 `board/ports/qp/`（QP 上游风格，不纳入 clang-format）；
  `board/vendor_wk/`、`RTE_Components.h` 等生成文件保持原样。
- 源码注释与文档一律使用简体中文；许可证/版权声明、厂商生成的代码与 QP 配置
  向导标记保持原有英文。源码文件为 UTF-8 无 BOM，并按文件保留 CRLF/LF。公开函数
  写 Doxygen `@brief`/`@param`/`@return`；结构体成员用 `/**< */`；不使用 `//`。
- 提交标题使用 `type(scope): summary`（如 `feat(board):`、`fix(ports):`）；检出在
  `develop` 分支上。绝不提交 `build/`。
