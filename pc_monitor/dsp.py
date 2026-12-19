"""Display-side digital filters for the ECG pane.

These filters run on a copy of the windowed waveform only.  The 1 kHz samples
in the ring buffer, the recorder and every CSV/XLSX export stay the raw ADC
codes converted to pin millivolts -- the filter changes what the screen shows,
never what was measured.

No SciPy dependency: the response of standard biquads (RBJ notch, second-order
Butterworth high/low-pass) is evaluated on the FFT bins of the padded window and
applied with zero phase, so the trace is not shifted in time and a QRS stays
aligned with the x axis.  Reflection padding at both ends keeps the circular
FFT from wrapping a step across the window boundary.
"""

from __future__ import annotations

import numpy as np

__all__ = [
    "FILTER_RAW",
    "FILTER_NOTCH50",
    "FILTER_NOTCH60",
    "FILTER_HP05",
    "FILTER_LP40",
    "FILTER_ECG",
    "FILTER_CHOICES",
    "FILTER_LABELS",
    "filter_magnitude",
    "apply_filter",
]

FILTER_RAW = "raw"
FILTER_NOTCH50 = "notch50"
FILTER_NOTCH60 = "notch60"
FILTER_HP05 = "hp05"
FILTER_LP40 = "lp40"
FILTER_ECG = "ecg"

#: Ordered choices for the combo box: (key, English label used as i18n key).
FILTER_CHOICES: tuple[tuple[str, str], ...] = (
    (FILTER_RAW, "RAW (no filter)"),
    (FILTER_NOTCH50, "Notch 50 Hz"),
    (FILTER_NOTCH60, "Notch 60 Hz"),
    (FILTER_HP05, "High-pass 0.5 Hz"),
    (FILTER_LP40, "Low-pass 40 Hz"),
    (FILTER_ECG, "ECG chain (HP + notch + LP)"),
)
FILTER_LABELS: dict[str, str] = dict(FILTER_CHOICES)

#: Quality factor of the single-notch display choices: -3 dB width 3.3 Hz at
#: 50 Hz. The ECG chain below uses a wider notch because bench captures showed
#: the mains line sitting a fraction of a Hz off 50 Hz (49.95 Hz) and slipping
#: through the narrow one: Q = 6 gives an 8.3 Hz wide null, still clear of the
#: QRS band (5-25 Hz), and the chain also nulls the 100 Hz and 150 Hz harmonics.
_NOTCH_Q = 15.0
_ECG_NOTCH_Q = 6.0
_ECG_NOTCH_HARMONICS_HZ = (50.0, 100.0, 150.0)
#: Chain corners: 0.8 Hz high-pass (more respiration / electrode-motion drift
#: rejected than 0.5 Hz) and 25 Hz low-pass (electrode/muscle hash above the
#: QRS band removed; 10 Hz keeps >0.98 gain).
_HP_CUTOFF_HZ = 0.8
_LP_CUTOFF_HZ = 25.0
_SQRT1_2 = 0.7071067811865476


def _biquad_magnitude(freqs: np.ndarray, fs: float, b, a) -> np.ndarray:
    """|H(e^jw)| of ``b``/``a`` at the given frequencies."""
    w = 2.0 * np.pi * np.asarray(freqs, dtype=np.float64) / float(fs)
    z1 = np.exp(-1j * w)
    z2 = z1 * z1
    num = b[0] + b[1] * z1 + b[2] * z2
    den = a[0] + a[1] * z1 + a[2] * z2
    return np.abs(num / den)


def _notch_magnitude(freqs: np.ndarray, fs: float, f0: float, q: float) -> np.ndarray:
    w0 = 2.0 * np.pi * f0 / float(fs)
    alpha = np.sin(w0) / (2.0 * q)
    b = (1.0, -2.0 * np.cos(w0), 1.0)
    a = (1.0 + alpha, -2.0 * np.cos(w0), 1.0 - alpha)
    return _biquad_magnitude(freqs, fs, b, a)


def _highpass_magnitude(freqs: np.ndarray, fs: float, fc: float) -> np.ndarray:
    w0 = 2.0 * np.pi * fc / float(fs)
    cw = np.cos(w0)
    alpha = np.sin(w0) / (2.0 * _SQRT1_2)
    b = ((1.0 + cw) / 2.0, -(1.0 + cw), (1.0 + cw) / 2.0)
    a = (1.0 + alpha, -2.0 * cw, 1.0 - alpha)
    return _biquad_magnitude(freqs, fs, b, a)


def _lowpass_magnitude(freqs: np.ndarray, fs: float, fc: float) -> np.ndarray:
    w0 = 2.0 * np.pi * fc / float(fs)
    cw = np.cos(w0)
    alpha = np.sin(w0) / (2.0 * _SQRT1_2)
    b = ((1.0 - cw) / 2.0, 1.0 - cw, (1.0 - cw) / 2.0)
    a = (1.0 + alpha, -2.0 * cw, 1.0 - alpha)
    return _biquad_magnitude(freqs, fs, b, a)


def filter_magnitude(freqs: np.ndarray, fs: float, key: str) -> np.ndarray:
    """Zero-phase gain at ``freqs`` for filter ``key`` (0..1 passband)."""
    if key not in FILTER_LABELS:
        raise ValueError("unknown filter %r (expected one of %s)" % (key, sorted(FILTER_LABELS)))
    f = np.asarray(freqs, dtype=np.float64)
    if key == FILTER_RAW:
        return np.ones_like(f)
    if key == FILTER_NOTCH50:
        return _notch_magnitude(f, fs, 50.0, _NOTCH_Q)
    if key == FILTER_NOTCH60:
        return _notch_magnitude(f, fs, 60.0, _NOTCH_Q)
    if key == FILTER_HP05:
        return _highpass_magnitude(f, fs, _HP_CUTOFF_HZ)
    if key == FILTER_LP40:
        return _lowpass_magnitude(f, fs, _LP_CUTOFF_HZ)
    mag = (
        _highpass_magnitude(f, fs, _HP_CUTOFF_HZ)
        * _lowpass_magnitude(f, fs, _LP_CUTOFF_HZ)
    )
    for f0 in _ECG_NOTCH_HARMONICS_HZ:
        mag = mag * _notch_magnitude(f, fs, f0, _ECG_NOTCH_Q)
    return mag


def apply_filter(
    values: np.ndarray,
    key: str,
    fs: float = 1000.0,
) -> np.ndarray:
    """Return a filtered copy of ``values`` for display (zero phase).

    ``key`` is one of :data:`FILTER_CHOICES`.  Non-finite samples (gap holes)
    are linearly interpolated for the computation and restored as NaN in the
    output, so the plot still lifts its pen across a dropout.  The input array
    is never modified.
    """
    arr = np.asarray(values, dtype=np.float64)
    if key not in FILTER_LABELS:
        raise ValueError("unknown filter %r (expected one of %s)" % (key, sorted(FILTER_LABELS)))
    if arr.ndim != 1:
        raise ValueError("apply_filter expects a 1-D array, got shape %r" % (arr.shape,))
    out = arr.copy()
    if key == FILTER_RAW or arr.size < 8:
        return out

    finite = np.isfinite(arr)
    if not finite.any():
        return out
    if finite.all():
        work = arr
    else:
        positions = np.arange(arr.size, dtype=np.float64)
        work = arr.copy()
        work[~finite] = np.interp(positions[~finite], positions[finite], arr[finite])

    rate = float(fs) if fs and fs > 0 else 1000.0
    n = work.size
    pad = min(n - 1, max(8, int(round(rate))))   # up to 1 s of reflection padding
    if pad > 0:
        left = work[1:1 + pad][::-1]
        right = work[-1 - pad:-1][::-1]
        extended = np.concatenate((left, work, right))
    else:
        extended = work

    spectrum = np.fft.rfft(extended)
    freqs = np.fft.rfftfreq(extended.size, d=1.0 / rate)
    spectrum *= filter_magnitude(freqs, rate, key)
    filtered = np.fft.irfft(spectrum, n=extended.size)[pad:pad + n]

    if not finite.all():
        filtered[~finite] = np.nan
    return filtered
