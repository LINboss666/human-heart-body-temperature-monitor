"""Data-model tests for the lead-off and RTC detail the AD8232 V0.5 firmware
adds -- pure ``protocol.py``, no GUI, so it runs in any environment.

The wire ``lead_state_t`` enum has no "wiring not confirmed" / "reconnecting"
value, so the firmware ships a richer ``lead_internal`` (plus ``lead_raw`` and
``SFLAG_RTC_UNAVAILABLE``). These tests pin that the host decodes them and can
tell the five states apart, which is what the UI then renders.
"""

from pc_monitor import protocol as p


def test_lead_internal_enum_matches_firmware_order():
    assert [int(v) for v in p.LeadInternal] == [0, 1, 2, 3, 4]
    assert int(p.LeadInternal.UNVERIFIED) == 0
    assert int(p.LeadInternal.CONNECTED) == 1
    assert int(p.LeadInternal.DISCONNECTED) == 2
    assert int(p.LeadInternal.RECONNECT_WAIT) == 3
    assert int(p.LeadInternal.SIGNAL_POOR) == 4


def test_lead_internal_name_distinguishes_every_state():
    assert p.lead_internal_name(0) == "NOT VERIFIED"
    assert p.lead_internal_name(1) == "CONNECTED"
    assert p.lead_internal_name(2) == "DISCONNECTED"
    assert p.lead_internal_name(3) == "RECONNECTING"
    assert p.lead_internal_name(4) == "SIGNAL POOR"
    # Out of range falls back, never crashes.
    assert p.lead_internal_name(0xFF) == "NOT VERIFIED"


def test_status_carries_lead_detail_and_rtc_unavailable():
    st = p.StatusPacket.decode(p.StatusPacket.encode(
        adc_running=True, hr_bpm=72, lead_internal=3, lead_raw=0x02,
        flags=p.make_flags(rtc_valid=False, rtc_unavailable=True)))
    assert st.lead_internal == 3
    assert st.lead_raw == 0x02
    flags = st.flags_decoded
    assert flags.rtc_unavailable is True
    assert flags.rtc_valid is False


def test_rtc_unavailable_is_distinct_from_not_set():
    # Both are "not valid", but unavailable is a hardware fact carried separately.
    unavailable = p.make_flags(rtc_valid=False, rtc_unavailable=True)
    not_set = p.make_flags(rtc_valid=False, rtc_unavailable=False)
    assert p.split_flags(unavailable).rtc_unavailable is True
    assert p.split_flags(not_set).rtc_unavailable is False
    # The raw words differ only in bit 15, so they never collapse into one state.
    assert unavailable != not_set
    assert unavailable & p.SFLAG_RTC_UNAVAILABLE


def test_nack_rtc_unavailable_reason_exists():
    assert int(p.NackReason.RTC_UNAVAILABLE) == 6


def test_nack_rtc_not_set_reason_is_distinct():
    # GET_RTC on an unset clock is "not set" (7), NOT a fake 1970 date, and is
    # a different reason from "unavailable" (6).
    assert int(p.NackReason.RTC_NOT_SET) == 7
    assert p.NackReason.RTC_NOT_SET != p.NackReason.RTC_UNAVAILABLE
