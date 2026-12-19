# AD8232 V0.5 第三轮复验 — 返修闭合记录

2026-12-15　｜　针对 `AD8232_V05_recheck_第三轮复验包.zip` 的意见，基线为 recheck 版。

本轮只返修第 2、3 节的实际问题（PC 过期心率、RTC 异常恢复），保留原有正确路径。
第 4 节（300 bpm 连续性）按“项目优先级”处理：未改算法，仅在报告中如实记录限制。

## 第 2 节　PC 端缓存旧心率（已修复）

- 根因：`AcquisitionEngine.metrics()` 的心率取自 `_last_batch`，导联细节取自 `status`；收到更新的
  无效 STATUS、端口关闭或停流时，旧批次仍被当作当前值。
- 修复（`pc_monitor/app.py`）：
  - 新增可撤销的实时心率字段 `_hr_valid/_hr_bpm/_hr_state/_hr_ts`；`ECG_BATCH` 重新建立它，
    `_on_status` 在**更新的无效 STATUS** 到达时撤销它（按 `device_ts_ms` 回绕安全比较，旧 STATUS 不覆盖新数据）；
  - `handle_port_closed` 撤销心率并清跨连接实时状态（保留 `session` 录制历史）；`handle_port_opened` 同样从
    干净实时状态开始，重连等新有效批次，不恢复旧缓存；
  - `stop_stream()` / `STOP_STREAM` ACK 撤销实时心率；
  - `metrics()` 改用实时字段，并选用批次与 STATUS 中较新的 flags。
- 导出细节：
  - 首个 STATUS 之前 `lead_internal`/`lead_raw` 记 `None`，CSV/XLSX 留空（不再写 `NOT VERIFIED`/`0`）；
  - 无 HELLO 时附注与摘要统一为“能力未知”，与“明确无此能力”“飞线未确认”三分。
- 断言：`pc_monitor/tests/test_pc_engine_cache.py`（7 项，完整 A→B→C→D 序列、重连、延迟旧状态、
  时间戳回绕、停流、连续流、首批留空）；复验包 `pc_probe.py` 复跑结果：
  B 行 `hr_valid=False, hr_bpm=0`，首批导出 `['CONNECTED', '', '']`，D 行 `hr_valid=False, hr_bpm=0`。

## 第 3 节　RTC 异常恢复两分支（已修复）

- 分支 1（RSF 同步超时、HAL 重试成功）：`rtc_service_preserve()` 判定不可读后，`MX_RTC_Init` 曾仍写入
  默认日历，计数从 43210 变成 0。修复：新增 `rtc_service_clock_captured()`
  （= 预读是否成功），`Core/Src/rtc.c` 仅在预读成功时才做默认 SetTime/SetDate；预读失败时保留计数并
  报 unavailable。任一启动写入失败后不再继续写默认日历（SetTime 失败即跳过 SetDate）。
- 分支 2（默认初始化成功、恢复写 BIN 失败）：`rtc_service_restore()` 曾在 `hw_set` 成功前置 `valid`，
  且失败后仍 `anchor_now()`。修复：`hw_set` 失败即 `valid=0` 并返回，不提交未确认锚点；`init()` 不再
  二次置 `valid`。
- 断言：`tests/host/test_rtc_boot.c`（真实 `Core/Src/rtc.c` + `rtc_service.c`，HAL 替身注入
  RSF 超时/初始化失败/恢复写失败）。复跑观测：
  `RSF timeout then HAL init succeeds: available=0 sync_failed=1 init_calls=1 calendar_write_calls=0 counter_after=43210`；
  `Failed saved-clock write after default init: available=1 valid=0 returned_date=1970-01-01`。

## 构建产物（已重建）

新 AXF/HEX/MAP 大小与 SHA-256 见 `AD8232_V05_BUILD_AND_TEST.md` §5；Keil 0 Error / 0 Warning，
Flash≈42.5 KB / SRAM≈7.8 KB。

## 仍待硬件实测

前端增益/偏置、ADC 电压、1 kHz 实际采样、LSE 起振、VBAT 保持、导联电极检测、人体验证——均未验证。
`ECG_LEAD_INPUTS_VERIFIED` 仍为 0。
