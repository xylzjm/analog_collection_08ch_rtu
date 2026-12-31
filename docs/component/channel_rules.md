# channel_rules — 配置与校准规则纯逻辑

`app/channel_rules.h/.c` 是无 QP 运行时、不访问 Flash/GPIO、不写日志的纯模块，供
`modbus_ao.c`、`param_store.c`、`channel_ao.c` 与宿主测试共用。公开接口：
`channel_cfg_validate`、`channel_cfg_addr_valid`、`channel_cal_identity`、
`channel_cal_validate`。

## 1. 配置与地址校验

`channel_cfg_validate(cfg)` 校验 `ch_config_t` 并就地归一化，两者同一次操作：语义相同的
配置必须逐字节相等（`param_store` 的 memcmp 变化检查依赖）。规则：`type` 0..3
（`CH_TYPE_MAX=4` 无效）；TC 的 `tc_type` 0..7，非 TC 归一 `CH_TC_TYPE_NONE`（0xFF）；
`rate_code` 0..12；`linear_min/linear_max/offset/gain` 必须有限；非线性型（TC/PT100）线性
上下限归一 0.0。返回 false 时入参保持不变。写事务与 `param_store_load_cfg()` 共用此边界
校验，契约记录在 `ch_config_t` 上。

`channel_cfg_addr_valid(addr)` 判断基址是否位于 1..240（`MODBUS_SLAVE_ADDRESS_MIN` ..
`REG_MAP_DEV_ADDR_MAX`，其中 `REG_MAP_DEV_ADDR_MAX = MODBUS_SLAVE_ADDRESS_MAX -
BOARD_ADDR_SWITCH_CODE_MAX`）。`Q_ASSERT_STATIC` 保证“合法基址 + 3 位拨码码仍在从站地址
范围”与默认基址合法。模块不做拨码码运算，不检查 NULL。

## 2. 工厂系数与槽序

`ch_cal_t`（`app.h`）固定 32 B：`float k[4]`、`float b[4]` 各 16 B；`CH_CAL_SLOT_COUNT`
由 `CH_TYPE_MAX` 派生，槽 0/1/2/3 = TC / PT100 / 4-20 mA / 0-10 V，TC 八分型共用槽 0。
工厂校正为 `M' = M*k + b`，M 单位随类型变化（TC mV 不含冷端补偿、PT100 ohm、4-20 mA mA、
0-10 V V）；本模块不做传感器换算。板级 `analog_input_convert()` 的 `context.gain/offset`
承载工厂 k/b，恒等 1/0；用户 gain/offset 由 `channel_ao` 在接口返回后施加。

`channel_cal_identity(cal)` 将四槽置 k=1.0、b=0.0。`channel_cal_validate(cal)` 检查全部 k/b
为有限 float32，k∈[0.5, 2.0]，b 绝对值限幅：TC 10 mV、PT100 50 ohm、4-20 mA 10 mA、
0-10 V 5 V。比较依赖 IEEE 有序语义，构建不得启用 fast-math/finite-math 改变契约。

## 3. KV 值与边界职责

`cal/ch0..7` 的 KV 值直接是 32 B `ch_cal_t`，无记录头或版本字段：`k[4]` 偏移 0、`b[4]`
偏移 16；本板小端 IEEE-754 float32，保存与读取用同一结构。偏移由宿主 `test_channel_cal.c`
的 `offsetof` 检查，`CH_TYPE_MAX == CH_TYPE_0_10V+1` 有静态断言；KV 读入与协议写入都调用
`channel_cal_validate()`，无独立记录编解码。

- 配置/基址协议写入：`holding_write()` 定位后调用 `channel_cfg_validate()` /
  `channel_cfg_addr_valid()` 一次，非法回 EX 03。
- 配置 KV 读入：`param_store_load_cfg()` 读入 `ch_config_t` 后在键边界调用
  `channel_cfg_validate()` 一次，失败不写输出。
- 校准协议写入：AO 读-改-写合并后调用 `channel_cal_validate()` 一次，非法回 EX 03。
- 校准 KV 读入：`param_store_load_cal()` 读 32 B 并在键边界调用 `channel_cal_validate()`
  一次，失败不写输出；缺键、不可读（含 CRC 坏键）及可读损坏由加载路径保持 identity 兜底并
  让 `cal_ok_mask` 对应位为 0（b2），成功重写置位。
- 空盘首启由 `param_defaults` 预写 `cal/ch0..7` identity；加载失败置 b2。
- 调用方传非空对象地址，本模块不做 NULL/范围兜底。模块不保存解锁状态（解锁魔数与 RAM
  生命周期只在 `modbus_ao.c`）；锁定只限制校准区 82..209 的写入，读取校准系数与前端 M
  不经过本模块，不受锁定限制。

## 4. 宿主测试

`test_config_validate.c` 覆盖配置校验、归一化、失败不改入参与基址边界；`test_channel_cal.c`
覆盖 32 B 布局、恒等、每槽 k/b 边界、NaN/Inf 与 `ch_config_t/ch_cal_t/measure_evt_t/
config_set_evt_t` 及池块尺寸；两者都链接 `app/channel_rules.c`，不链接 QP 与 FlashDB。
