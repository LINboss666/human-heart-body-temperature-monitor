# AD8232 V0.5 — 开源中文字库试用（Ark Pixel Font 12px 子集，2026-12-18）

## 来源与授权

- 字库：**Ark Pixel Font（方舟像素字体）12px**，<https://github.com/TakWolf/ark-pixel-font>
  （release 2026.11.10，仓库 master 字形源文件 `assets/glyphs/12/cmap/common/`）。
- 授权：**SIL Open Font License 1.1**（copyright TakWolf）；许可证全文见
  `ThirdParty/ark_pixel_font/LICENSE-OFL.txt`（未修改），未使用保留字体名。
- 按界面用字取所需 118 个汉字/符号（12×12 原始 PNG 字形，随附于 `ThirdParty/ark_pixel_font/glyphs12/`），
  未整体引入字库；`tools/gen_oled_fonts.py` 把它们重打包进 `App/ui/ui_fonts.c` 的
  u8g2 压缩格式（Unicode 跳转表 + 3 字节 Unicode 记录头 + 与 ASCII 相同的度量/RLE 数据）。

## 已收字形（115 个）

覆盖首页、ECG 页、主菜单/日期时间/设置菜单、监测/诊断/关于信息页、对话框（返回/取消/确定/开/关/提示）、Toast 与 ℃ 符号；完整清单即 `ThirdParty/ark_pixel_font/glyphs12/` 下的 4 位十六进制 PNG 文件名。

新增字形直接放入 `glyphs12/<4位HEX>.png` 后运行 `tools/gen_oled_fonts.py` 即可（生成器按目录自动收集，无需改列表）。

## 字库数据

- 总计 **213 字形**（95 ASCII + 118 CJK/符号），**5010 字节**（原 ASCII-only 为 1117 字节，
  增加 3806 字节；Keil Flash 余量仍约 17 KB）。
- ASCII：宽 5 / 高 7 / advance 6；汉字：宽 12 / 高 12 / advance 12（满格，12px 一行）。
- 头部度量修正：原字体 ascent_text=7、y_offset=-7 在 KK_UI 的
  `OLED_FONT_POS_TOP + OLED_FONT_REF_ALL` 下把文字整体画在 **y+8**，导致首页第 5 行
  （y=56）落到 64..70 行被裁掉。新头 `max 12x12, y_offset=-12, ascent_text=0` 使
  ASCII 与 12×12 汉字都从 **y+1** 开始绘制：实测首页 5 行落在 10..63 行内全部可见，
  菜单标题/行/高亮框仍在 2..49 行内正常显示。

## 生成与测试

- 生成：`python tools/gen_oled_fonts.py`（纯标准库解析 PNG，无第三方依赖）。
- 测试：`tests/host/test_font_format.c` 用 vendored 解码器验证全部 118 个字形走
  Unicode 路径、advance=12、非空且两两不同、子集外汉字（如 一 U+4E00）回退空格且不画垃圾、
  UTF-8 宽度（4 汉字=48、“LEAD 常”=42）、POS_TOP 顶部对齐；`6528 checks PASS`。
- `test_ui_frame.c` 36 checks PASS（真实 UI 阴影面板：首页 5 行可行内显示、ECG 页右上角框）。

## 局限（下一步 OLED 方案要处理）

- 12px 汉字高度占满一行：现有 12px 行距会让汉字几乎贴行，建议 OLED 改版用 12px 行距
  （5 行=60px）或 13px（4 行）并重排页面；
- 字库已覆盖当前全部界面文案（见 `docs/AD8232_V05_OLED_UI_ZH.md`）；新增文案缺字时补 PNG 即可。

## 追加字形（左右导联，2026-12-18）

- 新增 3 个 12×12 字形：`5DE6`（左）、`53F3`（右）、`5747`（均），来源同为 Ark Pixel Font 12px
  `assets/glyphs/12/cmap/common/4E00-9FFF CJK Unified Ideographs/`。
- 现共 118 个汉字/符号，总 213 字形、5010 字节（Keil `RO-data=7216`）。
