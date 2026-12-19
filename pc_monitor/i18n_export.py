"""Chinese strings for :mod:`pc_monitor.export` (and the row/recorder text it
writes). See :mod:`pc_monitor.i18n` for the contract: the key is the English
literal exactly as it appears at the point of writing, so ``--lang en`` still
produces the original English workbook.

What deliberately has **no** entry here, and therefore stays English in a
Chinese file: packet names, ``sample_index``/``lead_state``-style field names as
they appear inside a label, ``TempState``/``LeadState``/``Capability`` member
names, units, hex, timestamps, and the ``origin`` marker of a row -- a record
whose vocabulary stopped matching ``docs/PROTOCOL.md`` would no longer be a
record.  CSV/XLSX column labels are therefore additive: the Chinese label comes
first and the field name it translates stays behind it.
"""

from . import i18n

ZH: dict[str, str] = {
    # -- sheet tabs: exported files are read by people, not only by scripts --
    "Data": "数据",
    "Summary": "汇总",
    "ECG Series": "ECG 序列",
    "Waveforms": "波形图",
    "Temperature Series": "温度序列",
    "%s body temperature (degC)": "%s 体温（℃）",
    "body temperature (degC)": "体温（℃）",
    # -- column labels, both the CSV header row and the Data sheet's first row.
    #    Order and column content never change; only this text does.
    "host_timestamp": "主机时间戳 host_timestamp",
    "host_epoch_s": "主机纪元秒 host_epoch_s",
    "device_ts_ms": "设备时间戳(ms) device_ts_ms",
    "sample_index": "样本序号 sample_index",
    "sample_time_s": "样本时刻(s) sample_time_s",
    "ecg_raw": "ECG 原始码值 ecg_raw",
    "ecg_pin_mv": "引脚电压(mV) ecg_pin_mv",
    "ecg_filtered_mv": "滤波后引脚电压(mV) ecg_filtered_mv",
    "ecg_body_mv": "体表估算电压(mV) ecg_body_mv",
    "ecg_filtered_body_mv": "体表估算滤波后电压(mV) ecg_filtered_body_mv",
    "temp_raw": "温度原始码值 temp_raw",
    "temp_centi": "温度百分度 temp_centi",
    "temp_c": "温度摄氏度 temp_c",
    "hr_bpm": "心率(bpm) hr_bpm",
    "hr_valid": "心率有效标记 hr_valid",
    "hr_state": "心率状态 hr_state",
    "lead_state": "导联状态 lead_state",
    "lead_internal": "导联详细状态 lead_internal",
    "lead_raw": "导联原始电平 lead_raw",
    "probe_state": "探头状态 probe_state",
    "status_flags": "状态标志 status_flags",
    "origin": "数据来源 origin",
    "device_time_s": "设备时间(s) device_time_s",
    # -- formula-driven (3)(4) metric sheets --
    "ECG Metrics": "心电指标",
    "Noise Calc": "噪声计算",
    "ECG metric check -- baseline wander (3) and noise (4), computed from the "
    "filtered ECG Series sheet": (
        "心电指标自检 —— 基线漂移 (3) 与噪声 (4)，由滤波后的 ECG 序列表公式计算"
    ),
    "Source: column ecg_filtered_body_mv of sheet '%s' (zero-phase filtered, "
    "body-surface estimate in mV; ratios are identical in pin mV). The cleanest "
    "run of 11 regular R peaks (10 cardiac cycles) in this recording is chosen "
    "automatically.": (
        "数据来源：工作表“%s”的 ecg_filtered_body_mv 列（零相位滤波后的体表估算电压，"
        "单位 mV；用引脚 mV 计算比值完全相同）。本记录中自动挑选最干净的 11 个规则 R 波"
        "（连续 10 个心动周期）。"
    ),
    "Not enough regular beats (need 11 R peaks forming 10 regular cycles), "
    "so the formulas below are not filled.": (
        "规则心拍不足（需要 11 个 R 波组成连续 10 个心动周期），因此未填写下方公式。"
    ),
    "Helper calculation for (4): each TP segment is linearly detrended; the "
    "residual column is used for VPP.": (
        "(4) 的辅助计算：每个 TP 段先扣除线性趋势，VPP 由残差列计算。"
    ),
    "Interval": "间期",
    "x (s from segment start)": "x（距该段起点 s）",
    "Filtered value (mV)": "滤波值（mV）",
    "Linear trend (mV)": "线性趋势（mV）",
    "Residual (mV)": "残差（mV）",
    "Beat": "心拍",
    "R time (s)": "R 波时刻（s）",
    "R peak (mV)": "R 波峰值（mV）",
    "Isoelectric baseline (mV)": "等电位基线（mV）",
    "R amplitude a_i (mV)": "R 波幅度 a_i（mV）",
    "(3) Baseline wander: B / A < 50%": "(3) 基线漂移：B / A < 50%",
    "R amplitude A (median of a_i, mV)": "R 波幅度 A（a_i 中位数，mV）",
    "Baseline wander B (max - min of baselines, mV)": (
        "基线漂移 B（基线最大值 − 最小值，mV）"
    ),
    "Baseline wander ratio B / A": "基线漂移占比 B / A",
    "Verdict (3)": "判定 (3)",
    "(4) Noise VPP / A < 10% (TP segment: +420 ms after R to -220 ms before the "
    "next R; linear trend removed)": (
        "(4) 噪声 VPP / A < 10%（TP 段：R 后 +420 ms 至下一个 R 前 −220 ms；已去线性趋势）"
    ),
    "From R (s)": "起始 R 时刻（s）",
    "To R (s)": "结束 R 时刻（s）",
    "Detrended VPP (mV)": "去趋势后 VPP（mV）",
    "Noise VPP (max over 10 intervals, mV)": "噪声 VPP（10 个间期中的最大值，mV）",
    "Noise ratio VPP / A": "噪声占比 VPP / A",
    "Verdict (4)": "判定 (4)",
    "PASS": "通过",
    "FAIL": "不通过",
    "Ratio = B / A. Limits: baseline wander < 50 % of R, noise VPP < 10 % of R "
    "(course items 3 and 4).": (
        "比值 = B / A。限值：基线漂移 < R 波幅度的 50%，噪声峰峰值 < R 波幅度的 10%"
        "（课程指标第 3、4 项）。"
    ),
    # -- the export summary line the event log and status bar show --
    "%s: %d rows": "%s：%d 行",
    "%s: %d rows, sheets %s, %d chart points": "%s：%d 行，工作表 %s，图表 %d 个绘制点",
    # -- Summary sheet: block heading, table head, warning --
    "ECG + body temperature recording -- summary": "心电 + 体温记录 —— 汇总表",
    "DEMO / SYNTHETIC DATA -- GENERATED ON THIS PC, NOT MEASURED": (
        "演示 / 合成数据 —— 由本机生成，未经测量，不得作为实测结果"
    ),
    "Item": "项目",
    "Value": "数值",
    # -- Summary key/value block --
    "Recording origin": "记录来源",
    "Synthetic data?": "是否为合成数据？",
    "YES -- DEMO MODE": "是 —— 演示模式生成",
    "yes": "是",
    "no": "否",
    "n/a": "无",
    "none": "无",
    "Source": "数据源",
    "Device identity (HELLO)": "设备标识（HELLO）",
    "Device capabilities": "设备能力",
    "no HELLO received: capabilities unknown": (
        "未收到 HELLO：设备能力未知"
    ),
    "present: %s | absent: %s": "具备：%s | 不具备：%s",
    "Started (PC clock)": "开始时间（PC 时钟）",
    "Stopped (PC clock)": "停止时间（PC 时钟）",
    "Duration": "时长",
    "Duration (h:mm:ss.s)": "时长（时:分:秒.秒）",
    "Sample rate (from ECG_BATCH)": "采样率（取自 ECG_BATCH）",
    "Rows in Data sheet": "“数据”工作表行数",
    "ECG samples": "ECG 采样点数",
    "First sample_index": "首个 sample_index",
    "Last sample_index": "末个 sample_index",
    "Index span": "序号跨度",
    "Samples missing (index span - stored)": "缺失样本数（序号跨度减已存数）",
    "Heart-rate reports valid": "有效心率报告数",
    "Heart rate mean (valid)": "平均心率（仅有效值）",
    "Heart rate min (valid)": "最低心率（仅有效值）",
    "Heart rate max (valid)": "最高心率（仅有效值）",
    "Temperature reports valid": "有效温度报告数",
    "Temperature mean (degC)": "平均温度（degC）",
    "Temperature min (degC)": "最低温度（degC）",
    "Temperature max (degC)": "最高温度（degC）",
    "Temperature certified?": "温度是否经过认证？",
    "no (TEMP_UNCALIBRATED)": "否（TEMP_UNCALIBRATED）",
    "Lead state": "导联状态",
    "UNKNOWN only (no lead-off hardware)": "始终为 UNKNOWN（无导联脱落检测硬件）",
    "UNKNOWN only (capabilities unknown)": "始终为 UNKNOWN（能力未知）",
    "UNKNOWN only (wiring not confirmed)": "始终为 UNKNOWN（接线尚未确认）",
    "UNKNOWN only (verified wiring, never connected)": "始终为 UNKNOWN（接线已确认，从未连接）",
    "see Data sheet": "见“数据”工作表",
    "Probe state": "探头状态",
    "no data": "无数据",
    " (temperature uncertified)": "（温度未经认证）",
    "ECG raw min / max (ADC code)": "ECG 原始码值最小 / 最大（ADC 码）",
    "Packets received": "接收报文数",
    "Sequence gaps": "序列号空洞数",
    "Packets missing by sequence": "按序列号推算的缺失报文数",
    "ECG index gaps (batches lost)": "ECG 序号跳变（丢失批次数）",
    # matches pc_monitor/i18n_widgets.py: the same label in two places must
    # not be rendered two ways (test_i18n fails on a cross-table collision).
    "CRC errors": "CRC 错误",
    "Discarded bytes (resync)": "重同步丢弃字节数",
    "Protocol version": "协议版本",
    "Frame layout": "帧结构",
    "ECG_BATCH payload = %d + 2n bytes (tail = %d)": "ECG_BATCH 负载 = %d + 2n 字节（尾部 = %d）",
    "Exported at (PC clock)": "导出时间（PC 时钟）",
    "Exporter": "导出工具",
    # -- the decimated series sheet and the embedded chart --
    "Decimated for the chart only. The complete record is on '%s'. "
    "1 plotted point ~= %d sample(s); each bin contributes its maximum and "
    "minimum so the QRS survives.": (
        "本表仅为绘图抽稀，完整记录见“%s”工作表。1 个绘制点约等于 %d 个采样点；"
        "每个分箱各取最大值与最小值，因此 QRS 波不会被抹平。"
    ),
    "%s ECG -- filtered, estimated body-surface millivolts (G=156)": (
        "%s ECG —— 滤波后体表估算电压（毫伏，G=156）"
    ),
    "ECG (filtered, estimated body-surface mV) and body temperature charts -- "
    "interactive Excel charts bound to the ECG Series / Temperature Series sheets.": (
        "心电（滤波后，体表估算 mV）与体温波形图 —— 绑定 ECG 序列 / 温度序列工作表的 Excel 交互图表。"
    ),
    "%s ECG mV": "%s ECG（mV）",
    "DEMO / SYNTHETIC": "演示 / 合成数据",
    "Device": "设备",
    "device": "设备",
    "device time (s, from first_sample_index at 1 kHz)": (
        "设备时间（s，由 first_sample_index 按 1 kHz 推算）"
    ),
    "filtered body-surface voltage (mV) = (pin mV - 1650) / 156; "
    "0.8 Hz HP + 50/100/150 Hz notch + 25 Hz LP": (
        "滤波后体表估算电压（mV）=（引脚 mV − 1650）/ 156；"
        "0.8 Hz 高通 + 50/100/150 Hz 陷波 + 25 Hz 低通"
    ),
    # -- "how to read this file": recorder caveats, translated as written --
    "How to read this file (limits stated by the firmware contract)": (
        "如何阅读本文件（固件契约已声明的限制）"
    ),
    "SYNTHETIC DATA: this recording was generated by --demo. It is not a "
    "measurement and must not be presented as one.": (
        "合成数据（SYNTHETIC DATA）：本记录由 --demo 生成，不是测量结果，"
        "严禁作为测量结果呈现。"
    ),
    "MIXED SOURCE: part of this recording was synthesized on this PC by the Virtual "
    "signal switch. The origin column names which rows, and none of those are "
    "measurements.": (
        "混合来源（MIXED SOURCE）：本记录中有一部分是上位机用「虚拟信号」开关在本机合成的，"
        "origin 列指明是哪些行，那些行都不是测量结果。"
    ),
    "ecg_pin_mv is raw, unfiltered ADC code converted to millivolts at the MCU "
    "pin with VDDA = 3.30 V. It is a pin voltage, not a body-surface potential.": (
        "ecg_pin_mv 是未经滤波的原始 ADC 码按 VDDA = 3.30 V 换算出的 MCU 引脚毫伏数，"
        "它是引脚电压，不是体表电位。"
    ),
    "ecg_body_mv (Data/CSV) and ecg_body_mv / ecg_filtered_body_mv (ECG Series) "
    "estimate the body-surface potential as (pin millivolts - 1650 mV) / 156, "
    "using the front-end gain 156, offset 1.65 V and VDDA 3.30 V supplied by the "
    "hardware design. These are nominal estimates, not a bench calibration with a "
    "signal generator.": (
        "ecg_body_mv（数据/CSV）与 ecg_body_mv / ecg_filtered_body_mv（ECG 序列）按"
        "（引脚毫伏 − 1650 mV）/ 156 估算体表电位，采用硬件设计给定的前端增益 156、"
        "偏置 1.65 V 与 VDDA 3.30 V。这些是按设计参数得到的估算值，未经信号源实测标定。"
    ),
    "ecg_filtered_mv (ECG Series sheet only) is a zero-phase display filter applied "
    "to raw pin millivolts: 0.8 Hz high-pass, 50/100/150 Hz notch, 25 Hz low-pass. "
    "It is for reading the waveform (baseline wander / noise checks), not a "
    "diagnostic signal; the Data sheet keeps the raw samples.": (
        "ecg_filtered_mv（仅 ECG Series 工作表）是对原始引脚毫伏做的零相位显示滤波："
        "0.8 Hz 高通 + 50/100/150 Hz 陷波 + 25 Hz 低通，用于读波形（基线漂移/噪声检查），"
        "不是诊断信号；数据表保留原始采样。"
    ),
    "Temperature degrees are blank wherever the device reported "
    "TEMP_UNCALIBRATED (TEMP_SENSOR_MODEL is uncalibrated in this baseline), "
    "so the temperature statistics cover only certified samples.": (
        "设备报告 TEMP_UNCALIBRATED 之处，温度摄氏度一栏留空（本基线的 "
        "TEMP_SENSOR_MODEL 尚未校准），因此温度统计只涵盖已认证样本。"
    ),
    "temp_c is blank whenever the device did not certify the temperature.": (
        "设备未认证温度时，temp_c 一律留空。"
    ),
    "lead_state is UNKNOWN throughout and no HELLO was received, so the "
    "device capabilities are unknown: it is not known whether lead-off "
    "detection hardware exists or whether its wiring is confirmed.": (
        "lead_state 全程为 UNKNOWN，且未收到 HELLO，设备能力未知：既无法确认是否存在"
        "导联脱落检测硬件，也无法确认飞线是否已确认。"
    ),
    "lead_state is UNKNOWN throughout: no lead-off detection hardware is "
    "advertised (CAP_LEAD_HW_DETECT clear), so no electrode verdict exists.": (
        "lead_state 全程为 UNKNOWN：设备未声明导联脱落检测硬件（CAP_LEAD_HW_DETECT "
        "位为 0），因此不存在任何电极状态结论。"
    ),
    "lead_state is UNKNOWN throughout: the board reads LO+/LO- but the "
    "fly-wiring is not yet confirmed (CAP_LEAD_INPUTS_VERIFIED clear), so "
    "UNKNOWN means 'wiring not confirmed', not a disconnected verdict.": (
        "lead_state 全程为 UNKNOWN：本板已读取 LO+/LO-，但飞线尚未确认"
        "（CAP_LEAD_INPUTS_VERIFIED 位为 0），因此 UNKNOWN 表示“接线尚未确认”，"
        "而不是脱落判定。"
    ),
    "lead_state is UNKNOWN throughout despite verified lead inputs; the "
    "electrodes were never confirmed connected during this recording.": (
        "lead_state 全程为 UNKNOWN，尽管导联输入已确认：本次记录期间电极始终未被"
        "确认为已连接。"
    ),
    "lead_state is carried per ECG_BATCH; the richer lead detail (lead_internal / "
    "lead_raw) comes from the low-rate STATUS packet (2 Hz) and is attached to each "
    "batch as the latest-known value, not a per-sample measurement.": (
        "lead_state 随每个 ECG_BATCH 记录；更详细的导联状态（lead_internal / "
        "lead_raw）来自低频 STATUS 报文（2 Hz），以“最近已知值”附着到各批次，"
        "并非逐样本同步测量。"
    ),
    "host_timestamp is per-batch arrival time; per-sample timing comes from "
    "first_sample_index at 1 kHz, which is the contract's authoritative time axis.": (
        "host_timestamp 是各批次的到达时刻；逐样本时间取自 first_sample_index（1 kHz），"
        "后者才是契约规定的时间基准。"
    ),
    "%d batch(es) disagreed about heart-rate validity across hr_bpm / hr_state / "
    "SFLAG_HR_VALID; those were recorded as invalid.": (
        "有 %d 个批次在 hr_bpm / hr_state / SFLAG_HR_VALID 三处对心率有效性的判定"
        "不一致，这些批次均按无效记录。"
    ),
}

i18n.register(ZH)
