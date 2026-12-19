# AD8232 V0.5 固件适配 — 编译与测试报告（第三轮复验版）

> **2026-12-18 更新**：温度宏/探头故障修复、`ECG_LEAD_INPUTS_VERIFIED=1`、首页 UI 及最新
> Host/PC/Keil 数据见 [`AD8232_V05_TEMP_FAULT_FIX.md`](AD8232_V05_TEMP_FAULT_FIX.md)；
> 本页下方为第三轮复验版的基线记录。

> 工具、命令、退出码、产物与资源占用。分开写“源码静态检查 / host 测试 / 目标编译 / 硬件未测”，
> 失败如实列出，不用“总体通过”掩盖。本版在 recheck 版基线上返修第三轮复验第 2、3 节的实际问题。

## 1. 工具链可用性

| 工具 | 版本 | 用途 |
|---|---|---|
| git | 2.55.0 | 版本记录 / diff / patch |
| Keil MDK | MDK Plus 5.43，ARM Compiler 5.06 update 5 (build 528) | 目标编译 |
| Python (host 测试) | pc_monitor/.venv 内 3.12.5 | 跑 C host 测试脚本 |
| ziglang (venv) | 0.16.0（`python -m ziglang cc`） | C host 测试编译器 |
| pytest | 9.1.1 | PC 测试 |
| arm-none-eabi-gcc / Zig(全局) | **未安装** | 未用（Keil 是原始构建入口） |

## 2. 源码静态检查（通过）

- 引脚：`gpio.c` 仅新增 PB0/PB1 输入 NOPULL；`PC13` 未配置未读；`PC14/15` 仅 LSE；`.ioc` 与之一致
  （`PB0/PB1=GPIO_Input`，`PinsNb=21`）。
- `ecg_hr_t.bpm` / `diagnostics.hr_bpm` 均为 `uint16_t`，`publish()` 无 255 截断、无范围裁切。
- `ECG_REFRACTORY_SAMPLES=180ms`、`HR_BPM_MAX_VALID=300`、`HR_BPM_MIN_VALID=30`。
- RR 接受窗（含抖动容差）：`ECG_RR_MIN_SAMPLES=192`（60000/300 − 8）、`ECG_RR_MAX_SAMPLES=2008`（60000/30 + 8）。
- `ecg_signal_reset_detection()` 不清 `sample_index`；`s_detect_age` 独立计数。
- `App/lead/lead_state.c`、`App/rtc_service/rtc_service.c` 均已在 `.uvprojx`。
- RTC 启动异常两分支（第三轮修复）：
  - 预读失败（缺 LSE 或 APB 同步 RSF 超时）时，`rtc_service_clock_captured()` 为假，
    `MX_RTC_Init` 跳过破坏性默认日历写入——计数器不再被 2000-01-01 覆盖；
  - 默认初始化成功但恢复原时间写入失败时，`rtc_service_restore()` 不置 `valid`、不提交未确认锚点；
  - 任一启动写入失败后停止继续写默认日历（SetTime 失败即不再 SetDate）。

### 2.1 心率范围外读数策略（明确，不裁切、不撒谎）

- **接受窗**：单个 RR 落在 `[192, 2008] ms` 之外才被拒绝（这是“生理可置信”门）。
- **发布值**：`bpm = 60000 / 中位RR`，**不做裁切**。裁到 300/30 会凭空造出一个检测器没测出来的数。
- **边界后果（如实记录）**：持续 192 ms → 发布 312 bpm；持续 2008 ms → 发布 29 bpm；真实 300 bpm
  因检测器 ±2 bpm 量化读数为 298~302。
- **两个精度口径分开**：课程提高项 **±2 bpm**（零噪声合成信号）；演示口径 **±5 bpm**（带工频+漂移+
  噪声的既有用例）。连续表现用 60 s 统计，不用单次末值自测。

### 2.2 300 bpm 持续表现（第三轮第 4 节，未改算法，如实记录）

- 固定 T 波：有效 48,987 / 50,000（97.97%），最长连续无效 **1.013 s**。
- 随心率缩放 T 波：有效 43,517 / 50,000（87.03%），最长连续无效 **1.414 s**。
- 上述有效时刻均在目标 ±2 次/分内。`test_ecg_pipeline.c` 的 **80% 有效率门槛是工程自选门限**，
  不是课程验收标准；最长空窗仅打印不断言。高心率连续性改善留待后续（第 4 节为可选优先项）。

## 3. Host 测试（12 个二进制全绿）

命令（退出码 0）：

```bash
pc_monitor/.venv/Scripts/python.exe tools/run_host_tests.py            # 默认 Zig
pc_monitor/.venv/Scripts/python.exe tools/run_host_tests.py --cc gcc   # 系统编译器复现
```

| 二进制 | 检查数 | 结果 |
|---|---|---|
| test_ecg_pipeline（HR 宽度 + 端到端 30~300 + 零噪声 + 连续表现 + 重连年龄） | 92677 | PASS |
| test_font_format | 78 | PASS |
| test_lead_app（真实 app.c + protocol_service.c 集成） | 50 | PASS |
| test_lead_state（导联状态机） | 6035 | PASS |
| test_protocol（协议 + CRC） | 624 | PASS |
| test_rtc_boot（**新增**：真实 Core/Src/rtc.c MX_RTC_Init 全链 + 故障注入） | 24 | PASS |
| test_rtc_calendar | 189 | PASS |
| test_rtc_service（HAL stub：LSE 缺失/RSF 超时/HAL 初始化失败/锚点恢复失败） | 30 | PASS |
| test_temperature（未校准） | 50 | PASS |
| test_temperature_calibrated | 12 | PASS |
| test_temperature_ntc | 16 | PASS |
| test_ui_frame | 24 | PASS |

关键覆盖（第三轮新增）：

- `test_rtc_boot.c`：RSF 超时 + HAL 重试成功 → 0 次日历写、计数保留 43210；恢复写 BIN 失败 →
  `valid=0`、旧锚点未被覆盖、日期不显示 2000-01-01；正常恢复路径 → `valid=1` 并重锚；
  HAL_RTC_Init 失败 → unavailable 且 0 写入。
- `test_lead_app.c` / `test_ecg_pipeline.c` / `test_rtc_service.c`：保留上轮全部断言（第二轮已固化的
  导联同轮撤销、两条重连准备期、NACK_RTC_NOT_SET、首个命令触发 HELLO 等）。

## 4. PC 测试（304 通过）

命令（退出码 0）：

```bash
pc_monitor/.venv/Scripts/python.exe -m pytest pc_monitor/tests -q
# 304 passed
```

第三轮新增覆盖（`test_pc_engine_cache.py`）：

- 更新的无效 STATUS 当轮撤销实时心率（无需新批次）；无效批次继续无效；端口关闭后不再显示实时心率；
- 断开重连不会恢复旧缓存，等新有效批次才重新有效，且录制历史保留；
- 更早（延迟）的 STATUS 不覆盖更新的有效批次；32 位设备时间戳回绕仍正确判定新旧；
- 停流（STOP_STREAM）撤销实时心率；正常连续流持续有效；
- 首个 STATUS 之前的首批导出 `lead_internal`/`lead_raw` 留空，不再写 `NOT VERIFIED`/`0`。

导出语义：无 HELLO 时附注与摘要统一为“能力未知”，与“明确无此能力（CAP_LEAD_HW_DETECT 清零）”、
“飞线未确认（CAP_LEAD_INPUTS_VERIFIED 清零）”三种情况分开。

## 5. 目标编译（Keil，0 Error / 0 Warning）

命令：

```bash
"/c/Keil_v5/UV4/UV4.exe" -b "MDK-ARM/Human Heart and Body Temperature Monitor.uvprojx" -j0
# 退出码 0；0 Error(s), 0 Warning(s)
```

产物（`MDK-ARM/Human Heart and Body Temperature Monitor/`）：

| 文件 | 大小 | SHA-256 |
|---|---|---|
| Human Heart and Body Temperature Monitor.axf | 1,038,332 | `a754e301f2ef823495fcdfdbb24077ecb5f88d839786d836e0b707f03745785f` |
| Human Heart and Body Temperature Monitor.hex | 121,392 | `b530bf2df718656a785c209440a434c365dbef1a6648b14883d4f28cc87a6f95` |
| Human Heart and Body Temperature Monitor.map | 499,001 | `5f2d5a83bfbffb89227f10a620be72b0505b5d44d67ae299e62617f83fdeb4ef` |

资源占用：

```text
Program Size: Code=39804 RO-data=3280 RW-data=412 ZI-data=7612
Flash ≈ Code + RO-data + RW-data = 43496 B ≈ 42.5 KB  (预算 64 KB) ✓
SRAM  ≈ RW-data + ZI-data       =  8024 B ≈  7.8 KB  (预算 20 KB) ✓
```

目标型号 STM32F103C8T6（64KB Flash / 20KB SRAM），未偷改 128KB。

## 6. 硬件实测

**未做。** 以下全部留待飞线后联调（见 `AD8232_V05_FLASH_BRINGUP.md`）：
1kHz 实际采样、ADC 电压、前端增益/偏置、LSE 起振、VBAT 保持、导联电极检测、人体验证。
`ECG_LEAD_INPUTS_VERIFIED` 默认仍为 0，飞线完成并人工核对后再置 1 重编译。
