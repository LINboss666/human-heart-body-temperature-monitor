"""Realtime monitor: worker thread -> engine -> widgets, repainted at 25 FPS.

Data flow, which is the whole design::

    SerialWorker (QThread)          GUI thread
    ========================        =========================================
    blocking read(4096)
      -> StreamParser.feed()          (never touched by the GUI thread)
      -> framesReady.emit([frames]) -> AcquisitionEngine.handle_frames()
                                        -> decode, StreamTracker, ring buffer,
                                           recording session
                                     QTimer(40 ms) -> MonitorWindow._repaint()
                                        -> one snapshot, one setData, one label pass

Three rules this file exists to enforce:

* **No per-sample emission.**  A 68-byte ``ECG_BATCH`` frame carries 20 samples,
  so 50 frames/s become ~6 queued signal emissions per second, and 1000 samples/s
  become 25 repaints.  Nothing scales with the sample rate.
* **No redraw from the reader.**  The plot reads a lock-guarded snapshot of a
  fixed-capacity :class:`~pc_monitor.ring_buffer.IndexedRingBuffer`; a paused or
  slow repaint therefore costs dropped *frames*, never dropped *data*.
* **Protocol state becomes screen state in exactly one place.**  The widgets take
  decoded values and render them; the engine decides what a value *means*
  (including whether degrees may be shown at all).

``UI_FRAME_INTERVAL_MS`` is 40 in ``App/config/app_config.h`` -- the OLED runs at
25 FPS, so the PC matches it instead of inventing its own cadence.
"""

from __future__ import annotations

import datetime as dt
import time
from pathlib import Path
from typing import Any, Callable

from PySide6 import QtCore, QtGui, QtWidgets

from . import i18n
from . import protocol
from . import rtc as rtc_module
from .demo_source import (
    DEMO_BANNER,
    DEMO_ORIGIN,
    DEMO_PORT_LABEL,
    DemoByteSource,
    DemoDevice,
    looks_like_demo,
)
from .export import default_stem, export_csv, export_xlsx
from .recorder import ORIGIN_DEVICE, RecordingSession, reconcile_hr, temp_certified
from .ring_buffer import EventRateMeter, IndexedRingBuffer
from .serial_worker import DEFAULT_BAUD, SerialWorker, open_serial_port
from .widgets import ConnectionPanel, EcgPane, MetricStrip, StatusStrip

__all__ = ["AcquisitionEngine", "MonitorWindow", "run", "REPAINT_INTERVAL_MS"]

#: 40 ms == 25 FPS, matching UI_FRAME_INTERVAL_MS in app_config.h.
REPAINT_INTERVAL_MS = 40
#: Ring capacity: the widest window preset (60 s at 1 kHz) plus headroom.
PLOT_CAPACITY_SAMPLES = 64000
#: Default rolling plot span, also the CLI's --window-seconds default.
DEFAULT_WINDOW_SECONDS = 10.0


# ============================================================== the engine
class AcquisitionEngine(QtCore.QObject):
    """Turns CRC-verified frames into samples, counters and card values.

    Lives entirely on the GUI thread: frames reach it through a queued signal
    from :class:`~pc_monitor.serial_worker.SerialWorker`, and the repaint timer
    runs on the same thread, so no state here needs a lock beyond the ring
    buffer's own (the worker's data can arrive between repaints, and it does).
    """

    logMessage = QtCore.Signal(str)
    demoSuspected = QtCore.Signal(str)
    rtcResponded = QtCore.Signal(object)
    commandAnswered = QtCore.Signal(str)
    sampleStateChanged = QtCore.Signal(bool, int)

    def __init__(
        self,
        worker: SerialWorker,
        *,
        demo: bool = False,
        parent: QtCore.QObject | None = None,
    ) -> None:
        super().__init__(parent)
        self.worker = worker
        self.demo = bool(demo)
        self.buffer = IndexedRingBuffer(PLOT_CAPACITY_SAMPLES)
        self.tracker = protocol.StreamTracker()
        self.rate = EventRateMeter(window_seconds=2.0)
        self.session = RecordingSession(
            origin=DEMO_ORIGIN if self.demo else ORIGIN_DEVICE, source_label="not opened"
        )
        self.hello: protocol.Hello | None = None
        self.status: protocol.StatusPacket | None = None
        self.temp_status: protocol.TempStatus | None = None
        self.sample_state: protocol.SampleState | None = None
        self.rtc: protocol.RtcCalendar | None = None
        self.link: dict[str, Any] = {"open": False, "label": "", "crc_errors": 0}
        self._batch_temp: tuple[int, int, int] | None = None  # (centi, state, ts_ms)
        self._status_temp: tuple[int, int, int] | None = None
        self.temp_disagreements = 0
        self._last_batch: tuple[Any, bool] | None = None
        self._last_batch_ts = 0
        self._status_ts: int | None = None
        # Realtime heart rate: derived from the latest ECG_BATCH, but revocable by
        # a newer invalid STATUS, a port close or a stream stop, so a stale value
        # never lingers when no new batch arrives. A later batch re-establishes it.
        self._hr_valid = False
        self._hr_bpm = 0
        self._hr_state = int(protocol.HrState.INVALID)
        self._hr_ts: int | None = None
        self._sample_period_us = protocol.SAMPLE_PERIOD_US
        self._ping_token: bytes | None = None
        self._ping_sent_at: float | None = None
        self.ping_rtt_ms: float | None = None
        self._first_seen_host: float | None = None
        self._recording_started_host: float | None = None
        self._events_seen = 0
        self.last_event_text = ""
        self.session.hello = None  # type: ignore[attr-defined]

    # ------------------------------------------------------------------ ingest
    @QtCore.Slot(object)
    def handle_frames(self, frames: list) -> None:
        """Slot for ``SerialWorker.framesReady`` -- a whole read, not a sample."""
        for frame in frames:
            self.rate.tick()
            self._handle_frame(frame)

    def _handle_frame(self, frame: protocol.Frame) -> None:
        for event in self.tracker.observe(frame):
            self._events_seen += 1
            self.last_event_text = event.detail
            # ``kind.name`` and ``detail`` are protocol vocabulary: only the
            # separator between them is ours, and it becomes a full-width colon.
            self.logMessage.emit(i18n.t("%s: %s") % (event.kind.name, event.detail))
        if frame.type == protocol.PacketType.HELLO:
            self._on_hello(frame)
        elif frame.type == protocol.PacketType.STATUS:
            self._on_status(frame)
        elif frame.type == protocol.PacketType.TEMP_STATUS:
            self._on_temp_status(frame)
        elif frame.type == protocol.PacketType.SAMPLE_STATE:
            self._on_sample_state(frame)
        elif frame.type == protocol.PacketType.ECG_BATCH:
            self._on_ecg_batch(frame)
        elif frame.type == protocol.PacketType.RTC_RESPONSE:
            self._on_rtc_response(frame)
        elif frame.type == protocol.PacketType.PONG:
            self._on_pong(frame)

    def _on_hello(self, frame: protocol.Frame) -> None:
        try:
            hello = protocol.Hello.decode(frame.payload)
        except protocol.MalformedPayload as exc:
            self.logMessage.emit(i18n.t("HELLO rejected: %s") % exc)
            return
        self.hello = hello
        self.session.hello = hello  # type: ignore[attr-defined]
        if hello.proto_version != protocol.PROTOCOL_VERSION:
            self.logMessage.emit(
                i18n.t("WARNING device protocol 0x%02X, host mirrors 0x%02X")
                % (hello.proto_version, protocol.PROTOCOL_VERSION)
            )
        self.logMessage.emit(
            i18n.t("HELLO fw %s, %d Hz, batch<=%d, %d-bit, caps 0x%04X")
            % (hello.fw_version, hello.sample_rate_hz, hello.batch_max_samples, hello.adc_bits, hello.caps)
        )
        if not self.demo and looks_like_demo(hello, frame.payload):
            self.demoSuspected.emit(i18n.t("device looks synthetic (firmware 0.0.0)"))

    def _on_status(self, frame: protocol.Frame) -> None:
        try:
            status = protocol.StatusPacket.decode(frame.payload)
        except protocol.MalformedPayload as exc:
            self.logMessage.emit(i18n.t("STATUS rejected: %s") % exc)
            return
        self.status = status
        self._status_ts = int(frame.device_ts_ms)
        flags = status.flags_decoded
        status_hr_valid = (
            bool(flags.hr_valid)
            and status.hr_bpm != 0
            and status.hr_state != int(protocol.HrState.INVALID)
        )
        # A STATUS that is newer than the batch which set the live HR and reports
        # the rate invalid revokes it at once, even before the next batch arrives.
        # An older (delayed) STATUS never overrides newer valid data.
        if not status_hr_valid:
            if self._hr_ts is None or self._ts_newer(frame.device_ts_ms, self._hr_ts):
                self._revoke_hr()

    def _on_temp_status(self, frame: protocol.Frame) -> None:
        try:
            self.temp_status = protocol.TempStatus.decode(frame.payload)
        except protocol.MalformedPayload as exc:
            self.logMessage.emit(i18n.t("TEMP_STATUS rejected: %s") % exc)
            return
        self._status_temp = (
            self.temp_status.temp_centi,
            int(self.temp_status.temp_state),
            frame.device_ts_ms,
        )
        self._check_temp_routes()

    def _on_sample_state(self, frame: protocol.Frame) -> None:
        """The device announces that its sampling chain started or stopped.

        This is what turns the waveform display on when the ECG page's long OK
        started sampling on the board: the PC did not press its own button, so
        the button is mirrored from this packet instead of from a local click.
        """
        try:
            state = protocol.decode_sample_state(frame)
        except protocol.MalformedPayload as exc:
            self.logMessage.emit(i18n.t("SAMPLE_STATE rejected: %s") % exc)
            return
        self.sample_state = state
        if not state.running:
            self._revoke_hr()
        who = i18n.t("device keypad") if state.started_by_device else i18n.t("PC command")
        self.logMessage.emit(
            i18n.t("sampling %s (%s)")
            % (i18n.t("started") if state.running else i18n.t("stopped"), who)
        )
        self.sampleStateChanged.emit(bool(state.running), int(state.source))

    def _on_ecg_batch(self, frame: protocol.Frame) -> None:
        try:
            batch = protocol.EcgBatch.decode(frame.payload)
        except protocol.MalformedPayload as exc:
            self.logMessage.emit(i18n.t("ECG_BATCH rejected: %s") % exc)
            return
        self._sample_period_us = batch.sample_period_us or self._sample_period_us
        codes = batch.samples
        mv = [protocol.ecg_raw_to_mv(code) for code in codes]
        self.buffer.append_block(batch.first_sample_index, mv)
        if self._first_seen_host is None:
            self._first_seen_host = time.monotonic()
        flags = batch.flags_decoded
        self._batch_temp = (batch.temp_centi, int(flags.temp), frame.device_ts_ms)
        hr_valid, _disagreed = reconcile_hr(batch, flags)
        # Store the derived quantities the cards need; no per-sample work beyond
        # the conversion above, which the recorder would otherwise repeat.
        self._last_batch = (batch, hr_valid)
        self._last_batch_ts = frame.device_ts_ms
        # The batch re-establishes the realtime HR (and clears any prior revoke).
        # hr_state follows the batch even when hr_valid is false, so ACQUIRING is
        # still reported while the rate is not yet certified.
        self._hr_valid = bool(hr_valid)
        self._hr_bpm = int(batch.hr_bpm) if hr_valid else 0
        self._hr_state = int(batch.hr_state)
        self._hr_ts = int(frame.device_ts_ms)
        # Lead detail comes from STATUS: leave it unset (None) until one arrives,
        # so the export marks it blank rather than writing a fabricated 0 / raw 0.
        lead_internal = int(self.status.lead_internal) if self.status else None
        lead_raw = int(self.status.lead_raw) if self.status else None
        chunk = self.session.add_batch(
            frame,
            batch,
            lead_internal=lead_internal,
            lead_raw=lead_raw,
        )
        if chunk is not None and self._recording_started_host is None:
            self._recording_started_host = time.monotonic()

    def _on_rtc_response(self, frame: protocol.Frame) -> None:
        try:
            calendar = protocol.RtcCalendar.decode(frame.payload)
        except protocol.MalformedPayload as exc:
            self.logMessage.emit(i18n.t("RTC_RESPONSE rejected: %s") % exc)
            return
        self.rtc = calendar
        self.rtcResponded.emit(calendar)
        self.logMessage.emit(i18n.t("device clock: %s") % calendar.text)

    def _on_pong(self, frame: protocol.Frame) -> None:
        if self._ping_sent_at is not None:
            self.ping_rtt_ms = (time.monotonic() - self._ping_sent_at) * 1000.0
            self._ping_sent_at = None
        self.logMessage.emit(
            i18n.t("PONG %s (%s ms round trip)")
            % (frame.payload.hex(), "n/a" if self.ping_rtt_ms is None else "%.0f" % self.ping_rtt_ms)
        )

    def _check_temp_routes(self) -> None:
        """``temp_state`` is carried by ECG_BATCH flags *and* TEMP_STATUS.

        The contract sends it twice with no stated tie-break, so the freshest
        reading (by ``device_ts_ms``) wins for the card and a disagreement is
        counted rather than smoothed over.
        """
        if self._batch_temp is None or self._status_temp is None:
            return
        if self._batch_temp[1] != self._status_temp[1]:
            self.temp_disagreements += 1

    # ------------------------------------------------------------- link events
    @QtCore.Slot(object)
    def handle_stats(self, stats: dict) -> None:
        self.link = dict(stats)

    @QtCore.Slot(str)
    def handle_port_opened(self, label: str) -> None:
        self.link["open"] = True
        self.link["label"] = label
        self.session.source_label = label
        # A new connection starts from clean live state, never from the previous
        # link's cached HR/status/batch. Recorded history is left untouched.
        self._reset_live_state()
        self.logMessage.emit(i18n.t("port open: %s") % label)

    @QtCore.Slot(str)
    def handle_port_closed(self, label: str) -> None:
        self.link["open"] = False
        # Closing the link revokes the realtime HR and clears per-connection live
        # state (but keeps the recording), so a stale rate is never shown after
        # the port is gone and a reconnect cannot resume from an old cache.
        self._reset_live_state()
        self.hello = None
        self.logMessage.emit(i18n.t("port closed: %s") % label)

    @staticmethod
    def _ts_newer(a: int, b: int) -> bool:
        """Wrap-safe "a is newer than b" for the 32-bit device millisecond clock."""
        delta = (int(a) - int(b)) & 0xFFFFFFFF
        return 0 < delta < 0x80000000

    def _revoke_hr(self) -> None:
        """Drop the realtime heart rate; a later ECG_BATCH re-establishes it."""
        self._hr_valid = False
        self._hr_bpm = 0
        self._hr_state = int(protocol.HrState.INVALID)
        self._hr_ts = None

    def _reset_live_state(self) -> None:
        """Clear per-connection live caches without touching recorded history."""
        self.status = None
        self._status_ts = None
        self._last_batch = None
        self._last_batch_ts = 0
        self._batch_temp = None
        self._status_temp = None
        self.temp_status = None
        self.sample_state = None
        self._revoke_hr()

    @QtCore.Slot(str)
    def handle_port_error(self, message: str) -> None:
        self.logMessage.emit(i18n.t("link error: %s") % message)

    @QtCore.Slot(object)
    def handle_command_result(self, result: tuple) -> None:
        acked_type, sequence, ok, reason = result
        if ok and int(acked_type) == int(protocol.PacketType.STOP_STREAM):
            # Acquisition stopped: no new ECG_BATCH will refresh the rate, so do
            # not keep displaying the last one as live.
            self._revoke_hr()
        text = i18n.t("%s of seq %d: %s") % (
            protocol.packet_type_name(int(acked_type)),
            int(sequence),
            i18n.t("accepted") if ok else i18n.t("rejected (%s)") % reason,
        )
        self.commandAnswered.emit(text)
        self.logMessage.emit(text)

    # ------------------------------------------------------------------ counts
    def plot_window(self, seconds: float) -> tuple[Any, Any]:
        return self.buffer.snapshot_window(seconds, self.sample_rate_hz)

    @property
    def sample_rate_hz(self) -> float:
        return 1e6 / self._sample_period_us if self._sample_period_us else float(protocol.SAMPLE_RATE_HZ)

    @property
    def streaming(self) -> bool:
        """Whether ECG_BATCH frames are arriving (the device's own ADC is always on)."""
        return bool(self.link.get("open")) and self.rate.total > 0 and (
            self.tracker.by_type.get(int(protocol.PacketType.ECG_BATCH), 0) > 0
        )

    def _temperature(self) -> dict[str, Any]:
        """Reconcile the two routes ``temp_centi``/``temp_state`` arrive by."""
        candidates = []
        if self._batch_temp is not None:
            candidates.append(("ECG_BATCH", self._batch_temp))
        if self._status_temp is not None:
            candidates.append(("TEMP_STATUS", self._status_temp))
        if not candidates:
            return {"centi": 0, "state": int(protocol.TempState.UNCALIBRATED), "source": "none", "certified": False}
        source, (centi, state, _ts) = max(candidates, key=lambda item: item[1][2])
        flags = protocol.split_flags(
            protocol.make_flags(temp=state, temp_uncalibrated=state == int(protocol.TempState.UNCALIBRATED))
        )
        certified = temp_certified_from(flags, state)
        return {"centi": centi, "state": state, "source": source, "certified": certified}

    def metrics(self) -> dict[str, Any]:
        """One flat dict per repaint: the only bridge from protocol to pixels."""
        caps = self.hello.caps if self.hello else 0
        hello_present = self.hello is not None
        batch = self._last_batch
        ecg_batch = batch[0] if batch is not None else None

        # Realtime HR comes from the revocable live fields, not straight from the
        # last batch, so a newer invalid STATUS, a port close or a stream stop
        # revokes it even when no new batch arrives.
        hr_valid = self._hr_valid
        hr_bpm = self._hr_bpm if hr_valid else 0
        hr_state = self._hr_state

        # Show the flags of whichever source is newer (batch vs STATUS); a delayed
        # old STATUS must not override newer data, so compare device timestamps
        # wrap-safely.
        batch_flags = ecg_batch.flags_decoded if ecg_batch is not None else None
        status_flags = self.status.flags_decoded if self.status is not None else None
        flags = batch_flags
        if status_flags is not None and (
            batch is None
            or self._status_ts is None
            or self._ts_newer(self._status_ts, self._last_batch_ts)
        ):
            flags = status_flags
        temperature = self._temperature()
        temp_mv = int(self.temp_status.temp_mv) if self.temp_status is not None else 0
        recording_seconds = self._recording_seconds()
        return {
            "demo": self.demo,
            "hr_bpm": hr_bpm,
            "hr_state": hr_state,
            "hr_valid": bool(hr_valid),
            "temp_centi": temperature["centi"],
            "temp_state": temperature["state"],
            "temp_certified": temperature["certified"],
            "temp_source": temperature["source"],
            "temp_mv": temp_mv,
            "lead": int(flags.lead) if flags else int(protocol.LeadState.UNKNOWN),
            "lead_internal": int(self.status.lead_internal) if self.status else int(protocol.LeadInternal.UNVERIFIED),
            "lead_raw": int(self.status.lead_raw) if self.status else 0,
            "lead_inputs_verified": bool(caps & protocol.Capability.LEAD_INPUTS_VERIFIED),
            "rtc_unavailable": bool(self.status.flags_decoded.rtc_unavailable) if self.status else False,
            "flags": flags,
            "flags_raw": int(ecg_batch.flags) if ecg_batch else (self.status.flags if self.status else 0),
            "recording_active": self.session.is_recording,
            "recording_seconds": recording_seconds,
            "recording_rows": self.session.row_count,
            "samples": self.tracker.total_samples,
            "sample_rate_hz": self.sample_rate_hz,
            "packets": self.tracker.packets,
            "packets_per_s": self.rate.rate,
            "bytes_per_s": float(self.link.get("bytes_per_second", 0.0)),
            "crc_errors": int(self.link.get("crc_errors", 0)),
            "discarded": int(self.link.get("discarded", 0)),
            "resyncs": int(self.link.get("resyncs", 0)),
            "sequence_gaps": self.tracker.sequence_gaps,
            "sequence_missing": self.tracker.sequence_missing,
            "index_gaps": self.tracker.index_gaps,
            "samples_missing": self.tracker.samples_missing,
            "malformed_batches": self.tracker.malformed_batches,
            "temp_disagreements": self.temp_disagreements,
            "hello_present": hello_present,
            "caps": caps,
            "lead_hw_detect": bool(caps & protocol.Capability.LEAD_HW_DETECT),
            "probe_hw_detect": bool(caps & protocol.Capability.PROBE_HW_DETECT),
            "link_open": bool(self.link.get("open")),
            "link_label": str(self.link.get("label", "")),
            "pending_bytes": int(self.link.get("pending_bytes", 0)),
            "buffered": len(self.buffer),
            "device_line": self._device_line(),
            "identity": (
                i18n.t("fw %s proto 0x%02X, %d Hz")
                % (self.hello.fw_version, self.hello.proto_version, self.hello.sample_rate_hz)
                if self.hello
                else i18n.t("no HELLO received")
            ),
            "ping_rtt_ms": self.ping_rtt_ms,
            "batch": batch[0] if batch else None,
        }

    def _recording_seconds(self) -> float:
        if self.session.row_count:
            return self.session.duration_s()
        if self.session.is_recording and self._recording_started_host is not None:
            return time.monotonic() - self._recording_started_host
        return 0.0

    def _device_line(self) -> str:
        """One line from STATUS, in the same words the OLED STATUS page uses.

        The ``ADC``/``DMA``/``UART``/``OLED``/``RTC`` tokens are the STATUS
        packet's own field names, so they stay English in both languages; only
        the words around them are translated.
        """
        status = self.status
        if status is None:
            return i18n.t("waiting for STATUS")
        parts = [
            i18n.t("uptime %s") % _hms(status.uptime_s),
            i18n.t("ADC %s") % (i18n.t("running") if status.adc_running else i18n.t("stopped")),
            i18n.t("DMA %d blocks / %d dropped") % (status.dma_blocks, status.dma_dropped),
            i18n.t("%d ECG samples") % status.ecg_samples,
            i18n.t("UART tx %d rx %d crc %d proto %d")
            % (status.uart_tx, status.uart_rx, status.uart_crc_err, status.proto_err),
            i18n.t("OLED %s") % ("0x%02X" % status.oled_addr if status.oled_present else i18n.t("absent")),
            i18n.t("RTC %s") % (
                i18n.t("valid") if status.rtc_valid
                else (i18n.t("unavailable") if status.flags_decoded.rtc_unavailable else i18n.t("not set"))
            ),
        ]
        ts = self.temp_status
        if ts is not None and ts.debug_enabled:
            parts.append(
                i18n.t("TEMP raw %d filt %d mv %d c10 %d")
                % (ts.temp_raw_sample, ts.temp_filtered, ts.temp_mv, ts.temp_c10)
            )
        return ", ".join(parts)

    # ------------------------------------------------------------- recording
    def start_recording(self) -> dt.datetime:
        moment = self.session.start()
        if self.session.row_count == 0:
            self._recording_started_host = time.monotonic()
        self.logMessage.emit(i18n.t("recording started at %s") % moment.isoformat(timespec="seconds"))
        return moment

    def stop_recording(self) -> dt.datetime:
        moment = self.session.stop(counters=self.counters())
        self.logMessage.emit(
            i18n.t("recording stopped: %s rows, %.1f s")
            % (f"{self.session.row_count:,}", self.session.duration_s())
        )
        return moment

    def counters(self) -> dict[str, int]:
        """Link counters, for the Summary sheet's drop and CRC columns."""
        return {
            "packets": self.tracker.packets,
            "sequence_gaps": self.tracker.sequence_gaps,
            "sequence_missing": self.tracker.sequence_missing,
            "index_gaps": self.tracker.index_gaps,
            "crc_errors": int(self.link.get("crc_errors", 0)),
            "discarded": int(self.link.get("discarded", 0)),
            "samples_missing": self.tracker.samples_missing,
        }

    def new_recording(self) -> None:
        self.session.clear()
        self._recording_started_host = None
        self.logMessage.emit(i18n.t("recording buffer cleared"))

    # --------------------------------------------------------------- commands
    def start_stream(self) -> int:
        return self.worker.send_command(protocol.PacketType.START_STREAM)

    def stop_stream(self) -> int:
        self._revoke_hr()
        return self.worker.send_command(protocol.PacketType.STOP_STREAM)

    def get_rtc(self) -> int:
        return self.worker.send_command(protocol.PacketType.GET_RTC)

    def set_rtc(self, calendar: protocol.RtcCalendar) -> int:
        payload = rtc_module.to_payload(calendar)
        return self.worker.send_command(protocol.PacketType.SET_RTC, payload)

    def sync_rtc_from_pc(self) -> int:
        return self.set_rtc(rtc_module.pc_calendar())

    def set_source_mode(self, demo: bool) -> None:
        """Switch between the synthetic device and a real UART.

        Only rows written *after* the switch carry the new origin: a recording
        that spans one cannot claim a single source, and the export says so per
        row rather than per file.
        """
        self.demo = bool(demo)
        self.session.origin = DEMO_ORIGIN if self.demo else ORIGIN_DEVICE

    def ping(self) -> int:
        self._ping_token = (int(time.monotonic() * 1000) % 0xFFFFFFFF).to_bytes(4, "little")
        self._ping_sent_at = time.monotonic()
        return self.worker.send_command(protocol.PacketType.PING, self._ping_token)


def temp_certified_from(flags: protocol.Flags, state: int) -> bool:
    """Degrees exist only for OK/LOW/HIGH and never while uncalibrated.

    Same rule as :func:`pc_monitor.recorder.temp_certified`, applied to a
    ``temp_state`` that may have come from ``TEMP_STATUS`` rather than a batch.
    """
    if flags.temp_uncalibrated or state == int(protocol.TempState.UNCALIBRATED):
        return False
    return state in (int(protocol.TempState.OK), int(protocol.TempState.LOW), int(protocol.TempState.HIGH))


def _hms(seconds: int) -> str:
    hours, rest = divmod(int(seconds), 3600)
    minutes, secs = divmod(rest, 60)
    return "%d:%02d:%02d" % (hours, minutes, secs)


# ================================================================ the window
class MonitorWindow(QtWidgets.QMainWindow):
    """Main window: connection column, metric cards, ECG pane, status strip."""

    def __init__(
        self,
        *,
        demo: bool = False,
        port: str = "",
        baud: int = DEFAULT_BAUD,
        demo_hr: float = 72.0,
        demo_uncalibrated: bool = False,
        window_seconds: float = DEFAULT_WINDOW_SECONDS,
        autoconnect: bool = True,
        parent: QtWidgets.QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self.demo = bool(demo)
        self._port = port
        self._baud = int(baud)
        self._demo_hr = float(demo_hr)
        self._demo_uncalibrated = bool(demo_uncalibrated)
        self._autoconnect = bool(autoconnect)
        self._virtual_start_pending = False
        self._refresh_title()
        self.resize(1360, 860)

        self.worker = SerialWorker(self)
        self.engine = AcquisitionEngine(self.worker, demo=self.demo, parent=self)
        self.worker.framesReady.connect(self.engine.handle_frames)
        self.worker.linkStats.connect(self.engine.handle_stats)
        self.worker.portOpened.connect(self.engine.handle_port_opened)
        self.worker.portClosed.connect(self.engine.handle_port_closed)
        self.worker.portError.connect(self.engine.handle_port_error)
        self.worker.portsListed.connect(self._on_ports_listed)
        self.worker.commandResult.connect(self.engine.handle_command_result)
        self.engine.demoSuspected.connect(self._on_demo_suspected)

        self._build_ui(window_seconds)
        self._wire()

        self.timer = QtCore.QTimer(self)
        self.timer.setInterval(REPAINT_INTERVAL_MS)
        self.timer.timeout.connect(self._repaint)
        self.timer.start()

        self.worker.start()
        self.worker.request_port_scan()
        if self._autoconnect and (self.demo or self._port):
            QtCore.QTimer.singleShot(150, self._auto_open)

    # ------------------------------------------------------------------- build
    def _build_ui(self, window_seconds: float) -> None:
        central = QtWidgets.QWidget()
        self.setCentralWidget(central)
        outer = QtWidgets.QHBoxLayout(central)
        outer.setContentsMargins(8, 8, 8, 8)
        outer.setSpacing(8)

        left = QtWidgets.QVBoxLayout()
        left.setSpacing(8)
        self.panel = ConnectionPanel(demo=self.demo)
        left.addWidget(self.panel)
        left.addWidget(self._build_controls_group())
        left.addWidget(self._build_log_group(), 1)
        left_container = QtWidgets.QWidget()
        left_container.setLayout(left)
        left_container.setFixedWidth(390)
        outer.addWidget(left_container)

        right = QtWidgets.QVBoxLayout()
        right.setSpacing(6)
        self.banner = self._build_banner()
        right.addWidget(self.banner)
        self.cards = MetricStrip()
        right.addWidget(self.cards)
        self.pane = EcgPane(window_seconds=window_seconds)
        right.addWidget(self.pane, 1)
        right_container = QtWidgets.QWidget()
        right_container.setLayout(right)
        outer.addWidget(right_container, 1)

        self.strip = StatusStrip()
        bar = self.statusBar()
        bar.setSizeGripEnabled(True)
        bar.addPermanentWidget(self.strip, 1)
        bar.showMessage(i18n.t("ready"), 5000)
        self._apply_source_look(self.demo)

    def _apply_source_look(self, demo: bool) -> None:
        """Say on screen which source is feeding the trace, in three places.

        The banner is the loud one, the plot title survives a cropped screenshot,
        and the link row names the source the worker actually opened.
        """
        self.banner.setText(i18n.t(DEMO_BANNER) if demo else "")
        self.banner.setVisible(bool(demo))
        self.pane.set_demo_style(demo)

    def _build_banner(self) -> QtWidgets.QLabel:
        """Built empty and hidden; :meth:`_apply_source_look` fills it in."""
        label = QtWidgets.QLabel("")
        label.setAlignment(QtCore.Qt.AlignmentFlag.AlignCenter)
        label.setObjectName("DemoBanner")
        label.setStyleSheet(
            "QLabel#DemoBanner { background-color: #7a1f1f; color: #fff3cd;"
            " font-size: 15px; font-weight: 800; padding: 8px; letter-spacing: 1px; }"
        )
        label.setSizePolicy(QtWidgets.QSizePolicy.Policy.Expanding, QtWidgets.QSizePolicy.Policy.Fixed)
        return label

    def _build_controls_group(self) -> QtWidgets.QWidget:
        box = QtWidgets.QGroupBox(i18n.t("Acquisition"))
        grid = QtWidgets.QGridLayout(box)
        grid.setContentsMargins(8, 4, 8, 4)

        self.stream_button = QtWidgets.QPushButton(i18n.t("Start acquisition"))
        self.stream_button.setCheckable(True)
        self.stream_button.setToolTip(
            i18n.t(
                "Sends START_STREAM / STOP_STREAM. The board samples by default at power-up; "
                "START_STREAM turns the PC waveform stream on (restarting sampling if it was "
                "stopped) and STOP_STREAM stops sampling. A run started or stopped from the "
                "keypad is reported too, which mirrors this display."
            )
        )
        grid.addWidget(self.stream_button, 0, 0)

        self.record_button = QtWidgets.QPushButton(i18n.t("Start recording"))
        self.record_button.setCheckable(True)
        self.record_button.setToolTip(i18n.t("Rows are only written to the export buffer while this is on."))
        grid.addWidget(self.record_button, 0, 1)

        self.new_button = QtWidgets.QPushButton(i18n.t("New"))
        self.new_button.setToolTip(i18n.t("Discard the held rows so the next export cannot mix two sessions."))
        grid.addWidget(self.new_button, 0, 2)

        self.export_csv_button = QtWidgets.QPushButton(i18n.t("Export CSV"))
        self.export_xlsx_button = QtWidgets.QPushButton(i18n.t("Export XLSX"))
        grid.addWidget(self.export_csv_button, 1, 0)
        grid.addWidget(self.export_xlsx_button, 1, 1, 1, 2)

        self.status_note = QtWidgets.QLabel(i18n.t("idle"))
        self.status_note.setObjectName("CardSub")
        self.status_note.setWordWrap(True)
        grid.addWidget(self.status_note, 2, 0, 1, 3)
        return box

    def _build_log_group(self) -> QtWidgets.QWidget:
        box = QtWidgets.QGroupBox(i18n.t("Events"))
        layout = QtWidgets.QVBoxLayout(box)
        layout.setContentsMargins(8, 4, 8, 4)
        self.log = QtWidgets.QPlainTextEdit()
        self.log.setReadOnly(True)
        self.log.setMaximumBlockCount(400)
        self.log.setObjectName("EventLog")
        self.log.setLineWrapMode(QtWidgets.QPlainTextEdit.LineWrapMode.NoWrap)
        layout.addWidget(self.log)
        return box

    def _wire(self) -> None:
        self.panel.connectRequested.connect(self._on_connect)
        self.panel.disconnectRequested.connect(self._on_disconnect)
        self.panel.virtualModeRequested.connect(self._on_virtual_mode)
        self.worker.portOpened.connect(self._on_link_opened)
        self.worker.portClosed.connect(self._on_link_closed)
        self.panel.refreshRequested.connect(self.worker.request_port_scan)
        self.panel.rtcSyncRequested.connect(self._on_sync_time)
        self.panel.rtcSetRequested.connect(self._on_set_time)
        self.panel.rtcGetRequested.connect(lambda: self._send("GET_RTC", self.engine.get_rtc))
        self.panel.pingRequested.connect(lambda: self._send("PING", self.engine.ping))
        self.engine.rtcResponded.connect(self.panel.show_rtc)
        self.engine.commandAnswered.connect(self.panel.show_command_result)
        self.engine.sampleStateChanged.connect(self._on_sample_state)
        self.engine.logMessage.connect(self._append_log)
        self.stream_button.toggled.connect(self._on_stream_toggled)
        self.record_button.toggled.connect(self._on_record_toggled)
        self.new_button.clicked.connect(self._on_new_recording)
        self.export_csv_button.clicked.connect(lambda: self._on_export(csv=True))
        self.export_xlsx_button.clicked.connect(lambda: self._on_export(csv=False))
        self.pane.filterChanged.connect(lambda _key: self._repaint())

    # ------------------------------------------------------------- port handling
    def _make_source(self):
        """The byte source for the current mode: a UART, or the synthetic device."""
        if self.demo:
            device = DemoDevice(
                target_hr=self._demo_hr,
                calibrated_temperature=not self._demo_uncalibrated,
            )
            return DemoByteSource(device), DEMO_PORT_LABEL
        return open_serial_port(self._port, self._baud), "%s @ %d" % (self._port, self._baud)

    def _auto_open(self) -> None:
        self._open_requested(*self._source_for_current_settings())

    def _source_for_current_settings(self) -> tuple[str, int]:
        if self.demo:
            return DEMO_PORT_LABEL, self._baud
        return self.panel.current_port(), self.panel.current_baud()

    def _on_connect(self, port: str, baud: int) -> None:
        self._port, self._baud = port, int(baud)
        self._open_requested(port, baud)

    def _refresh_title(self) -> None:
        self.setWindowTitle(
            i18n.t("Human Heart & Body Temperature Monitor -- PC host")
            + (i18n.t("  [DEMO / SYNTHETIC DATA]") if self.demo else "")
        )

    def _open_requested(self, port: str, baud: int) -> None:
        try:
            source, label = self._make_source()
        except Exception as exc:  # a bad port name is a user error, not a crash
            self.stream_button.setChecked(False)
            self.stream_button.setEnabled(True)
            self._virtual_start_pending = False
            self.panel.set_link_error("%s" % exc)
            self._append_log(i18n.t("open failed: %s") % exc)
            return
        self.panel.set_detail(i18n.t("opening %s") % label)
        self.worker.request_open(source, label)

    def _on_disconnect(self) -> None:
        self.worker.request_close()
        self.stream_button.setChecked(False)

    def _on_virtual_mode(self, checked: bool) -> None:
        """Swap the byte source under a running window: UART <-> synthetic."""
        if checked == self.demo:
            return
        if not checked:
            # Stop reporting first, while the link is still up, so the device
            # does not keep sending into a source we are about to drop.
            self.stream_button.setChecked(False)
        self.demo = bool(checked)
        self.engine.set_source_mode(checked)
        self.panel.set_demo_mode(checked)
        self._apply_source_look(checked)
        self._refresh_title()
        if checked:
            self._virtual_start_pending = True
            self._open_requested(DEMO_PORT_LABEL, self._baud)
        else:
            self.worker.request_close()
            self.worker.request_port_scan()
        self._append_log(
            i18n.t("signal source: virtual, synthesized on this PC")
            if checked
            else i18n.t("signal source: serial port")
        )

    @QtCore.Slot(str)
    def _on_link_opened(self, label: str) -> None:
        """Draw the waveform without a second click after switching to virtual."""
        self.panel.set_connected(True, label)
        if not self._virtual_start_pending:
            return
        self._virtual_start_pending = False
        self.stream_button.setChecked(True)

    @QtCore.Slot(str)
    def _on_link_closed(self, label: str) -> None:
        self.panel.set_connected(False)
        self._reset_stream_button()

    def _reset_stream_button(self) -> None:
        """Uncheck without sending STOP_STREAM over a link that just went away."""
        self.stream_button.blockSignals(True)
        self.stream_button.setChecked(False)
        self.stream_button.setText(i18n.t("Start acquisition"))
        self.stream_button.blockSignals(False)

    @QtCore.Slot(object)
    def _on_ports_listed(self, ports: list) -> None:
        self.panel.set_ports(list(ports or []))

    @QtCore.Slot(str)
    def _on_demo_suspected(self, text: str) -> None:
        self._append_log(i18n.t("WARNING %s") % text)
        self.pane.set_note(text)

    # ---------------------------------------------------------------- commands
    def _send(self, what: str, action: Callable[[], int]) -> None:
        # ``what`` is a packet name and stays English; only the sentence around it
        # is translated, so the key never contains a value.
        if not self.engine.link.get("open"):
            message = i18n.t("%s not sent: port is closed") % what
            self._append_log(message)
            self.panel.show_command_result(message, ok=False)
            return
        sequence = action()
        self._append_log(i18n.t("%s sent (seq %d)") % (what, sequence))

    def _on_stream_toggled(self, checked: bool) -> None:
        if checked:
            self._send("START_STREAM", self.engine.start_stream)
            self.stream_button.setText(i18n.t("Stop acquisition"))
        else:
            self._send("STOP_STREAM", self.engine.stop_stream)
            self.stream_button.setText(i18n.t("Start acquisition"))

    @QtCore.Slot(bool, int)
    def _on_sample_state(self, running: bool, source: int) -> None:
        """Mirror the device's sampling state on the Start/Stop button.

        Blocked signals stop the button's own handler from sending START_STREAM
        straight back when the board (not the PC) started or stopped sampling.
        """
        self.stream_button.blockSignals(True)
        self.stream_button.setChecked(bool(running))
        self.stream_button.setText(
            i18n.t("Stop acquisition") if running else i18n.t("Start acquisition")
        )
        self.stream_button.blockSignals(False)
        if running:
            self._append_log(i18n.t("waveform display on (sampling started by device)"))
        else:
            self._append_log(i18n.t("waveform display off (sampling stopped by device)"))

    def _on_record_toggled(self, checked: bool) -> None:
        if checked:
            self.engine.start_recording()
            self.record_button.setText(i18n.t("Stop recording"))
        else:
            self.engine.stop_recording()
            self.record_button.setText(i18n.t("Start recording"))

    def _on_new_recording(self) -> None:
        if self.engine.session.row_count and self.record_button.isChecked():
            QtWidgets.QMessageBox.information(
                self, i18n.t("Still recording"), i18n.t("Stop the recording first.")
            )
            return
        if self.engine.session.row_count:
            answer = QtWidgets.QMessageBox.question(
                self,
                i18n.t("Discard rows"),
                i18n.t("Discard the %s rows held for export?") % f"{self.engine.session.row_count:,}",
            )
            if answer != QtWidgets.QMessageBox.StandardButton.Yes:
                self.record_button.setChecked(True)
                return
        self.engine.new_recording()

    def _on_sync_time(self) -> None:
        calendar = rtc_module.pc_calendar()
        self._append_log(
            i18n.t("SET_RTC %s (%s)")
            % (
                calendar.text,
                i18n.t("PC wall clock -> demo device")
                if self.demo
                else i18n.t("PC wall clock"),
            )
        )
        self._send("SET_RTC", self.engine.sync_rtc_from_pc)

    def _on_set_time(self, calendar: protocol.RtcCalendar) -> None:
        self._append_log(i18n.t("SET_RTC %s (picked)") % calendar.text)
        self._send("SET_RTC", lambda: self.engine.set_rtc(calendar))

    # ------------------------------------------------------------------ exports
    def _on_export(self, *, csv: bool) -> None:
        session = self.engine.session
        if session.row_count == 0:
            QtWidgets.QMessageBox.warning(
                self,
                i18n.t("Nothing recorded"),
                i18n.t(
                    "No rows have been recorded, so there is nothing to export.\n"
                    "Start recording and let ECG_BATCH frames arrive first."
                ),
            )
            return
        stem = default_stem(session)
        if csv:
            path, _chosen = QtWidgets.QFileDialog.getSaveFileName(
                self,
                i18n.t("Export CSV"),
                "%s.csv" % stem,
                i18n.t("CSV files (*.csv);;All files (*)"),
            )
            writer = export_csv
        else:
            path, _chosen = QtWidgets.QFileDialog.getSaveFileName(
                self,
                i18n.t("Export XLSX"),
                "%s.xlsx" % stem,
                i18n.t("Excel workbook (*.xlsx);;All files (*)"),
            )
            writer = export_xlsx
        if not path:
            return
        QtWidgets.QApplication.setOverrideCursor(QtGui.QCursor(QtCore.Qt.CursorShape.WaitCursor))
        try:
            result = writer(session, path)
        except Exception as exc:
            QtWidgets.QApplication.restoreOverrideCursor()
            QtWidgets.QMessageBox.critical(self, i18n.t("Export failed"), "%s" % exc)
            self._append_log(i18n.t("export failed: %s") % exc)
            return
        QtWidgets.QApplication.restoreOverrideCursor()
        self._append_log(i18n.t("wrote %s") % result.describe())
        self.status_note.setText(i18n.t("last export: %s") % result.describe())
        self.panel.show_command_result(result.describe(), ok=True)
        # Show the exported file's folder in the system file manager. Opening the
        # directory (not the file) avoids launching Excel/WPS with its macro
        # prompts; a failure here must never mask a successful export.
        try:
            folder = str(Path(path).resolve().parent)
            QtGui.QDesktopServices.openUrl(QtCore.QUrl.fromLocalFile(folder))
            self._append_log(i18n.t("opened folder: %s") % folder)
        except Exception:
            pass

    # ------------------------------------------------------------------ repaint
    def _repaint(self) -> None:
        """The only place protocol state becomes screen state. 25 times a second."""
        metrics = self.engine.metrics()
        indices, values = self.engine.plot_window(self.pane.window_seconds)
        self.pane.set_data(
            indices,
            values,
            sample_rate_hz=metrics["sample_rate_hz"],
            note=i18n.t(DEMO_SHORT) if metrics["demo"] else "",
        )
        self._paint_cards(metrics)
        self._paint_strip(metrics)
        self._paint_panel(metrics)

    def _paint_cards(self, m: dict[str, Any]) -> None:
        self.cards.set_heart_rate(
            m["hr_bpm"], m["hr_state"], hr_valid=m["hr_valid"], flags_present=m["hello_present"]
        )
        self.cards.set_temperature(
            m["temp_centi"],
            m["temp_state"],
            certified=m["temp_certified"],
            probe_hw_detect=m["probe_hw_detect"],
            temp_mv=m.get("temp_mv", 0),
        )
        self.cards.set_lead(
            m["lead"],
            lead_internal=m["lead_internal"],
            lead_raw=m["lead_raw"],
            lead_hw_detect=m["lead_hw_detect"],
            lead_inputs_verified=m["lead_inputs_verified"],
            hello_present=m["hello_present"],
        )
        self.cards.set_recording(
            active=m["recording_active"], seconds=m["recording_seconds"], rows=m["recording_rows"]
        )
        self.cards.set_loss(m["samples_missing"], m["index_gaps"], m["sequence_missing"])
        self.cards.set_crc_errors(m["crc_errors"], m["discarded"])

    def _paint_strip(self, m: dict[str, Any]) -> None:
        state = (
            i18n.t("demo (synthetic)")
            if m["demo"]
            else (m["link_label"] or i18n.t("closed"))
        )
        self.strip.set_link(
            state if m["link_open"] else (i18n.t("demo closed") if m["demo"] else state),
            "good" if m["link_open"] else "idle",
        )
        self.strip.set_throughput(m["packets_per_s"], m["bytes_per_s"])
        self.strip.set_packets(m["packets"])
        self.strip.set_dropped(m["sequence_missing"])
        self.strip.set_index_gaps(m["index_gaps"], m["samples_missing"])
        self.strip.set_crc_errors(m["crc_errors"], m["discarded"])
        self.strip.set_samples(m["samples"], m["sample_rate_hz"])
        notes = []
        if m["malformed_batches"]:
            notes.append(i18n.t("%d malformed batch(es)") % m["malformed_batches"])
        if m["temp_disagreements"]:
            notes.append(i18n.t("%d temp_state route disagreements") % m["temp_disagreements"])
        if m["pending_bytes"]:
            notes.append(i18n.t("%d byte(s) awaiting the rest of a frame") % m["pending_bytes"])
        self.strip.set_note(" | ".join(notes))

    def _paint_panel(self, m: dict[str, Any]) -> None:
        if m["hello_present"]:
            self.panel.show_hello(self.engine.hello)
        self.panel.show_status_line(m["device_line"])
        if m["link_open"]:
            self.panel.set_detail(
                i18n.t("%s | %s samples buffered for the plot | %s")
                % (m["link_label"], f"{m['buffered']:,}", _flag_text(m["flags"], m["flags_raw"]))
            )

    # -------------------------------------------------------------------- misc
    def _append_log(self, text: str) -> None:
        stamp = dt.datetime.now().strftime("%H:%M:%S.%f")[:-3]
        self.log.appendPlainText("[%s] %s" % (stamp, text))

    def closeEvent(self, event: QtGui.QCloseEvent) -> None:  # noqa: N802 - Qt naming
        """Stop the reader thread before the window goes away."""
        self.timer.stop()
        # A session left "recording" past the window's death has no stop time and
        # no owner, so its Summary would describe a recording still in progress.
        if self.engine.session.is_recording:
            self.engine.stop_recording()
        try:
            self.worker.request_close()
        except Exception:
            pass
        self.worker.stop()
        super().closeEvent(event)


#: The plot's corner note in demo mode.  ``DEMO / SYNTHETIC`` is kept verbatim in
#: both languages by the translation table, because it is the marker a screenshot
#: is judged by.
DEMO_SHORT = "DEMO / SYNTHETIC -- generated on this PC"


def _flag_text(flags: protocol.Flags | None, raw: int) -> str:
    """The flag notation, i.e. the batch's own field names and enum members.

    Deliberately identical in both languages: every token here (``flags``,
    ``lead=``, ``temp=``, ``hr_valid=``, ``notch=``) is copied from
    ``protocol.h``, so it is looked up through ``t()`` for completeness and maps
    to itself.
    """
    if flags is None:
        return i18n.t("flags 0x%04X") % raw
    return i18n.t("flags 0x%04X lead=%s temp=%s hr_valid=%d notch=%s") % (
        raw,
        flags.lead.name,
        flags.temp.name,
        int(flags.hr_valid),
        flags.notch.text,
    )


# =================================================================== bootstrap
def _apply_style(app: QtWidgets.QApplication) -> None:
    """A dark, low-glare theme: an ECG trace is easier to read against it."""
    app.setStyle("Fusion")
    palette = QtGui.QPalette()
    colours = {
        QtGui.QPalette.Window: "#15191f",
        QtGui.QPalette.Base: "#10151b",
        QtGui.QPalette.Text: "#dbe4ee",
        QtGui.QPalette.WindowText: "#dbe4ee",
        QtGui.QPalette.Button: "#222a33",
        QtGui.QPalette.ButtonText: "#dbe4ee",
        QtGui.QPalette.Highlight: "#2f6fb0",
        QtGui.QPalette.HighlightedText: "#ffffff",
        QtGui.QPalette.ToolTipBase: "#222a33",
        QtGui.QPalette.ToolTipText: "#dbe4ee",
        QtGui.QPalette.PlaceholderText: "#6b7885",
    }
    for role, hex_value in colours.items():
        palette.setColor(role, QtGui.QColor(hex_value))
    palette.setColor(QtGui.QPalette.BrightText, QtGui.QColor("#ff6b6b"))
    app.setPalette(palette)
    app.setStyleSheet(
        """
        QGroupBox { border: 1px solid #2b333c; border-radius: 5px; margin-top: 10px;
                    padding: 6px; font-weight: 600; }
        QGroupBox::title { subcontrol-origin: margin; left: 8px; padding: 0 4px; }
        QFrame#MetricCard { background-color: #1a2129; border: 1px solid #2b333c;
                            border-radius: 5px; }
        QLabel#CardTitle { color: #8ab4f8; font-size: 10px; font-weight: 700; }
        QLabel#CardValue { color: #dbe4ee; }
        QLabel#CardSub { color: #7d8b99; font-size: 9px; }
        QLabel#CardSide { color: #9fb3c8; font-size: 11px; padding-bottom: 4px; }
        QPushButton { padding: 4px 10px; }
        QPushButton:checked { background-color: #2f6fb0; color: #ffffff; }
        QPlainTextEdit#EventLog { color: #a9b7c6; font-size: 9px; }
        QStatusBar { background-color: #12161b; }
        """
    )


def run(
    *,
    demo: bool = False,
    port: str = "",
    baud: int = DEFAULT_BAUD,
    demo_hr: float = 72.0,
    demo_uncalibrated: bool = False,
    window_seconds: float = DEFAULT_WINDOW_SECONDS,
    smoke_seconds: float = 0.0,
    lang: str = i18n.DEFAULT_LANGUAGE,
    argv: list[str] | None = None,
) -> int:
    """Build the QApplication and enter the event loop; returns the exit code.

    ``smoke_seconds`` is the headless self-check: the window is built, the loop
    runs for that long, and a one-line counter summary goes to stdout instead of
    a window staying open.  That is what makes "it works" verifiable on a machine
    with no display, and it is what the tests use.

    ``lang`` is resolved here rather than at import time because the language is a
    runtime choice: every label is looked up through :func:`pc_monitor.i18n.t`
    when it is set, so switching before the window is built is enough.
    """
    i18n.set_language(lang)
    app = QtWidgets.QApplication.instance() or QtWidgets.QApplication(argv or [])
    _apply_style(app)
    window = MonitorWindow(
        demo=demo,
        port=port,
        baud=baud,
        demo_hr=demo_hr,
        demo_uncalibrated=demo_uncalibrated,
        window_seconds=window_seconds,
    )
    window.show()
    if smoke_seconds > 0:
        report: dict[str, Any] = {}

        def _finish() -> None:
            metrics = window.engine.metrics()
            report.update(
                {
                    "packets": metrics["packets"],
                    "samples": metrics["samples"],
                    "plotted": window.pane.plotted_points,
                    "crc_errors": metrics["crc_errors"],
                    "index_gaps": metrics["index_gaps"],
                    "rows": metrics["recording_rows"],
                    "hello": metrics["hello_present"],
                    "link_open": metrics["link_open"],
                    "demo": metrics["demo"],
                }
            )
            print("SMOKE " + " ".join("%s=%s" % (key, value) for key, value in sorted(report.items())))
            window.close()
            app.quit()

        QtCore.QTimer.singleShot(int(smoke_seconds * 1000), _finish)
    return int(app.exec())
