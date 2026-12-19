"""Data-model tests for the PC engine's realtime heart-rate cache.

These load the original ``AcquisitionEngine`` out of ``pc_monitor/app.py`` without
PySide6 (the reviewer's probe technique: AST-filter the class plus its module
helpers and exec them against a no-op QtCore), then drive it with real
encode -> parse frames. Pins the third-review findings:

* a newer invalid STATUS revokes the live HR even with no new ECG_BATCH;
* a port close / stream stop revokes it; a reconnect waits for a new batch;
* a delayed (older) STATUS never overrides newer valid data;
* device timestamp wrap is compared wrap-safely;
* the first batch before any STATUS records the lead detail as blank, not 0.
"""
from __future__ import annotations

import ast
import datetime as dt  # noqa: F401 - the exec'd engine uses dt.datetime
import time
from pathlib import Path

import pytest

from pc_monitor import protocol as p
from pc_monitor.recorder import (
    ORIGIN_DEVICE,
    ROW_COLUMNS,
    RecordingSession,
    reconcile_hr,
    temp_certified,
)
from pc_monitor.demo_source import DEMO_ORIGIN
from pc_monitor.ring_buffer import EventRateMeter, IndexedRingBuffer
from pc_monitor import export, i18n


class _Signal:
    def __init__(self, *a):
        pass

    def emit(self, *a):
        pass


class _NoQt:
    class QObject:
        def __init__(self, parent=None):
            pass

    Signal = _Signal

    @staticmethod
    def Slot(*a):
        return lambda fn: fn


def _load_engine_class():
    src = Path(__file__).resolve().parents[1] / "app.py"
    tree = ast.parse(src.read_text(encoding="utf-8"))
    tree.body = [
        node
        for node in tree.body
        if (isinstance(node, ast.ClassDef) and node.name == "AcquisitionEngine")
        or (isinstance(node, ast.FunctionDef) and node.name in ("temp_certified_from", "_hms"))
        or (
            isinstance(node, ast.Assign)
            and any(isinstance(t, ast.Name) and t.id == "PLOT_CAPACITY_SAMPLES" for t in node.targets)
        )
    ]
    ns = {
        "QtCore": _NoQt,
        "time": time,
        "dt": dt,
        "i18n": i18n,
        "protocol": p,
        "export": export,
        "DEMO_ORIGIN": DEMO_ORIGIN,
        "ORIGIN_DEVICE": ORIGIN_DEVICE,
        "RecordingSession": RecordingSession,
        "reconcile_hr": reconcile_hr,
        "temp_certified": temp_certified,
        "EventRateMeter": EventRateMeter,
        "IndexedRingBuffer": IndexedRingBuffer,
    }
    exec(compile(tree, str(src), "exec"), ns)
    return ns["AcquisitionEngine"]


Engine = _load_engine_class()


def _pkt(type_, seq, ts, body):
    return p.parse_frame(p.encode_frame(type_, seq, ts, body))[1]


def _batch(seq, ts, first_index, ok, lead_connected=None):
    if lead_connected is None:
        lead_connected = ok
    return _pkt(
        p.PacketType.ECG_BATCH,
        seq,
        ts,
        p.EcgBatch.encode(
            first_sample_index=first_index,
            samples=[2000 + i for i in range(20)],
            temp_raw=1731,
            temp_centi=0,
            hr_bpm=75 if ok else 0,
            hr_state=int(p.HrState.NORMAL if ok else p.HrState.INVALID),
            flags=p.make_flags(
                lead=p.LeadState.CONNECTED if lead_connected else p.LeadState.DISCONNECTED,
                hr_valid=ok,
                adc_running=True,
                temp_uncalibrated=True,
            ),
        ),
    )


def _status(seq, ts, *, lead_internal=2, lead_raw=1, hr_valid=False, lead=None):
    if lead is None:
        lead = p.LeadState.DISCONNECTED if not hr_valid else p.LeadState.CONNECTED
    return _pkt(
        p.PacketType.STATUS,
        seq,
        ts,
        p.StatusPacket.encode(
            adc_running=True,
            hr_bpm=75 if hr_valid else 0,
            hr_state=int(p.HrState.NORMAL if hr_valid else p.HrState.INVALID),
            lead_internal=lead_internal,
            lead_raw=lead_raw,
            flags=p.make_flags(lead=lead, hr_valid=hr_valid, adc_running=True),
        ),
    )


class _Worker:
    """Minimal serial-worker stand-in: only send_command is reached."""

    def __init__(self):
        self.sent = []

    def send_command(self, type_, payload=None):
        self.sent.append(type_)
        return len(self.sent)


def _engine():
    e = Engine(_Worker())
    e.handle_port_opened("stub")
    e.session.start()
    return e


def test_stale_hr_revoked_by_newer_invalid_status_and_port_close():
    e = _engine()
    e.handle_frames([_batch(0, 1000, 0, True)])
    m = e.metrics()
    assert (m["hr_valid"], m["hr_bpm"], m["lead"]) == (True, 75, int(p.LeadState.CONNECTED))

    # Newer STATUS says lead off + HR invalid; no new batch yet.
    e.handle_frames([_status(1, 1031, hr_valid=False)])
    m = e.metrics()
    assert m["hr_valid"] is False
    assert m["hr_bpm"] == 0
    assert m["lead_internal"] == 2
    assert m["lead_raw"] == 1

    # Next invalid batch keeps it invalid.
    e.handle_frames([_batch(2, 1128, 20, False)])
    m = e.metrics()
    assert m["hr_valid"] is False
    assert m["hr_bpm"] == 0

    # Last batch valid, then port closed -> no live HR.
    e.handle_frames([_batch(3, 1300, 40, True)])
    assert e.metrics()["hr_valid"] is True
    e.handle_port_closed("stub")
    m = e.metrics()
    assert m["link_open"] is False
    assert m["hr_valid"] is False
    assert m["hr_bpm"] == 0


def test_reconnect_does_not_restore_old_cache():
    e = _engine()
    e.handle_frames([_batch(0, 1000, 0, True)])
    assert e.metrics()["hr_valid"] is True
    rows_before = e.session.row_count

    e.handle_port_closed("stub")
    e.handle_port_opened("stub")
    # Reconnected but no new batch yet: must not resume from the old cache.
    assert e.metrics()["hr_valid"] is False
    assert e.metrics()["hr_bpm"] == 0
    # The recorded history survives the disconnect.
    assert e.session.row_count == rows_before

    # A new batch re-establishes the rate.
    e.handle_frames([_batch(1, 2000, 60, True)])
    assert e.metrics()["hr_valid"] is True
    assert e.metrics()["hr_bpm"] == 75


def test_older_status_does_not_override_newer_batch():
    e = _engine()
    e.handle_frames([_batch(0, 5000, 0, True)])
    # A delayed STATUS with an OLDER timestamp must not revoke the newer valid HR.
    e.handle_frames([_status(1, 4000, hr_valid=False)])
    m = e.metrics()
    assert m["hr_valid"] is True
    assert m["hr_bpm"] == 75


def test_wrapped_timestamp_still_revokes():
    e = _engine()
    # Batch just before the 32-bit ms wrap; STATUS just after, so it is newer.
    e.handle_frames([_batch(0, 0xFFFFFF00, 0, True)])
    assert e.metrics()["hr_valid"] is True
    e.handle_frames([_status(1, 0x00000100, hr_valid=False)])
    assert e.metrics()["hr_valid"] is False


def test_stop_stream_revokes_hr():
    e = _engine()
    e.handle_frames([_batch(0, 1000, 0, True)])
    assert e.metrics()["hr_valid"] is True
    e.stop_stream()
    assert e.metrics()["hr_valid"] is False
    assert e.metrics()["hr_bpm"] == 0


def test_normal_continuous_stream_stays_valid():
    e = _engine()
    for i in range(10):
        e.handle_frames([_batch(i, 1000 + i * 20, i * 20, True)])
        assert e.metrics()["hr_valid"] is True
        assert e.metrics()["hr_bpm"] == 75


def test_first_batch_before_status_leaves_lead_detail_blank():
    e = _engine()
    e.handle_frames([_batch(0, 1000, 0, True)])
    e.handle_frames([_status(1, 1031, lead_internal=2, lead_raw=1, hr_valid=False)])
    e.handle_frames([_batch(2, 1128, 20, False)])

    rows = list(e.session.iter_rows())
    col = {name: i for i, name in enumerate(ROW_COLUMNS)}
    # First batch came before any STATUS: lead detail blank, wire lead_state set.
    assert rows[0][col["lead_state"]] == "CONNECTED"
    assert rows[0][col["lead_internal"]] == ""
    assert rows[0][col["lead_raw"]] == ""
    # After STATUS: the richer detail is recorded.
    assert rows[20][col["lead_internal"]] == "DISCONNECTED"
    assert rows[20][col["lead_raw"]] == 1


def test_probe_fault_batch_and_temp_status_route_never_certify_degrees():
    """A probe fault must never surface as degrees, even with a non-zero centi.

    The engine's temperature card is fed by the two routes that carry
    ``temp_state`` (ECG_BATCH flags and TEMP_STATUS); a STATUS arriving in
    between must not turn the fault back into a number either.
    """
    e = _engine()
    batch = _pkt(
        p.PacketType.ECG_BATCH, 0, 1000,
        p.EcgBatch.encode(
            first_sample_index=0,
            samples=[2048] * 20,
            temp_raw=100, temp_centi=4500,
            hr_bpm=0, hr_state=int(p.HrState.INVALID),
            flags=p.make_flags(lead=p.LeadState.DISCONNECTED,
                               temp=p.TempState.PROBE_FAULT, adc_running=True),
        ),
    )
    e.handle_frames([batch])
    m = e.metrics()
    assert m["temp_state"] == int(p.TempState.PROBE_FAULT)
    assert m["temp_certified"] is False

    # STATUS also reports the fault (flags + temp_valid), with a defensive
    # non-zero centi: it must agree, not restore a degree reading.
    status = _pkt(
        p.PacketType.STATUS, 1, 1000,
        p.StatusPacket.encode(
            adc_running=True, temp_valid=False, temp_centi=4500,
            hr_bpm=0, hr_state=int(p.HrState.INVALID),
            lead_internal=2, lead_raw=0,
            flags=p.make_flags(lead=p.LeadState.DISCONNECTED,
                               temp=p.TempState.PROBE_FAULT, adc_running=True),
        ),
    )
    e.handle_frames([status])
    m = e.metrics()
    assert m["temp_state"] == int(p.TempState.PROBE_FAULT)
    assert m["temp_certified"] is False

    # The 2 Hz TEMP_STATUS route agrees with the batch view.
    temp = _pkt(p.PacketType.TEMP_STATUS, 1, 1031,
                p.TempStatus.encode(100, 80, 4500, p.TempState.PROBE_FAULT))
    e.handle_frames([temp])
    m = e.metrics()
    assert m["temp_state"] == int(p.TempState.PROBE_FAULT)
    assert m["temp_certified"] is False
