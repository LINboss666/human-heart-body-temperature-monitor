"""CSV and XLSX writers.

CSV is the plain, greppable artifact: UTF-8, one header row, one row per ECG
sample, no BOM (a course project's data gets opened by scripts as often as by
Excel, and ``utf-8`` is what ``docs`` promise).

XLSX has to satisfy the course requirement that the waveform is viewable *in
Excel* ("可在 Excel 中进行波形显示"), which a flat table does not.  So the
workbook is three sheets:

===========  ==============================================================
``Data``     every recorded row, nothing thrown away
``Summary``  duration, counts, heart-rate and temperature statistics, drop
             and CRC counts, and the embedded chart
``ECG Series`` the decimated columns the chart actually plots
===========  ==============================================================

The chart never points at ``Data``.  Excel redraws a line chart from every
referenced point, so a ten-minute recording (600 000 samples) would lock the
spreadsheet; :func:`decimate_for_chart` reduces the plotted series to a few
thousand *extremum-preserving* points -- two per bin, the largest positive and
largest negative deviation -- so the QRS spikes survive decimation instead of
being averaged into a flat band, while ``Data`` keeps the full record.

Everything is written through openpyxl's write-only mode: a 100 000-row sheet
would otherwise cost hundreds of megabytes of live cell objects.
"""

from __future__ import annotations

import datetime as dt
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Sequence

import numpy as np
from openpyxl import Workbook, load_workbook
from openpyxl.cell import WriteOnlyCell
from openpyxl.chart import LineChart, Reference
from openpyxl.styles import Alignment, Font, PatternFill
from openpyxl.utils import get_column_letter

from . import dsp
from . import i18n
from . import protocol
from .recorder import ROW_COLUMNS, RecordingSession, RecordingSummary

__all__ = [
    "CHARTS_SHEET",
    "CHART_SHEET",
    "DATA_SHEET",
    "METRICS_SHEET",
    "NOISE_SHEET",
    "SUMMARY_SHEET",
    "TEMP_SERIES_SHEET",
    "ExportResult",
    "decimate_for_chart",
    "export_csv",
    "export_xlsx",
    "default_stem",
    "recommended_chart_points",
    "readback_workbook",
]

DATA_SHEET = "Data"
SUMMARY_SHEET = "Summary"
CHART_SHEET = "ECG Series"
CHARTS_SHEET = "Waveforms"
TEMP_SERIES_SHEET = "Temperature Series"
METRICS_SHEET = "ECG Metrics"
NOISE_SHEET = "Noise Calc"

#: Keep Excel responsive: a few thousand plotted points still shows a QRS.
DEFAULT_CHART_POINTS = 4000

_HEADER_FILL = PatternFill("solid", fgColor="1F3864")
_HEADER_FONT = Font(color="FFFFFF", bold=True)
_LABEL_FONT = Font(bold=True)
_WARNING_FONT = Font(color="9C0006", bold=True)
_WARNING_FILL = PatternFill("solid", fgColor="FFC7CE")


@dataclass(frozen=True)
class ExportResult:
    path: Path
    rows: int
    sheets: tuple[str, ...] = ()
    chart_points: int = 0
    chart_series_cells: int = 0

    def describe(self) -> str:
        if self.sheets:
            return i18n.t("%s: %d rows, sheets %s, %d chart points") % (
                self.path.name,
                self.rows,
                ", ".join(i18n.t(name) for name in self.sheets),
                self.chart_points,
            )
        return i18n.t("%s: %d rows") % (self.path.name, self.rows)


def default_stem(session: RecordingSession, when: dt.datetime | None = None) -> str:
    """A filename stem that says at a glance whether it is real data.

    Deliberately not translated: a stem is a name, not interface copy, and the
    ``ecg_demo`` / ``ecg_device`` prefix is the provenance marker a script greps
    for.  ``--lang zh`` must not make a synthetic file *look* like a recording.
    """
    moment = when or dt.datetime.now()
    prefix = "ecg_demo" if session.has_synthetic_rows else "ecg_device"
    return "%s_%s" % (prefix, moment.strftime("%Y%m%d-%H%M%S"))


def recommended_chart_points(row_count: int) -> int:
    """Chart resolution: the cap, but never denser than the data itself."""
    return int(max(64, min(DEFAULT_CHART_POINTS, max(1, row_count))))


def decimate_for_chart(
    times: np.ndarray, values: np.ndarray, max_points: int = DEFAULT_CHART_POINTS
) -> tuple[np.ndarray, np.ndarray, int]:
    """Extremum-preserving downsample: ``(times, values, samples_per_point)``.

    Two points per bin -- the bin's maximum and minimum -- returned in index
    order.  Peak-preserving matters for an ECG: mean-decimating a 1 kHz record by
    a factor of 15 would flatten an 80 ms QRS into a shrug, which would be worse
    than useless in a teaching workbook.
    """
    times = np.asarray(times)
    values = np.asarray(values)
    total = int(values.size)
    if total == 0:
        return times, values, 0
    if max_points <= 0 or total <= max_points:
        return times, values, 1
    bins = max(1, int(max_points) // 2)
    edges = np.linspace(0, total, bins + 1).astype(np.int64)
    keep: list[int] = []
    for start, end in zip(edges[:-1], edges[1:]):
        if end <= start:
            continue
        window = values[start:end]
        keep.append(int(start + np.argmax(window)))
        keep.append(int(start + np.argmin(window)))
    keep = sorted(set(keep))
    index = np.asarray(keep, dtype=np.int64)
    return times[index], values[index], max(1, total // len(index)) if len(index) else 1


# ------------------------------------------------------------------------ CSV
#: The one delimiter, spelled once so the header and the rows cannot disagree.
CSV_DELIMITER = ","


def csv_header_line(delimiter: str = CSV_DELIMITER) -> str:
    """The CSV header row, translated at write time.

    Each cell is the Chinese label followed by the field name it stands for.
    The label is what a reader needs; the field name is what
    ``docs/PROTOCOL.md``, ``pc_monitor/tests`` and every script that has ever
    parsed one of these files use as the join key, so it survives in both
    languages.  Column *order* comes from :data:`ROW_COLUMNS` and never changes.
    """
    return delimiter.join(i18n.t(name) for name in ROW_COLUMNS)


def export_csv(session: RecordingSession, path: str | Path) -> ExportResult:
    """Write the complete recording as UTF-8 CSV with a header row."""
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    rows = 0
    # newline="" keeps Python in charge of the line terminator, so the file is
    # byte-identical on every platform instead of CSV-CRLF-by-accident.
    with target.open("w", encoding="utf-8", newline="") as handle:
        handle.write(csv_header_line(CSV_DELIMITER))
        handle.write("\n")
        lines = session.iter_csv_lines(delimiter=CSV_DELIMITER)
        next(lines, None)  # the recorder's row is the untranslated key list
        for line in lines:
            handle.write(line)
            handle.write("\n")
            rows += 1
    return ExportResult(path=target, rows=rows)


# ----------------------------------------------------------------------- XLSX
def _summary_pairs(summary: RecordingSummary, session: RecordingSession) -> list[tuple[str, object]]:
    """The Summary sheet's key/value block, in reading order.

    Only host copy is translated here: the left-hand label and the phrases this
    tool writes itself.  Values that came off the wire -- the ``origin`` marker,
    the device identity, a ``TempState`` name, a hex flag word, an ISO
    timestamp, a version number -- are written verbatim, because the Summary has
    to agree cell for cell with the Data sheet it describes.
    """
    duration = summary.duration_s
    hrs, remainder = divmod(duration, 3600)
    minutes, seconds = divmod(int(remainder), 60)
    clock = "%02d:%02d:%04.1f" % (int(hrs), minutes, seconds + (duration - int(duration)))
    caps_text = _capabilities(session)
    return [
        (i18n.t("Recording origin"), summary.origin),
        (i18n.t("Synthetic data?"), i18n.t("YES -- DEMO MODE") if session.is_demo else i18n.t("no")),
        (i18n.t("Source"), summary.source_label or i18n.t("n/a")),
        (i18n.t("Device identity (HELLO)"), summary.device_identity),
        (i18n.t("Device capabilities"), caps_text),
        (i18n.t("Started (PC clock)"), _iso(summary.started_at)),
        (i18n.t("Stopped (PC clock)"), _iso(summary.stopped_at)),
        (i18n.t("Duration"), "%.3f s" % duration),
        (i18n.t("Duration (h:mm:ss.s)"), clock),
        (i18n.t("Sample rate (from ECG_BATCH)"), "%.0f Hz" % summary.sample_rate_hz),
        (i18n.t("Rows in Data sheet"), summary.row_count),
        (i18n.t("ECG samples"), summary.sample_count),
        (i18n.t("First sample_index"), "" if summary.first_sample_index is None else summary.first_sample_index),
        (i18n.t("Last sample_index"), "" if summary.last_sample_index is None else summary.last_sample_index),
        (i18n.t("Index span"), summary.index_span),
        (i18n.t("Samples missing (index span - stored)"), summary.missing_samples),
        (i18n.t("Heart-rate reports valid"), summary.hr_valid_reports),
        (i18n.t("Heart rate mean (valid)"), "" if summary.hr_mean is None else round(summary.hr_mean, 1)),
        (i18n.t("Heart rate min (valid)"), "" if summary.hr_min is None else summary.hr_min),
        (i18n.t("Heart rate max (valid)"), "" if summary.hr_max is None else summary.hr_max),
        (i18n.t("Temperature reports valid"), summary.temp_valid_reports),
        (i18n.t("Temperature mean (degC)"), "" if summary.temp_mean_c is None else round(summary.temp_mean_c, 2)),
        (i18n.t("Temperature min (degC)"), "" if summary.temp_min_c is None else round(summary.temp_min_c, 2)),
        (i18n.t("Temperature max (degC)"), "" if summary.temp_max_c is None else round(summary.temp_max_c, 2)),
        (
            i18n.t("Temperature certified?"),
            i18n.t("no (TEMP_UNCALIBRATED)") if summary.temp_uncalibrated else i18n.t("yes"),
        ),
        (
            i18n.t("Lead state"),
            i18n.t(summary.lead_summary),
        ),
        (i18n.t("Probe state"), _probe_state_value(summary.probe_state_text)),
        (i18n.t("ECG raw min / max (ADC code)"), _both(summary.ecg_min_raw, summary.ecg_max_raw)),
        (i18n.t("Packets received"), summary.packets_total),
        (i18n.t("Sequence gaps"), summary.sequence_gaps),
        (i18n.t("Packets missing by sequence"), summary.sequence_missing),
        (i18n.t("ECG index gaps (batches lost)"), summary.index_gaps),
        (i18n.t("CRC errors"), summary.crc_errors),
        (i18n.t("Discarded bytes (resync)"), summary.discarded_bytes),
        (i18n.t("Protocol version"), "0x%02X" % protocol.PROTOCOL_VERSION),
        (
            i18n.t("Frame layout"),
            i18n.t("ECG_BATCH payload = %d + 2n bytes (tail = %d)")
            % (protocol.ECGP_SAMPLES, protocol.ECG_BATCH_TAIL_SIZE),
        ),
        (i18n.t("Exported at (PC clock)"), _iso(dt.datetime.now())),
        # The exporter is a package name plus a version: not a sentence.
        (i18n.t("Exporter"), "pc_monitor %s" % _tool_version()),
    ]


def export_xlsx(
    session: RecordingSession,
    path: str | Path,
    *,
    summary: RecordingSummary | None = None,
    max_chart_points: int = DEFAULT_CHART_POINTS,
) -> ExportResult:
    """Write the three-sheet workbook, including the embedded ECG line chart."""
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    summary = summary or session.summary()
    rows_written = 0

    wb = Workbook(write_only=True)

    # ---- Data: every row, nothing dropped -------------------------------
    data = wb.create_sheet(i18n.t(DATA_SHEET))
    data.freeze_panes = "A2"
    _set_widths(data, ROW_COLUMNS)
    data.append(_header_row(data, ROW_COLUMNS))
    for row in session.iter_rows():
        data.append(list(row))
        rows_written += 1

    # ---- ECG Series: decimated, chart-sized -----------------------------
    times, values = session.ecg_time_mv()
    points = recommended_chart_points(rows_written)
    # Sample times in the session are absolute device seconds (first_sample_index
    # / 1 kHz), e.g. 866.304 s after a long uptime. Filtering works on the array
    # position, so decimate/lookup on times RELATIVE to the first recorded sample
    # and add the origin back only for the display column.
    t_origin = float(times[0]) if values.size else 0.0
    times_rel = times - t_origin
    dec_rel, dec_v, per_point = decimate_for_chart(times_rel, values, max_chart_points)
    dec_t = dec_rel + t_origin
    # A filtered companion series for the chart: the course baseline-wander and
    # noise tests (10 cycles, drift < 50 % / noise VPP < 1/10 R) are read from
    # the displayed waveform, and a raw export keeps both mains hum and drift.
    # The filter is the same zero-phase display chain the ECG pane offers
    # (0.8 Hz HP + 50/100/150 Hz notch + 25 Hz LP) applied to the raw pin
    # millivolts; the Data sheet and CSV remain untouched raw.
    if values.size:
        filt_full = dsp.apply_filter(values, dsp.FILTER_ECG, float(protocol.SAMPLE_RATE_HZ))
        idx = np.clip(np.rint(dec_rel * float(protocol.SAMPLE_RATE_HZ)).astype(np.int64),
                      0, filt_full.size - 1)
        dec_f = filt_full[idx]
        # Body-surface estimates: (pin mV - 1650) / 156, hardware-supplied gain
        # and offset. Pin mV columns stay for anyone who wants the raw ADC scale.
        dec_body = protocol.ecg_pin_to_body_mv(dec_v)
        dec_f_body = protocol.ecg_pin_to_body_mv(dec_f)
    else:
        filt_full = np.empty(0)
        dec_f = np.empty(0)
        dec_body = np.empty(0)
        dec_f_body = np.empty(0)
    series = wb.create_sheet(i18n.t(CHART_SHEET))
    # Translated even though nothing writes it today: the series sheet has to stay
    # the plain numeric range the chart points at, in either language.
    note = i18n.t(
        "Decimated for the chart only. The complete record is on '%s'. "
        "1 plotted point ~= %d sample(s); each bin contributes its maximum and "
        "minimum so the QRS survives."
    ) % (i18n.t(DATA_SHEET), max(1, per_point))
    series_cols = ("device_time_s", "ecg_pin_mv", "ecg_filtered_mv",
                   "ecg_body_mv", "ecg_filtered_body_mv")
    series.append(_header_row(series, series_cols))
    for i, (t, v) in enumerate(zip(dec_t.tolist(), dec_v.tolist())):
        f = float(dec_f[i]) if i < dec_f.size else ""
        b = float(dec_body[i]) if i < dec_body.size else ""
        fb = float(dec_f_body[i]) if i < dec_f_body.size else ""
        series.append([round(float(t), 6), round(float(v), 4),
                       round(f, 4) if f != "" else "",
                       round(b, 4) if b != "" else "",
                       round(fb, 4) if fb != "" else ""])
    _set_widths(series, series_cols)

    # ---- Temperature Series: certified body-temperature points for a chart --
    # The course's communication bonus asks for ECG and body temperature to be
    # transmitted separately and turned into waveform displays in Excel. The ECG
    # chart lives on Summary; this second chart plots the temperature view. Only
    # rows the device certified (temp_valid) become points, so a probe fault or
    # an uncalibrated build leaves the series empty instead of drawing a fake
    # number. Data/CSV remain the full per-sample table.
    temp_points = [
        (
            (chunk.first_sample_index + chunk.count / 2.0) / float(protocol.SAMPLE_RATE_HZ),
            chunk.temp_centi / 100.0,
        )
        for chunk in session.chunks
        if chunk.temp_valid
    ]
    temp_t = np.asarray([p[0] for p in temp_points], dtype=np.float64)
    temp_v = np.asarray([p[1] for p in temp_points], dtype=np.float64)
    if temp_v.size > max_chart_points:
        temp_t, temp_v, _ = decimate_for_chart(temp_t, temp_v, max_chart_points)
    temp_sheet = wb.create_sheet(i18n.t(TEMP_SERIES_SHEET))
    temp_sheet.append(_header_row(temp_sheet, ("device_time_s", "temp_c")))
    for t, v in zip(temp_t.tolist(), temp_v.tolist()):
        temp_sheet.append([round(float(t), 6), round(float(v), 3)])
    _set_widths(temp_sheet, ("device_time_s", "temp_c"))

    # ---- Summary: statistics plus the chart -----------------------------
    info = wb.create_sheet(i18n.t(SUMMARY_SHEET))
    info.append([])
    title = WriteOnlyCell(info, value=i18n.t("ECG + body temperature recording -- summary"))
    title.font = Font(bold=True, size=14)
    info.append([title])
    if session.is_demo:
        warn = WriteOnlyCell(
            info, value=i18n.t("DEMO / SYNTHETIC DATA -- GENERATED ON THIS PC, NOT MEASURED")
        )
        warn.font = _WARNING_FONT
        warn.fill = _WARNING_FILL
        info.append([warn, warn, warn])
    info.append([])
    head_k = WriteOnlyCell(info, value=i18n.t("Item"))
    head_v = WriteOnlyCell(info, value=i18n.t("Value"))
    head_k.font = _HEADER_FONT
    head_k.fill = _HEADER_FILL
    head_v.font = _HEADER_FONT
    head_v.fill = _HEADER_FILL
    info.append([head_k, head_v])
    for key, value in _summary_pairs(summary, session):
        label = WriteOnlyCell(info, value=key)
        label.font = _LABEL_FONT
        info.append([label, value])

    info.append([])
    caveat_head = WriteOnlyCell(
        info, value=i18n.t("How to read this file (limits stated by the firmware contract)")
    )
    caveat_head.font = _LABEL_FONT
    info.append([caveat_head])
    for text in summary.caveats:
        cell = WriteOnlyCell(info, value=_caveat_text(text))
        cell.alignment = Alignment(wrap_text=True, vertical="top")
        info.append([cell])
    info.column_dimensions["A"].width = 40
    info.column_dimensions["B"].width = 46

    # ---- Waveforms: a dedicated, first-opened sheet with both charts ------
    # The workbook used to open on the 11k-row Data table with the charts tucked
    # at D3 of the 4th sheet, which looked like "no chart at all". This sheet is
    # created last and set active, so the images are the first thing on screen.
    wave = wb.create_sheet(i18n.t(CHARTS_SHEET))
    wave_note = WriteOnlyCell(wave, value=i18n.t(
        "ECG (filtered, estimated body-surface mV) and body temperature charts -- "
        "interactive Excel charts bound to the ECG Series / Temperature Series sheets."
    ))
    wave_note.font = Font(bold=True)
    wave.append([wave_note])
    chart = _build_chart(series, len(dec_t), session, per_point)
    wave.add_chart(chart, "A3")
    if temp_v.size:
        temp_chart = _build_temp_chart(temp_sheet, int(temp_v.size), session, temp_v)
        wave.add_chart(temp_chart, "A27")

    # ---- ECG Metrics: formulas for course items (3) and (4) ---------------
    fs = float(protocol.SAMPLE_RATE_HZ)
    metric_beats = _metric_beats(filt_full, fs)
    _write_metrics_sheets(wb, dec_rel, metric_beats, fs, t_origin=t_origin)
    wb.active = wb.sheetnames.index(i18n.t(CHARTS_SHEET))

    wb.save(str(target))
    return ExportResult(
        path=target,
        rows=rows_written,
        sheets=(DATA_SHEET, CHART_SHEET, TEMP_SERIES_SHEET, SUMMARY_SHEET,
                CHARTS_SHEET, METRICS_SHEET, NOISE_SHEET),
        chart_points=int(dec_v.size),
        chart_series_cells=int(dec_v.size),
    )


def _build_chart(series, point_count: int, session: RecordingSession, per_point: int) -> LineChart:
    """A real Excel line chart object bound to the ``ECG Series`` columns."""
    chart = LineChart()
    chart.title = i18n.t(
        "%s ECG -- filtered, estimated body-surface millivolts (G=156)"
    ) % (i18n.t("DEMO / SYNTHETIC") if session.is_demo else i18n.t("Device"))
    chart.style = 2
    chart.height = 10
    chart.width = 34
    chart.x_axis.title = i18n.t("device time (s, from first_sample_index at 1 kHz)")
    chart.y_axis.title = i18n.t(
        "filtered body-surface voltage (mV) = (pin mV - 1650) / 156; "
        "0.8 Hz HP + 50/100/150 Hz notch + 25 Hz LP"
    )
    chart.x_axis.numFmt = "0.0"
    chart.y_axis.numFmt = "0.000"
    chart.legend = None  # one filtered trace; raw pin mV stays on the series sheet
    last = max(2, point_count + 1)
    # Column 5 (E) is ecg_filtered_body_mv. Plotting it alone matters: the raw
    # body column still carries the 50 Hz band (+-4 mV), which flattened the
    # ~0.35 mV filtered ECG into a straight line on a shared axis.
    values = Reference(series, min_col=5, max_col=5, min_row=1, max_row=last)
    categories = Reference(series, min_col=1, min_row=2, max_row=last)
    chart.add_data(values, titles_from_data=True)
    chart.set_categories(categories)
    for plot in chart.series:
        plot.smooth = False  # Excel smoothing would lie about QRS width
        plot.marker.symbol = "none"
    return chart


def _build_temp_chart(series, point_count: int, session: RecordingSession,
                      temp_values: np.ndarray | None = None) -> LineChart:
    """Body-temperature line chart bound to the ``Temperature Series`` columns."""
    chart = LineChart()
    chart.title = i18n.t("%s body temperature (degC)") % (
        i18n.t("DEMO / SYNTHETIC") if session.is_demo else i18n.t("Device")
    )
    chart.style = 2
    chart.height = 7
    chart.width = 34
    chart.x_axis.title = i18n.t("device time (s, from first_sample_index at 1 kHz)")
    chart.y_axis.title = i18n.t("body temperature (degC)")
    chart.x_axis.numFmt = "0.0"
    chart.y_axis.numFmt = "0.00"
    chart.legend = None  # single temperature series
    last = max(2, point_count + 1)
    # Zoom the y-axis onto the recorded range: a steady 36.64 degC trace on an
    # auto 0-40 axis is an invisible flat line.
    if temp_values is not None and temp_values.size:
        lo = float(np.min(temp_values))
        hi = float(np.max(temp_values))
        span = hi - lo
        pad = max(0.2, span * 0.25)
        chart.y_axis.scaling.min = round(lo - pad, 2)
        chart.y_axis.scaling.max = round(hi + pad, 2)
    values = Reference(series, min_col=2, min_row=1, max_row=last)
    categories = Reference(series, min_col=1, min_row=2, max_row=last)
    chart.add_data(values, titles_from_data=True)
    chart.set_categories(categories)
    for plot in chart.series:
        plot.smooth = False
        plot.marker.symbol = "none"
    return chart


def _metric_beats(filt: np.ndarray, fs: float) -> list[int]:
    """Return the 11 full-rate R-peak indices of the cleanest 10-cycle window.

    NumPy-only (the runtime venv ships no SciPy): FFT band-pass 5-20 Hz,
    100 ms moving-square energy, 30 % of the 95th percentile as threshold,
    450 ms refractory. The longest run of regular RR intervals (0.40-1.50 s) is
    kept, then the 11-peak window with the smallest baseline-p-p / R ratio is
    chosen. Returns [] when the recording has fewer than 11 regular beats.
    """
    n = int(filt.size)
    if n < int(4.0 * fs):
        return []
    spec = np.fft.rfft(filt)
    freqs = np.fft.rfftfreq(n, 1.0 / fs)
    spec[(freqs < 5.0) | (freqs > 20.0)] = 0.0
    bp = np.fft.irfft(spec, n)
    win = max(1, int(round(0.1 * fs)))
    ma = np.convolve(bp * bp, np.ones(win) / float(win), mode="same")
    p95 = float(np.percentile(ma, 95))
    if not np.isfinite(p95) or p95 <= 0.0:
        return []
    thr = p95 * 0.30
    inner = ma[1:-1]
    cand = np.where((inner >= ma[:-2]) & (inner >= ma[2:]) & (inner > thr))[0] + 1
    if cand.size == 0:
        return []
    order = cand[np.argsort(ma[cand])[::-1]]
    min_d = max(1, int(0.45 * fs))
    picked: list[int] = []
    for idx in order:
        i = int(idx)
        if all(abs(i - q) >= min_d for q in picked):
            picked.append(i)
    peaks0 = sorted(picked)
    if len(peaks0) < 11:
        return []
    peaks: list[int] = []
    for p in peaks0:
        lo = max(0, p - int(0.08 * fs))
        hi = min(n, p + int(0.04 * fs) + 1)
        seg = filt[lo:hi]
        if seg.size == 0:
            continue
        r = lo + (int(np.argmax(seg)) if float(np.max(seg)) >= -float(np.min(seg))
                  else int(np.argmin(seg)))
        peaks.append(r)
    peaks = sorted(set(peaks))
    if len(peaks) < 11:
        return []
    runs: list[list[int]] = []
    cur = [peaks[0]]
    for i in range(1, len(peaks)):
        d = peaks[i] - peaks[i - 1]
        if 0.40 * fs <= d <= 1.50 * fs:
            cur.append(peaks[i])
        else:
            runs.append(cur)
            cur = [peaks[i]]
    runs.append(cur)
    runs.sort(key=len, reverse=True)
    run = runs[0]
    if len(run) < 11:
        return []
    best = None
    for s0 in range(0, len(run) - 10):
        beats = run[s0:s0 + 11]
        bases: list[float] = []
        amps: list[float] = []
        for r in beats:
            b0 = max(0, r - int(0.12 * fs))
            b1 = max(b0 + 1, r - int(0.04 * fs))
            base = float(np.median(filt[b0:b1]))
            lo = max(0, r - int(0.03 * fs))
            hi = min(n, r + int(0.03 * fs) + 1)
            amps.append(float(np.max(filt[lo:hi])) - base)
            bases.append(base)
        med = float(np.median(amps))
        score = (max(bases) - min(bases)) / med if med > 0 else 1e9
        if best is None or score < best[0]:
            best = (score, beats)
    return list(best[1]) if best else []


def _write_metrics_sheets(wb, dec_t, beats, fs: float, t_origin: float = 0.0) -> None:
    """Write the formula-driven (3) baseline-wander and (4) noise sheets.

    Every number is an Excel formula pointing at the filtered body-surface
    column (E) of the chart series sheet or at the helper detrending sheet, so
    opening the workbook recalculates and the method stays inspectable.
    """
    dec_t = np.asarray(dec_t, dtype=np.float64)
    n = int(dec_t.size)
    series_title = i18n.t(CHART_SHEET)
    sn = "'" + series_title.replace("'", "''") + "'"
    noise_title = i18n.t(NOISE_SHEET)
    nn = "'" + noise_title.replace("'", "''") + "'"

    met = wb.create_sheet(i18n.t(METRICS_SHEET))
    title = WriteOnlyCell(met, value=i18n.t(
        "ECG metric check -- baseline wander (3) and noise (4), computed from the "
        "filtered ECG Series sheet"
    ))
    title.font = Font(bold=True, size=13)
    met.append([title])
    met.append([])
    met.append([i18n.t(
        "Source: column ecg_filtered_body_mv of sheet '%s' (zero-phase filtered, "
        "body-surface estimate in mV; ratios are identical in pin mV). The cleanest "
        "run of 11 regular R peaks (10 cardiac cycles) in this recording is chosen "
        "automatically."
    ) % series_title])
    met.append([])

    if len(beats) < 11 or n == 0:
        met.append([i18n.t(
            "Not enough regular beats (need 11 R peaks forming 10 regular cycles), "
            "so the formulas below are not filled."
        )])
        met.column_dimensions["A"].width = 120
        ns = wb.create_sheet(noise_title)
        ns.append([i18n.t(
            "Helper calculation for (4): each TP segment is linearly detrended; the "
            "residual column is used for VPP."
        )])
        return

    def _rows_between(t0: float, t1: float) -> tuple[int, int]:
        lo = int(np.searchsorted(dec_t, t0, side="left"))
        hi = int(np.searchsorted(dec_t, t1, side="right")) - 1
        lo = max(0, min(lo, n - 1))
        hi = max(lo, min(hi, n - 1))
        return lo + 2, hi + 2

    # ---- Noise helper sheet first, so its row ranges are known -----------
    ns = wb.create_sheet(noise_title)
    ns_head = WriteOnlyCell(ns, value=i18n.t(
        "Helper calculation for (4): each TP segment is linearly detrended; the "
        "residual column is used for VPP."
    ))
    ns_head.font = Font(bold=True, size=12)
    ns.append([ns_head])
    ns.append([])
    ns.append([i18n.t("Interval"), i18n.t("x (s from segment start)"),
               i18n.t("Filtered value (mV)"), i18n.t("Linear trend (mV)"),
               i18n.t("Residual (mV)")])
    nrow = 3
    interval_ranges: list[tuple[int, int]] = []
    for j in range(10):
        t0 = beats[j] / fs + 0.42
        t1 = beats[j + 1] / fs - 0.22
        if t1 - t0 < 0.06:
            t0 = beats[j] / fs + 0.40
            t1 = beats[j + 1] / fs - 0.18
        lo = int(np.searchsorted(dec_t, t0, side="left"))
        hi = int(np.searchsorted(dec_t, t1, side="right")) - 1
        lo = max(0, min(lo, n - 1))
        hi = max(lo, min(hi, n - 1))
        count = hi - lo + 1
        s_row = nrow + 1
        e_row = nrow + count
        for k in range(count):
            idx = lo + k
            r = s_row + k
            x = round(float(dec_t[idx] - dec_t[lo]), 6)
            ns.append([
                j + 1,
                x,
                "=%s!E%d" % (sn, idx + 2),
                "=SLOPE(C%d:C%d,B%d:B%d)*B%d+INTERCEPT(C%d:C%d,B%d:B%d)"
                % (s_row, e_row, s_row, e_row, r, s_row, e_row, s_row, e_row),
                "=C%d-D%d" % (r, r),
            ])
        nrow = e_row
        interval_ranges.append((s_row, e_row))

    # ---- Metrics sheet ---------------------------------------------------
    met.append([i18n.t("Beat"), i18n.t("R time (s)"), i18n.t("R peak (mV)"),
                i18n.t("Isoelectric baseline (mV)"), i18n.t("R amplitude a_i (mV)")])
    first_beat_row = 6
    for i, r_idx in enumerate(beats):
        t = r_idx / fs
        rlo, rhi = _rows_between(t - 0.03, t + 0.03)
        blo, bhi = _rows_between(t - 0.12, t - 0.04)
        er = first_beat_row + i
        met.append([i + 1, round(t_origin + t, 4),
                    "=MAX(%s!E%d:E%d)" % (sn, rlo, rhi),
                    "=MEDIAN(%s!E%d:E%d)" % (sn, blo, bhi),
                    "=C%d-D%d" % (er, er)])
    last_beat_row = first_beat_row + len(beats) - 1
    met.append([])
    sec3 = WriteOnlyCell(met, value=i18n.t("(3) Baseline wander: B / A < 50%"))
    sec3.font = Font(bold=True)
    met.append([sec3])
    r_a = last_beat_row + 3          # row of the A value cell
    r_b = r_a + 1
    r_ratio3 = r_b + 1
    r_verdict3 = r_ratio3 + 1
    met.append([i18n.t("R amplitude A (median of a_i, mV)"),
                "=MEDIAN(E%d:E%d)" % (first_beat_row, last_beat_row)])
    met.append([i18n.t("Baseline wander B (max - min of baselines, mV)"),
                "=MAX(D%d:D%d)-MIN(D%d:D%d)" % (first_beat_row, last_beat_row,
                                                first_beat_row, last_beat_row)])
    ratio3 = WriteOnlyCell(met, value="=B%d/B%d" % (r_b, r_a))
    ratio3.number_format = "0.0%"
    met.append([i18n.t("Baseline wander ratio B / A"), ratio3])
    met.append([i18n.t("Verdict (3)"),
                '=IF(B%d<0.5,"%s","%s")' % (r_ratio3, i18n.t("PASS"), i18n.t("FAIL"))])
    met.append([])
    sec4 = WriteOnlyCell(met, value=i18n.t(
        "(4) Noise VPP / A < 10% (TP segment: +420 ms after R to -220 ms before the "
        "next R; linear trend removed)"
    ))
    sec4.font = Font(bold=True)
    met.append([sec4])
    met.append([i18n.t("Interval"), i18n.t("From R (s)"), i18n.t("To R (s)"),
                i18n.t("Detrended VPP (mV)")])
    # Row of the first interval row: last beat, blank, section (3), A/B/ratio,
    # verdict (3), blank, section (4), interval header -> 9 rows later + 1.
    first_int_row = last_beat_row + 10
    for j, (s_row, e_row) in enumerate(interval_ranges):
        met.append([j + 1, round(t_origin + beats[j] / fs, 4),
                    round(t_origin + beats[j + 1] / fs, 4),
                    "=MAX(%s!E%d:E%d)-MIN(%s!E%d:E%d)"
                    % (nn, s_row, e_row, nn, s_row, e_row)])
    last_int_row = first_int_row + len(interval_ranges) - 1
    met.append([])
    r_noise = last_int_row + 2
    r_ratio4 = r_noise + 1
    r_verdict4 = r_ratio4 + 1
    met.append([i18n.t("Noise VPP (max over 10 intervals, mV)"),
                "=MAX(D%d:D%d)" % (first_int_row, last_int_row)])
    ratio4 = WriteOnlyCell(met, value="=B%d/B%d" % (r_noise, r_a))
    ratio4.number_format = "0.0%"
    met.append([i18n.t("Noise ratio VPP / A"), ratio4])
    met.append([i18n.t("Verdict (4)"),
                '=IF(B%d<0.1,"%s","%s")' % (r_ratio4, i18n.t("PASS"), i18n.t("FAIL"))])
    met.append([])
    met.append([i18n.t(
        "Ratio = B / A. Limits: baseline wander < 50 % of R, noise VPP < 10 % of R "
        "(course items 3 and 4)."
    )])
    for col, width in (("A", 52), ("B", 20), ("C", 18), ("D", 22), ("E", 22)):
        met.column_dimensions[col].width = width
    for col, width in (("A", 10), ("B", 24), ("C", 20), ("D", 18), ("E", 16)):
        ns.column_dimensions[col].width = width


def _header_row(sheet, columns: Sequence[str]) -> list:
    """The styled header cells.  ``columns`` stay the field names: they are the
    keys into :data:`_WIDTHS` and the vocabulary of the wire protocol, so the
    translation is additive -- the sheet reads Chinese and still names the
    field."""
    cells = []
    for name in columns:
        cell = WriteOnlyCell(sheet, value=i18n.t(name))
        cell.font = _HEADER_FONT
        cell.fill = _HEADER_FILL
        cell.alignment = Alignment(horizontal="center")
        cells.append(cell)
    return cells


_WIDTHS = {
    "host_timestamp": 24,
    "host_epoch_s": 18,
    "device_ts_ms": 14,
    "sample_index": 13,
    "sample_time_s": 13,
    "ecg_raw": 9,
    "ecg_pin_mv": 12,
    "ecg_filtered_mv": 18,
    "ecg_body_mv": 16,
    "ecg_filtered_body_mv": 22,
    "temp_raw": 10,
    "temp_centi": 11,
    "temp_c": 9,
    "hr_bpm": 8,
    "hr_valid": 9,
    "hr_state": 9,
    "lead_state": 15,
    "probe_state": 17,
    "status_flags": 12,
    "origin": 20,
    "device_time_s": 14,
}


def _set_widths(sheet, columns: Iterable[str]) -> None:
    for offset, name in enumerate(columns, start=1):
        sheet.column_dimensions[get_column_letter(offset)].width = _WIDTHS.get(name, 14)


def _iso(moment: dt.datetime | None) -> str:
    return moment.isoformat(timespec="seconds") if moment else i18n.t("n/a")


def _both(low, high) -> str:
    if low is None or high is None:
        return i18n.t("n/a")
    return "%s / %s" % (low, high)


#: The two phrases :func:`pc_monitor.recorder._probe_text` adds around the
#: ``TempState`` names.  The enum names themselves stay English in either
#: language, so only these are looked up, and the key carries the space so the
#: English cell stays byte-identical to what the recorder builds.
_PROBE_NO_DATA = "no data"
_PROBE_UNCERTIFIED = " (temperature uncertified)"


def _probe_state_value(text: str) -> str:
    """Translate the host-written part of a probe-state string, names included."""
    if text == _PROBE_NO_DATA:
        return i18n.t(_PROBE_NO_DATA)
    if text.endswith(_PROBE_UNCERTIFIED):
        return text[: -len(_PROBE_UNCERTIFIED)] + i18n.t(_PROBE_UNCERTIFIED)
    return text


#: ``RecordingSession.caveats()`` hands back finished sentences, one of which has
#: a count already interpolated -- so that note is matched, not looked up, and
#: translated from its template.  A wording change on the recorder side falls
#: through to :func:`pc_monitor.i18n.t` verbatim, which records it as missed.
_HR_DISAGREEMENT_NOTE = (
    "%d batch(es) disagreed about heart-rate validity across hr_bpm / hr_state / "
    "SFLAG_HR_VALID; those were recorded as invalid."
)
_COUNT_PREFIXED_NOTE = re.compile(r"^(\d+) (batch\(es\) disagreed about )")


def _caveat_text(text: str) -> str:
    """One line of the 'how to read this file' block, in the active language."""
    match = _COUNT_PREFIXED_NOTE.match(text)
    if match:
        return i18n.t(_HR_DISAGREEMENT_NOTE) % int(match.group(1))
    return i18n.t(text)


def _capabilities(session: RecordingSession) -> str:
    hello = getattr(session, "hello", None)
    if hello is None:
        return i18n.t("no HELLO received: capabilities unknown")
    caps = protocol.Capability(hello.caps)
    named = [cap.name for cap in protocol.Capability if cap is not protocol.Capability.NONE and caps & cap]
    missing = [
        cap.name
        for cap in protocol.Capability
        if cap is not protocol.Capability.NONE and not caps & cap
    ]
    # ``Capability`` member names are protocol vocabulary: they stay English here
    # so the line can be read straight against protocol.h.
    return i18n.t("present: %s | absent: %s") % (
        ", ".join(named) or i18n.t("none"),
        ", ".join(missing) or i18n.t("none"),
    )


def _tool_version() -> str:
    from . import __version__

    return __version__


def readback_workbook(path: str | Path):
    """Open a written workbook -- used by the tests to prove the file is valid."""
    return load_workbook(str(path))
