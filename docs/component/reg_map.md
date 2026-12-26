# reg_map — Modbus 数据空间映射（纯函数无状态）

被动模块（非活动对象）：Modbus 四个数据空间的寻址判定与寄存器编解码
（`app/reg_map.h/.c`），由 `AoModbus` 的数据空间回调内联调用。无状态、无定时器、
不使用 QP 工具宏。寄存器**数据定义**（地址/布局/写校验/故障位域位义）见
`docs/ao/modbus_ao.md` §4–§5；类型化镜像、写事务与持久化归 `AoModbus`
（`modbus_ao.md` §6），本文只覆盖纯映射本身。

> 不建独立 AO：纯函数无自主行为、无独立时限，寄存器访问是 AoModbus RTC 步的一
> 部分。独立成模块的理由：互操作规格的函数化——读回调与写事务共用，可独立宿主
> 测试（`tests/test_reg_map.c`）。

## 1. 数据空间与跨度表（地图唯一出处）

`reg_space_t`（coil/discrete/holding/input）、`reg_span_kind_t`（CH_CFG/DEV/
INPUT）、`reg_span_t`（space/base/n/kind/channel）。一张按 `space` 分段的
静态 const 表即寄存器地图的唯一出处：holding 段 9 项（8×`CH_CFG` @ 16n +
`DEV` @ 128）、input 段 **1 项**（`INPUT` @ 0..26，长度 27，紧凑连续无保留
占位，channel 固定 0xFF）、coil/discrete 段**为空**。"空间有无映射"由表回答，
产品裁剪零成本。

- **8 位置单源**：保持通道行由 `board_config.h` 的 `BOARD_POSITIONS` X 宏展开
  （与 KV 默认表同源），行数编译期守卫——不存在第二份手维护的位置清单。
- **SKU 装配数过滤**：表描述底板 8 位置全布局。保持通道行把未装配位置
  （`channel >= BOARD_CHANNEL_COUNT`）过滤为 EX 02；输入区为单跨度，`reg_map_find`
  校验少通道 SKU 的未装配通道区间 `[BOARD_CHANNEL_COUNT*3, 24)` 返回 EX 02，系统区
  24..26 固定有效；整段 0..26 全读仅在 8 通道全装配时成功。既有通道地址不随装配数
  变化。
- 字段一律枚举类型直用（类型安全、自文档），表在 ROM。几何常量
  （`REG_MAP_CH_CFG_LEN`、`REG_MAP_DEV_BASE`、`REG_MAP_CH_IN_LEN/_STRIDE`、
  `REG_MAP_SYS_BASE`、`REG_MAP_SYS_LEN`、`REG_MAP_INPUT_LEN`、
  `REG_MAP_DEFAULT_DEV_ADDR`、`REG_MAP_DEV_ADDR_MAX`）定义在 `reg_map.h`。

## 2. 寻址与异常口径

`reg_map_find(space, start, count)`（文件内 static）：[start, start+count) 整体落在
某跨度内 → 该跨度；否则 NULL。输入区单跨度还要排除少通道 SKU 的未装配通道区间
`[BOARD_CHANNEL_COUNT*3, 24)`。`reg_map_check(...)`：唯一的寻址入口，异常码 + 命中
跨度输出。

| 情形 | 码 | 归属 |
| --- | --- | --- |
| 空间无任何跨度（本产品 coil/discrete） | EX 01（ILLEGAL_FUNCTION） | `reg_map_check` |
| 有跨度但区间不整体落在单跨度内（越界/空档/跨块/SKU 未装配通道区间） | EX 02（ILLEGAL_DATA_ADDRESS） | `reg_map_check` |
| 命中但写值语义非法 | EX 03 | 写事务（`modbus_ao.c` `config_validate`/`addr_valid`；地址基址 1..240） |
| 固化/读回失败 | EX 04 | 写事务（`modbus_ao.c` `save_cfg`/`save_addr`） |

EX 01 口径：空间整体不存在 = 函数不支持（比 EX 02 诚实——不是地址错，是本产品
没有线圈/离散量）。

## 3. 编解码

- **字节序**只在本模块出现一次：u16 经 `modbus_slave_get_u16`/`put_u16`；float32 =
  2 寄存器大端字序（高字在低地址）。
- **通道块 codec**：`reg_map_ch_encode`（类型化 → 10 字）/`reg_map_ch_decode`
  （10 字 → 类型化）。只管布局：类型码 >10 解码为 0xFF 交给语义校验拒绝；子块写
  的读-改-写（encode(当前) → 帧覆盖 → decode(全块)）由写事务编排，任意单寄存器
  写天然正确。往返无损：`decode(encode(x)) == normalize(x)`。
- **设备寄存器 codec**：`reg_map_dev_encode/decode`（u16 直通；基址范围校验归写事务），
  线上地址由 AoModbus 以注入的上电采样拨码码合成。生产 `main()` 在 `board_init()` 返回后
  调用 `dip_switch_read()` 一次并传入 `dip_code`，失败按 0；驱动构造不读 GPIO、不锁存拨码。
  `board_init()` 末尾 TMP75 的 300 ms 等待覆盖拨码 RC；board_test 用文件内局部常量
  `BT_DIP_SETTLE_WAIT_MS` 等 5 ms，为 `addr` 实时采样等 RC 稳定。
- **输入区编码**：`reg_map_input_encode(value, status, cjc_temp, fault_word,
  start, count, buf)`（无写路径）。按绝对地址派发：0..23 为 8 个通道块（每块 3
  寄存器：float32 高/低字 + 状态字），24..25 为冷端温度 float32，26 为故障字；
  不再按 span 种类分支，调用前由
  `reg_map_check(REG_SPACE_INPUT, start, count, NULL)` 校验连续性/越界/SKU
  未装配区间。

## 4. 故障字合成

`reg_map_fault_word(cjc_valid, latched)`：b0 实时反映冷端有效性，b1..b3 携带调用方
传入的锁存位（`REG_MAP_FAULT_*` 位定义在此），b4..15 恒 0。锁存位的**推导**（b2/b3
从加载终局状态现算，含 `store.db_ok` 守卫与 SKU 掩码）归 `modbus_ao.c`，见
`modbus_ao.md` §5。

已迁出（勿在此找）：`reg_map_status_t` → `app.h` 的 `ch_status_t`；线位→状态码
映射 → `channel_ao.c` 的 `wire_status_code()`；从站地址基址合法性与基址+上电采样拨码合成
→ `modbus_ao.c` 的 `addr_valid()` / `address()`；`dip_code` 由组合根采样一次，
经 `modbus_ao_ctor()` 注入并保存。`dip_switch_board_get_device()` 仅返回驱动对象。

验证：`tests/test_reg_map.c`（跨度穷举、编解码往返、输入区 0..26 全段/子区间布局、
规范 NaN 透传、故障字）。
