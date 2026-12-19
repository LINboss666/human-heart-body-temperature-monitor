"""Realtime metric cards.

Each card is a title, a large value, and a qualifier line.  The qualifier is not
decoration: it is where the honest hedging goes, because this protocol carries
"we did not measure that" as a first-class answer.

Rules from the contract are enforced here rather than in the caller:

* ``LEAD_UNKNOWN`` renders as its own neutral state, never as ``DISCONNECTED``.
  With ``CAP_LEAD_HW_DETECT`` set but ``CAP_LEAD_INPUTS_VERIFIED`` clear, the
  richer ``lead_internal`` distinguishes "wiring not confirmed" from
  "reconnecting" from "signal poor", and ``lead_raw`` tells which of LO+ / LO-
  is off.
* Temperature renders ``--.-`` whenever the device did not certify degrees
  (``TEMP_UNCALIBRATED``), so an uncalibrated build can never flash a
  plausible-looking 36.6 on screen.
"""

from __future__ import annotations

from PySide6 import QtCore, QtGui, QtWidgets

from .. import i18n
from ..protocol import LeadInternal, LeadState, TempState

__all__ = ["MetricCard", "MetricStrip", "QUALITY_COLOURS", "TEMP_BLANK"]

#: What the temperature card shows when the device has not certified degrees.
TEMP_BLANK = "--.-"

QUALITY_COLOURS: dict[str, str] = {
    "idle": "#8ab4f8",
    "good": "#1a8f4c",
    "normal": "#1f2933",
    "warn": "#b26a00",
    "bad": "#b00020",
    # Neutral, deliberately *not* red: "we do not know" is not "it fell off".
    "unknown": "#5c6b7a",
}

_FONTS = {
    "idle": "font-size: 20px; font-weight: 600; color: %s;",
    "good": "font-size: 20px; font-weight: 600; color: %s;",
    "normal": "font-size: 20px; font-weight: 600; color: %s;",
    "warn": "font-size: 20px; font-weight: 700; color: %s;",
    "bad": "font-size: 20px; font-weight: 700; color: %s;",
    "unknown": "font-size: 17px; font-weight: 600; color: %s;",
}


class MetricCard(QtWidgets.QFrame):
    """One labelled number with a colour-coded confidence."""

    def __init__(
        self,
        title: str,
        *,
        unit: str = "",
        initial: str = "--",
        sub: str = "",
        tooltip: str = "",
        quality: str = "idle",
        parent: QtWidgets.QWidget | None = None,
    ) -> None:
        """``title``, ``sub`` and ``tooltip`` are display strings: pass them through
        :func:`pc_monitor.i18n.t` at the call site, which is where the literal lives.
        ``unit`` and ``initial`` are protocol notation and stay as given."""
        super().__init__(parent)
        self.setFrameShape(QtWidgets.QFrame.Shape.StyledPanel)
        self.setObjectName("MetricCard")
        self._quality = ""
        self._unit = unit
        self._value_text = initial

        box = QtWidgets.QVBoxLayout(self)
        box.setContentsMargins(8, 6, 8, 6)
        box.setSpacing(1)

        self.title_label = QtWidgets.QLabel(title)
        self.title_label.setObjectName("CardTitle")
        self.value_label = QtWidgets.QLabel(self._compose(initial))
        self.value_label.setObjectName("CardValue")
        # Small secondary readout beside the big number (e.g. the PA1 voltage
        # that produced the temperature). Hidden until set_side() gives text.
        self.side_label = QtWidgets.QLabel("")
        self.side_label.setObjectName("CardSide")
        self.side_label.setAlignment(
            QtCore.Qt.AlignmentFlag.AlignLeft | QtCore.Qt.AlignmentFlag.AlignBottom
        )
        self.side_label.setVisible(False)
        value_row = QtWidgets.QHBoxLayout()
        value_row.setContentsMargins(0, 0, 0, 0)
        value_row.setSpacing(6)
        value_row.addWidget(self.value_label)
        value_row.addWidget(self.side_label)
        value_row.addStretch(1)
        self.sub_label = QtWidgets.QLabel(sub or i18n.t("waiting for device"))
        self.sub_label.setObjectName("CardSub")
        self.sub_label.setWordWrap(True)
        self.sub_label.setTextInteractionFlags(QtCore.Qt.TextInteractionFlag.TextSelectableByMouse)

        box.addWidget(self.title_label)
        box.addLayout(value_row)
        box.addWidget(self.sub_label)
        if tooltip:
            self.setToolTip(tooltip)
            self.title_label.setToolTip(tooltip)
        self.set_quality(quality)

    # -- value -------------------------------------------------------------
    def _compose(self, value: str) -> str:
        return "%s %s" % (value, self._unit) if self._unit and value not in ("", "--") else value

    def set_value(self, value: str, *, quality: str | None = None) -> None:
        if value != self._value_text:
            self._value_text = value
            self.value_label.setText(self._compose(value))
        if quality is not None:
            self.set_quality(quality)

    def set_sub(self, text: str) -> None:
        if text != self.sub_label.text():
            self.sub_label.setText(text)

    def set_side(self, text: str) -> None:
        """Small annotation beside the value; empty text hides the label."""
        self.side_label.setVisible(bool(text))
        if text != self.side_label.text():
            self.side_label.setText(text)

    def set_quality(self, quality: str) -> None:
        if quality == self._quality:
            return
        self._quality = quality
        colour = QUALITY_COLOURS.get(quality, QUALITY_COLOURS["normal"])
        self.value_label.setStyleSheet(_FONTS.get(quality, _FONTS["normal"]) % colour)

    def set_unit(self, unit: str) -> None:
        self._unit = unit
        self.value_label.setText(self._compose(self._value_text))


class MetricStrip(QtWidgets.QWidget):
    """The seven cards the brief asks for, plus the setters that fill them.

    The setters take decoded protocol values, not strings, so the honesty rules
    live in exactly one place.
    """

    def __init__(self, parent: QtWidgets.QWidget | None = None) -> None:
        super().__init__(parent)
        grid = QtWidgets.QGridLayout(self)
        grid.setContentsMargins(0, 0, 0, 0)
        grid.setSpacing(6)

        self.hr = MetricCard(
            i18n.t("Heart rate"),
            unit="bpm",
            tooltip=i18n.t(
                "Only a rate the device certified is shown. hr_bpm, hr_state and "
                "SFLAG_HR_VALID must all agree, otherwise the value is treated as "
                "uncertified."
            ),
        )
        self.temperature = MetricCard(
            i18n.t("Temperature"),
            unit="\u00b0C",
            initial=TEMP_BLANK,
            tooltip=i18n.t(
                "Blank as --.- while the device reports TEMP_UNCALIBRATED. The firmware's "
                "temperature model is uncalibrated in this baseline, so no degrees claim exists."
            ),
        )
        self.lead = MetricCard(
            i18n.t("Lead state"),
            tooltip=i18n.t(
                "UNKNOWN means no lead-off verdict is available. With CAP_LEAD_HW_DETECT set "
                "but CAP_LEAD_INPUTS_VERIFIED clear the wiring is not confirmed, so the device "
                "reports UNKNOWN and keeps HR invalid until the fly-wiring is verified."
            ),
        )
        self.probe = MetricCard(
            i18n.t("Probe state"),
            tooltip=i18n.t(
                "Derived from temp_state. Without CAP_PROBE_HW_DETECT the device can only "
                "infer a fault from the ADC range, which is a heuristic, not a probe test."
            ),
        )
        self.recording = MetricCard(
            i18n.t("Recording"),
            tooltip=i18n.t("Elapsed time of the local recording, from the first stored sample."),
        )
        self.loss = MetricCard(
            i18n.t("Packet loss"),
            tooltip=i18n.t(
                "Authoritative measure: first_sample_index discontinuity in ECG_BATCH, which "
                "also catches the device dropping its own DMA blocks. Sequence gaps are "
                "reported alongside as the link-level view."
            ),
        )
        self.crc = MetricCard(
            i18n.t("CRC errors"),
            tooltip=i18n.t("Frames rejected by CRC-16/CCITT-FALSE and resynchronised past."),
        )

        cards = (self.hr, self.temperature, self.lead, self.probe, self.recording, self.loss, self.crc)
        columns = 7
        for index, card in enumerate(cards):
            grid.addWidget(card, index // columns, index % columns)

    # -- fillers -----------------------------------------------------------
    def set_heart_rate(self, bpm: int, state: int, *, hr_valid: bool, flags_present: bool = True) -> None:
        from ..protocol import HrState, hr_state_name

        name = hr_state_name(state)
        if not hr_valid or bpm <= 0:
            self.hr.set_value("--", quality="idle")
            self.hr.set_sub(
                i18n.t("%s: no certified rate from the device") % name if flags_present else name
            )
            return
        quality = {
            HrState.NORMAL: "good",
            HrState.LOW: "warn",
            HrState.HIGH: "warn",
            HrState.ACQUIRING: "idle",
            HrState.INVALID: "bad",
        }.get(_as_hr(state), "normal")
        self.hr.set_value("%d" % bpm, quality=quality)
        self.hr.set_sub(i18n.t("%s (certified)") % name if hr_valid else name)

    def set_temperature(
        self,
        centi: int,
        state: int,
        *,
        certified: bool,
        probe_hw_detect: bool = False,
        route: str = "",
        temp_mv: int = 0,
    ) -> None:
        """``certified`` is the caller's verdict; blank beats a plausible number.

        ``route`` names which packet the value came from, because ``TEMP_STATUS``
        and the ``ECG_BATCH`` tail both carry a temperature view at different
        cadences and the last writer wins.

        ``temp_mv`` is the PA1 voltage in millivolts from TEMP_STATUS; when
        non-zero, a small readout beside the value shows the voltage, e.g.
        "2.147 V".
        """
        label = TempState(state).text if _in_range(TempState, state) else "STATE_%d" % state
        suffix = i18n.t(" | via %s") % route if route else ""
        if not certified:
            self.temperature.set_value(TEMP_BLANK, quality="unknown")
            self.temperature.set_sub(
                i18n.t("%s -- degrees are not claimed%s") % (label, suffix)
            )
        else:
            celsius = centi / 100.0
            quality = {
                TempState.OK: "good",
                TempState.LOW: "warn",
                TempState.HIGH: "warn",
                TempState.PROBE_FAULT: "bad",
                TempState.UNCALIBRATED: "unknown",
            }.get(_as_temp(state), "normal")
            self.temperature.set_value("%.1f" % celsius, quality=quality)
            self.temperature.set_sub("%s%s" % (label, suffix))
        self.temperature.set_side("%.3f V" % (temp_mv / 1000.0) if temp_mv > 0 else "")
        self.set_probe(state, probe_hw_detect=probe_hw_detect, certified=certified)

    def set_probe(self, state: int, *, probe_hw_detect: bool, certified: bool) -> None:
        if state == int(TempState.PROBE_FAULT):
            self.probe.set_value("FAULT", quality="bad")
            self.probe.set_sub(
                i18n.t("probe fault reported")
                + (
                    ""
                    if probe_hw_detect
                    else i18n.t(" -- inferred from the ADC range, no probe hardware")
                )
            )
            return
        if not certified:
            self.probe.set_value("UNCAL", quality="unknown")
            self.probe.set_sub(
                i18n.t("temperature uncalibrated")
                + ("" if probe_hw_detect else i18n.t("; no probe-detect hardware"))
            )
            return
        self.probe.set_value("OK", quality="good")
        self.probe.set_sub(
            i18n.t("in range")
            + (
                ""
                if probe_hw_detect
                else i18n.t(" -- heuristic only (CAP_PROBE_HW_DETECT clear)")
            )
        )

    def set_lead(
        self,
        state: int,
        *,
        lead_internal: int = 0,
        lead_raw: int = 0,
        lead_hw_detect: bool = False,
        lead_inputs_verified: bool = False,
        hello_present: bool = True,
    ) -> None:
        """Render the lead card from the wire enum plus the richer STATUS detail.

        ``lead_internal`` travels in every V3 STATUS frame, so it is honoured even
        before HELLO arrives; only the "wiring verified" claim depends on the
        HELLO capability word, which the host must not assume when it has not
        seen one.
        """
        internal = _in_range(LeadInternal, lead_internal)
        detail = LeadInternal(lead_internal) if internal else None

        if detail is LeadInternal.UNVERIFIED:
            self.lead.set_value("UNKNOWN", quality="unknown")
            if not hello_present:
                self.lead.set_sub(i18n.t("capabilities unknown (no HELLO)"))
            elif lead_hw_detect:
                self.lead.set_sub(i18n.t("wiring not confirmed"))
            else:
                self.lead.set_sub(i18n.t("no lead-off hardware configured"))
            return
        if detail is LeadInternal.RECONNECT_WAIT:
            self.lead.set_value("RECONNECTING", quality="warn")
            self.lead.set_sub(i18n.t("both leads low, waiting to stabilise"))
            return
        if detail is LeadInternal.DISCONNECTED:
            self.lead.set_value("DISCONNECTED", quality="bad")
            if lead_raw & 0x03 == 0x03:
                self.lead.set_sub(i18n.t("LO+ and LO- both off"))
            elif lead_raw & 0x01:
                self.lead.set_sub(i18n.t("LO+ off"))
            elif lead_raw & 0x02:
                self.lead.set_sub(i18n.t("LO- off"))
            else:
                self.lead.set_sub(i18n.t("lead-off reported"))
            return
        if detail is LeadInternal.SIGNAL_POOR:
            self.lead.set_value("SIGNAL POOR", quality="warn")
            self.lead.set_sub(i18n.t("software judgement, NOT an electrode verdict"))
            return
        if detail is LeadInternal.CONNECTED:
            self.lead.set_value("CONNECTED", quality="good")
            if not hello_present:
                self.lead.set_sub(i18n.t("electrodes connected (capabilities unknown)"))
            elif lead_inputs_verified:
                self.lead.set_sub(i18n.t("wiring verified and leads stable"))
            else:
                self.lead.set_sub(i18n.t("electrodes reported connected"))
            return

        # Fall back to the four-value wire enum when lead_internal is absent.
        known = _in_range(LeadState, state)
        lead = LeadState(state) if known else LeadState.UNKNOWN
        if not known:
            self.lead.set_value("REPORTED %d" % state, quality="unknown")
            self.lead.set_sub(i18n.t("outside lead_state_t"))
            return
        quality = {
            LeadState.UNKNOWN: "unknown",
            LeadState.CONNECTED: "good",
            LeadState.DISCONNECTED: "bad",
            LeadState.SIGNAL_POOR: "warn",
        }[lead]
        self.lead.set_value(lead.text, quality=quality)
        if lead is LeadState.UNKNOWN:
            self.lead.set_sub(
                i18n.t("no lead-off hardware configured")
                if not lead_hw_detect
                else i18n.t("hardware present, reports UNKNOWN")
            )
        elif lead is LeadState.SIGNAL_POOR:
            self.lead.set_sub(i18n.t("software judgement, NOT an electrode verdict"))
        elif lead is LeadState.DISCONNECTED:
            self.lead.set_sub(
                i18n.t("reported by lead-off hardware")
                if lead_hw_detect
                else i18n.t("unexpected without hardware")
            )
        else:
            self.lead.set_sub(i18n.t("electrodes reported connected"))

    def set_recording(self, *, active: bool, seconds: float, rows: int) -> None:
        stamp = _mmss(seconds)
        if active:
            self.recording.set_value(stamp, quality="bad" if rows else "warn")
            self.recording.set_sub(i18n.t("recording, %s rows") % f"{rows:,}")
        elif rows:
            self.recording.set_value(stamp, quality="idle")
            self.recording.set_sub(i18n.t("stopped, %s rows held") % f"{rows:,}")
        else:
            self.recording.set_value("00:00", quality="idle")
            self.recording.set_sub(i18n.t("not recording"))

    def set_loss(self, samples_missing: int, index_gaps: int, sequence_missing: int) -> None:
        total = samples_missing + sequence_missing
        self.loss.set_value(f"{samples_missing:,}", quality="good" if not total else "warn")
        self.loss.set_sub(
            i18n.t("%d index gap(s); %d packet(s) missing by sequence")
            % (index_gaps, sequence_missing)
        )

    def set_crc_errors(self, count: int, discarded: int = 0) -> None:
        self.crc.set_value(f"{count:,}", quality="good" if not count else "bad")
        self.crc.set_sub(i18n.t("%d byte(s) discarded while resyncing") % discarded)


# ---------------------------------------------------------------- small helpers
def _in_range(enum_cls, value: int) -> bool:
    try:
        enum_cls(value)
    except ValueError:
        return False
    return True


def _as_hr(state: int):
    from ..protocol import HrState

    return _enum_or(HrState, state, HrState.INVALID)


def _as_temp(state: int):
    return _enum_or(TempState, state, TempState.UNCALIBRATED)


def _enum_or(enum_cls, value: int, fallback):
    try:
        return enum_cls(value)
    except ValueError:
        return fallback


def _mmss(seconds: float) -> str:
    seconds = max(0.0, float(seconds))
    minutes, rest = divmod(int(seconds), 60)
    hours, minutes = divmod(minutes, 60)
    return "%02d:%02d:%02d" % (hours, minutes, rest) if hours else "%02d:%02d" % (minutes, rest)
