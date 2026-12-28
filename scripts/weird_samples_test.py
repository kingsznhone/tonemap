#!/usr/bin/env python3
"""
Tonemap Weird-Format & Extreme-Signal Regression Suite (CI-ready, pure Python stdlib).

Exercises Git-tracked synthetic fixtures in tests/fixtures/weird_audio/ end-to-end through
the native `tonemap` CLI (`info`, `analyze`, `render`) covering:
  - Container & codec quirks: VBR MP3, AAC M4A, Opus, mono Vorbis, 24-bit/96 kHz FLAC, dual-audio offset MKV
  - Extreme PCM & DSP signals: f32 Over-0 dBFS + NaN/Inf poison, f64 64-bit quiet, 5.1 6ch,
    8 kHz DC+impulse, 50 ms ultra-short tiny tiles, and 57.6 s odd-batch Wavelet LOD 1 tail
  - Silent-tail right-edge leak guard (catches VkFFT odd-batch R2C residual bleed)
  - GPU vs CPU pixel-by-pixel PNG differential audit when a hardware Vulkan GPU is active

Zero external Python packages required (uses pure stdlib zlib/struct PNG decoding).

Usage:
    python scripts/weird_samples_test.py
    python scripts/weird_samples_test.py --cli build/release/core/tonemap --cpu-only
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
FIXTURES_DIR = REPO_ROOT / "tests" / "fixtures" / "weird_audio"


def read_png_rgb24(path: Path) -> tuple[int, int, bytes]:
    """Minimal pure-stdlib 8-bit RGB24 PNG decoder (supports all 5 PNG scanline filters)."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a PNG file: {path}")
    pos = 8
    width = height = 0
    idat_chunks: list[bytes] = []
    while pos + 8 <= len(data):
        length, ctype = struct.unpack(">I4s", data[pos : pos + 8])
        chunk_data = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, comp, flt, interlace = struct.unpack(">IIBBBBB", chunk_data)
            if bit_depth != 8 or color_type != 2 or comp != 0 or flt != 0 or interlace != 0:
                raise ValueError(
                    f"Unsupported PNG format in {path}: depth={bit_depth}, color={color_type}, interlace={interlace}"
                )
        elif ctype == b"IDAT":
            idat_chunks.append(chunk_data)
        elif ctype == b"IEND":
            break

    raw = zlib.decompress(b"".join(idat_chunks))
    stride = width * 3
    out = bytearray(height * stride)
    in_pos = 0
    for y in range(height):
        flt_type = raw[in_pos]
        in_pos += 1
        row_out = y * stride
        prev_out = (y - 1) * stride
        if flt_type == 0:
            out[row_out : row_out + stride] = raw[in_pos : in_pos + stride]
        elif flt_type == 1:  # Sub
            for x in range(stride):
                a = out[row_out + x - 3] if x >= 3 else 0
                out[row_out + x] = (raw[in_pos + x] + a) & 0xFF
        elif flt_type == 2:  # Up
            for x in range(stride):
                b = out[prev_out + x] if y > 0 else 0
                out[row_out + x] = (raw[in_pos + x] + b) & 0xFF
        elif flt_type == 3:  # Average
            for x in range(stride):
                a = out[row_out + x - 3] if x >= 3 else 0
                b = out[prev_out + x] if y > 0 else 0
                out[row_out + x] = (raw[in_pos + x] + ((a + b) >> 1)) & 0xFF
        elif flt_type == 4:  # Paeth
            for x in range(stride):
                a = out[row_out + x - 3] if x >= 3 else 0
                b = out[prev_out + x] if y > 0 else 0
                c = out[prev_out + x - 3] if (y > 0 and x >= 3) else 0
                p = a + b - c
                pa = abs(p - a)
                pb = abs(p - b)
                pc = abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                out[row_out + x] = (raw[in_pos + x] + pr) & 0xFF
        else:
            raise ValueError(f"Unsupported PNG filter {flt_type} in {path}")
        in_pos += stride

    return width, height, bytes(out)


def max_r_in_right_columns(width: int, height: int, rgb: bytes, num_cols: int = 4) -> list[int]:
    """Returns max R channel value in each of the rightmost `num_cols` columns."""
    stride = width * 3
    res: list[int] = []
    for x in range(max(0, width - num_cols), width):
        mx = 0
        off = x * 3
        for y in range(height):
            r = rgb[y * stride + off]
            if r > mx:
                mx = r
        res.append(mx)
    return res


def diff_rgb_images(w: int, h: int, a: bytes, b: bytes) -> tuple[float, int]:
    """Returns (mean_abs_channel_diff, max_abs_channel_diff) across two identical-size RGB24 buffers."""
    if len(a) != len(b):
        raise ValueError(f"Image byte length mismatch: {len(a)} vs {len(b)}")
    total = 0
    mx = 0
    for ba, bb in zip(a, b):
        d = abs(ba - bb)
        total += d
        if d > mx:
            mx = d
    return total / max(1, len(a)), mx


def find_cli(explicit: str | None) -> Path:
    if explicit:
        p = Path(explicit)
        if not p.is_file():
            raise FileNotFoundError(f"Specified CLI not found: {p}")
        return p
    for rel in [
        "build/release/core/tonemap.exe",
        "build/release/core/tonemap",
        "build/core/tonemap.exe",
        "build/core/tonemap",
    ]:
        cand = REPO_ROOT / rel
        if cand.is_file():
            return cand
    raise FileNotFoundError("Could not locate built `tonemap` CLI binary; pass --cli <path>")


def run_cli_json(cli: Path, args: list[str]) -> dict[str, Any]:
    cmd = [str(cli)] + args
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"CLI failed ({' '.join(cmd)}):\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}")
    return json.loads(res.stdout)


def check_finite_tree(obj: Any, path: str = "root") -> None:
    if isinstance(obj, float):
        if not math.isfinite(obj):
            raise AssertionError(f"Non-finite float at {path}: {obj}")
    elif isinstance(obj, dict):
        for k, v in obj.items():
            check_finite_tree(v, f"{path}.{k}")
    elif isinstance(obj, list):
        for i, v in enumerate(obj):
            check_finite_tree(v, f"{path}[{i}]")


class SuiteRunner:
    def __init__(self, cli: Path, use_gpu_diff: bool) -> None:
        self.cli = cli
        self.use_gpu_diff = use_gpu_diff
        self.passed = 0
        self.failed = 0
        self.failures: list[str] = []

    def check(self, name: str, fn) -> None:
        try:
            fn()
            self.passed += 1
            print(f"  [PASS] {name}")
        except Exception as exc:
            self.failed += 1
            msg = f"{name}: {exc}"
            self.failures.append(msg)
            print(f"  [FAIL] {msg}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Run Tonemap weird-format & extreme-signal regression suite")
    parser.add_argument("--cli", default=None, help="Path to tonemap CLI executable")
    parser.add_argument("--cpu-only", action="store_true", help="Skip GPU vs CPU differential render checks")
    args = parser.parse_args()

    cli = find_cli(args.cli)
    ver = run_cli_json(cli, ["version", "--json"])
    backend = ver.get("backend", {})
    backend_kind = backend.get("kind", "cpu")
    backend_name = backend.get("device", "unknown")
    has_gpu = (not args.cpu_only) and backend_kind != "cpu"

    print(f"Tonemap Weird-Samples Regression Suite")
    print(f"  CLI:     {cli}")
    print(f"  Version: {ver.get('version', '?')} | Backend: {backend_name} ({backend_kind})")
    print(f"  GPU/CPU differential checks: {'ENABLED' if has_gpu else 'SKIPPED (CPU-only)'}")
    print()

    if not FIXTURES_DIR.is_dir():
        print(f"ERROR: fixtures directory missing: {FIXTURES_DIR}", file=sys.stderr)
        return 2

    suite = SuiteRunner(cli, has_gpu)

    # ------------------------------------------------------------------
    # 1. Info & Analyze contracts per weird fixture
    # ------------------------------------------------------------------
    print("[1/3] Metadata (`info`) & Acoustic Hardening (`analyze`)")

    expected_info: list[dict[str, Any]] = [
        {"file": "01_mp3_vbr_odd_tail.mp3", "sr": 44100, "ch": 2, "codec": "mp3", "float": False},
        {"file": "02_aac_m4a_silence_tail.m4a", "sr": 48000, "ch": 2, "codec": "aac", "float": False},
        {"file": "03_opus_48k_ogg_sweep.opus", "sr": 48000, "ch": 2, "codec": "opus", "float": False},
        {"file": "04_vorbis_mono_q3.ogg", "sr": 44100, "ch": 1, "codec": "vorbis", "float": False},
        {"file": "05_flac_24bit_96k_ultrasonic.flac", "sr": 96000, "ch": 2, "codec": "flac", "float": False, "bits": 24},
        {"file": "06_wav_f32_over0db_nan_inf.wav", "sr": 48000, "ch": 1, "codec": "pcm_f32le", "float": True, "bits": 32},
        {"file": "07_wav_f64_64bit_quiet.wav", "sr": 48000, "ch": 1, "codec": "pcm_f64le", "float": True, "bits": 64},
        {"file": "08_wav_51_surround_6ch.wav", "sr": 16000, "ch": 6, "codec": "pcm_s16le", "float": False, "bits": 16},
        {"file": "09_wav_8khz_dc_impulse.wav", "sr": 8000, "ch": 1, "codec": "pcm_s16le", "float": False, "bits": 16},
        {"file": "10_mkv_dual_audio_offset.mkv", "sr": 48000, "ch": 2, "codec": "aac", "float": False, "streams": 2},
        {"file": "11_wav_ultrashort_50ms.wav", "sr": 48000, "ch": 1, "codec": "pcm_s16le", "float": False, "bits": 16},
        {"file": "12_flac_odd_lod1_57s6.flac", "sr": 44100, "ch": 1, "codec": "flac", "float": False, "bits": 16},
    ]

    for spec in expected_info:
        fpath = FIXTURES_DIR / spec["file"]

        def _test_info_and_analyze(sp: dict[str, Any] = spec, fp: Path = fpath) -> None:
            assert fp.is_file(), f"Missing fixture {fp}"
            info_out = run_cli_json(cli, ["info", "--json", str(fp)])
            res = info_out["results"][0]
            assert res["ok"], f"info failed: {res}"
            meta = res["meta"]
            assert meta["sampleRate"] == sp["sr"], f"sr {meta['sampleRate']} != {sp['sr']}"
            assert meta["channels"] == sp["ch"], f"ch {meta['channels']} != {sp['ch']}"
            assert meta["codec"] == sp["codec"], f"codec {meta['codec']} != {sp['codec']}"
            assert bool(meta.get("isFloatPcm", False)) == sp["float"], f"isFloatPcm mismatch: {meta}"
            if "bits" in sp:
                assert meta["bitDepth"] == sp["bits"], f"bitDepth {meta['bitDepth']} != {sp['bits']}"
            if "streams" in sp:
                assert len(meta["streams"]) == sp["streams"], f"streams {len(meta['streams'])} != {sp['streams']}"
            assert meta["durationSec"] > 0.04 and math.isfinite(meta["durationSec"])

            ana_out = run_cli_json(cli, ["analyze", "--json", str(fp)])
            ares = ana_out["results"][0]
            assert ares["ok"], f"analyze failed: {ares}"
            check_finite_tree(ares)

            loud = ares["loudness"]
            auth = ares["authenticity"]
            if sp["file"] == "06_wav_f32_over0db_nan_inf.wav":
                assert loud["nonfiniteSamples"] == 4, f"expected 4 repaired NaN/Inf, got {loud['nonfiniteSamples']}"
                assert loud["truePeakDbtp"] > 2.5, f"expected Over-0dBFS truePeak > 2.5, got {loud['truePeakDbtp']}"
                assert loud["clippedSamples"] > 0, "expected clippedSamples > 0 for +3.5 dBFS float"
            elif sp["file"] == "07_wav_f64_64bit_quiet.wav":
                assert -41.5 <= loud["truePeakDbtp"] <= -38.5, f"unexpected f64 quiet peak {loud['truePeakDbtp']}"
                assert loud["nonfiniteSamples"] == 0
            elif sp["file"] == "05_flac_24bit_96k_ultrasonic.flac":
                bw = auth["bandwidthHz"]
                assert bw > 28000.0, f"expected ultrasonic bandwidth > 28 kHz, got {bw}"
            elif sp["file"] == "08_wav_51_surround_6ch.wav":
                assert len(loud["channels"]) == 6, f"expected 6 channel metrics, got {len(loud['channels'])}"
            elif sp["file"] == "11_wav_ultrashort_50ms.wav":
                assert -10.0 <= loud["truePeakDbtp"] <= -4.0, f"unexpected 50ms peak {loud['truePeakDbtp']}"

        suite.check(f"info+analyze {spec['file']}", _test_info_and_analyze)

    # ------------------------------------------------------------------
    # 2. Silent-tail right-edge leak audit (including exact 57.6s LOD 1 odd-batch case)
    # ------------------------------------------------------------------
    print("\n[2/3] Silent-Tail & Odd-Batch Right-Edge Leak Guard")

    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)

        # Exact regression for the VkFFT odd-batch R2C bug: 57.6s @ 44.1 kHz at width=2400 (LOD 1)
        odd_lod1_file = FIXTURES_DIR / "12_flac_odd_lod1_57s6.flac"
        for mode in ["wavelet", "reassigned", "multires", "stft"]:
            for extra_label, extra in [("2d", []), ("smooth", ["--no-reassigned-2d"])]:

                def _test_odd_lod1(md: str = mode, ex: list[str] = extra, lbl: str = extra_label) -> None:
                    gpu_png = tmp / f"odd_{md}_{lbl}_gpu.png"
                    cmd = [
                        "render", str(odd_lod1_file), "-o", str(gpu_png),
                        "--mode", md, "--width", "2400", "--height", "400", "--floor", "-85", "--json",
                    ] + ex
                    if not has_gpu:
                        cmd.append("--cpu")
                    info = run_cli_json(cli, cmd)
                    assert info["ok"], f"render failed: {info}"
                    w, h, rgb = read_png_rgb24(gpu_png)
                    assert (w, h) == (2400, 400)
                    tail = max_r_in_right_columns(w, h, rgb, 6)
                    assert max(tail) <= 4, f"right-edge leak detected in {md}/{lbl} (lod={info['lod']}): tail maxR={tail}"

                    if has_gpu:
                        cpu_png = tmp / f"odd_{md}_{lbl}_cpu.png"
                        run_cli_json(cli, [
                            "render", str(odd_lod1_file), "-o", str(cpu_png),
                            "--mode", md, "--width", "2400", "--height", "400", "--floor", "-85", "--json", "--cpu",
                        ] + ex)
                        _, _, cpu_rgb = read_png_rgb24(cpu_png)
                        mae, max_d = diff_rgb_images(w, h, rgb, cpu_rgb)
                        assert mae < 1.5, f"GPU vs CPU PNG MAE too large ({mae:.3f}, max={max_d})"

                suite.check(f"odd-LOD1 silent tail {mode}/{extra_label}", _test_odd_lod1)

        # Silent-tail check across compressed/weird containers (MP3 VBR, AAC M4A, Opus, Vorbis, 96k FLAC, 8k WAV)
        tail_fixtures = [
            "01_mp3_vbr_odd_tail.mp3",
            "02_aac_m4a_silence_tail.m4a",
            "03_opus_48k_ogg_sweep.opus",
            "04_vorbis_mono_q3.ogg",
            "05_flac_24bit_96k_ultrasonic.flac",
            "09_wav_8khz_dc_impulse.wav",
            "10_mkv_dual_audio_offset.mkv",
        ]
        for fname in tail_fixtures:
            fpath = FIXTURES_DIR / fname

            def _test_container_tail(fp: Path = fpath, fn: str = fname) -> None:
                for md in ["reassigned", "stft"]:
                    out_png = tmp / f"tail_{fn}_{md}.png"
                    cmd = [
                        "render", str(fp), "-o", str(out_png),
                        "--mode", md, "--width", "640", "--height", "256", "--floor", "-85", "--json",
                    ]
                    if not has_gpu:
                        cmd.append("--cpu")
                    info = run_cli_json(cli, cmd)
                    assert info["ok"]
                    w, h, rgb = read_png_rgb24(out_png)
                    tail = max_r_in_right_columns(w, h, rgb, 4)
                    assert max(tail) <= 10, f"silent-tail bleed in {fn} ({md}): tail maxR={tail}"

            suite.check(f"container silent tail {fname}", _test_container_tail)

        # ------------------------------------------------------------------
        # 3. Edge-case render matrix + GPU vs CPU pixel differential
        # ------------------------------------------------------------------
        print("\n[3/3] Extreme-Signal Render Matrix & GPU/CPU Differential")

        edge_renders: list[tuple[str, str, list[str]]] = [
            ("f32_nan_inf_wavelet", "06_wav_f32_over0db_nan_inf.wav", ["--mode", "wavelet", "--width", "320", "--height", "200"]),
            ("f32_nan_inf_stft_adaptive", "06_wav_f32_over0db_nan_inf.wav", ["--mode", "stft", "--adaptive", "--width", "320", "--height", "200"]),
            ("f64_quiet_reassigned", "07_wav_f64_64bit_quiet.wav", ["--mode", "reassigned", "--width", "320", "--height", "200"]),
            ("surround_51_multires", "08_wav_51_surround_6ch.wav", ["--mode", "multires", "--width", "320", "--height", "200"]),
            ("low_sr_8khz_log_wavelet", "09_wav_8khz_dc_impulse.wav", ["--mode", "wavelet", "--scale", "log", "--width", "320", "--height", "200"]),
            ("mono_vorbis_stereo_pan", "04_vorbis_mono_q3.ogg", ["--mode", "stft", "--channel", "stereo_pan", "--width", "320", "--height", "200"]),
            ("opus_stereo_pan_reassigned", "03_opus_48k_ogg_sweep.opus", ["--mode", "reassigned", "--channel", "stereo_pan", "--width", "400", "--height", "200"]),
            ("ultrashort_50ms_wavelet", "11_wav_ultrashort_50ms.wav", ["--mode", "wavelet", "--width", "256", "--height", "128"]),
            ("ultrashort_50ms_stft", "11_wav_ultrashort_50ms.wav", ["--mode", "stft", "--width", "256", "--height", "128"]),
            ("ultrashort_50ms_multires", "11_wav_ultrashort_50ms.wav", ["--mode", "multires", "--width", "256", "--height", "128"]),
            ("mkv_dual_offset_reassigned", "10_mkv_dual_audio_offset.mkv", ["--mode", "reassigned", "--width", "400", "--height", "200"]),
            ("hires_96k_linear_zp4", "05_flac_24bit_96k_ultrasonic.flac", ["--mode", "stft", "--zero-pad", "4", "--scale", "linear", "--width", "400", "--height", "200"]),
        ]

        for label, fname, extra_args in edge_renders:
            fpath = FIXTURES_DIR / fname

            def _test_edge_render(lbl: str = label, fp: Path = fpath, ex: list[str] = extra_args) -> None:
                p_main = tmp / f"edge_{lbl}_main.png"
                cmd_main = ["render", str(fp), "-o", str(p_main), "--floor", "-95", "--json"] + ex
                if not has_gpu:
                    cmd_main.append("--cpu")
                info = run_cli_json(cli, cmd_main)
                assert info["ok"]
                w, h, rgb = read_png_rgb24(p_main)
                assert w >= 128 and h >= 64
                # Ensure rendered spectrogram actually contains non-trivial signal (not blank/all-zero)
                assert max(rgb) > 20, f"rendered spectrogram unexpectedly blank for {lbl}"

                if has_gpu:
                    p_cpu = tmp / f"edge_{lbl}_cpu.png"
                    run_cli_json(cli, ["render", str(fp), "-o", str(p_cpu), "--floor", "-95", "--json", "--cpu"] + ex)
                    wc, hc, rgb_cpu = read_png_rgb24(p_cpu)
                    assert (w, h) == (wc, hc)
                    mae, max_d = diff_rgb_images(w, h, rgb, rgb_cpu)
                    assert mae < 2.0, f"GPU vs CPU PNG MAE={mae:.3f} (max={max_d}) for {lbl}"

            suite.check(f"render {label}", _test_edge_render)

        # ------------------------------------------------------------------
        # 4. CLI 1.3.0 Parity: Waveform PNG, --backend, --window-fn, Phase Correlation
        # ------------------------------------------------------------------
        print("\n[4/4] CLI 1.3.0 Parity (Waveform PNG, Backend, Window-Fn, Phase Correlation)")

        def _test_version_available_backends() -> None:
            v = run_cli_json(cli, ["version", "--json"])
            assert "availableBackends" in v and isinstance(v["availableBackends"], list)

        suite.check("version --json availableBackends", _test_version_available_backends)

        def _test_stereo_phase_correlation() -> None:
            fp = FIXTURES_DIR / "05_flac_24bit_96k_ultrasonic.flac"
            j = run_cli_json(cli, ["analyze", str(fp), "--range", "0.2:1.2", "--bandpass", "200:4000:24", "--json"])
            r0 = j["results"][0]
            assert r0["ok"]
            st = r0["stereo"]
            assert -1.0 <= st["phaseCorrelation"] <= 1.0
            assert -1.0 <= st["minPhaseCorrelation"] <= st["phaseCorrelation"] + 1e-3
            sel = r0["selection"]
            assert -1.0 <= sel["phaseCorrelation"] <= 1.0
            assert -1.0 <= sel["bandPhaseCorrelation"] <= 1.0

        suite.check("analyze stereo phaseCorrelation & selection bandpass", _test_stereo_phase_correlation)

        def _test_waveform_envelope_png() -> None:
            fp = FIXTURES_DIR / "05_flac_24bit_96k_ultrasonic.flac"
            out_png = tmp / "wave_env.png"
            info = run_cli_json(cli, [
                "render", str(fp), "-o", str(out_png),
                "--mode", "waveform", "--width", "640", "--height", "320", "--json",
            ])
            assert info["ok"] and info["mode"] == "waveform" and info["waveMode"] == "envelope"
            assert info["lanes"] == 2
            w, h, rgb = read_png_rgb24(out_png)
            assert (w, h) == (640, 320) and max(rgb) > 100

        suite.check("render --mode waveform (stereo envelope)", _test_waveform_envelope_png)

        def _test_waveform_deep_zoom_raw_png() -> None:
            fp = FIXTURES_DIR / "06_wav_f32_over0db_nan_inf.wav"
            out_png = tmp / "wave_raw.png"
            info = run_cli_json(cli, [
                "render", str(fp), "-o", str(out_png),
                "--mode", "waveform", "--start", "0.10", "--end", "0.103",
                "--amp", "2.0", "--width", "640", "--height", "320", "--json",
            ])
            assert info["ok"] and info["mode"] == "waveform" and info["waveMode"] == "raw"
            assert info["hasClip"] is True and info["samplesOrCols"] > 100
            assert abs(info["ampMax"] - 2.0) < 1e-3
            w, h, rgb = read_png_rgb24(out_png)
            assert (w, h) == (640, 320) and max(rgb) > 100

        suite.check("render --mode waveform (deep-zoom raw Lanczos-3 + over0dB clip + --amp)", _test_waveform_deep_zoom_raw_png)

        def _test_render_backend_and_window_fn() -> None:
            fp = FIXTURES_DIR / "05_flac_24bit_96k_ultrasonic.flac"
            out_png = tmp / "stft_bh_cpu.png"
            info = run_cli_json(cli, [
                "render", str(fp), "-o", str(out_png),
                "--mode", "stft", "--window-fn", "blackman_harris",
                "--backend", "cpu", "--width", "320", "--height", "200", "--json",
            ])
            assert info["ok"] and info["backend"]["kind"] == "cpu"
            w, h, rgb = read_png_rgb24(out_png)
            assert (w, h) == (320, 200) and max(rgb) > 20

        suite.check("render --backend cpu --window-fn blackman_harris", _test_render_backend_and_window_fn)

        def _test_slice_snapshot_png() -> None:
            fp = FIXTURES_DIR / "05_flac_24bit_96k_ultrasonic.flac"
            out_png = tmp / "slice_snap.png"
            info = run_cli_json(cli, [
                "render", str(fp), "-o", str(out_png),
                "--mode", "slice", "--time", "0.5", "--tilt", "4.5",
                "--width", "640", "--height", "320", "--json",
            ])
            assert info["ok"] and info["mode"] == "slice" and info["sliceKind"] == "snapshot"
            assert abs(info["timeSec"] - 0.5) < 1e-2 and abs(info["tiltDbPerOct"] - 4.5) < 1e-2
            assert "meters" in info and -1.0 <= info["meters"]["correlation"] <= 1.0
            assert len(info["peaks"]) >= 1
            w, h, rgb = read_png_rgb24(out_png)
            assert (w, h) == (640, 320) and max(rgb) > 100

        suite.check("render --mode slice --time 0.5 --tilt 4.5 (snapshot + meters + peaks)", _test_slice_snapshot_png)

        def _test_slice_selection_avg_png() -> None:
            fp = FIXTURES_DIR / "05_flac_24bit_96k_ultrasonic.flac"
            out_png = tmp / "slice_avg.png"
            info = run_cli_json(cli, [
                "render", str(fp), "-o", str(out_png),
                "--mode", "slice", "--start", "0.2", "--end", "1.0",
                "--channel", "stereo_pan", "--width", "640", "--height", "320", "--json",
            ])
            assert info["ok"] and info["mode"] == "slice" and info["sliceKind"] == "selection_avg"
            assert len(info["peaks"]) >= 1
            w, h, rgb = read_png_rgb24(out_png)
            assert (w, h) == (640, 320) and max(rgb) > 100

        suite.check("render --mode slice --start/--end (A-B selection average L/R)", _test_slice_selection_avg_png)

        def _test_multistream_and_crest_band_energy() -> None:
            fp = FIXTURES_DIR / "10_mkv_dual_audio_offset.mkv"
            # Stream 0 = AAC 2ch stereo, Stream 1 = Opus 1ch mono
            j0 = run_cli_json(cli, ["analyze", str(fp), "--stream", "0", "--range", "0.2:1.2", "--bandpass", "200:2000:24", "--json"])
            r0 = j0["results"][0]
            assert r0["ok"] and r0["streamIndex"] == 0 and r0["meta"]["codec"] == "aac" and r0["meta"]["channels"] == 2
            assert r0["loudness"]["crestDb"] >= 0.0
            sel0 = r0["selection"]
            assert sel0["crestDb"] >= 0.0 and "bandEnergyPct" in sel0 and "bandEnergyPctBox" in sel0
            pct_sum = sum(sel0["bandEnergyPct"].values())
            assert 99.0 <= pct_sum <= 101.0, f"5-band pct sum={pct_sum}"

            j1 = run_cli_json(cli, ["analyze", str(fp), "--stream", "1", "--json"])
            r1 = j1["results"][0]
            assert r1["ok"] and r1["streamIndex"] == 1 and r1["meta"]["codec"] == "opus" and r1["meta"]["channels"] == 1

            # Render secondary stream 1 in waveform + 2D slice modes (mono -> 1 lane)
            w_png = tmp / "mkv_s1_wave.png"
            wi = run_cli_json(cli, ["render", str(fp), "-o", str(w_png), "--stream", "1", "--mode", "waveform", "--width", "320", "--height", "160", "--json"])
            assert wi["ok"] and wi["streamIndex"] == 1 and wi["lanes"] == 1

            s_png = tmp / "mkv_s1_slice.png"
            si = run_cli_json(cli, ["render", str(fp), "-o", str(s_png), "--stream", "1", "--mode", "slice", "--time", "1.0", "--width", "320", "--height", "160", "--json"])
            assert si["ok"] and si["streamIndex"] == 1

        suite.check("multi-stream --stream 0/1 (analyze + render) & crestDb/bandEnergyPct", _test_multistream_and_crest_band_energy)

    print()
    print(f"Summary: {suite.passed} passed, {suite.failed} failed")
    if suite.failures:
        print("Failures:")
        for f in suite.failures:
            print(f"  - {f}")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
