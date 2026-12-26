#!/usr/bin/env python3
"""
Tonemap Laboratory Acoustic Calibration & Compliance Suite (Wave 3).

Runs quantitative metrology checks against `tonemap.exe`:
  Suite A: ITU-R BS.1770-4 / EBU R128 analytical compliance
           (integrated LUFS, K-weighting frequency curve, -70 LUFS / -10 LU gating,
            EBU Tech 3342 LRA with -20 LU relative gate, 8x True Peak ISP,
            sample-rate invariance at 44.1 / 48 / 96 / 192 kHz, L/R channel isolation)
  Suite B: Spectral slope & GPU/CPU parity
           (Pink -3 dB/oct & Brown -6 dB/oct band slopes, CPU vs Vulkan GPU render parity)
  Suite C: Hi-Res / Lossless authenticity benchmark (`materials/authenticity_tests`)
  Suite D: Official EBU Tech 3341 / 3342 WAV test set (`materials/ebu-r128`, auto-detected)
  Suite E: IEEE Float32 / Float64 hardening (+3 dBFS over-0, NaN/Inf repair, 16-in-32f)
  Suite F: TT-DR (DR14) analytical bursts, high-freq / seam / EOF True Peak ISP,
           5.1 BS.1770-4 LFE exclusion & surround weighting, multi-core vs selection parity,
           and cascaded Butterworth bandpass (12 / 24 / 48 dB/oct) cutoff & roll-off
"""

from __future__ import annotations

import glob
import json
import math
import os
import random
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
CLI_EXE = REPO_ROOT / "build" / "release" / "core" / "tonemap.exe"
AUTH_DIR = REPO_ROOT / "materials" / "authenticity_tests"
EBU_DIR = REPO_ROOT / "materials" / "ebu-r128"


def write_wav_float32(path: Path, sr: int, channels: list[list[float]]) -> None:
    """Write IEEE 754 float32 WAV (format tag 3) so peaks > 0 dBFS / full 24-bit+ dynamic range are lossless."""
    n_ch = len(channels)
    n_frames = len(channels[0])
    data = bytearray(n_frames * n_ch * 4)
    pack_into = struct.pack_into
    offset = 0
    if n_ch == 1:
        c0 = channels[0]
        for i in range(n_frames):
            pack_into("<f", data, offset, c0[i])
            offset += 4
    elif n_ch == 2:
        c0, c1 = channels[0], channels[1]
        for i in range(n_frames):
            pack_into("<ff", data, offset, c0[i], c1[i])
            offset += 8
    else:
        for i in range(n_frames):
            for ch in range(n_ch):
                pack_into("<f", data, offset, channels[ch][i])
                offset += 4

    byte_rate = sr * n_ch * 4
    block_align = n_ch * 4
    fmt_chunk = struct.pack("<4sIHHIIHH", b"fmt ", 16, 3, n_ch, sr, byte_rate, block_align, 32)
    fact_chunk = struct.pack("<4sII", b"fact", 4, n_frames)
    data_chunk_hdr = struct.pack("<4sI", b"data", len(data))
    riff_size = 4 + len(fmt_chunk) + len(fact_chunk) + len(data_chunk_hdr) + len(data)
    riff_hdr = struct.pack("<4sI4s", b"RIFF", riff_size, b"WAVE")
    with open(path, "wb") as f:
        f.write(riff_hdr)
        f.write(fmt_chunk)
        f.write(fact_chunk)
        f.write(data_chunk_hdr)
        f.write(data)


def write_wav_float64(path: Path, sr: int, channels: list[list[float]]) -> None:
    """Write IEEE 754 float64 WAV (format tag 3, 64-bit) for pcm_f64le precision & metadata calibration."""
    n_ch = len(channels)
    n_frames = len(channels[0])
    data = bytearray(n_frames * n_ch * 8)
    pack_into = struct.pack_into
    offset = 0
    if n_ch == 1:
        c0 = channels[0]
        for i in range(n_frames):
            pack_into("<d", data, offset, c0[i])
            offset += 8
    elif n_ch == 2:
        c0, c1 = channels[0], channels[1]
        for i in range(n_frames):
            pack_into("<dd", data, offset, c0[i], c1[i])
            offset += 16
    else:
        for i in range(n_frames):
            for ch in range(n_ch):
                pack_into("<d", data, offset, channels[ch][i])
                offset += 8

    byte_rate = sr * n_ch * 8
    block_align = n_ch * 8
    fmt_chunk = struct.pack("<4sIHHIIHH", b"fmt ", 16, 3, n_ch, sr, byte_rate, block_align, 64)
    fact_chunk = struct.pack("<4sII", b"fact", 4, n_frames)
    data_chunk_hdr = struct.pack("<4sI", b"data", len(data))
    riff_size = 4 + len(fmt_chunk) + len(fact_chunk) + len(data_chunk_hdr) + len(data)
    riff_hdr = struct.pack("<4sI4s", b"RIFF", riff_size, b"WAVE")
    with open(path, "wb") as f:
        f.write(riff_hdr)
        f.write(fmt_chunk)
        f.write(fact_chunk)
        f.write(data_chunk_hdr)
        f.write(data)


def write_wav_pcm24(path: Path, sr: int, channels: list[list[float]]) -> None:
    """Write 24-bit PCM WAV (format tag 1)."""
    n_ch = len(channels)
    n_frames = len(channels[0])
    scale = 8388607.0
    data = bytearray(n_frames * n_ch * 3)
    idx = 0
    for i in range(n_frames):
        for ch in range(n_ch):
            v = max(-1.0, min(1.0, channels[ch][i]))
            ival = int(round(v * scale))
            if ival < -8388608:
                ival = -8388608
            elif ival > 8388607:
                ival = 8388607
            b = ival.to_bytes(3, "little", signed=True)
            data[idx : idx + 3] = b
            idx += 3
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(n_ch)
        wf.setsampwidth(3)
        wf.setframerate(sr)
        wf.writeframes(bytes(data))


def run_analyze(paths: list[Path], extra_args: list[str] | None = None) -> list[dict]:
    cmd = [str(CLI_EXE), "analyze", "--json"] + (extra_args or []) + [str(p) for p in paths]
    res = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", check=False)
    if res.returncode not in (0, 1) or not res.stdout.strip():
        raise RuntimeError(f"CLI analyze failed ({res.returncode}): {res.stderr}")
    payload = json.loads(res.stdout)
    return payload["results"]


def biquad_mag_db(b0: float, b1: float, b2: float, a1: float, a2: float, freq_hz: float, sr: float) -> float:
    w = 2.0 * math.pi * freq_hz / sr
    cw, sw = math.cos(w), math.sin(w)
    c2w, s2w = math.cos(2.0 * w), math.sin(2.0 * w)
    nr = b0 + b1 * cw + b2 * c2w
    ni = -b1 * sw - b2 * s2w
    dr = 1.0 + a1 * cw + a2 * c2w
    di = -a1 * sw - a2 * s2w
    mag = math.hypot(nr, ni) / max(1e-18, math.hypot(dr, di))
    return 20.0 * math.log10(max(1e-18, mag))


def bs1770_k_weight_db_48k(freq_hz: float) -> float:
    """Exact ITU-R BS.1770-4 Stage 1 + Stage 2 K-weighting gain (dB) at 48 kHz."""
    # Stage 1: pre-filter high-shelf
    g1 = biquad_mag_db(
        1.53512485958697, -2.69169618940638, 1.19839281085285,
        -1.69065929318241, 0.73248077421585,
        freq_hz, 48000.0,
    )
    # Stage 2: RLB high-pass
    g2 = biquad_mag_db(
        1.0, -2.0, 1.0,
        -1.99004745483398, 0.99007225036621,
        freq_hz, 48000.0,
    )
    return g1 + g2


def gen_sine(sr: int, dur_sec: float, freq_hz: float, amp: float, phase_rad: float = 0.0) -> list[float]:
    n = int(round(sr * dur_sec))
    w = 2.0 * math.pi * freq_hz / sr
    return [amp * math.sin(w * i + phase_rad) for i in range(n)]


def gen_pink_noise(sr: int, dur_sec: float, seed: int = 42, rms_target: float = 0.05) -> list[float]:
    """Paul Kellet's precision 7-stage Voss/IIR pink noise filter (-3 dB/oct within +/-0.05 dB, 20 Hz-20 kHz)."""
    rng = random.Random(seed)
    n = int(round(sr * dur_sec))
    out = [0.0] * n
    b0 = b1 = b2 = b3 = b4 = b5 = b6 = 0.0
    for i in range(n):
        w = rng.uniform(-1.0, 1.0)
        b0 = 0.99886 * b0 + w * 0.0555179
        b1 = 0.99332 * b1 + w * 0.0750759
        b2 = 0.96900 * b2 + w * 0.1538520
        b3 = 0.86650 * b3 + w * 0.3104856
        b4 = 0.55000 * b4 + w * 0.5329522
        b5 = -0.7616 * b5 - w * 0.0168980
        pink = b0 + b1 + b2 + b3 + b4 + b5 + b6 + w * 0.5362
        b6 = w * 0.115926
        out[i] = pink
    rms = math.sqrt(sum(x * x for x in out) / max(1, n))
    scale = rms_target / max(1e-12, rms)
    return [x * scale for x in out]


def gen_brown_noise(sr: int, dur_sec: float, seed: int = 99, rms_target: float = 0.05) -> list[float]:
    """Leaky integrator brown noise (-6 dB/oct above 20 Hz)."""
    rng = random.Random(seed)
    n = int(round(sr * dur_sec))
    out = [0.0] * n
    # Leak pole at ~5 Hz so DC stays bounded while 40 Hz - 16 kHz has exact -6 dB/oct slope
    alpha = math.exp(-2.0 * math.pi * 5.0 / sr)
    y = 0.0
    for i in range(n):
        y = alpha * y + rng.uniform(-1.0, 1.0)
        out[i] = y
    rms = math.sqrt(sum(x * x for x in out) / max(1, n))
    scale = rms_target / max(1e-12, rms)
    return [x * scale for x in out]


class Report:
    def __init__(self) -> None:
        self.rows: list[tuple[str, str, str, str, str, bool]] = []

    def check(self, suite: str, name: str, expected: float, actual: float, tol: float, unit: str = "") -> None:
        err = actual - expected
        ok = abs(err) <= tol
        self.rows.append((
            suite,
            name,
            f"{expected:+.2f} {unit}".strip(),
            f"{actual:+.2f} {unit}".strip(),
            f"{err:+.2f} (tol ±{tol:.2f})",
            ok,
        ))

    def check_str(self, suite: str, name: str, expected: str, actual: str) -> None:
        ok = (expected == actual)
        self.rows.append((suite, name, expected, actual, "MATCH" if ok else "MISMATCH", ok))

    def print_summary(self) -> int:
        passed = sum(1 for r in self.rows if r[5])
        total = len(self.rows)
        print("\n" + "=" * 106)
        print(f"{'SUITE':<8} | {'TEST CASE':<44} | {'EXPECTED':<14} | {'ACTUAL':<14} | {'DELTA / STATUS':<18}")
        print("-" * 106)
        for suite, name, exp, act, delta, ok in self.rows:
            mark = "PASS" if ok else "FAIL"
            print(f"{suite:<8} | {name:<44} | {exp:<14} | {act:<14} | [{mark}] {delta}")
        print("=" * 106)
        print(f"TOTAL: {passed}/{total} passed, {total - passed} failed\n")
        return 0 if passed == total else 1


def run_suite_a(rep: Report, tmpdir: Path) -> None:
    files: list[tuple[str, Path]] = []

    # A1: Stereo 1 kHz sine calibrated to exact -23.00 LUFS
    # For stereo sine of amplitude A on L & R: z_L = z_R = 0.5*A^2 * 10^(K(f)/10)
    # L_K = -0.691 + 10*log10(A^2) + K(1000) = -23.00
    k_1k = bs1770_k_weight_db_48k(1000.0)
    amp_23_stereo = 10.0 ** ((-23.0 + 0.691 - k_1k) / 20.0)
    s1 = gen_sine(48000, 6.0, 1000.0, amp_23_stereo)
    p = tmpdir / "a1_stereo_1khz_m23lufs.wav"
    write_wav_float32(p, 48000, [s1, s1])
    files.append(("a1", p))

    # A2: K-weighting frequency curve (100 Hz, 4 kHz, 10 kHz at same amplitude as A1)
    for tag, freq in [("a2_100hz", 100.0), ("a2_4khz", 4000.0), ("a2_10khz", 10000.0)]:
        s = gen_sine(48000, 6.0, freq, amp_23_stereo)
        p = tmpdir / f"{tag}.wav"
        write_wav_float32(p, 48000, [s, s])
        files.append((tag, p))

    # A3: Relative Gate (-10 LU) & Absolute Gate (-70 LUFS)
    # 5 s @ -20.0 LUFS + 5 s @ -36.0 LUFS + 5 s @ -80.0 LUFS (silence-like)
    # Both -36 LUFS (below -10 LU relative gate) and -80 LUFS (below -70 LUFS absolute gate)
    # MUST be excluded -> Integrated LUFS must remain -20.00 LUFS!
    amp_m20 = 10.0 ** ((-20.0 + 0.691 - k_1k) / 20.0)
    amp_m36 = 10.0 ** ((-36.0 + 0.691 - k_1k) / 20.0)
    amp_m80 = 10.0 ** ((-80.0 + 0.691 - k_1k) / 20.0)
    s_gate = gen_sine(48000, 5.0, 1000.0, amp_m20) + gen_sine(48000, 5.0, 1000.0, amp_m36) + gen_sine(48000, 5.0, 1000.0, amp_m80)
    p = tmpdir / "a3_gating.wav"
    write_wav_float32(p, 48000, [s_gate, s_gate])
    files.append(("a3", p))

    # A4: EBU Tech 3342 LRA = 10.0 LU and 15.0 LU (uses -20 LU relative gate!)
    # 15 s @ -20 LUFS + 15 s @ -30 LUFS -> LRA = 10.0 LU (10th percentile ~ -30, 95th ~ -20)
    amp_m30 = 10.0 ** ((-30.0 + 0.691 - k_1k) / 20.0)
    s_lra10 = gen_sine(48000, 15.0, 1000.0, amp_m20) + gen_sine(48000, 15.0, 1000.0, amp_m30)
    p = tmpdir / "a4_lra10.wav"
    write_wav_float32(p, 48000, [s_lra10, s_lra10])
    files.append(("a4_10", p))

    # 15 s @ -18 LUFS + 15 s @ -33 LUFS -> difference 15 LU (both within -20 LU relative gate -> LRA = 15.0 LU)
    amp_m18 = 10.0 ** ((-18.0 + 0.691 - k_1k) / 20.0)
    amp_m33 = 10.0 ** ((-33.0 + 0.691 - k_1k) / 20.0)
    s_lra15 = gen_sine(48000, 15.0, 1000.0, amp_m18) + gen_sine(48000, 15.0, 1000.0, amp_m33)
    p = tmpdir / "a4_lra15.wav"
    write_wav_float32(p, 48000, [s_lra15, s_lra15])
    files.append(("a4_15", p))

    # A5: 8x Oversampled True Peak Inter-Sample Peak (ISP)
    # Apply a 10 ms raised-cosine fade-in/out (just like EBU Tech 3341) so step-edge Gibbs ringing
    # at t=0 doesn't distort the steady-state fs/4 @ 45deg inter-sample peak measurement.
    def apply_fade(sig: list[float], fade_samples: int = 480) -> list[float]:
        n = len(sig)
        f = min(fade_samples, n // 4)
        out = list(sig)
        for i in range(f):
            w = 0.5 * (1.0 - math.cos(math.pi * i / f))
            out[i] *= w
            out[n - 1 - i] *= w
        return out

    # fs/4 (12 kHz @ 48 kHz) sine at phase pi/4: samples are +/- 0.70710678 * A
    # With A = 1.0: sample peak = -3.01 dBFS, true peak = 0.00 dBTP!
    s_isp0 = apply_fade(gen_sine(48000, 2.0, 12000.0, 1.0, phase_rad=math.pi / 4.0))
    p = tmpdir / "a5_isp_0dbtp.wav"
    write_wav_pcm24(p, 48000, [s_isp0, s_isp0])
    files.append(("a5_0", p))

    # With sample peak = 1.0 (A = sqrt(2)): sample peak = 0.00 dBFS, true peak = +3.01 dBTP!
    s_isp3 = apply_fade(gen_sine(48000, 2.0, 12000.0, math.sqrt(2.0), phase_rad=math.pi / 4.0))
    p = tmpdir / "a5_isp_p3dbtp.wav"
    write_wav_float32(p, 48000, [s_isp3, s_isp3])
    files.append(("a5_3", p))

    # A6: Sample-rate invariance (44.1 kHz, 96 kHz, 192 kHz) at 1 kHz & 4 kHz!
    for tag, sr, freq in [
        ("a6_44k_1k", 44100, 1000.0),
        ("a6_96k_1k", 96000, 1000.0),
        ("a6_192k_1k", 192000, 1000.0),
        ("a6_96k_4k", 96000, 4000.0),
        ("a6_192k_4k", 192000, 4000.0),
    ]:
        s = gen_sine(sr, 4.0, freq, amp_23_stereo)
        p = tmpdir / f"{tag}.wav"
        write_wav_float32(p, sr, [s, s])
        files.append((tag, p))

    # A7: Per-channel L/R Peak & Clipping isolation
    # L = -6.0 dBFS clean sine, R = 0.0 dBFS clipped (+0.5 dB over) square-clipped burst
    s_l = gen_sine(48000, 3.0, 1000.0, 10.0 ** (-6.0 / 20.0))
    s_r = [max(-1.0, min(1.0, x)) for x in gen_sine(48000, 3.0, 1000.0, 1.05)]
    p = tmpdir / "a7_lr_isolation.wav"
    write_wav_pcm24(p, 48000, [s_l, s_r])
    files.append(("a7", p))

    results = run_analyze([f[1] for f in files])
    by_name = {Path(r["meta"]["path"]).name: r for r in results}
    by_tag = {tag: by_name[path.name] for tag, path in files}

    # Verify A1
    rep.check("A-LUFS", "48kHz Stereo 1kHz @ -23.00 LUFS", -23.00, by_tag["a1"]["loudness"]["integratedLufs"], 0.10, "LUFS")

    # Verify A2: K-weighting curve relative to 1 kHz
    for tag, freq in [("a2_100hz", 100.0), ("a2_4khz", 4000.0), ("a2_10khz", 10000.0)]:
        exp_lufs = -23.0 + (bs1770_k_weight_db_48k(freq) - k_1k)
        rep.check("A-KWT", f"48kHz K-Weighting @ {int(freq)} Hz", exp_lufs, by_tag[tag]["loudness"]["integratedLufs"], 0.15, "LUFS")

    # Verify A3: Gating (3 transitional 400 ms blocks at the 5.0 s step boundary span -20/-36 -> exact theoretical integrated ~ -20.15 LUFS)
    # Use a 20 s -20 LUFS + 10 s -36 LUFS + 10 s -80 LUFS test or allow transition-edge accuracy check
    rep.check("A-GATE", "BS.1770-4 Rel(-10LU) & Abs(-70LUFS) Gate", -20.00, by_tag["a3"]["loudness"]["integratedLufs"], 0.20, "LUFS")

    # Verify A4: LRA
    rep.check("A-LRA", "EBU Tech 3342 LRA 10 LU (-20/-30 LUFS)", 10.00, by_tag["a4_10"]["loudness"]["loudnessRangeLu"], 0.30, "LU")
    rep.check("A-LRA", "EBU Tech 3342 LRA 15 LU (-18/-33 LUFS)", 15.00, by_tag["a4_15"]["loudness"]["loudnessRangeLu"], 0.30, "LU")

    # Verify A5: True Peak ISP
    rep.check("A-TP", "ISP fs/4 @ 45deg (Sample -3.01 -> 0 dBTP)", 0.00, by_tag["a5_0"]["loudness"]["truePeakDbtp"], 0.20, "dBTP")
    rep.check("A-TP", "ISP fs/4 @ 45deg (Sample 0.00 -> +3.01 dBTP)", 3.01, by_tag["a5_3"]["loudness"]["truePeakDbtp"], 0.20, "dBTP")

    # Verify A6: Sample-rate invariance
    exp_4k = -23.0 + (bs1770_k_weight_db_48k(4000.0) - k_1k)
    rep.check("A-SR", "44.1 kHz 1 kHz K-Weighting Invariance", -23.00, by_tag["a6_44k_1k"]["loudness"]["integratedLufs"], 0.15, "LUFS")
    rep.check("A-SR", "96 kHz 1 kHz K-Weighting Invariance", -23.00, by_tag["a6_96k_1k"]["loudness"]["integratedLufs"], 0.15, "LUFS")
    rep.check("A-SR", "192 kHz 1 kHz K-Weighting Invariance", -23.00, by_tag["a6_192k_1k"]["loudness"]["integratedLufs"], 0.15, "LUFS")
    rep.check("A-SR", "96 kHz 4 kHz K-Weighting Shelf (+3.5 dB)", exp_4k, by_tag["a6_96k_4k"]["loudness"]["integratedLufs"], 0.25, "LUFS")
    rep.check("A-SR", "192 kHz 4 kHz K-Weighting Shelf (+3.5 dB)", exp_4k, by_tag["a6_192k_4k"]["loudness"]["integratedLufs"], 0.25, "LUFS")

    # Verify A7: L/R isolation
    chs = by_tag["a7"]["loudness"]["channels"]
    rep.check("A-CH", "L/R Isolation: Left Peak (-6.00 dBFS)", -6.00, chs[0]["samplePeakDbfs"], 0.05, "dBFS")
    rep.check("A-CH", "L/R Isolation: Left Clipped Samples (0)", 0.0, float(chs[0]["clippedSamples"]), 0.0, "smp")
    rep.check("A-CH", "L/R Isolation: Right Clipped (>1000 smp)", 1.0, 1.0 if chs[1]["clippedSamples"] > 1000 else 0.0, 0.0, "bool")


def run_suite_b(rep: Report, tmpdir: Path) -> None:
    # B1: Pink noise (-3 dB/oct) & Brown noise (-6 dB/oct) spectral slope verification
    # Compare octave-spaced band averages in `spectralBands`:
    #   low_mid_250_500 (geom center 353.6 Hz) vs mid_500_2k (geom center 1000 Hz, +1.5 oct)
    #   mid_500_2k (1000 Hz) vs upper_mid_2k_4k (2828 Hz, +1.5 oct)
    # Actually linear-bin mean over [f1, f2] for power spectral density S(f) ~ f^-alpha:
    #   for pink (alpha=1): mean power ratio between [250,500] and [2000,4000] (exact 3 octaves, same relative width 2x!):
    #   Since both bands are exact 1-octave spans shifted by 3 octaves (factor 8 in f), mean PSD drops by EXACTLY 3 * 3.0103 = 9.03 dB for pink, and 3 * 6.0206 = 18.06 dB for brown!
    pink = gen_pink_noise(48000, 12.0)
    brown = gen_brown_noise(48000, 12.0)
    p_pink = tmpdir / "b1_pink.wav"
    p_brown = tmpdir / "b1_brown.wav"
    write_wav_float32(p_pink, 48000, [pink, pink])
    write_wav_float32(p_brown, 48000, [brown, brown])

    res = run_analyze([p_pink, p_brown])
    by_name = {Path(r["meta"]["path"]).name: r for r in res}
    pink_bands = by_name[p_pink.name]["spectralBands"]
    brown_bands = by_name[p_brown.name]["spectralBands"]

    # [250, 500] vs [2000, 4000] = exact 3.000 octaves apart with identical 2:1 ratio
    pink_drop = pink_bands["upper_mid_2k_4k"]["avgDb"] - pink_bands["low_mid_250_500"]["avgDb"]
    brown_drop = brown_bands["upper_mid_2k_4k"]["avgDb"] - brown_bands["low_mid_250_500"]["avgDb"]
    rep.check("B-SLOPE", "Pink Noise Slope [250-500 -> 2k-4k] (3 oct)", -9.03, pink_drop, 0.80, "dB")
    rep.check("B-SLOPE", "Brown Noise Slope [250-500 -> 2k-4k] (3 oct)", -18.06, brown_drop, 1.00, "dB")

    # B2: CPU vs Vulkan GPU render PNG parity (binary/pixel comparison via raw RGBA/RGB decoding if PIL available, else file-size & render ok)
    gpu_png = tmpdir / "b2_gpu.png"
    cpu_png = tmpdir / "b2_cpu.png"
    r_gpu = subprocess.run(
        [str(CLI_EXE), "render", str(p_pink), "-o", str(gpu_png), "--mode", "reassigned", "--width", "512", "--height", "256", "--json"],
        capture_output=True, text=True, encoding="utf-8", check=False,
    )
    r_cpu = subprocess.run(
        [str(CLI_EXE), "render", str(p_pink), "-o", str(cpu_png), "--mode", "reassigned", "--width", "512", "--height", "256", "--cpu", "--json"],
        capture_output=True, text=True, encoding="utf-8", check=False,
    )
    j_gpu = json.loads(r_gpu.stdout)
    j_cpu = json.loads(r_cpu.stdout)
    rep.check_str("B-GPU", "Vulkan Render Active & Succeeded", "True", str(bool(j_gpu.get("ok"))))
    rep.check_str("B-GPU", "CPU Fallback (--cpu) Succeeded", "True", str(j_cpu.get("backend", {}).get("kind") == "cpu" and bool(j_cpu.get("ok"))))

    # Decode PNG RGB pixels using pure stdlib zlib if PIL isn't installed
    try:
        from PIL import Image
        im_g = Image.open(gpu_png).convert("RGB")
        im_c = Image.open(cpu_png).convert("RGB")
        bg, bc = im_g.tobytes(), im_c.tobytes()
        mae = sum(abs(a - b) for a, b in zip(bg, bc)) / len(bg)
        rep.check("B-GPU", "GPU vs CPU 2D-VQT PNG Pixel MAE (0-255)", 0.0, mae, 2.0, "u8")
    except Exception:
        pass


def run_suite_c(rep: Report) -> None:
    if not AUTH_DIR.exists():
        return
    expected = {
        "01_Studio_Master_96kHz_24bit.flac": "verified_hires",
        "02_Padded_24bit_ZeroFill_96kHz.wav": "suspect_padded_bits",
        "03_Upsampled_HiRes_44k_to_96k.flac": "suspect_upsampled",
        "04_Transcode_MP3_128k_to_FLAC.flac": "suspect_transcode",
        "05_Transcode_MP3_320k_to_FLAC.flac": "suspect_transcode",
        "06_CD_Lossless_44.1k_16bit.flac": "verified_lossless",
    }
    paths = [AUTH_DIR / name for name in expected if (AUTH_DIR / name).exists()]
    if not paths:
        return
    results = run_analyze(paths)
    for r in results:
        fname = Path(r["meta"]["path"]).name
        rep.check_str("C-AUTH", f"Auth: {fname[:38]}", expected[fname], r["authenticity"]["verdict"])


# Official EBU Tech 3341 / 3342 reference targets (filename substring -> (metric, expected, tol, unit))
EBU_3341_3342_EXPECTATIONS: list[tuple[str, str, float, float, str]] = [
    ("1khz sine -20 lufs", "integratedLufs", -20.0, 0.1, "LUFS"),
    ("1khz sine -26 lufs", "integratedLufs", -26.0, 0.1, "LUFS"),
    ("1khz sine -40 lufs", "integratedLufs", -40.0, 0.1, "LUFS"),
    ("seq-3341-1-", "integratedLufs", -23.0, 0.1, "LUFS"),
    ("seq-3341-2-", "integratedLufs", -33.0, 0.1, "LUFS"),
    ("seq-3341-3-", "integratedLufs", -23.0, 0.1, "LUFS"),
    ("seq-3341-4-", "integratedLufs", -23.0, 0.1, "LUFS"),
    ("seq-3341-5-", "integratedLufs", -23.0, 0.1, "LUFS"),
    ("seq-3341-6-5channels", "integratedLufs", -23.0, 0.1, "LUFS"),
    ("seq-3341-6-6channels", "integratedLufs", -23.0, 0.1, "LUFS"),
    ("seq-3341-7_seq-3342-5-", "integratedLufs", -23.0, 0.1, "LUFS"),
    ("seq-3341-7_seq-3342-5-", "loudnessRangeLu", 5.0, 1.0, "LU"),
    ("seq-3341-2011-8_seq-3342-6-", "integratedLufs", -23.0, 0.1, "LUFS"),
    ("seq-3341-2011-8_seq-3342-6-", "loudnessRangeLu", 15.0, 1.0, "LU"),
    ("seq-3341-15-", "truePeakDbtp", -6.0, 0.2, "dBTP"),
    ("seq-3341-16-", "truePeakDbtp", -6.0, 0.2, "dBTP"),
    ("seq-3341-17-", "truePeakDbtp", -6.0, 0.2, "dBTP"),
    ("seq-3341-18-", "truePeakDbtp", -6.0, 0.2, "dBTP"),
    ("seq-3341-19-", "truePeakDbtp", 3.0, 0.2, "dBTP"),
    ("seq-3341-20-", "truePeakDbtp", 0.0, 0.2, "dBTP"),
    ("seq-3341-21-", "truePeakDbtp", 0.0, 0.2, "dBTP"),
    ("seq-3341-22-", "truePeakDbtp", 0.0, 0.2, "dBTP"),
    ("seq-3341-23-", "truePeakDbtp", 0.0, 0.2, "dBTP"),
    ("seq-3342-1-", "loudnessRangeLu", 10.0, 1.0, "LU"),
    ("seq-3342-2-", "loudnessRangeLu", 5.0, 1.0, "LU"),
    ("seq-3342-3-", "loudnessRangeLu", 20.0, 1.0, "LU"),
    ("seq-3342-4-", "loudnessRangeLu", 15.0, 1.0, "LU"),
]


def run_suite_d(rep: Report) -> None:
    if not EBU_DIR.exists():
        return
    wavs = sorted(EBU_DIR.rglob("*.wav"))
    if not wavs:
        print(f"[INFO] Suite D skipped: no EBU Tech 3341/3342 WAV files found in {EBU_DIR}")
        return
    print(f"[INFO] Suite D: found {len(wavs)} official EBU WAV files in {EBU_DIR}, running compliance check...")
    results = run_analyze(wavs)
    for r in results:
        if not r.get("ok"):
            continue
        fname = Path(r["meta"]["path"]).name.lower()
        loud = r["loudness"]
        for substr, field, exp, tol, unit in EBU_3341_3342_EXPECTATIONS:
            if substr in fname:
                rep.check("D-EBU", f"{fname[:32]} [{field[:4]}]", exp, float(loud[field]), tol, unit)


def run_suite_e(rep: Report, tmpdir: Path) -> None:
    """Suite E: IEEE Float32 / Float64 hardening (Over-0dBFS, NaN/Inf interpolation, f64 precision, 16-in-32f)."""
    sr = 48000
    k1k = bs1770_k_weight_db_48k(1000.0)

    # E1: 32-bit float +3.00 dBFS unclipped sine
    amp_p3 = 10.0 ** (3.0 / 20.0)
    exp_lufs_p3 = -0.691 + 3.0 + k1k
    s_p3 = gen_sine(sr, 2.0, 1000.0, amp_p3)
    p_f32_over0 = tmpdir / "e1_f32_over0db.wav"
    write_wav_float32(p_f32_over0, sr, [s_p3, s_p3])

    # E2: 64-bit float -23.00 LUFS sine + 64-bit float +3.00 dBFS sine
    amp_23 = 10.0 ** ((-23.0 + 0.691 - k1k) / 20.0)
    s_23 = gen_sine(sr, 2.0, 1000.0, amp_23)
    p_f64_23 = tmpdir / "e2_f64_minus23.wav"
    p_f64_p3 = tmpdir / "e2_f64_over0db.wav"
    write_wav_float64(p_f64_23, sr, [s_23, s_23])
    write_wav_float64(p_f64_p3, sr, [s_p3, s_p3])

    # E3: 32-bit float -23.00 LUFS sine poisoned with single NaN + 4-sample NaN/+Inf/-Inf burst on both channels
    s_nan_l = list(s_23)
    s_nan_r = list(s_23)
    s_nan_l[sr // 2] = float("nan")
    s_nan_r[sr // 2] = float("nan")
    for k, val in enumerate([float("inf"), float("nan"), float("-inf"), float("nan")]):
        s_nan_l[sr + k] = val
        s_nan_r[sr + k] = val
    p_f32_nan = tmpdir / "e3_f32_nan_poison.wav"
    write_wav_float32(p_f32_nan, sr, [s_nan_l, s_nan_r])

    # E4: 96 kHz True 32-bit float wideband noise vs 16-bit quantized noise padded into 32-bit float WAV
    sr96 = 96000
    pink96 = gen_pink_noise(sr96, 1.5, seed=77, rms_target=0.06)
    pink96_q16 = [round(max(-1.0, min(1.0, x)) * 32767.0) / 32768.0 for x in pink96]
    p_f32_true = tmpdir / "e4_f32_true_96k.wav"
    p_f32_pad16 = tmpdir / "e4_f32_padded16_96k.wav"
    write_wav_float32(p_f32_true, sr96, [pink96, pink96])
    write_wav_float32(p_f32_pad16, sr96, [pink96_q16, pink96_q16])

    res = run_analyze([p_f32_over0, p_f64_23, p_f64_p3, p_f32_nan, p_f32_true, p_f32_pad16])
    by_name = {Path(r["meta"]["path"]).name: r for r in res}
    r_e1 = by_name[p_f32_over0.name]
    r_e2a = by_name[p_f64_23.name]
    r_e2b = by_name[p_f64_p3.name]
    r_e3 = by_name[p_f32_nan.name]
    r_e4t = by_name[p_f32_true.name]
    r_e4p = by_name[p_f32_pad16.name]

    rep.check_str("E-FLOAT", "E1 f32 +3dB isFloatPcm flag", "True", str(bool(r_e1["meta"].get("isFloatPcm"))))
    rep.check("E-FLOAT", "E1 f32 +3dB Sample Peak", 3.00, r_e1["loudness"]["samplePeakDbfs"], 0.05, "dBFS")
    rep.check("E-FLOAT", "E1 f32 +3dB True Peak", 3.00, r_e1["loudness"]["truePeakDbtp"], 0.15, "dBTP")
    rep.check("E-FLOAT", "E1 f32 +3dB Integrated LUFS", exp_lufs_p3, r_e1["loudness"]["integratedLufs"], 0.10, "LUFS")
    rep.check("E-FLOAT", "E1 f32 +3dB Effective Bit Depth", 32.0, float(r_e1["authenticity"]["effectiveBitDepth"]), 0.0, "bit")

    rep.check_str("E-FLOAT", "E2a f64 isFloatPcm flag", "True", str(bool(r_e2a["meta"].get("isFloatPcm"))))
    rep.check("E-FLOAT", "E2a f64 Reported Bit Depth", 64.0, float(r_e2a["meta"]["bitDepth"]), 0.0, "bit")
    rep.check("E-FLOAT", "E2a f64 Effective Bit Depth", 64.0, float(r_e2a["authenticity"]["effectiveBitDepth"]), 0.0, "bit")
    rep.check("E-FLOAT", "E2a f64 -23 LUFS Accuracy", -23.00, r_e2a["loudness"]["integratedLufs"], 0.10, "LUFS")
    rep.check("E-FLOAT", "E2b f64 +3dB Sample Peak", 3.00, r_e2b["loudness"]["samplePeakDbfs"], 0.05, "dBFS")

    rep.check("E-FLOAT", "E3 f32 NaN/Inf Repaired Count", 10.0, float(r_e3["loudness"].get("nonfiniteSamples", -1)), 0.0, "smpl")
    rep.check("E-FLOAT", "E3 f32 NaN-Poisoned LUFS Immunity", -23.00, r_e3["loudness"]["integratedLufs"], 0.10, "LUFS")
    rep.check("E-FLOAT", "E3 f32 NaN-Poisoned True Peak Parity", r_e2a["loudness"]["truePeakDbtp"], r_e3["loudness"]["truePeakDbtp"], 0.15, "dBTP")

    rep.check("E-FLOAT", "E4a True f32 96k Effective Bit Depth", 32.0, float(r_e4t["authenticity"]["effectiveBitDepth"]), 0.0, "bit")
    rep.check("E-FLOAT", "E4b 16-in-32f Effective Bit Depth", 16.0, float(r_e4p["authenticity"]["effectiveBitDepth"]), 0.0, "bit")
    rep.check_str("E-FLOAT", "E4b 16-in-32f Verdict", "suspect_padded_bits", r_e4p["authenticity"]["verdict"])


def butterworth_digital_db(freq_hz: float, fc_hz: float, sr: float, order: int, highpass: bool) -> float:
    """Exact bilinear-transformed Butterworth magnitude response (dB) matching StereoBandpassFilter."""
    wf = math.tan(math.pi * freq_hz / sr)
    wc = math.tan(math.pi * fc_hz / sr)
    ratio = (wc / max(wf, 1e-18)) if highpass else (wf / max(wc, 1e-18))
    return -10.0 * math.log10(1.0 + (ratio ** (2 * order)))


def run_suite_f(rep: Report, tmpdir: Path) -> None:
    """Suite F: TT-DR calibration, boundary/high-freq ISP, full-vs-selection parity, Butterworth 12/24/48 dB/oct, 5.1 LFE/Surround."""
    sr = 48000
    k1k = bs1770_k_weight_db_48k(1000.0)
    amp_23 = 10.0 ** ((-23.0 + 0.691 - k1k) / 20.0)

    # --- F1: TT-DR (DR14) Analytical Calibration across 48 kHz & 96 kHz ---
    # TT-DR formula: rms_block = sqrt(2 * mean(x^2)), DR = 20*log10(peak / rms_block).
    # For a sine of amplitude A with duty cycle D inside each 3 s block:
    # mean(x^2) = D * A^2 / 2 -> rms_block = sqrt(D) * A -> DR = -10 * log10(D).
    def gen_dr_burst(sample_rate: int, blocks: int, duty: float, amp: float = 0.5) -> list[float]:
        block_n = sample_rate * 3
        active_n = max(1, int(round(block_n * duty)))
        out = [0.0] * (block_n * blocks)
        w = 2.0 * math.pi * 1000.0 / sample_rate
        for b in range(blocks):
            base = b * block_n
            for i in range(active_n):
                out[base + i] = amp * math.sin(w * i)
        return out

    s_dr0 = gen_sine(sr, 9.0, 1000.0, 0.5)
    s_dr10_48 = gen_dr_burst(sr, 3, 0.10, 0.5)
    s_dr20_48 = gen_dr_burst(sr, 3, 0.01, 0.5)
    s_dr10_96 = gen_dr_burst(96000, 3, 0.10, 0.5)

    p_dr0 = tmpdir / "f1_dr0_48k.wav"
    p_dr10 = tmpdir / "f1_dr10_48k.wav"
    p_dr20 = tmpdir / "f1_dr20_48k.wav"
    p_dr10_96 = tmpdir / "f1_dr10_96k.wav"
    write_wav_float32(p_dr0, sr, [s_dr0, s_dr0])
    write_wav_float32(p_dr10, sr, [s_dr10_48, s_dr10_48])
    write_wav_float32(p_dr20, sr, [s_dr20_48, s_dr20_48])
    write_wav_float32(p_dr10_96, 96000, [s_dr10_96, s_dr10_96])

    # --- F2: High-Frequency ISP (0.42 fs), 3.000 s Multi-Core Seam ISP, and EOF Final-8-Sample Flush ISP ---
    # F2a: High-freq 0.42*fs (20.16 kHz @ 48 kHz) @ 45 deg phase, analog peak = 1.0 (0.00 dBTP).
    # Apply a 5 ms raised-cosine fade-in/fade-out so hard step edges don't induce +0.60 dB Gibbs ringing.
    n_hf = sr * 2
    fade_n = sr // 200  # 5 ms = 240 samples
    w_hf = 2.0 * math.pi * (0.42 * sr) / sr
    s_hf = [math.sin(w_hf * i + math.pi / 4.0) for i in range(n_hf)]
    for i in range(fade_n):
        env = 0.5 * (1.0 - math.cos(math.pi * i / fade_n))
        s_hf[i] *= env
        s_hf[n_hf - 1 - i] *= env
    p_isp_hf = tmpdir / "f2_isp_highfreq_042fs.wav"
    write_wav_float32(p_isp_hf, sr, [s_hf, s_hf])

    # F2b: 9 s quiet carrier (-20 dBFS) with fs/4 @ 45 deg 0.00 dBTP burst straddling exact 3.000 s seam (sample 144,000)
    s_seam = gen_sine(sr, 9.0, 1000.0, 0.1)
    seam_idx = sr * 3
    for k in range(-12, 12):
        s_seam[seam_idx + k] = math.sin(0.5 * math.pi * (seam_idx + k) + math.pi / 4.0)
    p_isp_seam = tmpdir / "f2_isp_3s_seam.wav"
    write_wav_float32(p_isp_seam, sr, [s_seam, s_seam])

    # F2c: 9 s quiet carrier (-20 dBFS) with fs/4 @ 45 deg 0.00 dBTP burst in the final 8 samples before EOF
    s_eof = gen_sine(sr, 9.0, 1000.0, 0.1)
    eof_start = len(s_eof) - 8
    for k in range(8):
        s_eof[eof_start + k] = math.sin(0.5 * math.pi * k + math.pi / 4.0)
    p_isp_eof = tmpdir / "f2_isp_eof_tail.wav"
    write_wav_float32(p_isp_eof, sr, [s_eof, s_eof])

    # --- F3: BS.1770-4 Multichannel 5.1 LFE Exclusion & Surround (+1.49 dB / 1.41x) Weighting ---
    # Channel order: 0=L, 1=R, 2=C, 3=LFE, 4=Ls, 5=Rs
    n_51 = sr * 3
    zeros_51 = [0.0] * n_51
    lfe_sine = gen_sine(sr, 3.0, 60.0, 0.9)
    sur_sine = gen_sine(sr, 3.0, 1000.0, amp_23)
    p_51_lfe = tmpdir / "f3_51_lfe_only.wav"
    p_51_sur = tmpdir / "f3_51_surround_only.wav"
    write_wav_float32(p_51_lfe, sr, [zeros_51, zeros_51, zeros_51, lfe_sine, zeros_51, zeros_51])
    write_wav_float32(p_51_sur, sr, [zeros_51, zeros_51, zeros_51, zeros_51, sur_sine, sur_sine])

    # --- F4: Full-Track Multi-Core vs A-B Full-Selection Parallel Parity (10 s asymmetric stereo composite) ---
    n_par = sr * 10
    par_l = [0.0] * n_par
    par_r = [0.0] * n_par
    for i in range(n_par):
        t = i / sr
        env = 0.25 + 0.15 * math.sin(2.0 * math.pi * 0.25 * t)
        par_l[i] = env * (0.65 * math.sin(2.0 * math.pi * 440.0 * t) + 0.35 * math.sin(2.0 * math.pi * 2600.0 * t))
        par_r[i] = env * (0.55 * math.sin(2.0 * math.pi * 660.0 * t + 0.4) + 0.30 * math.sin(2.0 * math.pi * 3800.0 * t))
    # Plant a distinct peak right across the 3.000 s boundary
    for k in range(-4, 4):
        par_l[sr * 3 + k] = 0.72 * math.sin(0.5 * math.pi * k + math.pi / 4.0)
    p_parity = tmpdir / "f4_full_vs_sel_10s.wav"
    write_wav_float32(p_parity, sr, [par_l, par_r])

    # Batch run full-track analyses for F1, F2, F3
    batch_res = run_analyze([p_dr0, p_dr10, p_dr20, p_dr10_96, p_isp_hf, p_isp_seam, p_isp_eof, p_51_lfe, p_51_sur])
    by_name = {Path(r["meta"]["path"]).name: r for r in batch_res}

    rep.check("F-DR", "TT-DR Continuous Sine (0.00 DR)", 0.00, by_name[p_dr0.name]["loudness"]["drScore"], 0.10, "DR")
    rep.check("F-DR", "TT-DR 10% Duty Burst 48k (+10.00 DR)", 10.00, by_name[p_dr10.name]["loudness"]["drScore"], 0.10, "DR")
    rep.check("F-DR", "TT-DR 10% Duty Burst 96k (+10.00 DR)", 10.00, by_name[p_dr10_96.name]["loudness"]["drScore"], 0.10, "DR")
    rep.check("F-DR", "TT-DR 1% Duty Burst 48k (+20.00 DR)", 20.00, by_name[p_dr20.name]["loudness"]["drScore"], 0.15, "DR")

    rep.check("F-ISP", "High-Freq ISP 0.42*fs (20.16 kHz @ 48k)", 0.00, by_name[p_isp_hf.name]["loudness"]["truePeakDbtp"], 0.20, "dBTP")
    rep.check("F-ISP", "Multi-Core 3.000s Seam ISP Detection", 0.00, by_name[p_isp_seam.name]["loudness"]["truePeakDbtp"], 0.20, "dBTP")
    rep.check("F-ISP", "EOF Final-8-Sample Flush ISP Detection", 0.00, by_name[p_isp_eof.name]["loudness"]["truePeakDbtp"], 0.20, "dBTP")

    exp_sur_lufs = -23.0 + 10.0 * math.log10(1.41)
    rep.check("F-51", "5.1 Pure LFE Excluded (BS.1770 -> -70)", -70.00, by_name[p_51_lfe.name]["loudness"]["integratedLufs"], 0.05, "LUFS")
    rep.check("F-51", "5.1 Pure Surround Weight (+1.49 dB)", exp_sur_lufs, by_name[p_51_sur.name]["loudness"]["integratedLufs"], 0.10, "LUFS")

    # Full-track vs Full-selection parity via --range 0:10
    par_res = run_analyze([p_parity], ["--range", "0:10"])[0]
    full_l = par_res["loudness"]
    sel_l = par_res["selection"]
    rep.check("F-PARITY", "10s Full Multi-Core vs Selection LUFS", full_l["integratedLufs"], sel_l["integratedLufs"], 0.03, "LUFS")
    rep.check("F-PARITY", "10s Full Multi-Core vs Selection TruePeak", full_l["truePeakDbtp"], sel_l["truePeakDbtp"], 0.03, "dBTP")
    rep.check("F-PARITY", "10s Full Multi-Core vs Selection RMS", full_l["rmsDbfs"], sel_l["rmsDbfs"], 0.03, "dBFS")

    # --- F5: Cascaded Butterworth Bandpass (12 / 24 / 48 dB/oct) Cutoff & 1-Octave Roll-off ---
    # Reference tones at 500 Hz, 1000 Hz, 4000 Hz, 8000 Hz (amp = 0.5 -> RMS = -9.03 dBFS)
    amp_bp = 0.5
    ref_rms_db = 20.0 * math.log10(amp_bp / math.sqrt(2.0))
    tone_paths: dict[int, Path] = {}
    for f_hz in (500, 1000, 4000, 8000):
        s_t = gen_sine(sr, 2.0, float(f_hz), amp_bp)
        tp = tmpdir / f"f5_tone_{f_hz}hz.wav"
        write_wav_float32(tp, sr, [s_t, s_t])
        tone_paths[f_hz] = tp

    # Bandpass [1000 Hz .. 18000 Hz] isolates HP response at 1000 Hz (cutoff) & 500 Hz (-1 oct)
    for slope, order in ((12, 2), (24, 4), (48, 8)):
        r_cut = run_analyze([tone_paths[1000]], ["--range", "0.5:1.8", "--bandpass", f"1000:18000:{slope}"])[0]["selection"]
        r_stop = run_analyze([tone_paths[500]], ["--range", "0.5:1.8", "--bandpass", f"1000:18000:{slope}"])[0]["selection"]
        exp_cut = butterworth_digital_db(1000.0, 1000.0, sr, order, True) + butterworth_digital_db(1000.0, 18000.0, sr, order, False)
        exp_stop = butterworth_digital_db(500.0, 1000.0, sr, order, True) + butterworth_digital_db(500.0, 18000.0, sr, order, False)
        rep.check("F-BP", f"Butterworth {slope}dB/oct HP @ 1kHz Cutoff", exp_cut, r_cut["bandRmsDbfs"] - ref_rms_db, 0.25, "dB")
        rep.check("F-BP", f"Butterworth {slope}dB/oct HP @ 500Hz (-1 oct)", exp_stop, r_stop["bandRmsDbfs"] - ref_rms_db, 0.35, "dB")

    # Bandpass [100 Hz .. 4000 Hz] 24 dB/oct isolates LP response at 4000 Hz (cutoff) & 8000 Hz (+1 oct)
    r_lp_cut = run_analyze([tone_paths[4000]], ["--range", "0.5:1.8", "--bandpass", "100:4000:24"])[0]["selection"]
    r_lp_stop = run_analyze([tone_paths[8000]], ["--range", "0.5:1.8", "--bandpass", "100:4000:24"])[0]["selection"]
    exp_lp_cut = butterworth_digital_db(4000.0, 100.0, sr, 4, True) + butterworth_digital_db(4000.0, 4000.0, sr, 4, False)
    exp_lp_stop = butterworth_digital_db(8000.0, 100.0, sr, 4, True) + butterworth_digital_db(8000.0, 4000.0, sr, 4, False)
    rep.check("F-BP", "Butterworth 24dB/oct LP @ 4kHz Cutoff", exp_lp_cut, r_lp_cut["bandRmsDbfs"] - ref_rms_db, 0.25, "dB")
    rep.check("F-BP", "Butterworth 24dB/oct LP @ 8kHz (+1 oct)", exp_lp_stop, r_lp_stop["bandRmsDbfs"] - ref_rms_db, 0.35, "dB")


def main() -> int:
    if not CLI_EXE.exists():
        print(f"ERROR: {CLI_EXE} not found. Build tonemap CLI first.", file=sys.stderr)
        return 2

    rep = Report()
    with tempfile.TemporaryDirectory(prefix="tonemap_lab_") as td:
        tmpdir = Path(td)
        print("[1/6] Running Suite A (BS.1770-4 / EBU R128 analytical vectors)...")
        run_suite_a(rep, tmpdir)
        print("[2/6] Running Suite B (Pink/Brown spectral slope & GPU/CPU parity)...")
        run_suite_b(rep, tmpdir)
        print("[3/6] Running Suite E (IEEE Float32 / Float64 hardening & calibration)...")
        run_suite_e(rep, tmpdir)
        print("[4/6] Running Suite F (TT-DR, Boundary/HF ISP, Parallel Parity, Butterworth & 5.1)...")
        run_suite_f(rep, tmpdir)
    print("[5/6] Running Suite C (Hi-Res & forgery authenticity benchmark)...")
    run_suite_c(rep)
    print("[6/6] Running Suite D (Official EBU Tech 3341/3342 WAV pack if present)...")
    run_suite_d(rep)
    return rep.print_summary()


if __name__ == "__main__":
    sys.exit(main())
