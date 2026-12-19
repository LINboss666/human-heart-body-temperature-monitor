# AD8232 V0.5 返修说明（复核问题逐条关闭）

> 对象：上一轮交付 `human-heart-body-temperature-monitor-ad8232-v05.zip` 的复核意见。
> 本轮在原分支上继续返修，未回退到最初仓库，未改动已保留的用户提交。

## 一、LSE 不可用路径闭合（复核问题一）

**改动**（`App/rtc_service/rtc_service.c/.h`、`Core/Src/main.c`、`Core/Src/rtc.c`、
`App/protocol/protocol_service.c`、`App/app.c`、`App/ui/ui_app.c`）：

- 新增 `rtc_service_is_available()`，内部 `s_hw_available = SystemClock_LSE_Ready()`；
  只有 LSE 真正起振、RTC 外设已初始化时才为真。与 `is_valid()`（是否设过时间）严格区分。
- `hw_get()` / `hw_set()` 入口加 `if (!s_hw_available) return false;`，杜绝以 NULL/未初始化
  的 `hrtc.Instance` 调用 `HAL_RTC_GetTime/SetTime`。
- `rtc_service_init/poll` 不再无条件 `hw_get`；`rtc_service_get_timestamp()` 在未设/不可用时
  返回 0（不再返回“0 epoch + 运行秒数”推导出的假时间）。
- `rtc_service_poll` 里“清空 commit”分支改为仅在 `!s_valid && s_hw_available`（确实从未设时间）
  时执行；**硬件不可用时不清除已有有效备份锚点**，晶振恢复后可继续恢复时间。
- `PKT_GET_RTC` / `PKT_SET_RTC` 在不可用时返回 `NACK_RTC_UNAVAILABLE`（新增 nack 原因 6），
  不再 ACK 假时间；`SET_RTC` 也不在不可用时尝试 `hw_set`。
- UI：状态页 RTC 行 `SET / NO LSE / UNSET`；面板时钟在不可用/未设时显示 `RTC --` / `--:--`。

**证据**：新增 `tests/host/test_rtc_service.c`（HAL stub，17 项），断言 LSE 缺失时
`g_rtc_read_calls == 0`、`set_datetime` 返回 false、`get_timestamp()==0`、有效锚点 commit
未被清除；LSE 正常路径回归。Stub 位于 `tests/host/rtc_stub/`。

## 二、重连后 settling/calibration 被跳过（复核问题二）

**改动**（`App/ecg/ecg_signal.c`）：新增检测器相对年龄 `s_detect_age`，`detect_qrs()` 的
2s 稳定 + 2s 校准窗口改用它判断；`ecg_signal_reset_detection()` 复位 `s_detect_age` 但
保留 `s_sample_index`。

**证据**：新增 `test_reconnect_reruns_settle_and_calibrate`——先跑 25s 使 `sample_index`
远超 4000，再 `reset_detection`，断言复位后 4000 样本内无 R 峰、`sample_index` 不回零、
之后重新检出。（原探针实测“复位后 1ms 即检出 1 个 R 峰”已消除。）

## 三、心率 30～300 完整波形检测（复核问题三）

**改动**（`App/config/ecg_config.h`）：RR 接受窗增加 `ECG_RR_JITTER_SAMPLES = 8` 的检测器
抖动容差（`RR_MIN=192`、`RR_MAX=2008`），使 30/300 bpm 边界不再因 ±2~3ms 抖动被误拒绝。
显示值仍为原始 `60000/RR`，该容差只决定哪些间期“生理上可信”。

**分析与证据**：
- 实测抖动：30 bpm 时 RR∈[1998,2002]（±2ms）；300 bpm 用固定 240ms T 波的旧激励时
  RR∈[186,213]（±14ms），改用随心率缩短 QT 的真实激励后 RR∈[197,203]（±3ms）。
- 固定 240ms T 波在 ≥250 bpm 时与下一心搏重叠，属**激励波形伪影而非检测器缺陷**（真实
  ECG 的 QT 随心率缩短）。新增 `run_stream_realistic`（QT 随心率缩放）。
- 新增 `test_full_waveform_hr_range`：干净+带噪，30/60/100/220/255/256/300 全测，
  断言 valid 且 bpm 误差 ≤5；320/25 bpm（范围外）被拒绝。
- 三种结论分开：字段能表示（u16，255/256/300 边界测试）、RR 算得出（RR→bpm 直测）、
  波形能检测（本端到端测试）。未通过项如实列入（见下）。

## 四、导联/质量切换与 RR 一致性（复核问题四）

**改动**（`App/app.c`）：
- 采样循环中 `ecg_hr_notify_beat` 仅在 `lead_state_hr_allowed()` 时调用——质量差/脱落期间
  不再向 RR 窗口积累可信间期，恢复后不可能“秒恢复”出旧 RR。
- `lead_poll` 状态切换：任何“离开 CONNECTED”的切换立即 `ecg_hr_invalidate()`（清 RR）；
  “硬件事件”（脱落、或重连完成）额外 `ecg_signal_reset_detection()`；`SIGNAL_POOR↔CONNECTED`
  只清读数、不重置检测器（快速恢复）。
- 注释明确 128ms 历史块的保守边界：GPIO 在块处理前采样，块内历史样本统一用当前门控，
  属“过失效”而非“欠失效”；重连经稳定等待+检测器重新 settle/calibrate 重建信任。

**证据**：`test_lead_state.c`（6035 项）覆盖短毛刺不跌落、质量差=SIGNAL_POOR 且 HR 不允许、
重连稳定等待、u32 回绕；`hr_allowed` 的门控源即被测状态机。跨块/无新 DMA 块属于 app.c
集成，由 Keil 编译 + 代码审查覆盖（见报告）。

## 五、PC 端可见状态接入（复核问题五）

**改动**（`pc_monitor/protocol.py`、`app.py`、`widgets/metric_cards.py`、`i18n_*.py`）：
- 新增 `LeadInternal` 枚举与 `lead_internal_name()`；`set_lead` 优先用 `lead_internal` +
  `lead_raw` + `CAP_LEAD_INPUTS_VERIFIED` 区分：接线未确认 / 重连中 / LO+ 脱落 / LO− 脱落 /
  双路脱落 / 信号差 / 已连接且接线已验证。
- `_device_line` 的 RTC 行区分 `valid / unavailable / not set`。
- 更新 i18n 中文表。

**证据**：新增 `tests/test_lead_rtc_model.py`（无 GUI 数据模型测试）+ `test_framing.py`
补 `SFLAG_RTC_UNAVAILABLE` 位与 `NackReason.RTC_UNAVAILABLE`。全部 294 项 PC 测试通过。

## 附：system-cc 下 host 测试问题（复核“验证边界”）

- `test_protocol.c` 越界写：填充循环 `<= PKT_MAX_PAYLOAD` → `<`（消除 payload[64] 越界）。
- `test_ui_frame.c` 截断告警：`s_status_rows[8][24]`、`s_clock_text[24]`、`s_rec_text[18]`
  加宽，消除 `-Werror=format-truncation`。
- `test_font_format.c` 段错误：根因是字体 `start_unicode` 指向数组末尾之外，Unicode 查找
  越界读。`tools/gen_oled_fonts.py` 增补 4 字节 Unicode 跳转终结项（`{0,0xFFFF}`）并重新
  生成字体（1113→1117 字节），使 >0xFF 码点安全返回“无字形”。
- `tools/run_host_tests.py` 新增 `--cc gcc/cc/clang`，同一套件可在系统编译器下复现。

## 仍未完成 / 待实测

真实 1kHz、ADC 电压、前端增益/偏置、LSE 起振、VBAT 掉电保持、导联电极检测、人体验证——
均未验证。`ECG_LEAD_INPUTS_VERIFIED` 默认仍为 0；飞线完成并核对后才置 1 重编译。
