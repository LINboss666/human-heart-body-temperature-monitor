"""Unit tests for the display-only ECG filters (no GUI, no SciPy)."""
from __future__ import annotations

import numpy as np
import pytest

from pc_monitor import dsp

FS = 1000.0


def _signal(*tones, dc=0.0, n=4000, fs=FS):
    t = np.arange(n) / fs
    y = np.full(n, dc, dtype=np.float64)
    for f, a in tones:
        y += a * np.sin(2.0 * np.pi * f * t)
    return y


def _amp_at(y, f, fs=FS):
    """Least-squares amplitude of a sinusoid at ``f`` on the middle 50 %."""
    n = len(y)
    t = np.arange(n) / fs
    sl = slice(n // 4, 3 * n // 4)
    design = np.column_stack(
        [np.sin(2.0 * np.pi * f * t[sl]), np.cos(2.0 * np.pi * f * t[sl]),
         np.ones(sl.stop - sl.start)]
    )
    coef, *_ = np.linalg.lstsq(design, y[sl], rcond=None)
    return float(np.hypot(coef[0], coef[1]))


def _dc(y):
    n = len(y)
    return float(np.mean(y[n // 4 : 3 * n // 4]))


def test_raw_is_identity_and_does_not_alias_input():
    x = _signal((10.0, 1.0), (50.0, 0.7), dc=100.0, n=500)
    out = dsp.apply_filter(x, dsp.FILTER_RAW, FS)
    assert np.array_equal(out, x)
    out[0] = 12345.0
    assert x[0] != 12345.0


def test_notch_50_removes_mains_and_keeps_10hz_and_dc():
    x = _signal((50.0, 1.0), (10.0, 0.5), dc=100.0)
    out = dsp.apply_filter(x, dsp.FILTER_NOTCH50, FS)
    assert _amp_at(out, 50.0) < 0.05
    assert 0.47 <= _amp_at(out, 10.0) <= 0.53
    assert abs(_dc(out) - 100.0) < 1.0


def test_notch_60_is_a_different_choice():
    x = _signal((60.0, 1.0), (50.0, 0.5))
    out = dsp.apply_filter(x, dsp.FILTER_NOTCH60, FS)
    assert _amp_at(out, 60.0) < 0.05
    assert _amp_at(out, 50.0) > 0.45
    assert dsp.filter_magnitude(np.array([50.0]), FS, dsp.FILTER_NOTCH60)[0] > 0.9


def test_highpass_removes_dc_and_keeps_10hz():
    x = _signal((10.0, 0.6), dc=120.0)
    out = dsp.apply_filter(x, dsp.FILTER_HP05, FS)
    assert abs(_dc(out)) < 0.5
    assert 0.56 <= _amp_at(out, 10.0) <= 0.64


def test_lowpass_40_attenuates_100hz_and_keeps_10hz():
    x = _signal((10.0, 0.5), (100.0, 0.5))
    out = dsp.apply_filter(x, dsp.FILTER_LP40, FS)
    assert 0.47 <= _amp_at(out, 10.0) <= 0.53
    assert _amp_at(out, 100.0) < 0.25 * 0.5


def test_ecg_chain_is_the_three_stages_and_removes_dc():
    x = _signal((10.0, 0.5), (50.0, 1.0), (100.0, 0.5), dc=110.0)
    out = dsp.apply_filter(x, dsp.FILTER_ECG, FS)
    assert abs(_dc(out)) < 0.5
    assert _amp_at(out, 50.0) < 0.05
    assert _amp_at(out, 100.0) < 0.15 * 0.5
    assert 0.45 <= _amp_at(out, 10.0) <= 0.55


def test_ecg_chain_uses_a_wide_notch_and_nulls_mains_harmonics():
    # Bench captures put the mains line at 49.95 Hz; a wide null plus harmonic
    # notches must reject it, the harmonics, and stay flat in the QRS band.
    x = _signal((49.95, 1.0), (100.0, 1.0), (150.0, 1.0), (10.0, 0.5))
    out = dsp.apply_filter(x, dsp.FILTER_ECG, FS)
    assert _amp_at(out, 49.95) < 0.15
    assert _amp_at(out, 100.0) < 0.1
    assert _amp_at(out, 150.0) < 0.1
    assert 0.45 <= _amp_at(out, 10.0) <= 0.55


def test_ecg_chain_has_the_stronger_drift_and_lowpass_corners():
    # 0.8 Hz HP / 25 Hz LP: 1 Hz is attenuated relative to 10 Hz, 40 Hz is cut.
    x = _signal((1.0, 1.0), (10.0, 1.0), (40.0, 1.0))
    out = dsp.apply_filter(x, dsp.FILTER_ECG, FS)
    assert _amp_at(out, 1.0) < 0.85
    assert 0.9 <= _amp_at(out, 10.0) <= 1.05
    assert _amp_at(out, 40.0) < 0.45   # 2nd-order LP 25 Hz: ~0.36 at 40 Hz


def test_filters_are_zero_phase_and_do_not_delay_a_pulse():
    n = 4000
    x = np.zeros(n)
    centre = n // 2
    x[centre] = 1.0
    for key in (dsp.FILTER_NOTCH50, dsp.FILTER_HP05, dsp.FILTER_LP40, dsp.FILTER_ECG):
        out = dsp.apply_filter(x, key, FS)
        peak = int(np.argmax(np.abs(out)))
        assert abs(peak - centre) <= 2, (key, peak, centre)


def test_nan_gap_holes_are_preserved():
    x = _signal((10.0, 1.0), (50.0, 1.0))
    x[100] = np.nan
    x[1000] = np.nan
    out = dsp.apply_filter(x, dsp.FILTER_ECG, FS)
    assert np.isnan(out[100]) and np.isnan(out[1000])
    assert np.count_nonzero(np.isnan(out)) == 2
    assert np.all(np.isfinite(np.delete(out, [100, 1000])))


def test_empty_short_and_all_nan_inputs_are_safe():
    assert dsp.apply_filter(np.array([]), dsp.FILTER_ECG, FS).size == 0
    short = np.array([1.0, 2.0, 3.0])
    assert np.array_equal(dsp.apply_filter(short, dsp.FILTER_HP05, FS), short)
    nans = np.full(50, np.nan)
    out = dsp.apply_filter(nans, dsp.FILTER_NOTCH50, FS)
    assert np.all(np.isnan(out))


def test_unknown_filter_is_rejected_not_silently_raw():
    with pytest.raises(ValueError):
        dsp.apply_filter(np.zeros(32), "not-a-filter", FS)
    with pytest.raises(ValueError):
        dsp.filter_magnitude(np.array([1.0]), FS, "not-a-filter")


def test_sample_rate_is_a_parameter_not_baked_in_at_1khz():
    # A 50 Hz tone sampled at 500 Hz must still be notched by the 50 Hz choice.
    x = _signal((50.0, 1.0), (10.0, 0.5), n=2000, fs=500.0)
    out = dsp.apply_filter(x, dsp.FILTER_NOTCH50, 500.0)
    assert _amp_at(out, 50.0, fs=500.0) < 0.05
    assert 0.45 <= _amp_at(out, 10.0, fs=500.0) <= 0.55
