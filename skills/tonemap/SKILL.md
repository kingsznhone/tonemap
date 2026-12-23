---
name: tonemap
description: >-
  Analyze audio files and render headless spectrograms using the `tonemap` CLI.
  Use when inspecting audio metadata, loudness (LUFS, true peak, DR, clipping),
  Hi-Res/lossless authenticity metrics, spectral band balance, stereo low-end
  M/S balance, or generating spectrogram PNGs for visual inspection.
---

# Tonemap CLI Skill

Use the `tonemap` CLI to extract structured audio metrics and render spectrogram images. Interpret all metrics and rendered visuals using your own judgment.

## 1. Check Availability

```bash
tonemap version [--json|--pretty]
```

(`--json` also reports the auto-probed compute backend: Vulkan discrete/integrated GPU vs CPU AVX2+FMA/vDSP/PFFFT.)

If `tonemap` is not found in `PATH`, tell the user to install Tonemap (Microsoft Store MSIX auto-registers `tonemap`, or download the standalone CLI from GitHub Releases).

## 2. Commands

Subcommands are required (bare file paths exit with code `2`).

### Fast Metadata Probe (`< 5 ms`, header-only)

```bash
tonemap info <file|dir> [...] [--json|--pretty] [-o <out.json>] [-r]
```

### Full Audio & Mastering Analysis

```bash
tonemap analyze <file|dir> [...] [--json|--pretty] [-o <out.json>] [-r]
```

Returns per-file JSON with:
- `meta`: path, title, artist, album, codec, sampleRate, channels, bitDepth, bitrate, durationSec, streams
- `loudness`: integratedLufs, loudnessRangeLu (EBU R128 LRA), maxShortTermLufs, truePeakDbtp, drScore, clippedSamples, clippedEvents, clippedTimesSec (up to 32 coalesced timestamps), clippedChannels (`L` | `R` | `L+R` | `M` parallel to `clippedTimesSec`), channels (per-channel `channel`, `truePeakDbtp`, `samplePeakDbfs`, `clippedSamples`)
- `authenticity`: advisory `verdict` (`verified_hires` | `verified_lossless` | `suspect_upsampled` | `suspect_transcode` | `suspect_padded_bits` | `lossy_native` | `low_sample_rate` | `inconclusive`), `isLosslessCodec`, `effectiveBitDepth` / `reportedBitDepth`, `unusedLsbBits`, `bandwidthHz`, `brickwallCutoffHz`, `brickwallDropDb`, `ultrasonicPeakDb`
- `spectralBands`: up to 8 bands (`sub_20_60` through `ultrasonic_20k_plus`, omitting bands above Nyquist) with `avgDb`, `peakDb`, and `sideAvgDb` (omitted on mono tracks)
- `stereo` (stereo tracks): `lowEndAvgDb`, `lowEndSideAvgDb`, `lowEndSideMinusMidDb` (`20–120 Hz`)

### Headless Spectrogram PNG Render

```bash
tonemap render <file> -o <out.png> [options]
```

Key options (all optional except `-o`):
- `--mode`: `reassigned` (default) | `wavelet` | `multires` | `stft`
- `--window-size <N>`: `128–32768` (default: auto ~85 ms by sample rate); `--zero-pad`: `1 | 2 | 4 | 8` (up to 262144 FFT)
- `--adaptive` / `--adaptive-bias <balanced|transient|frequency>`: Per-LOD zoom-adaptive STFT / Multi-Res windowing
- `--reassigned-2d` (alias `--2d`) / `--no-reassigned-2d` (alias `--smooth`): toggle 2D time-frequency reassignment (default: **on**, aligned with GUI v1.1.0)
- `--bpo <48|72|96>`: Wavelet pitch grid density in bins/octave (default `72`)
- `--wavelet-q <Q>`: Wavelet Q factor `4–48` (default `24`; GUI presets `12 / 16 / 24 / 32 / 48`)
- `--vqt-gamma <Hz>`: `0–40` (default `12`; Full-Band Dual-Bounded VQT aggressiveness: `0` = Constant-Q, `6` = Mild, `12` = Balanced, `20` = Aggressive)
- `--cpu`: force CPU FFT backend (AVX2+FMA / vDSP / PFFFT; skip Vulkan GPU auto-probe)
- `--scale`: `mel` (default) | `linear` | `log`
- `--palette`: `inferno` (default) | `magma` | `plasma` | `rx_classic` | `viridis` | `turbo` | `ice` | `sox` | `grayscale`
- `--channel`: `mono` (default) | `stereo_pan` | `mid` | `side` | `left` | `right`
- `--width <px>` / `--height <px>`: default `1280` × `600` (range `128–4096` × `64–2160`)
- `--floor <dB>` / `--ceiling <dB>` / `--gamma <val>`: default `-110` / `0` / `1.0`
- `--start <sec>` / `--end <sec>`: time slice (default: full duration)
- `--fmin <Hz>` / `--fmax <Hz>`: frequency slice (default: `0` or `20` for `log`, up to Nyquist)
- `--json` / `--pretty`: emit render metadata JSON to stdout

### Launch Desktop GUI (Windows)

```bash
tonemap open [file ...]
```

## 3. Execution Guidelines

- Prefer `--json` (or `--pretty`) for reliable parsing.
- For directories or multi-file batches, write directly to a file with `-o <report.json>` and read that file to avoid stdout truncation.
- Directory scans match 39 audio extensions (`.flac .wav .mp3 .m4a .m4b .aac .adts .opus .ogg .oga .wv .ape .tak .tta .shn .mpc .dsf .dff .aiff .aif .aifc .caf .w64 .rf64 .au .snd .alac .ac3 .eac3 .dts .thd .mlp .mp2 .m2a .wma .amr .oma .ra .mka`); add `-r` for subdirectories.
- When visual evidence helps, render a focused PNG crop (time/frequency/mode/channel) with `tonemap render` and inspect the image directly.
- Treat `authenticity.verdict` as advisory alongside raw numbers and spectrogram visuals.
- Exit codes: `0` = ok, `1` = runtime/file error, `2` = invalid arguments.
