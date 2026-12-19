#!/usr/bin/env python3
"""
Build and run the firmware's host-side C unit tests.

The pure algorithm modules (crc16, framing, calendar conversion, ECG filters and
the R-peak detector) do not touch HAL, so they can be compiled for the host and
actually executed. That is the only way to satisfy "the algorithm must work on
synthetic tests" without a board, so this script is part of the verification
story, not a convenience.

Compiler: the `ziglang` wheel in pc_monitor/.venv provides a full clang-based C
toolchain (`python -m ziglang cc`), which means no system compiler install is
needed on Windows.

    pc_monitor/.venv/Scripts/python.exe tools/run_host_tests.py
    pc_monitor/.venv/Scripts/python.exe tools/run_host_tests.py -v
"""
from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HOST_TESTS = ROOT / "tests" / "host"
BUILD_DIR = ROOT / "build" / "host-tests"

INCLUDES = [
    ROOT / "App",
    ROOT / "App" / "config",
    ROOT / "App" / "protocol",
    ROOT / "App" / "ecg",
    ROOT / "App" / "lead",
    ROOT / "App" / "temperature",
    ROOT / "App" / "rtc_service",
    ROOT / "tests" / "host",
    ROOT / "tests" / "host" / "rtc_stub",
    ROOT / "App" / "ui",
    ROOT / "App" / "buttons",
    ROOT / "App" / "diagnostics",
    ROOT / "App" / "display",
    ROOT / "ThirdParty" / "kk_ui" / "include",
    ROOT / "ThirdParty" / "kk_oled" / "include",
    ROOT / "ThirdParty" / "kk_oled" / "driver",
    ROOT / "ThirdParty" / "kk_oled" / "graphics",
    # kk_ui_internal.h: the host UI test reads the runtime, never modifies it.
    ROOT / "ThirdParty" / "kk_ui" / "src",
]

# Sources linked into every test, plus any test-specific extra sources.
COMMON_SOURCES = [
    ROOT / "App" / "protocol" / "crc16.c",
    ROOT / "App" / "protocol" / "protocol.c",
]

EXTRA_SOURCES = {
    "test_ecg_pipeline.c": [
        ROOT / "App" / "ecg" / "ecg_signal.c",
        ROOT / "App" / "ecg" / "ecg_hr.c",
    ],
    "test_rtc_calendar.c": [
        ROOT / "App" / "rtc_service" / "rtc_calendar.c",
    ],
    "test_rtc_service.c": [
        ROOT / "App" / "rtc_service" / "rtc_service.c",
        ROOT / "App" / "rtc_service" / "rtc_calendar.c",
        ROOT / "tests" / "host" / "rtc_stub" / "rtc_stub.c",
    ],
    # The real Core/Src/rtc.c MX_RTC_Init path plus the service, with the HAL
    # double able to inject RSF timeout / init failure / restore-write failure.
    "test_rtc_boot.c": [
        ROOT / "Core" / "Src" / "rtc.c",
        ROOT / "App" / "rtc_service" / "rtc_service.c",
        ROOT / "App" / "rtc_service" / "rtc_calendar.c",
        ROOT / "tests" / "host" / "rtc_stub" / "rtc_stub.c",
    ],
    "test_lead_state.c": [
        ROOT / "App" / "lead" / "lead_state.c",
    ],
    # The lead-poll integration: the REAL app.c / protocol_service.c are
    # #include'd by the test, so only their pure dependencies are linked, plus
    # the peripheral stubs and the RTC double. gc-sections drops the
    # hardware-bound paths (App_Init/App_Loop/consume_blocks) that reference the
    # un-stubbed HAL, leaving lead_poll / send_status / handle_frame reachable.
    "test_lead_app.c": [
        ROOT / "App" / "ecg" / "ecg_signal.c",
        ROOT / "App" / "ecg" / "ecg_hr.c",
        ROOT / "App" / "lead" / "lead_state.c",
        ROOT / "App" / "diagnostics" / "diagnostics.c",
        ROOT / "App" / "temperature" / "temperature.c",
        ROOT / "App" / "temperature" / "ysi400_pa1.c",
        ROOT / "App" / "rtc_service" / "rtc_service.c",
        ROOT / "App" / "rtc_service" / "rtc_calendar.c",
        ROOT / "tests" / "host" / "rtc_stub" / "rtc_stub.c",
        ROOT / "tests" / "host" / "app_harness.c",
    ],
    # Temperature probe-fault wire consistency: real app.c consume_blocks() fed
    # injected DMA blocks, real temperature module, real STATUS / TEMP_STATUS /
    # ECG_BATCH serializers. Same dependency set as test_lead_app.c.
    "test_temp_wire.c": [
        ROOT / "App" / "ecg" / "ecg_signal.c",
        ROOT / "App" / "ecg" / "ecg_hr.c",
        ROOT / "App" / "lead" / "lead_state.c",
        ROOT / "App" / "diagnostics" / "diagnostics.c",
        ROOT / "App" / "temperature" / "temperature.c",
        ROOT / "App" / "temperature" / "ysi400_pa1.c",
        ROOT / "App" / "rtc_service" / "rtc_service.c",
        ROOT / "App" / "rtc_service" / "rtc_calendar.c",
        ROOT / "tests" / "host" / "rtc_stub" / "rtc_stub.c",
        ROOT / "tests" / "host" / "app_harness.c",
    ],
    "test_temperature.c": [
        ROOT / "App" / "temperature" / "temperature.c",
        ROOT / "App" / "temperature" / "ysi400_pa1.c",
    ],
    "test_temperature_calibrated.c": [
        ROOT / "App" / "temperature" / "temperature.c",
        ROOT / "App" / "temperature" / "ysi400_pa1.c",
    ],
    "test_temperature_ntc.c": [
        ROOT / "App" / "temperature" / "temperature.c",
        ROOT / "App" / "temperature" / "ysi400_pa1.c",
    ],
    "test_temperature_ysi400_pa1.c": [
        ROOT / "App" / "temperature" / "temperature.c",
        ROOT / "App" / "temperature" / "ysi400_pa1.c",
    ],
    # The vendor decoder, unmodified, run against the generated font arrays.
    "test_font_format.c": [
        ROOT / "ThirdParty" / "kk_oled" / "graphics" / "kk_oled_font.c",
        ROOT / "App" / "ui" / "ui_fonts.c",
        ROOT / "tests" / "host" / "kk_oled_font_stubs.c",
    ],
    # The shipping interface, drawn for real and inspected on a shadow panel:
    # ui_app.c, KK_UI and the KK_OLED graphics core unchanged, only the I2C
    # driver and the peripheral-bound services replaced.
    "test_ui_frame.c": [
        ROOT / "App" / "ui" / "ui_app.c",
        ROOT / "App" / "ui" / "ui_fonts.c",
        ROOT / "App" / "diagnostics" / "diagnostics.c",
        ROOT / "App" / "rtc_service" / "rtc_calendar.c",
    ] + sorted((ROOT / "ThirdParty" / "kk_ui" / "src").glob("*.c"))
      + sorted((ROOT / "ThirdParty" / "kk_oled" / "graphics").glob("*.c"))
      + [ROOT / "tests" / "host" / "ui_panel_stubs.c"],
}

# Per-test -D flags. Applied to the whole compile, not just the test file,
# because test_temperature_calibrated.c is only meaningful if temperature.c
# itself is rebuilt against the calibration model.
EXTRA_DEFS = {
    # Always the preprocessor-visible numeric ids (TEMP_MODEL_ID_*): passing an
    # enum name through -D would evaluate to 0 inside #if and silently select
    # the placeholder threshold branch.
    "test_temperature.c": ["-DTEMP_SENSOR_MODEL=TEMP_MODEL_ID_UNCALIBRATED"],
    "test_temperature_calibrated.c": ["-DTEMP_SENSOR_MODEL=TEMP_MODEL_ID_LINEAR_MV"],
    "test_temperature_ntc.c": ["-DTEMP_SENSOR_MODEL=TEMP_MODEL_ID_NTC_YSI400"],
    "test_temperature_ysi400_pa1.c": ["-DTEMP_SENSOR_MODEL=TEMP_MODEL_ID_NTC_YSI400_PA1"],
    # Core/Src/rtc.c defines hrtc itself; stop the stub defining a second copy.
    "test_rtc_boot.c": ["-DRTC_STUB_NO_HRTC_DEF"],
}

CFLAGS = [
    "-std=c99", "-O1", "-g0",
    "-Wall", "-Wextra", "-Werror",
    "-Wno-unused-parameter",
]

# Per-test link needs: maths for the synthetic stimulus in the ECG test.
EXTRA_LIBS = {
    "test_ecg_pipeline.c": ["-lm"],
    "test_lead_app.c": ["-lm"],
}

# Per-test compile/link flags. test_lead_app.c pulls in App/app.c and
# App/protocol/protocol_service.c by #include, so function/data sections plus
# gc-sections are what let the hardware-bound paths (which reference the HAL
# stubs this test does not provide) be dropped rather than fail to link.
EXTRA_CFLAGS = {
    "test_lead_app.c": ["-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections"],
}


def zig_cc() -> list[str]:
    return [sys.executable, "-m", "ziglang", "cc"]


def compiler_command(name: str) -> list[str]:
    """The C compiler to drive. Zig is the default because it needs no system
    install; ``--cc gcc`` / ``--cc cc`` / ``--cc clang`` reproduce the same
    suite under a system toolchain, which is how the reviewer's machine runs it."""
    if name == "gcc":
        return ["gcc"]
    if name == "cc":
        return ["cc"]
    if name == "clang":
        return ["clang"]
    return zig_cc()


def build_one(test_src: Path, verbose: bool, compiler: str) -> tuple[Path | None, str]:
    exe = BUILD_DIR / (test_src.stem + ".exe")
    sources = [str(p) for p in COMMON_SOURCES]
    sources += [str(p) for p in EXTRA_SOURCES.get(test_src.name, [])]
    cmd = (compiler_command(compiler) + CFLAGS + EXTRA_CFLAGS.get(test_src.name, [])
           + EXTRA_DEFS.get(test_src.name, [])
           + [f"-I{p}" for p in INCLUDES] + sources
           + [str(test_src)] + EXTRA_LIBS.get(test_src.name, []) + ["-o", str(exe)])
    if verbose:
        print("  " + " ".join(cmd))
    proc = subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        return None, (proc.stdout + proc.stderr).strip()
    return exe, ""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("--cc", default="zig",
                    help="C compiler: zig (default), gcc, cc or clang")
    ap.add_argument("only", nargs="?", help="run a single test file name")
    args = ap.parse_args()

    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    tests = sorted(HOST_TESTS.glob("test_*.c"))
    if args.only:
        tests = [t for t in tests if t.name == args.only or t.stem == args.only]
    if not tests:
        print("no host tests found", file=sys.stderr)
        return 2

    failed: list[str] = []
    for test in tests:
        print(f"\n=== {test.name} ===")
        exe, err = build_one(test, args.verbose, args.cc)
        if exe is None:
            print("  COMPILE FAILED:\n" + "\n".join("    " + l for l in err.splitlines()))
            failed.append(f"{test.name} (compile)")
            continue
        proc = subprocess.run([str(exe)], capture_output=True, text=True,
                              encoding="utf-8", errors="replace")
        print(proc.stdout.rstrip())
        if proc.stderr.strip():
            print("  stderr:", proc.stderr.strip())
        if proc.returncode != 0:
            failed.append(f"{test.name} (exit {proc.returncode})")

    print("\n" + "=" * 60)
    if failed:
        print("HOST TESTS FAILED:")
        for f in failed:
            print("  -", f)
        return 1
    print(f"all {len(tests)} host test binaries passed ({args.cc})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
