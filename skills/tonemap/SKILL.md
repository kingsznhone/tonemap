---
name: tonemap
description: >-
  Analyze audio files and render headless spectrograms, precision waveforms, or 2D spectrum slices using the `tonemap` CLI.
  Use when inspecting audio metadata, loudness (LUFS, LRA, true peak, RMS, DR, clipping),
  stereo phase correlation, A-B selection & bandpass metering, Hi-Res/lossless authenticity metrics,
  spectral band balance, or generating spectrogram/waveform/2D-slice PNGs for visual inspection.
---

# Tonemap CLI Skill

Use the `tonemap` CLI to extract structured audio metrics and render spectrogram or waveform images. Interpret all metrics and rendered visuals using your own judgment.

## 1. Check Availability

```bash
tonemap version [--json|--pretty]
```

(`--json` reports the active compute backend and `availableBackends` array: Vulkan discrete/integrated GPUs vs CPU AVX2+FMA/vDSP/PFFFT.)

If `tonemap` is not found in `PATH`, tell the user to install Tonemap (Microsoft Store MSIX auto-registers `tonemap`, or download the standalone CLI from GitHub Releases).

## 2. Commands

Subcommands are required (bare file paths exit with code `2`).

### Fast Metadata Probe (`< 5 ms`, header-only)

```bash
tonemap info <file|dir> [...] [--json|--pretty] [-o <out.json>] [-r]
```

### Full Audio, Selection & Bandpass Mastering Analysis

```bash
tonemap analyze <file|dir> [...] [--stream <index>] [--range <start>:<end>] [--bandpass <lo>:<hi>[:<slope>]] [--json|--pretty] [-o <out.json>] [-r]
```

Key options:
- `--stream <index>`: Select a specific audio stream index in multi-track containers (from `tonemap info`'s `streams[].index`)
- `--range <start>:<end>`: Also audit an A-B time selection in seconds (emits `selection` JSON)
- `--bandpass <lo>:<hi>[:<slope>]`: Apply cascaded Butterworth bandpass (`slope`: `12 | 24 | 48` dB/oct, default `24`) over `--range` (or full track) and emit `bandLufs`, `bandTruePeakDbfs`, `bandRmsDbfs`, `bandEnergyPctBox`, and `bandPhaseCorrelation` inside `selection`

Returns per-file JSON with:
- `meta`: path, title, artist, album, codec, sampleRate, channels, bitDepth, isFloatPcm, bitrate, durationSec, streams
- `loudness`: integratedLufs, loudnessRangeLu (EBU R128 LRA, EBU Tech 3342), maxShortTermLufs, truePeakDbtp, samplePeakDbfs, rmsDbfs, crestDb, drScore, isFloatPcm, clippedSamples, nonfiniteSamples, clippedEvents, clippedTimesSec (up to 32 coalesced timestamps), clippedChannels (`L` | `R` | `L+R` | `M` parallel to `clippedTimesSec`), channels (per-channel `channel`, `truePeakDbtp`, `samplePeakDbfs`, `clippedSamples`)
- `authenticity`: advisory `verdict` (`verified_hires` | `verified_lossless` | `suspect_upsampled` | `suspect_transcode` | `suspect_padded_bits` | `lossy_native` | `low_sample_rate` | `inconclusive`), `isLosslessCodec`, `effectiveBitDepth` / `reportedBitDepth`, `unusedLsbBits`, `bandwidthHz`, `brickwallCutoffHz`, `brickwallDropDb`, `ultrasonicPeakDb`
- `spectralBands`: up to 8 bands (`sub_20_60` through `ultrasonic_20k_plus`, omitting bands above Nyquist) with `avgDb`, `peakDb`, and `sideAvgDb` (omitted on mono tracks)
- `stereo` (stereo tracks): `phaseCorrelation` (global L/R correlation in `[-1, +1]`), `minPhaseCorrelation` (worst active 100 ms block correlation), `lowEndAvgDb`, `lowEndSideAvgDb`, `lowEndSideMinusMidDb` (`20–120 Hz`)
- `selection` (when `--range` or `--bandpass` is passed): `startSec`, `endSec`, `durationSec`, `integratedLufs`, `loudnessRangeLu`, `truePeakDbtp`, `samplePeakDbfs`, `rmsDbfs`, `crestDb`, `drScore`, `bandEnergyPct` (`sub_20_60`, `bass_60_250`, `mid_250_2k`, `high_2k_8k`, `air_8k_20k`), `phaseCorrelation`, `minPhaseCorrelation`, plus bandpass fields (`hasFreqBand`, `bpLowHz`, `bpHighHz`, `bpSlopeDb`, `bandEnergyPctBox`, `bandLufs`, `bandTruePeakDbfs`, `bandRmsDbfs`, `bandPhaseCorrelation`)

### Headless Spectrogram, Waveform & 2D Spectrum Slice PNG Render

```bash
tonemap render <file> -o <out.png> [options]
```

Key options (all optional except `-o`):
- `--mode`: `reassigned` (default) | `wavelet` | `multires` | `stft` | `waveform` (alias `wave`) | `slice` (aliases `2d`, `rta`)
- 2D Spectrum Slice options (`--mode slice`):
  - `--time <sec>` (alias `--at <sec>`): instantaneous RTA 2D cross-section at `<sec>` (draws Mid/Side or L/R curves, Top 1–3 peak pins, and bottom per-frequency `φ` phase strip; `--json` also emits live `meters` and Top 1–5 `peaks` `(hz, db)`)
  - `--start <sec> --end <sec>` (without `--time`): power-averaged 2D spectrum cross-section over an A-B range (or full track if omitted)
  - `--tilt <dB/oct>`: `0–7.5` dB/oct slope compensation pivoted at 1 kHz (e.g. `4.5` for pink-noise flat mastering) with automatic `±3 dB` reference corridor
  - `--scale`: defaults to `log` in slice mode (`log` | `mel` | `linear`)
  - `--channel`: `mono` (Mid + Side on stereo), `stereo_pan` (L + R curves), `left`, `right`, `mid`, `side`
- Waveform-specific options (`--mode waveform`):
  - `--amp <val>`: Y-axis linear ceiling in `(0, 16]` (default: auto `1.05` or float-peak headroom)
  - `--no-clip-markers`: disable red/orange clipping & over-0 dBFS peak/dot highlights (default: on)
  - Automatically renders Peak + adaptive RMS envelope on wide spans and switches to **4× Lanczos-3 sample-accurate curves + clipped flat-top sample dots** on zoomed-in `--start`/`--end` slices (ideal for inspecting clipping transients!)
- Spectrogram-specific options:
  - `--window-size <N>`: `128–32768` (default: auto ~85 ms by sample rate); `--zero-pad`: `1 | 2 | 4 | 8` (up to 262144 FFT)
  - `--window-fn`: `hann` (default) | `hamming` | `blackman_harris` | `kaiser` | `flattop`
  - `--adaptive` / `--adaptive-bias <balanced|transient|frequency>`: Per-LOD zoom-adaptive STFT / Multi-Res windowing
  - `--reassigned-2d` (alias `--2d`) / `--no-reassigned-2d` (alias `--smooth`): toggle 2D time-frequency reassignment (default: **on**, aligned with GUI)
  - `--bpo <48|72|96>`: Wavelet pitch grid density in bins/octave (default `72`)
  - `--wavelet-q <Q>`: Wavelet Q factor `4–48` (default `24`; GUI presets `12 / 16 / 24 / 32 / 48`)
  - `--vqt-gamma <Hz>`: `0–40` (default `12`; Full-Band Dual-Bounded VQT aggressiveness: `0` = Constant-Q, `6` = Mild, `12` = Balanced, `20` = Aggressive)
  - `--backend`: `auto` (default) | `dgpu` | `igpu` | `cpu` (`--cpu` aliases `--backend cpu`)
  - `--scale`: `mel` (default) | `linear` | `log`
  - `--palette`: `inferno` (default) | `magma` | `plasma` | `rx_classic` | `viridis` | `turbo` | `ice` | `sox` | `grayscale`
  - `--floor <dB>` / `--ceiling <dB>` / `--gamma <val>`: default `-110` / `0` / `1.0`
  - `--fmin <Hz>` / `--fmax <Hz>`: frequency slice (default: `0` or `20` for `log`, up to Nyquist)
- Shared options:
  - `--stream <index>`: select a specific audio stream in multi-track video/audio containers (from `tonemap info`)
  - `--channel`: `mono` (default) | `stereo_pan` | `mid` | `side` | `left` | `right` (in waveform mode, `mono`/`stereo_pan` renders dual L/R lanes on stereo files)
  - `--width <px>` / `--height <px>`: default `1280` × `600` (range `128–4096` × `64–2160`)
  - `--start <sec>` / `--end <sec>`: time slice (default: full duration)
  - `--json` / `--pretty`: emit render metadata JSON to stdout

### Launch Desktop GUI (Windows)

```bash
tonemap open [file ...]
```

## 3. Execution Guidelines

- Prefer `--json` (or `--pretty`) for reliable parsing.
- For directories or multi-file batches, write directly to a file with `-o <report.json>` and read that file to avoid stdout truncation.
- Directory scans match 39 audio extensions (`.flac .wav .mp3 .m4a .m4b .aac .adts .opus .ogg .oga .wv .ape .tak .tta .shn .mpc .dsf .dff .aiff .aif .aifc .caf .w64 .rf64 .au .snd .alac .ac3 .eac3 .dts .thd .mlp .mp2 .m2a .wma .amr .oma .ra .mka`) plus 7 video containers (`.mkv .mp4 .mov .webm .avi .m4v .ts`); add `-r` for subdirectories.
- When visual evidence helps, render a focused spectrogram crop (`--start`/`--end`/`--fmin`/`--fmax`), a 2D spectrum cross-section (`--mode slice --time <sec> --tilt 4.5 --json`), or inspect a clipped transient directly with `--mode waveform --start <t-0.005> --end <t+0.005>`.
- Treat `authenticity.verdict` as advisory alongside raw numbers and rendered visuals.
- Exit codes: `0` = ok, `1` = runtime/file error, `2` = invalid arguments.
