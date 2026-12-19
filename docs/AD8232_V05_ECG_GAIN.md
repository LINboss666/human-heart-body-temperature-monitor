# AD8232 V0.5 — 心电前端增益/偏置参数与体表估算 mV（2026-12-18）

## 参数（硬件给定）

| 量 | 值 | 说明 |
|---|---|---|
| `ECG_FRONTEND_GAIN` | **156** | AD8232 前端电压增益，硬件设计给定 |
| `ECG_FRONTEND_OFFSET_MV` | **1650 mV** | 输出直流偏置（1.65 V，单电源中点） |
| `VDDA_MV` | **3300 mV** | ADC 参考电压 3.30 V |

换算关系（`App/config/app_config.h`）：

```
V_PA0 (mV) = V_heart (mV) * 156 + 1650
V_heart (mV) = (V_PA0 - 1650) / 156
V_PA0 (mV) = ADC_code * 3300 / 4095
```

`ECG_FRONTEND_PARAMS_VERIFIED` 置 1，HELLO 能力位 `CAP_FRONTEND_VERIFIED` 随之上报。
这些是硬件设计参数，**不是用信号源标定的实测值**；导出说明中明确写成“估算值（nominal estimate）”。

## 上位机换算与导出

- `pc_monitor/protocol.py`：`ECG_FRONTEND_GAIN=156.0`、`ECG_FRONTEND_OFFSET_MV=1650.0`、
  `ecg_pin_to_body_mv(pin_mv) = (pin_mv - 1650) / 156`。
- `Data` 表 / CSV 末尾新增列 `ecg_body_mv`（体表估算电压，未滤波）。
- `ECG Series` 表保留 `ecg_pin_mv`、`ecg_filtered_mv`，新增 `ecg_body_mv`、`ecg_filtered_body_mv`；
  Excel 心电图改画后两列（体表估算 mV，G=156），纵轴 `0.000` 格式。
- 导出 Summary 的说明更新为：`ecg_pin_mv` 是引脚电压；`ecg_body_mv` 是按硬件给定
  G=156 / 偏置 1.65 V / VDDA 3.30 V 的体表估算，未经信号源实测标定。
- 实时波形页仍画 MCU 引脚 mV（纵轴标签不变），中点参考线提示改为“中点偏置 1650 mV（前端增益 156）”。

## 对指标的影响

基线漂移（<50% R）与噪声（<10% R）都是相对 R 波幅度的比值，增益换算在分子分母中约掉；
QRS 检测为自适应阈值，也不受影响。只有绝对毫伏值从引脚量纲（R 波约 60–70 mV）变为
体表量纲（R 波约 0.35–0.4 mV），与正常人体心电幅度量级一致。

## 验证

- 主机 14 项测试 PASS；PC 导出/协议/i18n/引擎缓存 149 项 PASS（含新增体表列换算断言）。
- Keil AC5：0 Error / 0 Warning，`Code=43124 RO-data=7216 RW-data=480 ZI-data=7648`；已 J-Link 烧录。
