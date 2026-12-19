# AD8232 V0.5 返修复验 — 逐项闭合记录

2026-12-15　｜　针对 `AD8232_V05_返修复验包_2026-12-15.zip` 的复验意见。

上一轮修复被判定为“部分闭合”，本轮把复验探针的观测固化为正式断言，并关闭剩余缺陷。
所有行号/文件名以返修工程当前工作区为准。

## A　导联脱落与 HR 有效位同轮撤销（已修复）

- 根因：`lead_poll` 只在状态“跳变”时 `ecg_hr_invalidate()`，且诊断快照 `hr_valid/hr_bpm/hr_state`
  与协议缓存 `s_hr_*_latest` 只在 `consume_blocks` 拿到新 DMA 块时刷新。两个块之间拉高 LO+，STATUS
  仍带有效 75。
- 修复：`App/app.c` 的 `lead_poll` 在 `!lead_state_hr_allowed()` 的**同一轮**内撤销内部读数、诊断快照
  （`d->hr_valid/hr_bpm/hr_state`）与协议缓存（新增 `protocol_service_invalidate_hr()`，清
  `s_hr_*_latest`）。UI 读同一快照，随之下一次刷新即失效。
- 断言：`tests/host/test_lead_app.c`——首次高电平（仍在消抖）、31 ms 确认、无新 DMA 的 STATUS 均
  `hr_valid=false`；半批 ECG_BATCH 尾 `hr_bpm=0` 且 `SFLAG_HR_VALID` 清。

## B　经 SIGNAL_POOR 重连绕过准备期（已修复）

- 根因：`s_detect_age` 在脱落期间随采样继续增长；经 `RECONNECT_WAIT→SIGNAL_POOR→CONNECTED` 的路径
  被旧逻辑 `prev != SIGNAL_POOR` 排除，检测器不复位，重连时已越过 settle+calibrate。
- 修复：新增粘滞 `s_detach_pending`，DISCONNECTED 确认时置位，**进入 CONNECTED**（无论直接还是经
  SIGNAL_POOR）时清零并 `ecg_signal_reset_detection()`。复位只发生一次，质量抖动（SIGNAL_POOR↔CONNECTED）
  不触发，不反复清空质量历史。
- 断言：`test_lead_app.c` 两条路径（直接恢复、经 SIGNAL_POOR）在 settle+calibrate（4000 样本）内
  `r_peak` 数为 0，之后重新获取。

## C　RTC 未校时与不可用分离（已修复）

- 协议：`GET_RTC` 同时判断 `available` 与 `valid`——不可用→`NACK_RTC_UNAVAILABLE`(6)，已启动未校时→
  新增 `NACK_RTC_NOT_SET`(7)，不再 ACK 1970-01-01；`SET_RTC` 仍可首次设置。PC `NackReason` 同步。
- `Core/Src/rtc.c`：`HAL_RTC_Init/SetTime/SetDate` 失败不再 `Error_Handler()`，改 `rtc_service_mark_unavailable()`。
- `rtc_service.c`：`s_hw_available` 现在 = LSE 起振 ∧ 接口时钟 ∧ APB 同步（RSF），同步失败即 unavailable；
  `restore()` 加 `!s_hw_available` 守卫；`init()` 不再重算 `s_hw_available` 也不再二次置 `s_valid`；
  不可用时不清备份锚点。
- 断言：`test_rtc_service.c` 注入 RSF 超时、HAL 初始化失败、锚点恢复失败（stub 加 `g_rsf_timeout`/
  `g_tick_auto`/`stub_rtc_set_counter`）；`test_lead_app.c` 验证 GET 未校时 NACK 7、LSE 缺失 NACK 6。

## D　心率范围边界与持续表现（策略明确）

- 明确“接受窗”与“发布值”两层：接受窗 `[192,2008] ms` 是生理可置信门；发布值 `60000/中位RR` 不裁切。
  持续 192 ms→312 bpm、2008 ms→29 bpm 如实发布；真实 300 bpm 因 ±2 量化读 298~302。
- 新增：零噪声对照（7 档，±2）、192/2008 边界发布与 191/2009 拒绝、60 s 300 bpm 连续表现
  （固定 T 有效 48987/50000、最长空窗 1013 ms；缩放 T 有效 43517/50000、最长空窗 1414 ms）。
- 更正旧报告“>300 拒绝”的不实表述；±2 与 ±5 分开说明。

## E　首次连接 HELLO 与导出语义（已修复）

- 固件：首个有效命令（及 ≥5 s 后的再次命令）触发 HELLO，支持 PC 断开后不复位 MCU 的再连
  （`HELLO_REARM_MS=5000`）。
- PC：`metric_cards.set_lead` 始终采信 STATUS 的 `lead_internal`，无 HELLO 时显示“能力未知”而不再
  误报“无导联硬件”；录制导出新增 `lead_internal`/`lead_raw` 列（来自低频 STATUS，注明非逐样本），
  `lead_summary` 区分“无硬件/接线未确认/能力未知”。

## 构建产物（已重建）

新 AXF/HEX/MAP 大小与 SHA-256 见 `AD8232_V05_BUILD_AND_TEST.md` §5；Keil 0 Error / 0 Warning，
Flash≈42.5 KB / SRAM≈7.8 KB。

## 仍待硬件实测

前端增益/偏置、ADC 电压、1 kHz 实际采样、LSE 起振、VBAT 保持、导联电极检测、人体验证——均未验证。
`ECG_LEAD_INPUTS_VERIFIED` 仍为 0。
