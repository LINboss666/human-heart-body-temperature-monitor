# AD8232 V0.5 固件适配 — 修改说明

> 基线提交 `33660ed`，实际工作分支 `feature/ad8232-v05-firmware-adapt`（自 `4e20cc3` 切出，
> 保留原 `feature/pc-monitor-virtual-signal` 上已合入的 6 个用户提交）。
> 本文只描述行为，不把任何硬件事实写成“已验证”。

## 0. 交付结论（先看这里）

| 项 | 结果 |
|---|---|
| 源码可审查改动 | 完成（引脚适配 / LSE 解耦 / HR 加宽 / 导联状态机 / UI / PC / 测试） |
| 未飞线默认行为 | 导联 = UNKNOWN，HR 恒无效，RAW 照常输出 |
| LSE 失败 | 主循环 / OLED / 串口 / 采样继续运行，RTC 显示不可用 |
| HR 宽度 | 内部 `uint16_t`，协议 V3，30~300 bpm 边界测试通过 |
| RAW | 不经软件高通、不被状态机覆盖（逐 code 一致测试通过） |
| PC14/15 | 保持 LSE 配置，未作普通 GPIO / 导联输入 |
| 目标编译 | Keil AC5 通过，0 Error / 0 Warning |
| 硬件实测 | **未做**，全部留待飞线后联调 |

## 1. 引脚适配（任务 A）

### 1.1 引脚表

| 信号 | 已制版错误连接 | 目标连接 | 固件处理 |
|---|---|---|---|
| ECG_LOP | PC13 (U7.22) | **PB0 (U7.33)** | 数字输入，无内部上下拉 |
| ECG_LON | PC14 (U7.23) | **PB1 (U7.34)** | 数字输入，无内部上下拉 |
| PC13 | 被错误占用 | 保留板载 LED | 不配置、不读 |
| PC14/15 | PC14 被错误负载 | LSE 32.768kHz | 保持 LSE（`.ioc` 已如此） |
| ECG ADC | PA0 | 不变 | ADC CH0 |
| 温度 ADC | PA1 | 不变 | ADC CH1 |
| OLED | PB6/PB7 | 不变 | I2C |
| USART1 | PA9/PA10 | 不变 | 230400 |
| 按键 | PB12/13/14 | 不变 | 输入上拉 |
| 蜂鸣器 | PA8 | 不变 | （本项目未使用） |
| PA2 | 未分配 | 不变 | 未定义为 ECG_READY |

改动文件：`Core/Src/gpio.c`（MX_GPIO_Init 内新增 PB0/PB1 输入 NOPULL）、
`Human Heart and Body Temperature Monitor.ioc`（新增 PB0/PB1 为 GPIO_Input，`Mcu.PinsNb` 19→21）。

### 1.2 可信状态

- 新增 `ECG_LEAD_INPUTS_VERIFIED`（`App/config/app_config.h`），**默认 0**。
- 它只代表“飞线是否已人工确认”，与 `ECG_FRONTEND_PARAMS_VERIFIED`（模拟前端参数）、
  温度校准、`RTC 有效性` 相互独立。
- 默认构建：PB0/PB1 照常读入并送入导联状态机，原始电平经 `lead_raw`（bit0=LO+、bit1=LO-）
  输出供排障；但导联结论恒为 UNKNOWN，HR 恒无效，不会因两个脚恰好读低就宣称导联正常。
- 无开机“自认证飞线”：用户飞线并核对后，手动把 `ECG_LEAD_INPUTS_VERIFIED` 置 1 再重编译。
- RAW 采集、显示、传输在任何状态下都不被置零、插值或覆盖。

## 2. 双路导联状态机（任务 B）

新增纯 C 模块 `App/lead/lead_state.c/.h`（无 HAL，可 host 测试）。

- 内部状态（比 wire enum 丰富）：
  `UNVERIFIED / CONNECTED / DISCONNECTED / RECONNECT_WAIT / SIGNAL_POOR`。
- 协议枚举值**不变**：`UNKNOWN=0 / CONNECTED=1 / DISCONNECTED=2 / SIGNAL_POOR=3`。
- 内部→线上映射：`UNVERIFIED→UNKNOWN`、`RECONNECT_WAIT→UNKNOWN`、`CONNECTED→CONNECTED`、
  `DISCONNECTED→DISCONNECTED`、`SIGNAL_POOR→SIGNAL_POOR`。更细的内部状态经 STATUS 的
  `lead_internal`（u8）+ `lead_raw`（u8）另传到 PC，OLED 直接显示内部状态。

### 2.1 行为表（接线已人工确认时）

| 条件 | 处理 |
|---|---|
| LOP=1, LON=0 | LO+ 报警；**立即**停 HR，经 30ms 消抖后 DISCONNECTED |
| LOP=0, LON=1 | LO− 报警，同上 |
| LOP=1, LON=1 | 双路报警，同上 |
| LOP=0, LON=0 | 只代表芯片未报脱落；进入 300ms 稳定等待，不立即视为有效 |
| 双低但饱和/平线/质量不足 | SIGNAL_POOR，HR 无效 |
| 接线未确认 | UNKNOWN，HR 无效 |

### 2.2 最终时序参数（本实现取值，非硬件已验证）

- 脱落确认（消抖）：`LEAD_OFF_CONFIRM_MS = 30 ms`（建议区间 20~50ms）。
- 重连电平稳定：`LEAD_RECONNECT_STABLE_MS = 300 ms`（建议区间 200~500ms）。
- 检测器 settling 2s + calibration 2s 保持不变；重连后重新收集 RR。

关键性质：

- 脱落“立即”停 HR 靠的是原始位门控 `lead_state_hr_allowed()`，消抖只影响“何时显示 DISCONNECTED”。
- 次消抖抖动（<30ms 的 LO 毛刺）不会把 CONNECTED 打回重连等待，也不会误报 DISCONNECTED。
- 状态切换立即 `ecg_hr_invalidate()`（清 RR 窗口）+ `ecg_signal_reset_detection()`（清滤波/检测器），
  因此重连后按完整条件恢复，不复用断开前 RR 得到“秒恢复”。
- 时间消抖用单调 `now_ms`，减法回绕安全（u32 模运算，与 HAL_GetTick 一致），不依赖阻塞延时。
- GPIO 每主循环（约 5ms）采一次，不把单次读到的高电平冒充整块 128ms 每个样本的状态。
- 不靠 ADC 平线替代双路硬件脱落检测；不用两位输入推断不存在的独立 RL 脱落或前端供电状态。

## 3. 采样 / RAW / 滤波（任务 C）

- TIM3 1kHz 触发、PA0→ECG / PA1→TEMP 扫描顺序、双通道 DMA 未改动。
  核对：TIM3 挂在 APB1，`APB1 = 36MHz → ×2 = 72MHz`，PSC=71/ARR=999 → 1kHz；ADC 时钟 PCLK2/6 = 12MHz；
  采样周期 55.5 周期；TRGO=Update；块 128 帧、总 DMA 1024 字节——与 `.ioc` / `app_config.h` 一致。
- `ecg_signal_process` 的三条路径不变：RAW 原样输出 ADC code；DISPLAY 基线去除+工频梳；QRS 带通+能量积分。
- 显示路径 −3dB 约 22Hz（`test_boxcar_response_matches_its_documented_corner` 复现），三条路径在文档
  `ecg_filter_coeff.h` 中已列明。
- 断开/重连/未验证都不置零、插值或覆盖 RAW；状态字段只表达可信度。
- 软件不宣称能证明模拟 0.05Hz、硬件带宽、噪声或增益达标；0.05Hz 合成输入经 RAW 不被软件高通这一点由
  现有 `test_raw_is_never_filtered` + 逐 code 一致测试保证，实物扫频另行列出。

## 4. 采样轴连续性（任务 4.3）

- `ecg_signal_reset()` 拆成：完整复位（仍清 `sample_index`，仅上电时用）+ `ecg_signal_reset_detection()`（清滤波/检测器/质量，**保留** `sample_index`）。
- 导联断开/重连只调用 `reset_detection()`，串口 `sample_index` 不再回零。
- 连续编号、u32 回绕、新采集会话由 `ecg_signal_process` 内部 `s_sample_index` 单调维护。

## 5. 心率 30~300（任务 4.2）

- `ecg_hr_t.bpm` `uint8_t → uint16_t`，删除 `if (bpm>255) bpm=255` 截断。
- `diagnostics_t.hr_bpm`、`protocol_service` 内部缓存同改为 `uint16_t`。
- `HR_BPM_MAX_VALID` 220→300；`ECG_REFRACTORY_SAMPLES` 250ms→180ms（消除 240bpm 上限，仍高于 120ms
  MWI 单次 QRS 能量窗，不会把一个波双计）。
- 边界测试：30/60/100/220/**255/256/300** bpm 直接驱动 RR→bpm 路径，逐值断言；333 bpm 拒绝（不夹成假数）。

## 6. 协议 V3（任务 D 的协议部分）

`PROTOCOL_VERSION 2 → 3`。变更只做“明确版本升级”，不做“不动版本改字段宽”。

| 帧 | V2 | V3 |
|---|---|---|
| ECG_BATCH tail | hr_bpm u8，8 字节 | hr_bpm u16，9 字节（off 0/2/4/6/7） |
| STATUS | hr_bpm u8，43 字节 | hr_bpm u16 + lead_internal + lead_raw，46 字节 |
| SET_CONFIG | hr_low/high u8，7 字节 | hr_low/high u16，9 字节 |

- 能力位：`CAP_LEAD_HW_DETECT`（bit2）=“固件读 LO+/LO- 输出”，本构建恒置；
  `CAP_LEAD_INPUTS_VERIFIED`（bit6）=“本机飞线已确认”，仅当 `ECG_LEAD_INPUTS_VERIFIED=1`。
  二者严格区分“软件支持”与“本机接线已确认”，PC 不会因一个编译能力位显示“硬件已验证”。
- 新增状态标志 `SFLAG_RTC_UNAVAILABLE`（bit15）= LSE 缺失/RTC 计数器读不到。
- 旧 PC 无法读 V3 帧（版本检查拒绝）；PC 程序与固件同仓、同步交付。帧长/带宽见协议头注释（15.9%）。

## 7. LSE / RTC 解耦（任务 4.1）

- `SystemClock_Config` 拆三段：①HSE+PLL（必需，失败仍 `Error_Handler`）②LSE 有界尝试（失败仅记
  `s_lse_ready=false`，不死机）③外设时钟（ADC 必需；RTC 仅当 LSE 就绪才选 LSE 源）。
- `LSE_STARTUP_TIMEOUT` 5000→2000ms（有界，够健康 32k 晶振起振，死晶振 2s 内退出）。
- `MX_RTC_Init` 在 LSE 未就绪时跳过 HAL RTC 初始化与无条件日历复位，仍走 `preserve/restore`，
  `rtc_service_sync_failed()` 置位 → `rtc_unavailable` 上报，GET/SET 时间命令返回不可用而非假时间。
- 保留 `rtc_service_preserve/restore`、备份寄存器锚点与事务提交，不每次启动复位备份域、不破坏 VBAT。
- HSE 自身失败与 LSE 失败分开处理，采样时钟不变。

## 8. UI（任务 D）

- 状态页 RTC 行：`SET / NO LSE / UNSET` 三态。
- 导联文本（用内部状态）：`NOT VERIFIED / CONNECTED / LO+ OFF / LO- OFF / LO+/- OFF /
  RECONNECT.. / SIGNAL POOR`。
- 无有效 HR 显示 `-- bpm`（`HR --`），不残留旧心率；HR 值用 `%u` 直接支持到 300。
- 按键采集、波形查看/记录、温度显示、RTC 设置/读取、报警、CSV/XLSX 导出均保留。

## 9. 测试覆盖（任务 6）

见 `AD8232_V05_BUILD_AND_TEST.md`，含：引脚静态、未飞线 00/01/10/11、已接线单/双脱落与抖动与重连、
脱落不重置样本轴、RAW 逐 code、HR 边界、低频、RTC 降级、协议 V3 往返与未知包/CRC、功能回归。

## 10. 未完成 / 待硬件实测（不写“通过”）

- 真实 1kHz、ADC 电压、前端增益/偏置（`ECG_FRONTEND_PARAMS_VERIFIED=0`）。
- LSE 起振、VBAT 掉电保持、复位/冷启动。
- 飞线后 PB0/PB1 实际电平、导联电极检测、人体验证。
- 本工程无医疗设备安全认证；人体连接须电池供电+隔离。
