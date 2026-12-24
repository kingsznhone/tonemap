#!/usr/bin/env python3
"""
Generates a compact (< 500 KB total), deterministic, copyright-free suite of weird audio
formats, container edge cases, and extreme DSP signals under tests/fixtures/weird_audio/
for Git-tracked CI regression testing.

Usage:
    python scripts/generate_weird_fixtures.py
"""

from __future__ import annotations

import math
import os
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

TWO_PI = 2.0 * math.pi
REPO_ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = REPO_ROOT / "tests" / "fixtures" / "weird_audio"


def find_ffmpeg() -> str:
    found = shutil.which("ffmpeg")
    if found:
        return found
    for cand in [
        r"D:\FFMPEG\Bin\ffmpeg.exe",
        r"C:\ffmpeg\bin\ffmpeg.exe",
    ]:
        if os.path.isfile(cand):
            return cand
    raise RuntimeError("ffmpeg executable not found on PATH or standard locations")


def write_wav_pcm16(path: Path, sr: int, channels_data: list[list[float]]) -> None:
    ch = len(channels_data)
    n = len(channels_data[0])
    block_align = ch * 2
    data_bytes = n * block_align
    buf = bytearray()
    buf += struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_bytes,
        b"WAVE",
        b"fmt ",
        16,
        1,
        ch,
        sr,
        sr * block_align,
        block_align,
        16,
        b"data",
        data_bytes,
    )
    interleaved = bytearray(data_bytes)
    pos = 0
    for i in range(n):
        for c in range(ch):
            s = max(-1.0, min(1.0, channels_data[c][i]))
            v = int(round(s * 32767.0))
            v = max(-32768, min(32767, v))
            struct.pack_into("<h", interleaved, pos, v)
            pos += 2
    buf += interleaved
    path.write_bytes(buf)


def write_wav_pcm24(path: Path, sr: int, channels_data: list[list[float]]) -> None:
    ch = len(channels_data)
    n = len(channels_data[0])
    block_align = ch * 3
    data_bytes = n * block_align
    buf = bytearray()
    buf += struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_bytes,
        b"WAVE",
        b"fmt ",
        16,
        1,
        ch,
        sr,
        sr * block_align,
        block_align,
        24,
        b"data",
        data_bytes,
    )
    interleaved = bytearray(data_bytes)
    pos = 0
    for i in range(n):
        for c in range(ch):
            s = max(-1.0, min(1.0, channels_data[c][i]))
            v = int(round(s * 8388607.0))
            v = max(-8388608, min(8388607, v))
            b = v.to_bytes(3, "little", signed=True)
            interleaved[pos : pos + 3] = b
            pos += 3
    buf += interleaved
    path.write_bytes(buf)


def write_wav_float(path: Path, sr: int, bit_depth: int, channels_data: list[list[float]]) -> None:
    assert bit_depth in (32, 64)
    ch = len(channels_data)
    n = len(channels_data[0])
    bps = bit_depth // 8
    block_align = ch * bps
    data_bytes = n * block_align
    buf = bytearray()
    buf += struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_bytes,
        b"WAVE",
        b"fmt ",
        16,
        3,  # IEEE float
        ch,
        sr,
        sr * block_align,
        block_align,
        bit_depth,
        b"data",
        data_bytes,
    )
    fmt = "<f" if bit_depth == 32 else "<d"
    interleaved = bytearray(data_bytes)
    pos = 0
    for i in range(n):
        for c in range(ch):
            struct.pack_into(fmt, interleaved, pos, channels_data[c][i])
            pos += bps
    buf += interleaved
    path.write_bytes(buf)


def run_ffmpeg(ffmpeg: str, args: list[str]) -> None:
    cmd = [ffmpeg, "-y", "-hide_banner", "-loglevel", "error"] + args
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"ffmpeg failed ({' '.join(cmd)}):\n{res.stderr}")


def fade_env(i: int, total_active: int, fade_samples: int) -> float:
    if i >= total_active:
        return 0.0
    if i < fade_samples:
        return 0.5 * (1.0 - math.cos(math.pi * i / fade_samples))
    rem = total_active - 1 - i
    if rem < fade_samples:
        return 0.5 * (1.0 - math.cos(math.pi * rem / fade_samples))
    return 1.0


def main() -> None:
    ffmpeg = find_ffmpeg()
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)

        # 01: VBR MP3 (44.1 kHz stereo, 2.2s multi-tone + 0.9s pure silence tail)
        sr = 44100
        n_act = int(2.2 * sr)
        n_tot = int(3.1 * sr) + 17
        l = [0.0] * n_tot
        r = [0.0] * n_tot
        for i in range(n_act):
            t = i / sr
            env = fade_env(i, n_act, 441)
            l[i] = env * (0.35 * math.sin(TWO_PI * 110.0 * t) + 0.30 * math.sin(TWO_PI * 880.0 * t))
            r[i] = env * (0.35 * math.sin(TWO_PI * 110.0 * t) + 0.30 * math.sin(TWO_PI * 1320.0 * t))
        src = tmp / "01.wav"
        write_wav_pcm16(src, sr, [l, r])
        run_ffmpeg(ffmpeg, ["-i", str(src), "-c:a", "libmp3lame", "-q:a", "5", str(OUT_DIR / "01_mp3_vbr_odd_tail.mp3")])

        # 02: AAC-LC in M4A (48 kHz stereo, 1.8s chirp + 0.8s silence tail)
        sr = 48000
        n_act = int(1.8 * sr)
        n_tot = int(2.6 * sr) + 11
        l = [0.0] * n_tot
        r = [0.0] * n_tot
        for i in range(n_act):
            t = i / sr
            env = fade_env(i, n_act, 480)
            ph = TWO_PI * (200.0 * t + 600.0 * t * t)
            l[i] = env * 0.45 * math.sin(ph)
            r[i] = env * 0.45 * math.sin(ph + 0.4)
        src = tmp / "02.wav"
        write_wav_pcm16(src, sr, [l, r])
        run_ffmpeg(ffmpeg, ["-i", str(src), "-c:a", "aac", "-b:a", "96k", str(OUT_DIR / "02_aac_m4a_silence_tail.m4a")])

        # 03: Opus in Ogg (48 kHz stereo, 1.8s L/R panned tones + 0.8s silence tail)
        sr = 48000
        n_act = int(1.8 * sr)
        n_tot = int(2.6 * sr)
        l = [0.0] * n_tot
        r = [0.0] * n_tot
        for i in range(n_act):
            t = i / sr
            env = fade_env(i, n_act, 480)
            l[i] = env * 0.45 * math.sin(TWO_PI * 330.0 * t)
            r[i] = env * 0.45 * math.sin(TWO_PI * 1980.0 * t)
        src = tmp / "03.wav"
        write_wav_pcm16(src, sr, [l, r])
        run_ffmpeg(ffmpeg, ["-i", str(src), "-c:a", "libopus", "-b:a", "64k", str(OUT_DIR / "03_opus_48k_ogg_sweep.opus")])

        # 04: Mono Ogg Vorbis (44.1 kHz 1ch, 1.8s harmonics + 0.7s silence tail)
        sr = 44100
        n_act = int(1.8 * sr)
        n_tot = int(2.5 * sr)
        m = [0.0] * n_tot
        for i in range(n_act):
            t = i / sr
            env = fade_env(i, n_act, 441)
            m[i] = env * (0.4 * math.sin(TWO_PI * 220.0 * t) + 0.25 * math.sin(TWO_PI * 660.0 * t))
        src = tmp / "04.wav"
        write_wav_pcm16(src, sr, [m])
        run_ffmpeg(ffmpeg, ["-i", str(src), "-c:a", "libvorbis", "-q:a", "3", str(OUT_DIR / "04_vorbis_mono_q3.ogg")])

        # 05: 24-bit / 96 kHz Hi-Res FLAC (0.9s tone + 32 kHz ultrasonic + 0.4s silence tail)
        sr = 96000
        n_act = int(0.9 * sr)
        n_tot = int(1.3 * sr) + 7
        l = [0.0] * n_tot
        r = [0.0] * n_tot
        for i in range(n_act):
            t = i / sr
            env = fade_env(i, n_act, 960)
            s = env * (0.35 * math.sin(TWO_PI * 1000.0 * t) + 0.08 * math.sin(TWO_PI * 32000.0 * t))
            l[i] = s
            r[i] = s
        src = tmp / "05.wav"
        write_wav_pcm24(src, sr, [l, r])
        run_ffmpeg(
            ffmpeg,
            ["-i", str(src), "-c:a", "flac", "-compression_level", "8", "-sample_fmt", "s32", "-bits_per_raw_sample", "24",
             str(OUT_DIR / "05_flac_24bit_96k_ultrasonic.flac")],
        )

        # 06: 32-bit IEEE float WAV (+3.5 dBFS over-0dBFS + 4 NaN/Inf poison samples + silence tail)
        sr = 48000
        n_act = int(0.25 * sr)
        n_tot = int(0.40 * sr)
        amp_hot = 10.0 ** (3.5 / 20.0)
        m = [0.0] * n_tot
        for i in range(n_act):
            t = i / sr
            env = fade_env(i, n_act, 240)
            m[i] = env * amp_hot * math.sin(TWO_PI * 1000.0 * t)
        m[2000] = float("nan")
        m[4000] = float("inf")
        m[6000] = float("-inf")
        m[8000] = float("nan")
        write_wav_float(OUT_DIR / "06_wav_f32_over0db_nan_inf.wav", sr, 32, [m])

        # 07: 64-bit IEEE double WAV (-40 dBFS 1 kHz sine + silence tail)
        sr = 48000
        n_act = int(0.15 * sr)
        n_tot = int(0.25 * sr)
        amp_q = 10.0 ** (-40.0 / 20.0)
        m = [0.0] * n_tot
        for i in range(n_act):
            t = i / sr
            env = fade_env(i, n_act, 160)
            m[i] = env * amp_q * math.sin(TWO_PI * 1000.0 * t)
        write_wav_float(OUT_DIR / "07_wav_f64_64bit_quiet.wav", sr, 64, [m])

        # 08: 5.1 6-channel WAV (16 kHz, 0.5s active + 0.15s silence, distinct pitch per channel)
        sr = 16000
        n_act = int(0.50 * sr)
        n_tot = int(0.65 * sr)
        freqs = [220.0, 330.0, 440.0, 60.0, 660.0, 880.0]
        chs = []
        for f_hz in freqs:
            c = [0.0] * n_tot
            for i in range(n_act):
                env = fade_env(i, n_act, 160)
                c[i] = env * 0.25 * math.sin(TWO_PI * f_hz * (i / sr))
            chs.append(c)
        write_wav_pcm16(OUT_DIR / "08_wav_51_surround_6ch.wav", sr, chs)

        # 09: 8 kHz low sample rate mono WAV (DC offset + sharp impulse + tone + silence tail)
        sr = 8000
        n_act = int(0.75 * sr)
        n_tot = int(1.25 * sr)
        m = [0.0] * n_tot
        for i in range(n_act):
            env = fade_env(i, n_act, 80)
            m[i] = env * (0.12 + 0.35 * math.sin(TWO_PI * 500.0 * (i / sr)))
        m[int(0.40 * sr)] = 0.95  # single-sample impulse
        write_wav_pcm16(OUT_DIR / "09_wav_8khz_dc_impulse.wav", sr, [m])

        # 10: Dual-audio MKV with non-zero start_time offset (stream 0: 440Hz stereo AAC, stream 1: 1000Hz mono Opus)
        sr = 48000
        n_act = int(1.0 * sr)
        n_tot = int(1.5 * sr)
        s0_l = [fade_env(i, n_act, 480) * 0.4 * math.sin(TWO_PI * 440.0 * i / sr) for i in range(n_tot)]
        s0_r = [fade_env(i, n_act, 480) * 0.4 * math.sin(TWO_PI * 554.37 * i / sr) for i in range(n_tot)]
        s1_m = [fade_env(i, n_act, 480) * 0.4 * math.sin(TWO_PI * 1000.0 * i / sr) for i in range(n_tot)]
        w0 = tmp / "10_s0.wav"
        w1 = tmp / "10_s1.wav"
        write_wav_pcm16(w0, sr, [s0_l, s0_r])
        write_wav_pcm16(w1, sr, [s1_m])
        run_ffmpeg(
            ffmpeg,
            [
                "-i", str(w0),
                "-i", str(w1),
                "-map", "0:a:0",
                "-map", "1:a:0",
                "-c:a:0", "aac", "-b:a:0", "64k",
                "-c:a:1", "libopus", "-b:a:1", "48k",
                "-metadata:s:a:0", "language=eng", "-metadata:s:a:0", "title=Main Stereo",
                "-metadata:s:a:1", "language=jpn", "-metadata:s:a:1", "title=Alt Mono",
                "-output_ts_offset", "1.5",
                str(OUT_DIR / "10_mkv_dual_audio_offset.mkv"),
            ],
        )

        # 11: Ultra-short 50 ms WAV (48 kHz mono -> tiny tile widths 1..4)
        sr = 48000
        n_tot = 2400
        m = [fade_env(i, n_tot, 120) * 0.5 * math.sin(TWO_PI * 1000.0 * i / sr) for i in range(n_tot)]
        write_wav_pcm16(OUT_DIR / "11_wav_ultrashort_50ms.wav", sr, [m])

        # 12: Exact 57.6 s @ 44.1 kHz (2,540,160 samples) odd-batch Wavelet LOD 1 stress fixture in tiny FLAC:
        #     [0..44s) pure zero (compresses to ~2 KB), [44..54s) loud multi-tone (fills tile 6 + start of tile 7),
        #     [54..57.6s] pure zero (tile 7 odd width=385, sub_frames=3, virtual_width=1155!).
        sr = 44100
        n_tot = 2540160
        t_on = 44 * sr
        t_off = 54 * sr
        m = [0.0] * n_tot
        for i in range(t_on, t_off):
            t = i / sr
            env = fade_env(i - t_on, t_off - t_on, 441)
            m[i] = env * (
                0.35 * math.sin(TWO_PI * 90.0 * t)
                + 0.35 * math.sin(TWO_PI * 260.0 * t)
                + 0.25 * math.sin(TWO_PI * 720.0 * t)
            )
        src = tmp / "12.wav"
        write_wav_pcm16(src, sr, [m])
        run_ffmpeg(
            ffmpeg,
            ["-i", str(src), "-c:a", "flac", "-compression_level", "8", str(OUT_DIR / "12_flac_odd_lod1_57s6.flac")],
        )

    total = 0
    print("Generated weird audio fixtures:")
    for p in sorted(OUT_DIR.iterdir()):
        sz = p.stat().st_size
        total += sz
        print(f"  {p.name:38s} {sz / 1024:7.1f} KB")
    print(f"Total: {total / 1024:.1f} KB ({len(list(OUT_DIR.iterdir()))} files)")


if __name__ == "__main__":
    main()
