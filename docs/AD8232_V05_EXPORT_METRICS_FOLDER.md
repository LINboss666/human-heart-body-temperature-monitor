# 导出工作簿自带 (3)(4) 指标公式 + 导出后打开文件夹（2026-12-18）

## 新增工作表

`export_xlsx` 在原有 Data / ECG Series / Temperature Series / Summary 之后追加两张表：

- **ECG Metrics / 心电指标**
  - `Beat` 表（11 行 = 11 个 R 波 / 连续 10 个心动周期）：R 时刻、`R peak = MAX(...)`、
    `Isoelectric baseline = MEDIAN(...)`、`a_i = C-D`，全部是指向 `ECG Series` 表
    `ecg_filtered_body_mv` 列 E 的 Excel 公式。
  - (3) 基线漂移：`A = MEDIAN(a_i)`、`B = MAX(baselines)-MIN(baselines)`、`B/A`、
    `=IF(B21<0.5,"通过","不通过")`。
  - (4) 噪声 VPP：10 个 TP 段（前 R 后 +420 ms 至下一 R 前 −220 ms）的去趋势 VPP，
    `=MAX(D26:D35)`、`VPP/A`、`=IF(B38<0.1,"通过","不通过")`。
  - 自动选窗：5–20 Hz FFT 带通（纯 NumPy，不依赖 SciPy）→ 100 ms 能量 →
    阈值 0.30×P95、450 ms 不应期 → 取最长规则 RR 串（0.40–1.50 s）中
    “基线 p-p / R 幅度”最小的 11 个 R 波；不足 11 拍时表内写明「规则心拍不足」。
- **Noise Calc / 噪声计算**（辅助表）
  - 每个 TP 段逐点：`x`、`滤波值 = ECG 序列!E{row}`、`线性趋势 = SLOPE(...)*x+INTERCEPT(...)`、
    `残差 = 值-趋势`；指标表的 VPP 公式引用残差列。

公式用 openpyxl 写入，Excel/WPS 打开后自动重算；合成心电验证（Excel 重算）：
A=0.3166 mV、B=0.0019 mV、B/A=0.60% 通过；VPP=0.00667 mV、VPP/A=2.11% 通过。

注意：指标表基于 `ECG Series` 的抽稀滤波列（每箱保留 max/min），与全速数据略有差异，但用于 (3)(4) 比值足够；
Data/CSV 仍只有原始列（另有 `ecg_body_mv` 原始体表估算列）。

## 导出后自动打开文件夹

`pc_monitor/app.py` 的 `_on_export` 成功写出 CSV/XLSX 后，调用
`QDesktopServices.openUrl(QUrl.fromLocalFile(导出文件所在目录))` 打开系统文件管理器（打开的是文件夹而非文件本身，
避免触发 Excel 宏提示；打开失败只忽略、不影响导出成功状态）。日志追加「已打开所在文件夹：…」。

## 验证

- `test_recording_and_export.py` 新增 `TestMetricSheets`（2 项：公式/行号/辅助表；不足心拍提示）。
- 导出/文案/界面冒烟 99 项 PASS；合成工作簿经本机 Excel COM 打开重算，公式结果与预期一致。

## 修正：导出看不到图像（2026-12-18 21:05）

- 原因 1（真 bug）：`export_xlsx` 用绝对设备时间（如 866.304 s，设备运行时间）乘采样率作为 `filt_full` 的数组下标，
  远超数组长度后被 `np.clip` 全部截到最后一点 → `ecg_filtered_mv` / `ecg_filtered_body_mv` 整列是同一个常数，
  指标公式也找不到心拍。改为对**相对首样本的时间** `times_rel = times - times[0]` 做抽稀/滤波下标映射与指标窗口，
  写出的 `device_time_s` 仍保留绝对设备时间；指标表 R 时刻显示绝对设备时间。
- 原因 2（可见性）：图表原来挂在第 4 张「汇总」表右下 D3，打开工作簿默认停在 11k 行的「数据」表。
  现新增专用工作表 **波形图（Waveforms）**：心电（仅画 `ecg_filtered_body_mv` 滤波列）在 A3、体温图在 A27
  （体温图 y 轴自动缩放到记录范围 ±0.2℃ 以上，去掉图例），并将工作簿 **active sheet 设为「波形图」**，打开即见波形。
- 原因 3（心电图观感）：原图把未滤波 `ecg_body_mv`（含 ±4 mV 50 Hz 带）与滤波后 ~0.35 mV 心电画在同一 y 轴，
  滤波心电被压成直线。现心电主图只画滤波后体表估算列；原始体表列仍在 ECG 序列/数据表中。
- 回归测试：`TestMetricSheets` 合成数据 `first_sample_index=866304`，断言打开页为 `Waveforms`、滤波列不是常数、
  11 拍公式存在；`test_recording_and_export/test_i18n/test_gui_smoke` 100 项 PASS；合成工作簿经 Excel COM 重算
  B/A=0.57% 通过、VPP/A=2.11% 通过，图表可见 QRS/T 波。
