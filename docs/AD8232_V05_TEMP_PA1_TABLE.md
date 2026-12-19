# AD8232 V0.5 — 温度采集改为 YSI400 PA1 10 点标定表（34.0~42.5 ℃，2026-12-18）

> 对象：`feature/ad8232-v05-firmware-adapt` 分支工作区。
> 范围：温度采集链路（PA1 / ADC1_IN1）改用提供的 8 点理论标定表 + 外推 34.0/42.5 两个端点 + 分段线性插值，
> 滑动平均滤波、100 ms 更新、超范围不钳位、开路阈值与自动恢复、调试输出。
> 未改动心电采集通道 / DMA 顺序、OLED 显示框架、按键、RTC、串口协议主体。

## 1. 硬件与标定表

单片机 STM32F103C8T6，YSI400 NTC，PA1（ADC1_IN1），12 位右对齐，VDDA=3.3 V，
显示范围 **34.0~42.5 ℃**（课程要求的 35~42 ℃ 包含在内），显示分辨率 0.1 ℃。

10 点标定表（查表方向降序：ADC 码随温度升高而减小；34.0/42.5 为用 8 点拟合
Steinhart-Hart + 前端关系外推的端值，标为“外推”，理论未实测）：

| 温度 ℃ | 电阻 Ω | PA1 电压 V | ADC | 来源 |
|---|---|---|---|---|
| 34.0 | 1533 | 3.1081 | 3857 | 外推 |
| 35.0 | 1471 | 2.768789 | 3436 | 给定表 |
| 36.0 | 1412 | 2.431980 | 3018 |
| 37.0 | 1355 | 2.092372 | 2596 |
| 38.0 | 1301 | 1.756908 | 2180 |
| 39.0 | 1249 | 1.420435 | 1763 |
| 40.0 | 1200 | 1.090564 | 1353 |
| 41.0 | 1152 | 0.754643 | 936 |
| 42.0 | 1107 | 0.427548 | 531 | 给定表 |
| 42.5 | 1085 | 0.2632 | 327 | 外推 |

验收：`3857→34.0、3436→35.0、3018→36.0、2596→37.0、2180→38.0、1763→39.0、
1353→40.0、936→41.0、531→42.0、327→42.5`，主机测试逐点断言全部通过。
不能继续外推的原因：33.5 ℃ 外推为 3.278 V / 4067 码，与实测开路 3.30 V / 4066 码重合；
43.0 ℃ 外推为 0.100 V / 124 码，贴近短路 0 V 轨。

## 2. 修改文件

| 文件 | 改动 |
|---|---|
| `App/temperature/ysi400_pa1.h`（新） | 10 点标定表 `YSI400_PA1_TABLE`（独立数组）、每点修正数组 `YSI400_PA1_ADJUST_CODES`（默认 0）、范围常量、转换接口 |
| `App/temperature/ysi400_pa1.c`（新） | `Ysi400Pa1Convert()` 分段线性插值（降序查表、0.01 ℃ 精度、四舍五入）、`Ysi400Pa1ConvertC10()` 0.1 ℃ 半进位、`Ysi400Pa1CodeToMv()` |
| `App/config/temperature_calibration.h` | 新增模型 `TEMP_MODEL_ID_NTC_YSI400_PA1=3` 并设为默认；PA1 阈值 3950（开路）/200（短路）及编译期守卫；默认报警上限 37.3 ℃（`TEMP_CENTI_HIGH_DEFAULT=3730`）；`TEMP_AVERAGE_WINDOW=100`（100 ms 更新）；`TEMP_MOVING_AVERAGE_POINTS=10`（1.0 s 动平均）+ `TEMP_DISPLAY_HYSTERESIS_CENTI=8`（0.08 ℃ 显示死区） |
| `App/temperature/temperature.c` | 默认走 PA1 10 点表（34.0~42.5 ℃）；100 ms 窗口更新；转换后 10 点滑动平均 + 0.08 ℃ 死区 + 0.1 ℃ 半进位；超范围/查表失败 → `TEMP_PROBE_FAULT`（`valid=false`、不钳位到端点）；2 窗确认 / 4 窗自动恢复；调试接口 |
| `App/temperature/temperature.h` | `temperature_t` 增加 `filtered_raw`、`c10`、`debug_enabled`；新增 `temperature_raw_code()`、`temperature_convert_debug()`、`temperature_debug_set()` 等 |
| `App/protocol/protocol.h` | `TEMP_STATUS` 扩展到 14 字节（前 8 字节保持 v3 兼容）；新增 `PKT_TEMP_DEBUG=0x85` |
| `App/protocol/protocol_service.c` | `TEMP_STATUS` 带调试字段（滤波后 ADC、0.1 ℃ 值、原始 ADC、调试位）；`PKT_TEMP_DEBUG` 开关；调试开启时每 `TEMP_STATUS` 周期发一行 ASCII：`DBG TEMP raw= filt= mv= T= state=` |
| `MDK-ARM/Human Heart and Body Temperature Monitor.uvprojx` | 加入 `ysi400_pa1.c` |
| `tests/host/test_temperature_ysi400_pa1.c`（新） | 10 点验收（含 34.0/42.5 外推点）、降序插值、半进位、超范围拒收、100 ms 节拍、动平均、开路阈值与恢复、边界扫描 |
| `tests/host/test_temp_wire.c` | 驱动改为按样本/窗口喂数（100 ms 窗口），健康码改为 2596（37.0 ℃） |
| `tests/host/test_temperature.c` | 时基断言 250 ms → 100 ms（2 窗 200 ms / 4 窗 400 ms） |
| `tests/host/dump_vectors.c`、`protocol_vectors.json` | `TEMP_STATUS` 黄金向量带调试扩展并重新生成 |
| `pc_monitor/protocol.py`、`app.py`、`i18n_app.py` | 解析 14 字节与旧 8 字节 `TEMP_STATUS`；`encode_temp_debug`；设备行追加 `TEMP raw/filt/mv/c10` |
| `tests/host/`、`pc_monitor/tests/`、`docs/PROTOCOL*.md` | 同步测试与文档 |

## 3. 关键行为

- **查表**：`adc_code` 超出 `[327, 3857]` 直接返回无效，**不**钳位到端点。
- **插值**：`centi = base + (d_here*100 + d_code/2)/d_code`（每度 100 个 0.01 ℃，0.01 ℃ 精度），显示再半进位到 0.1 ℃。
- **滤波**：每 100 ms 窗口平均 100 个样本 → 查表 → 10 点滑动平均（1.0 s）→ 0.08 ℃ 显示死区 → 0.1 ℃ 半进位；
  单窗毛刺被平均掉（如 37.0 ℃ 中出现一窗 39.0 ℃ → 显示 37.4 ℃）。
- **节拍**：`TEMP_AVERAGE_WINDOW=100`，1 kHz 下每 100 ms 更新一次；计算在窗口完成时做一次，
  不阻塞心电采集（DMA 双缓冲 128 ms 深度不变）。
- **故障**：`avg >= 3950`（开路，实测拔掉约 3.3 V ≈ 4095 码）或 `avg <= 200`（短路，约 0 V）
  或表内查不到 → 连续 2 窗确认 `TEMP_PROBE_FAULT`；连续 4 窗健康自动恢复显示。
- **调试**：`PKT_TEMP_DEBUG(0x85)` 打开后每 500 ms 输出
  `DBG TEMP raw=<原始ADC> filt=<滤波ADC> mv=<PA1 mV> T=<x.y>C state=OK|LOW|HIGH|FAULT|UNCAL`；
  `TEMP_STATUS` 同步带 `filtered/c10/raw_sample/debug_flags`，上位机设备行显示 `TEMP raw … filt … mv … c10 …`。

## 4. 验证结果

- 主机测试：`tools/run_host_tests.py` → 14 个二进制全部 PASS（含 PA1 表 135 checks）。
- PC 测试：`pytest` → 330 passed。
- Keil AC5：`UV4 -b` → **0 Error / 0 Warning**，`Code=42088 RO-data=3296 RW-data=472 ZI-data=7640`。
- 标定表与实测对应：实测 PA1=2.147 V（2664 码）在新表下换算为 **36.8 ℃**（旧网表模型下会判故障）。

## 5. 待硬件确认（未完成，勿写成通过）

- 表中 10 点电压/码值均为理论/外推值，`YSI400_PA1_TABLE_VERIFIED=0`；实测校准请修改
  `ysi400_pa1.h` 中的 `YSI400_PA1_TABLE` 或 `YSI400_PA1_ADJUST_CODES`。
- 烧录后需实测确认：不同温度下的 PA1 电压与显示值的偏差、探头开路/短接识别的实际阈值。
