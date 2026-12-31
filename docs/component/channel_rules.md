# channel_rules — 配置与校准规则纯逻辑

`app/channel_rules.h/.c` 是无 QP 运行时的纯模块，供 `modbus_ao.c`、`param_store.c`、
`channel_ao.c`、`app_test` 注入路径与宿主测试共用。模块不访问 Flash、不访问 GPIO、不写日志。
它承载两组规则：配置校验+归一化与从站基址范围（`channel_cfg_validate` / `channel_cfg_addr_valid`），
以及工厂校准系数（`channel_cal_identity` / `channel_cal_validate`）。

## 1. 配置校验与归一化

`channel_cfg_validate()` 校验一份 `ch_config_t` 并就地归一化，两者是同一次操作：语义相同的配置
必须逐字节相等，`param_store` 的保存变化检查（memcmp）依赖这一点。返回 false 时入参保持不变
（失败不改入参）。写路径由 `holding_write()` 调用，KV 加载路径由 `param_store_load_cfg()`
调用，两处共用同一边界校验，契约记录在 `ch_config_t` 上。

`channel_cfg_addr_valid()` 判断 Modbus 从站地址基址是否落在 1..240：
`MODBUS_SLAVE_ADDRESS_MIN`（1）..`REG_MAP_DEV_ADDR_MAX`，其中
`REG_MAP_DEV_ADDR_MAX = MODBUS_SLAVE_ADDRESS_MAX - BOARD_ADDR_SWITCH_CODE_MAX`（3 位拨码码
上限）。`Q_ASSERT_STATIC` 断言
`REG_MAP_DEV_ADDR_MAX + BOARD_ADDR_SWITCH_CODE_MAX == MODBUS_SLAVE_ADDRESS_MAX`，保证合法基址
加上锁存拨码码仍位于 Modbus 从站地址范围内；另一条 `Q_ASSERT_STATIC` 保证默认基址落在合法区间。
模块内不做拨码码运算，也不检查 NULL。

## 2. 系数与槽序

`ch_cal_t` 定义在 `app.h`，固定 32 B：`float k[4]`、`float b[4]` 各 16 B。
`CH_CAL_SLOT_COUNT` 直接派生自 `CH_TYPE_MAX`。槽 0/1/2/3 与 `ch_type_t` 的
TC/PT100/4-20 mA/0-10 V 同序，TC 八个分型共用槽 0。
工厂校正为 `M' = M*k + b`；M 的单位随输入类型变化，本模块不做传感器换算。
板级 `analog_input_convert()` 的 `context.gain/offset` 承载工厂 k/b，恒等值为 1/0；用户
gain/offset 由 `channel_ao` 在接口返回后施加。

`channel_cal_identity()` 将四槽置为 k=1.0、b=0.0。`channel_cal_validate()` 检查所有值为有限 float32，
并检查 k∈[0.5,2.0] 及 b 的绝对值限幅：TC 10 mV、PT100 50 ohm、4-20 mA 10 mA、0-10 V 5 V。
比较依赖 IEEE 有序语义，构建不得启用 fast-math/finite-math 改变该契约。

## 3. KV 值

`cal/ch0..7` 的 KV 值直接是 32 B `ch_cal_t`，无记录头或版本字段：

| 字段 | 类型 | 契约 |
| --- | --- | --- |
| k[4] | float[4] | 槽序工厂增益，偏移 0 |
| b[4] | float[4] | 槽序工厂偏置，偏移 16 |

源码保留 `CH_TYPE_MAX` 与 `CH_TYPE_0_10V+1` 的枚举关系检查；`ch_cal_t` 的 k/b 偏移由宿主
`test_channel_cal.c` 的 `offsetof` 检查。本板为小端 IEEE-754 float32；同一结构用于保存和读取。
KV 读入与协议写入均在边界调用 `channel_cal_validate()`，无独立 KV 记录编解码函数。

## 4. 边界职责

- 配置/基址协议写入：`holding_write()` 经 `reg_map_holding_write_locate()` 定位后调用
  `channel_cfg_validate()` / `channel_cfg_addr_valid()` 一次，非法回 EX 03（基址非法）。
- 配置 KV 读入：`param_store_load_cfg()` 读入 `ch_config_t` 后在键边界调用
  `channel_cfg_validate()` 一次，失败不写输出。
- 校准协议写入：AO 完成读-改-写后调用 `channel_cal_validate()` 一次，非法回 EX 03。
- 校准 KV 读入：`param_store_load_cal()` 读取 32 B `ch_cal_t` 并在键边界调用 `channel_cal_validate()` 一次，
  失败不写输出；缺键、不可读
  （含 CRC 坏键）及可读损坏由 `load_all()` 保持 identity 兜底并让 `config.cal_ok_mask`
  对应位保持 0（b2），成功重写后置位。
- 空盘首次启动由 `param_store` 的 `param_defaults` 预写 `cal/ch0..7` identity；加载失败不再静默。
- 内部调用方传非空对象地址；本模块不为不可达路径添加重复 NULL/范围兜底。
- 纯模块本身不保存解锁状态；解锁魔数和 RAM 生命周期只在 `modbus_ao.c`。锁定只限制校准区
  82..209 的写入，读取校准系数与前端 M 不经过本模块，也不受锁定限制。

## 5. 宿主测试

`tests/test_config_validate.c` 覆盖 `channel_cfg_validate()`/`channel_cfg_addr_valid()` 的校验、归一化
与失败不改入参；`tests/test_channel_cal.c` 覆盖 `ch_cal_t` 32 B 布局、恒等、每槽 k/b 边界、
NaN/Inf，以及 `ch_config_t/ch_cal_t/measure_evt_t/config_set_evt_t` 与池块尺寸。
两个测试都链接 `app/channel_rules.c`，不链接 QP 与 FlashDB。
