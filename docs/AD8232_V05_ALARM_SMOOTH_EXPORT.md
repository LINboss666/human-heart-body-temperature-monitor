# AD8232 V0.5 — 蜂鸣器报警 / 温度防抖 / 滤波导出（2026-12-18）

## 1. 蜂鸣器报警（PA8 / TIM1_CH1）

- 新增 `App/alarm/buzzer.h/.c`：PA8 复用为 TIM1_CH1 PWM，72 MHz /(71+1)/(369+1) = **2702.7 Hz**，50% 占空比；
  `buzzer_init()` 在 `App_Init()` 配置引脚与 TIM1；`buzzer_poll(now_ms, alarm)` 在主循环运行。
- 报警联动（`App_Loop`）：`hr_valid && (HR_LOW || HR_HIGH)` 或 `temp_valid && (TEMP_LOW || TEMP_HIGH)` 时响；
  导联脱落/探头故障时 HR/TEMP 无效，因此不会误响。
- 节奏：`BUZZER_ALARM_ON_MS=200` / `BUZZER_ALARM_PERIOD_MS=1000`（`App/config/app_config.h`），
  条件解除立即静音。默认报警带：HR 60~100 bpm，体温 35.0~37.3 ℃（腋温发热线；可在 OLED SETTINGS / 上位机 SET_CONFIG 改）。
- Keil 工程加入 `App/alarm/buzzer.c`；`tests/host/app_harness.c` 提供空桩。

## 2. 温度防抖（满足“佩戴稳定后跳动 ≤0.2 ℃”）

- `TEMP_MOVING_AVERAGE_POINTS` 5 → **10**（1.0 s 滑动平均，100 ms 更新不变）。
- 新增 `TEMP_DISPLAY_HYSTERESIS_CENTI = 8`（0.08 ℃）：显示值只在滑动平均离开当前显示值 ≥0.08 ℃ 时跟随，
  低于 0.1 ℃ 分辨率，抑制末位来回跳。
- 探头故障/恢复时清空滑动平均与显示死区，重新接入后首个健康值立即显示。
- 主机测试：`test_temperature_ysi400_pa1.c` 更新单窗毛刺期望并新增死区测试（119 checks PASS）。

## 3. 导出增加滤波后电压（配合 10 周期基线漂移/噪声检查）

- `pc_monitor/export.py`：`ECG Series` 工作表增加第 3 列 `ecg_filtered_mv`；对原始引脚毫伏做
  **零相位显示滤波**（0.8 Hz 高通 + 50/100/150 Hz 陷波 + 25 Hz 低通，复用 `pc_monitor/dsp.py`），
  与原始列同点对齐；Excel 内嵌图表改为 **原始 + 滤波后两条曲线**（标题/纵轴同步更新）。
- `Data` 表与 CSV **保持 RAW 不变**（`ecg_pin_mv` 仍是未滤波原始码换算的引脚毫伏）。
- Summary 增加说明：`ecg_filtered_mv` 仅用于读波形，不是诊断信号。
- 新增测试 `TestFilteredChartSeries`（导出列=3 且滤波值与原始不同）；i18n 表同步。

## 4. 温度显示范围扩充（已按结论实施，见 2026-12-18 采样/UI/导出说明）

用给定 8 点表可精确反推前端关系 `V = 33.0·R/(1300+R) − 14.7494`（8 点误差 <0.05 mV），
R-T 用 8 点拟合 Steinhart-Hart（表内误差 0.007 ℃）后外推：

| 温度 ℃ | 外推 R Ω | PA1 电压 V | ADC 码 | 说明 |
|---|---|---|---|---|
| 33.5 | 1565 | 3.278 | 4067 | 与开路实测 3.28 V/4066 码重合，不可用 |
| 34.0 | 1533 | 3.108 | 3857 | 可扩下限（需把开路阈值 3500→≈3950） |
| 35.0 | 1471 | 2.769 | 3436 | 现表下限 |
| 42.0 | 1107 | 0.427 | 531 | 现表上限 |
| 42.5 | 1085 | 0.263 | 327 | 可扩上限（需把短路阈值 400→≈200） |
| 43.0 | 1064 | 0.100 | 124 | 贴近 0 V 轨，余量太小，不建议 |

结论（已实施）：显示范围扩充为 **34.0 ~ 42.5 ℃**（增加 34.0=3857 码与 42.5=327 码两个外推点，阈值改 3950/200，
标注为外推理论值）；33.5 ℃ 以下与开路无法区分，43.0 ℃ 以上贴近 0 V 轨/短路判断。

## 心率蜂鸣器报警规则修正（2026-12-18 21:42）

- 旧逻辑：`hr_valid && (hr_state == HR_LOW || HR_HIGH)`（按状态词，且可被显示门限改动影响）。
- 新逻辑（`App/app.c` App_Loop）：`hr_alarm = hr_valid && hr_bpm > 0 && (hr_bpm < HR_ALARM_LOW_BPM(60) || hr_bpm > HR_ALARM_HIGH_BPM(100))`。
  - 没有心率显示（`--` / INVALID / ACQUIRING / 导联脱落 / 停止采样，`hr_valid=0` 或 `bpm=0`）一律不响；
  - 只有显示中的有效心率 **<60 bpm 或 >100 bpm** 才触发蜂鸣器（200 ms 响、1 s 周期），60～100 正常不响；
  - 阈值常量在 `App/config/app_config.h`：`HR_ALARM_LOW_BPM=60U`、`HR_ALARM_HIGH_BPM=100U`。
- 体温报警逻辑不变（`temp_valid && (TEMP_LOW || TEMP_HIGH)`），任一报警有效即响。
- 主机 14 项测试 PASS；Keil 0/0 `Code=43128 RO-data=7216 RW=480 ZI=7648`；烧录时 J-Link 不在线，待插入后烧录 `hhbtm_hr_alarm60_100.hex`。
