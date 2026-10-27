# `pc_monitor` — PC host tool

**English** · [中文](README.zh-CN.md)

Realtime display, recording and export for the STM32 ECG + body-temperature
monitor. It speaks the binary framing in
[`docs/PROTOCOL.md`](../docs/PROTOCOL.md) over USART1 at 230400 baud, and mirrors
[`App/protocol/protocol.h`](../App/protocol/protocol.h) byte for byte in
[`protocol.py`](protocol.py).

> **Status: written, and verified running headlessly against its own synthetic
> device. Never connected to a real board.** No hardware has ever fed this
> application a byte. See [Verification](#verification) below.

## Install and run

```
python -m venv .venv
.venv/Scripts/pip install -r requirements.txt

.venv/Scripts/python -m pc_monitor --demo            # no board needed
.venv/Scripts/python -m pc_monitor --port COM7       # a real device
.venv/Scripts/python -m pc_monitor --demo --lang en  # English interface
.venv/Scripts/python -m pytest tests -q              # 274 cases
```

`--demo`, and the **Virtual signal** button in the link panel, synthesise 1 kHz ECG so
every path — framing, plot, cards, recording, CSV/XLSX, RTC set — is exercisable with no
hardware. The button swaps the source inside a running window and starts acquisition by
itself, so one click is enough to see a trace; clicking it again closes the synthetic
source and hands the port picker back to you. It cannot be mistaken for a measurement:

* the window carries a `DEMO / SYNTHETIC` banner, the plot says it again in its own title,
  and the trace is drawn in the demo colour;
* `RecordingSession.origin` follows whichever source is open — the flag at startup or the
  button at runtime — is never inferred from the bytes, and is written into
  **every exported row**;
* `export.default_stem()` puts `demo` in the file name;
* `caveats()` prepends `SYNTHETIC DATA: … must not be presented as one`.

`--demo-uncalibrated` reproduces what the shipping firmware actually reports:
`TEMP_UNCALIBRATED`, so the temperature card shows `--.-` rather than a number.

The plot window is selectable from **100 ms to 60 s**. The sub-second end is the useful
one: a QRS complex is ~100 ms wide, so at 10 s it is a hairline and at 200 ms the
P–QRS–T shape resolves. `--window-seconds` accepts any positive value, and the ring
buffer holds 64 s of 1 kHz data, so a preset is never wider than what is kept.
## Language

The interface is Chinese by default -- labels, tooltips, the event log, the workbook
sheet names and the CSV header row. `--lang en` gives the English original back, which is
also what the behavioural tests pin themselves to, so a wording change cannot masquerade
as a functional regression. Protocol vocabulary is deliberately not translated in either
language: packet names (`ECG_BATCH`, `TEMP_STATUS`), field names (`sample_index`,
`temp_centi`), enum members and units stay exactly as the firmware defines them, because
they are how a log line or an exported file lines up against [docs/PROTOCOL.md](../docs/PROTOCOL.md).
A header may gain a Chinese label in front of the field name; the field name never goes
away, and the column order is fixed by `recorder.ROW_COLUMNS`.


## What each file is

| File | Role |
| --- | --- |
| `protocol.py` | The wire mirror: offsets, CRC-16, framing, typed payload decoders, `StreamTracker`. Largest file, and the one to read first. |
| `rtc.py` | Calendar arithmetic, independent of `App/rtc_service/rtc_calendar.c` on purpose. |
| `ring_buffer.py` | `IndexedRingBuffer` (the device sample axis), `EventRateMeter`. |
| `serial_worker.py` | Reader thread; owns all framing state so the GUI never touches bytes. |
| `recorder.py` | `RecordingSession` → per-sample rows, and the caveats that stop an export over-claiming. |
| `export.py` | CSV and XLSX (Summary / Data / Chart sheets, with an embedded line chart). |
| `demo_source.py` | `DemoDevice`, a synthetic peer that speaks the real protocol. |
| `app.py` | Qt window and `AcquisitionEngine`, the only bridge from protocol to pixels. |
| `widgets/` | `EcgPane` (pyqtgraph trace), `MetricStrip`, `ConnectionPanel`, `StatusStrip`. |
| `i18n.py` | The language layer: the English literal is the key, `--lang zh\|en` selects, and any string shown without a translation is recorded rather than quietly falling back. `i18n_app.py`, `i18n_widgets.py` and `i18n_export.py` register their own tables. |

## Design decisions worth knowing

**The record is unfiltered.** `ECG_BATCH` carries raw 12-bit ADC codes because the
course metric is a 0.05–150 Hz recording bandwidth. The tool never re-filters what
it stores, and `ecg_pin_mv` is labelled a pin voltage, not a body-surface
potential — `ECG_FRONTEND_GAIN`/`_OFFSET_MV` are unverified.

**Gaps stay visible.** Every batch carries an absolute `first_sample_index`, so a
lost block shows up as a discontinuity in the exported axis and as
`missing_samples` in the Summary, instead of being stitched over. `sample_time_s`
is derived from the device axis, not from a host counter.

**Uncalibrated means blank.** When the device says `TEMP_UNCALIBRATED`, `temp_centi`
and `temp_c` are written as empty cells. The raw code is still recorded, because
that is what a later calibration needs.

**Filters are `label` + `labelOpts`.** Not a dict in `label`. See
[`widgets/ecg_plot.py`](widgets/ecg_plot.py) — the wrong form raises inside
pyqtgraph's constructor, and nothing else in the app would ever run.

## Verification

`tests/` holds 251 cases. Three groups matter for different reasons:

| File | What it pins down |
| --- | --- |
| `test_protocol_vectors.py` | 21 frames **generated by the firmware's own `crc16.c` and `protocol.c`** (see `tools/gen_protocol_vectors.py`), replayed here. Includes a stale-snapshot check that recompiles the C and diffs the JSON. |
| `test_framing.py` | CRC properties, resynchronisation, and that every `status_flags_t` bit round-trips — including the high byte `ECGP_TAIL` used to drop. |
| `test_gui_smoke.py` | Builds the real window under `QT_QPA_PLATFORM=offscreen`, clicks *Start acquisition* and *Record*, and asserts samples, plotted points and exported rows appear. |
| `test_i18n.py` | The language contract: placeholders must survive a translation, one string must not get two renderings, protocol names must not be translated away, and no string may be shown without an entry -- the window is built for real and every label, tooltip and log line is checked. Also proves a Chinese export keeps the column order and the data cells identical to the English one. |

Run the GUI group explicitly when you change anything under `app.py` or
`widgets/`:

```
QT_QPA_PLATFORM=offscreen .venv/Scripts/python -m pytest tests/test_gui_smoke.py -q
```

Building these tests found and fixed four defects that no amount of importing or
type-checking had surfaced: `QtGui.ColorRole` does not exist in PySide6 6.11,
`pg.InfiniteLine` rejects a dict `label`, `DEFAULT_WINDOW_SECONDS` was imported
but never defined, and `closeEvent()` left a session permanently recording. The
first three meant **the application could not start at all**.

## What is still unproven

* No real serial port, USB-serial quirk, or driver has ever been involved.
* No real device timing: pyqtgraph smoothness at 25 FPS on a loaded laptop.
* `--port` against hardware, including whether the firmware keeps 1 kHz while the
  UI and UART are both busy.
* The XLSX chart has been read back programmatically, never opened in Excel.

## Safety

Educational course project, **not a medical device**. Nothing here may be used for
diagnosis. Do not connect a person to this link without having thought about
isolation — see [the project README](../README.md#safety).
