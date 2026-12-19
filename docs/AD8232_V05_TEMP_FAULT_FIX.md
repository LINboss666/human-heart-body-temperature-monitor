# AD8232 V0.5 — 温度宏/探头故障一致性修复 + 首页 UI 更新（2026-12-18）

> 对象：`feature/ad8232-v05-firmware-adapt` 分支（`57d8ea0` 之上）的工作区改动。
> 范围：温度模型宏定义、默认生产配置编译期检查、ADC 阈值边界测试、探头故障期间
> OLED/串口/上位机一致性、`ECG_LEAD_INPUTS_VERIFIED=1`，以及同批完成的首页 UI 更新。
> 未改动 YSI400 换算公式、模拟增益、校准参数、阈值取值（1750/120）；未改动
> `ECG_FRONTEND_PARAMS_VERIFIED`（保持 0；模拟增益未实测）；未推送、未触碰远程 main。

## 1. `TEMP_SENSOR_MODEL` 统一为数字宏 `TEMP_MODEL_ID_*`

**原缺陷**：`App/config/temperature_calibration.h` 把 `TEMP_SENSOR_MODEL` 默认值写成枚举名
`TEMP_MODEL_NTC_YSI400`。枚举名不是宏，在 `#if TEMP_SENSOR_MODEL == TEMP_MODEL_ID_NTC_YSI400`
里按 0 计算，条件恒假，实际编译的是 `#else` 占位阈值 4031/64 而不是 NTC 推导的 1750/120；
而 host 测试也把模型定义成枚举名，16 项测试仍全绿，未能暴露。

**修改**：

| 文件 | 改动 |
|---|---|
| `App/config/temperature_calibration.h` | 默认值 `TEMP_SENSOR_MODEL` → `TEMP_MODEL_ID_NTC_YSI400`，并记录 `TEMP_SENSOR_MODEL_DEFAULTED` 标记 |
| `App/temperature/temperature.c` | `switch`/`case` 与 `calibrated` 判断统一使用 `TEMP_MODEL_ID_UNCALIBRATED / _LINEAR_MV / _NTC_YSI400`（数值与枚举一致，换算公式未动） |
| `tests/host/test_temperature_calibrated.c` | `TEMP_MODEL_LINEAR_MV` → `TEMP_MODEL_ID_LINEAR_MV`，比较改用 `TEMP_MODEL_ID_UNCALIBRATED` |
| `tests/host/test_temperature_ntc.c` | `TEMP_MODEL_NTC_YSI400` → `TEMP_MODEL_ID_NTC_YSI400`，比较改用 `TEMP_MODEL_ID_UNCALIBRATED` |
| `tools/run_host_tests.py` | 三个 `EXTRA_DEFS` 均改为 `TEMP_SENSOR_MODEL=TEMP_MODEL_ID_*` |

实测默认构建探针输出：`model=2 open=1750 short=120`。

## 2. 默认生产配置的编译期检查

`temperature_calibration.h` 新增两处编译期断言：

- NTC 分支内（任何 NTC 构建，含测试覆盖）：
  `TEMP_ADC_OPEN_THRESHOLD == 1750U && TEMP_ADC_SHORT_THRESHOLD == 120U`，
  不满足则负数组长度编译失败。
- 默认配置分支（`TEMP_SENSOR_MODEL_DEFAULTED` 已定义，即固件构建及未覆盖模型的测试）：
  `TEMP_SENSOR_MODEL == TEMP_MODEL_ID_NTC_YSI400` 且阈值必须为 1750/120。
- `tests/host/test_temperature_ntc.c` 另加同名断言，保证 NTC 测试二进制本身跑在 1750/120 上。

**反向验证（真实编译）**：

- 把临时副本的 `TEMP_ADC_SHORT_THRESHOLD` 改为 `121U` → gcc 编译失败：
  `size of array 'temp_ntc_thresholds_must_be_1750_and_120' is negative` 及
  `temp_default_thresholds_must_be_1750_and_120`。
- 把临时副本默认值改回枚举名 `TEMP_MODEL_NTC_YSI400` → gcc 编译失败：
  `temp_default_thresholds_must_be_1750_and_120`（错误分支仍被守卫拦截）。

## 3. ADC 边界测试（`tests/host/test_temperature_ntc.c`）

每个采样点按 250 样本平均值完成 1 个窗口（`fill(code, 1)`），阈值门限为 `<=120` 短路带、
`>=1750` 开路带。验证结果：

| ADC 均值 | 有效性 | 状态 | 落入故障带 | 确认（2 窗） | 说明 |
|---|---|---|---|---|---|
| 100 | 无效，centi=0 | `TEMP_PROBE_FAULT` | 是（短路） | 第 2 窗置 `probe_fault` | 第 1 窗即无效，绝不报 HIGH |
| 119 | 无效，centi=0 | `TEMP_PROBE_FAULT` | 是（短路） | 第 2 窗置 `probe_fault` | 同上 |
| 120 | 无效，centi=0 | `TEMP_PROBE_FAULT` | 是（短路，含等号） | 第 2 窗置 `probe_fault` | 阈值边界 |
| 121 | 有效，centi≈4500 | `TEMP_HIGH` | 否 | 不置位 | 短路阈值之上；YSI400 查表将 >45 °C 钳在表顶 45.0 °C（既有模型行为，未改） |
| 757 | 有效，centi≈3700 | `TEMP_OK` | 否 | 不置位 | 约 37.0 °C 健康点 |
| 1749 | 无效，centi=0 | `TEMP_PROBE_FAULT` | 否（在带内，但低于表下限 25 °C，换算拒绝） | 不置位 | `probe_fault` 保持 false，但状态为探头故障 |
| 1750 | 无效，centi=0 | `TEMP_PROBE_FAULT` | 是（开路，含等号） | 第 2 窗置 `probe_fault` | 阈值边界 |
| 1751 | 无效，centi=0 | `TEMP_PROBE_FAULT` | 是（开路） | 第 2 窗置 `probe_fault` | 同上 |
| 1800 | 无效，centi=0 | `TEMP_PROBE_FAULT` | 是（开路） | 第 2 窗置 `probe_fault` | 同上 |

恢复逻辑：确认故障（`probe_fault=true`）后喂入 757 健康窗口——前 3 个窗口仍保持
`probe_fault=true`、`TEMP_PROBE_FAULT`、无效、`centi=0`；第 4 个健康窗口（`TEMP_PROBE_OK_CONFIRM_WINDOWS`）
才清除并回到 `TEMP_OK` / 有效（≈37.0 °C）。测试逐一覆盖 100/119/120/1750/1751/1800 的确认与恢复。

## 4. 探头故障期间各视图一致性

**根因**：`temperature.c` 原先先换算再判故障。短接带（如 ADC=100）经 NTC 反查落到表外，
被钳成 45.0 °C 并通过 `TemperatureConvert()` 返回 true；在 `probe_fault` 确认（2 窗）之前的
第 1 个 250 ms 窗口，`valid=true / state=TEMP_HIGH`，会显示/上报为"高温"。

**修复**：`temperature_feed()` 增加 `out_of_band = (avg >= OPEN) || (avg <= SHORT)` 门控。
只要平均值在阈值外（或 `probe_fault` 已锁存），立即返回 `valid=false / centi_c=0 /
state=TEMP_PROBE_FAULT`，不咨询换算结果；确认/恢复的 2 窗/4 窗滞回保持不变。
未改动 YSI400 公式、增益、校准表与阈值数值。

**各视图一致性**（同改）：

| 视图 | 故障期间表现 | 证据 |
|---|---|---|
| OLED 首页 | 体温行显示 `PROBE FAULT`（不再出现 45.0 C） | `ui_app.c::format_temp_text()` |
| OLED MONITOR 页 | 体温行 `PROBE FAULT`，Probe 行 `FAULT` | 同一 `format_temp_text()` + `s_probe_text` |
| OLED DIAGNOSTICS 页 | TEMP 行 `FAULT` | `ui_app.c` `s_status_rows[5]` |
| 串口 STATUS | `temp_valid=0`，`temp_centi=0`，flags 的 temp 字段=`TEMP_PROBE_FAULT` | `tests/host/test_temp_wire.c` 实读帧载荷 |
| 串口 TEMP_STATUS | `temp_state=TEMP_PROBE_FAULT`，`temp_centi=0` | 同上 |
| 串口 ECG_BATCH 尾 | tail `temp_centi=0`，tail flags temp 字段=`TEMP_PROBE_FAULT` | 同上 |
| 上位机 | `temp_certified=false`（即使防御性地带非零 centi 也不认证），卡片显示空白；Probe 卡 `FAULT`；录制的 `temp_centi/temp_c` 留空、`probe_state=PROBE_FAULT` | `pc_monitor` 新用例（下节） |
| 蜂鸣器 | **本固件没有蜂鸣器驱动/报警输出**（PA8 未使用，见 `docs/AD8232_V05_ADAPTATION.md`），不存在从 `TEMP_HIGH` 误响的路径 | 代码检索无 buzzer/alarm 输出实现 |

新增集成测试 `tests/host/test_temp_wire.c`（92 项）：通过 `app_harness.c` 注入 DMA 块，驱动真实
`app.c::consume_blocks()` → `temperature.c` → `diagnostics` → 真实 `send_status()` /
`send_temp_status()` / `send_ecg_batch()`，验证短路与开路故障的 STATUS/TEMP_STATUS/ECG_BATCH
均为 `PROBE_FAULT` 且 0 度，并验证 4 窗恢复后 STATUS 回到 `temp_valid=1 / TEMP_OK`。

PC 侧新增用例（`pc_monitor/tests/`）：
- `test_recording_and_export.py`：`PROBE_FAULT` 批次即使带 `centi=4500`，导出 `temp_centi`/`temp_c` 仍为空、
  `probe_state=PROBE_FAULT`；`TempStatus` 的 `PROBE_FAULT` 不提供 `temp_c`。
- `test_pc_engine_cache.py`：ECG_BATCH、STATUS、TEMP_STATUS 三条路由为 `PROBE_FAULT` 时，
  引擎 `temp_certified` 均为 false，有效期不因非零 centi 恢复。

## 5. 引脚与验证标志

- `App/config/app_config.h` 第 122 行：`ECG_LEAD_INPUTS_VERIFIED` = **1**（已飞线：ECG_LOP→PB0、
  ECG_LON→PB1；`Core/Src/gpio.c` 只配置 PB0/PB1 为无上下拉数字输入）。
- `PC13` 未被固件配置或占用（`gpio.c` 只配置 PB12/13/14 按键与 PB0/PB1 导联输入，不配置
  GPIOC；板载 LED 保持原状）；`PC14/PC15` 保持 LSE 外部晶振配置（`.ioc` 中 `PC14-OSC32_IN` /
  `PC15-OSC32_OUT` 仍为 `LSE-External-Oscillator`，`main.c` 的 LSE 有界启动逻辑未改）。
- `ECG_FRONTEND_PARAMS_VERIFIED` 保持 **0**（`app_config.h` 第 71 行，模拟增益尚未实测）。

## 6. 首页 UI 更新（同批）

- 首页（`PAGE_HOME` 自定义 dashboard）时间行改为 `YYYY-MM-DD HH:MM`（未校时 `----/--/-- --:--`，
  无 LSE `RTC --`）。
- 新增第 4 行导联状态：`LEAD CONNECTED / LO+ OFF / LO- OFF / LO+/- OFF / RECONNECT.. /
  SIGNAL POOR / NOT VERIFIED`，与 MONITOR 页共用 `format_lead_verdict()`。
- 5 行布局：y=8/20/32/44/56（行距 12 px，末行仍为 `OK=MENU`）。

## 7. 验证结果（真实执行）

命令与结果：

```bash
# Host 测试（ziglang 0.16 编译器，退出码 0）
pc_monitor/.venv/Scripts/python.exe tools/run_host_tests.py

# PC 测试（退出码 0）
pc_monitor/.venv/Scripts/python.exe -m pytest pc_monitor/tests -q
# 307 passed

# 目标编译（退出码 0）
"/c/Keil_v5/UV4/UV4.exe" -b "MDK-ARM/Human Heart and Body Temperature Monitor.uvprojx" -j0
```

Host：**13 个二进制全绿**（新增 `test_temp_wire.c`）：

| 二进制 | 检查数 | 结果 |
|---|---|---|
| test_ecg_pipeline | 92677 | PASS |
| test_font_format | 78 | PASS |
| test_lead_app | 50 | PASS |
| test_lead_state | 6035 | PASS |
| test_protocol | 624 | PASS |
| test_rtc_boot | 24 | PASS |
| test_rtc_calendar | 189 | PASS |
| test_rtc_service | 30 | PASS |
| test_temp_wire（新增） | 92 | PASS |
| test_temperature（未校准） | 50 | PASS |
| test_temperature_calibrated | 12 | PASS |
| test_temperature_ntc（含边界/恢复） | 203 | PASS |
| test_ui_frame | 24 | PASS |

PC：**307 passed**（含新增温度故障用例 3 项）。

Keil（AC5）：**0 Error(s), 0 Warning(s)**；
`Program Size: Code=39904 RO-data=3280 RW-data=412 ZI-data=7612`
→ Flash ≈ 43596 B ≈ 42.6 KB / 64 KB；SRAM ≈ 8024 B ≈ 7.8 KB / 20 KB。

产物（`MDK-ARM/Human Heart and Body Temperature Monitor/`）：

| 文件 | 大小 | SHA-256 |
|---|---|---|
| `...Monitor.hex` | 121,670 B | `e21af0c42d8051c74f79d4060dea4b24f8e532a7b8df461426c235f46204abd4` |
| `...Monitor.axf` | 1,041,076 B | `c80f9c9de8eaf3970462627b4dafe724d88ea924c523d99068df981b11912160` |
| `...Monitor.map` | 500,503 B | `7df8af0141533b37a06d099649ca704060b14164260933dfabd92447fcbb4226` |
| `...build_log.htm` | 原始 Keil 日志 | （随交付压缩包附带） |

## 8. 声明与仍未验证项

- **1750 / 120 是理论推导阈值**：来自 `temperature_calibration.h` 中的网表传递函数
  （VEXC/VREF/GAIN/R-T 表）与 YSI400 公共阻温表推导，**不是硬件实测结果**。本轮所有边界测试
  验证的是"代码按这组推导阈值正确工作"，不能表述为"探头故障阈值已通过实测"。
- 硬件尚未实测：YSI400 探头实际 ADC 码、模拟前端增益/偏置、LSE 起振、VBAT 保持、
  ECG 导联电极人体信号、量程精度（±0.1/±0.2 °C）。`ECG_FRONTEND_PARAMS_VERIFIED` 保持 0。
- 没有蜂鸣器硬件驱动，本轮仅确认无相关误报路径；如后续新增蜂鸣器，应以 `temp_state == TEMP_HIGH`
  为准而非 `temp_centi`/`valid`。
- 121 码（短路阈值之上）仍沿用既有 YSI400 模型：查表低于 45 °C 档电阻时钳到表顶 45.0 °C /
  `TEMP_HIGH`；未修改该模型行为与阈值数值。
