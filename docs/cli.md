# Tonemap CLI Guide

**English** &nbsp;|&nbsp; [简体中文](./cli.zh-CN.md)

`tonemap` is Tonemap's native command-line acoustic engine (C++20 + FFmpeg + Vulkan Compute / AVX2+FMA & vDSP & PFFFT + libpng), sharing the exact same DSP and mastering core as the desktop application. It is designed for **batch scripts, CI audio quality checks, headless spectrogram rendering, and AI Agent automation**.

---

## 1. Installation & Setup

| Distribution | CLI Binary | PATH Setup |
| :--- | :--- | :--- |
| **Microsoft Store** | `tonemap` | Automatically registered in user `PATH` upon installation |
| **Windows Portable (GitHub Releases)** | `tonemap-<ver>-win64-cli.exe` | Zero external DLLs; rename to `tonemap.exe` and add to `PATH` |
| **Linux x64 Tarball (GitHub Releases)** | `tonemap` | Extract and add to `PATH` or symlink to `/usr/local/bin/tonemap` |

Verify installation and inspect the auto-probed compute backend:

```bash
tonemap version
# Example output: Tonemap 1.3.1

tonemap version --pretty
```

```json
{
  "version": "1.3.1",
  "backend": {
    "kind": "vulkan_discrete",
    "device": "NVIDIA GeForce RTX 4080",
    "apiVersion": "1.3.289"
  }
}
```

> `backend.kind` is one of `vulkan_discrete`, `vulkan_integrated`, or `cpu` (AVX2+FMA / vDSP / PFFFT fallback). Software renderers (such as `llvmpipe`) are always filtered out.

---

## 2. Commands & Conventions

`tonemap` enforces **strict subcommands** (bare file paths without a subcommand exit with code `2`):

```text
tonemap <command> [options] <arguments>
```

| Subcommand | Purpose | Typical Runtime |
| :--- | :--- | :--- |
| `analyze` | Full mastering audit: loudness (LUFS, EBU R128 LRA), 8× true peak, per-channel peaks & clips, DR, clipping timestamps & channels, Hi-Res/lossless check, 8-band spectral stats, low-end Mid/Side balance | ~50–500 ms / track |
| `info` | Fast header-only container and stream metadata probe (no PCM decode) | `< 5 ms` / track |
| `render` | Headless spectrogram PNG renderer (`libpng`, 4 engines / 2D reassignment ON by default / 3 scales / 9 palettes / 6 channel modes / time & frequency crops) | ~0.3–1.5 s / image |
| `open` | Launch the desktop GUI (`tonemap-gui`) from the terminal on Windows | Instant |
| `skill` | Print or export the bundled official Agent Skill (`SKILL.md`) offline | `< 1 ms` |
| `version` | Print version string, or version + auto-probed compute backend with `--json` / `--pretty` (aliases: `--version` / `-V`) | `< 1 ms` |
| `help` | Show full usage help (aliases: `--help` / `-h`) | `< 1 ms` |

### Exit Codes

| Code | Meaning |
| :---: | :--- |
| `0` | All operations succeeded (including `help` / `version` / bare `tonemap`) |
| `1` | Runtime error (file unreadable/undecodable, empty directory, output write error, or partial batch failure) |
| `2` | Invalid command-line arguments (unknown command/flag, missing required option or value) |

Error payload conventions:
- In `info` / `analyze` batch runs, failed files appear in `results[]` as `{ "ok": false, "path": "...", "error": "..." }` and the process exits with code `1`.
- On failure, `render --json` emits `{ "ok": false, "error": "..." }` and exits with code `1`.

### Supported Directory Scan Extensions

When given a directory, `info` and `analyze` automatically match these 39 audio extensions (case-insensitive):

`.flac` `.wav` `.mp3` `.m4a` `.m4b` `.aac` `.adts` `.opus` `.ogg` `.oga` `.wv` `.ape` `.tak` `.tta` `.shn` `.mpc` `.dsf` `.dff` `.aiff` `.aif` `.aifc` `.caf` `.w64` `.rf64` `.au` `.snd` `.alac` `.ac3` `.eac3` `.dts` `.thd` `.mlp` `.mp2` `.m2a` `.wma` `.amr` `.oma` `.ra` `.mka`

---

## 3. Subcommand Reference

### 3.1 `tonemap info` — Fast Metadata Probe

Inspects container and stream headers without decoding PCM samples, ideal for indexing large libraries.

```text
tonemap info <file|dir> [...] [options]
```

**Options:**

| Option | Description |
| :--- | :--- |
| `--json` | Emit compact single-line JSON |
| `--pretty` | Emit 2-space indented JSON (implies `--json`) |
| `-o, --output <path>` | Write output directly to a UTF-8 file (auto-creates parent dirs; prevents stdout truncation) |
| `-r, --recursive` | Recursively scan subdirectories |

**Examples:**

```bash
# Human-readable probe
tonemap info track.flac

# Recursive album inventory to JSON file
tonemap info ./album -r --pretty -o inventory.json
```

**JSON Output Schema:**

```json
{
  "version": "1.3.1",
  "command": "info",
  "count": 1,
  "results": [
    {
      "ok": true,
      "elapsedMs": 2.49,
      "meta": {
        "path": "D:\\audio\\Studio_Master_96kHz.flac",
        "title": "Studio Master 96kHz",
        "artist": "Tonemap Audio Lab",
        "album": "Reference Suite",
        "codec": "flac",
        "sampleRate": 96000,
        "channels": 2,
        "bitDepth": 24,
        "bitrate": 3149000,
        "durationSec": 254.52,
        "streams": [
          {
            "index": 0,
            "codec": "flac",
            "sampleRate": 96000,
            "channels": 2,
            "bitDepth": 24,
            "bitrate": 3149000,
            "language": "",
            "title": ""
          }
        ]
      }
    }
  ]
}
```

---

### 3.2 `tonemap analyze` — Mastering Audit & Lossless Authenticity

Performs a single-pass full-track decode and acoustic audit, reporting EBU R128 loudness & Loudness Range (LRA), 8× oversampled 24-tap Kaiser true peak, per-channel peaks & clipping, dynamic range, channel-labeled clipping timestamps, advisory Hi-Res/lossless authenticity, 8-band spectral statistics, and `< 120 Hz` stereo Mid/Side balance.

```text
tonemap analyze <file|dir> [...] [options]
```

**Options:** Same as `info` (`--json`, `--pretty`, `-o/--output <path>`, `-r/--recursive`), plus optional selection / bandpass audit flags:

| Option | Description |
| :--- | :--- |
| `--stream <index>` | Select a specific audio stream index in multi-track containers (from `tonemap info`'s `streams[].index`) |
| `--range <start>:<end>` | Also audit an A-B time selection in seconds (adds `selection` object with `crestDb` and 5-band `bandEnergyPct` in JSON output) |
| `--bandpass <lo>:<hi>[:<slope>]` | Apply cascaded Butterworth bandpass (`slope`: `12` / `24` / `48` dB/oct, default `24`) over `--range` (or full track) and report `bandLufs`, `bandTruePeakDbfs`, `bandRmsDbfs`, and `bandPhaseCorrelation` inside `selection` |

**Examples:**

```bash
# Human-readable summary for one track
tonemap analyze master.wav

# Batch audit an entire folder to a structured JSON report (recommended for scripts & AI Agents)
tonemap analyze ./masters -r --pretty -o report.json
```

**JSON Output Schema (`results[i]`):**

```json
{
  "ok": true,
  "elapsedMs": 142.35,
  "meta": { "...": "same as info" },
  "loudness": {
    "integratedLufs": -9.92,
    "loudnessRangeLu": 6.45,
    "maxShortTermLufs": -7.8,
    "truePeakDbtp": 0.05,
    "samplePeakDbfs": 0.0,
    "rmsDbfs": -12.41,
    "crestDb": 12.41,
    "drScore": 8.33,
    "isFloatPcm": false,
    "clippedSamples": 19,
    "nonfiniteSamples": 0,
    "clippedEvents": 17,
    "clippedTimesSec": [48.125, 62.41],
    "clippedChannels": ["L", "L+R"],
    "channels": [
      { "channel": "L", "truePeakDbtp": 0.05, "samplePeakDbfs": 0.0, "clippedSamples": 14 },
      { "channel": "R", "truePeakDbtp": -0.12, "samplePeakDbfs": -0.15, "clippedSamples": 5 }
    ]
  },
  "authenticity": {
    "verdict": "verified_hires",
    "isLosslessCodec": true,
    "reportedBitDepth": 24,
    "effectiveBitDepth": 24,
    "unusedLsbBits": 0,
    "bandwidthHz": 47300.0,
    "brickwallCutoffHz": 0.0,
    "brickwallDropDb": 0.0,
    "ultrasonicPeakDb": -61.73
  },
  "spectralBands": {
    "sub_20_60":           { "avgDb": -28.4, "peakDb": -11.2, "sideAvgDb": -44.1 },
    "bass_60_250":         { "avgDb": -24.1, "peakDb":  -8.9, "sideAvgDb": -35.0 },
    "low_mid_250_500":     { "avgDb": -26.7, "peakDb": -10.5, "sideAvgDb": -32.2 },
    "mid_500_2k":          { "avgDb": -25.9, "peakDb":  -9.8, "sideAvgDb": -30.1 },
    "upper_mid_2k_4k":     { "avgDb": -29.3, "peakDb": -12.1, "sideAvgDb": -33.4 },
    "presence_4k_6k":      { "avgDb": -31.8, "peakDb": -14.0, "sideAvgDb": -35.8 },
    "brilliance_6k_20k":   { "avgDb": -38.5, "peakDb": -17.3, "sideAvgDb": -41.2 },
    "ultrasonic_20k_plus": { "avgDb": -68.9, "peakDb": -61.7, "sideAvgDb": -71.5 }
  },
  "stereo": {
    "phaseCorrelation": 0.854,
    "minPhaseCorrelation": 0.218,
    "lowEndAvgDb": -26.2,
    "lowEndSideAvgDb": -40.5,
    "lowEndSideMinusMidDb": -14.3
  }
}
```

> **Notes:**
> - `loudness.loudnessRangeLu` follows **EBU Tech 3342** (validated within `±0.02 LU` on broadcast clips and `0.00 LU` on 5 / 10 / 15 / 20 LU reference vectors).
> - `loudness.clippedTimesSec` lists 100 ms coalesced clipping event timestamps (in seconds), capped at the first `32` events per file to keep payloads compact; the total count is in `clippedEvents`. `loudness.clippedChannels` is a parallel array tagging each event as `"L"`, `"R"`, `"L+R"`, or `"M"`.
> - `loudness.channels` reports per-channel `truePeakDbtp`, `samplePeakDbfs`, and `clippedSamples` (`"M"` for mono, `"L"`/`"R"` for stereo, `"ch1"`..`"chN"` for multichannel).
> - `spectralBands` automatically omits bands above the Nyquist frequency (e.g., 44.1 kHz tracks omit `ultrasonic_20k_plus`). Mono tracks omit `sideAvgDb` and `stereo`.

**`authenticity.verdict` Values:**

| Verdict | Advisory Meaning |
| :--- | :--- |
| `verified_hires` | Likely true Hi-Res (lossless codec, high sample rate, valid content above 20 kHz) |
| `verified_lossless` | Likely true CD lossless (`≥ 44.1 kHz` lossless codec, full bandwidth without lossy brickwall cutoff) |
| `suspect_upsampled` | Suspect upsampled Hi-Res (high sample rate container with sharp cutoff near CD/lower bands) |
| `suspect_transcode` | Suspect lossy-to-lossless transcode (lossless container exhibiting MP3/AAC-like brickwall shelf) |
| `suspect_padded_bits` | Suspect padded 24-bit (declared 24-bit with zero-filled LSB quantization grid, effective 16-bit) |
| `lossy_native` | Native lossy codec (MP3 / AAC / Opus / Ogg, etc.) |
| `low_sample_rate` | Narrowband low sample rate (`< 44.1 kHz`, lossless authenticity check not applicable) |
| `inconclusive` | Silent or too short to classify reliably |

---

### 3.3 `tonemap render` — Headless Spectrogram, Waveform & 2D Slice PNG Renderer

Renders `libpng`-compressed RGB24 spectrogram, precision time-domain waveform, or 2D spectrum cross-section images directly from the native engine with no GUI window required (spectrogram mode automatically accelerates on hardware Vulkan Discrete/Integrated GPUs when present — verified at **0.00 pixel MAE** against the CPU FFT backend — with seamless CPU fallback or explicit `--backend auto|dgpu|igpu|cpu` override).

```text
tonemap render <file> -o <out.png> [options]
```

**Options:**

| Option | Values / Range | Default | Description |
| :--- | :--- | :--- | :--- |
| `-o, --output <png>` | File path | **Required** | Output PNG path (auto-creates parent dirs) |
| `--stream <index>` | Integer stream index | Auto (default stream) | Select a specific audio stream in multi-track containers (`tonemap info`) |
| `--mode <name>` | `reassigned` (`sswt`) \| `wavelet` \| `multires` \| `stft` \| `waveform` (`wave`) \| `slice` (`2d`, `rta`) | `reassigned` | Time-frequency transform engine, time-domain waveform, or 2D spectrum cross-section |
| `--time <sec>` | `≥ 0` (alias `--at`) | — | Instantaneous timestamp for `--mode slice` (emits `φ` phase strip + live `meters` + `peaks`; omit and pass `--start`/`--end` for A-B averaged 2D slice) |
| `--tilt <dB/oct>` | `0` – `7.5` | `0` | 2D slice slope compensation pivoted at 1 kHz (auto-draws `±3 dB` reference target corridor when `> 0`) |
| `--amp <val>` | `(0, 16]` linear ceiling | Auto (`1.05` / float headroom) | Waveform Y-axis amplitude ceiling (`--mode waveform`) |
| `--no-clip-markers` | Flag | Off | Disable red/orange clipping & over-0 dBFS peak/dot highlights in waveform mode |
| `--window-size <N>` | Power of two `128` – `32768` (alias `--fft-size`) | Auto (~85 ms by sample rate) | Nominal STFT / 3-band Multi-Res window size |
| `--zero-pad <N>` | `1` \| `2` \| `4` \| `8` | `1` | STFT / Multi-Res zero-padding factor (up to 262144 FFT via compact 2048-row Mel tiles) |
| `--window-fn <name>` | `hann` \| `hamming` \| `blackman_harris` (`bh`) \| `kaiser` \| `flattop` | `hann` | STFT / Multi-Res analysis window function |
| `--adaptive` | Flag | Off | Enable Per-LOD zoom-adaptive STFT / Multi-Res window sizing |
| `--adaptive-bias <mode>` | `balanced` \| `transient` \| `frequency` | `balanced` | Adaptive priority (`transient`: ÷2, `frequency`: ×2; implies `--adaptive`) |
| `--reassigned-2d` | Flag (alias `--2d`) | **On** | Enable symmetric 2D time-frequency reassignment for Wavelet / STFT / Multi-Res (default ON in v1.1.0, aligned with GUI) |
| `--no-reassigned-2d` | Flag (alias `--smooth`) | Off | Disable 2D reassignment (fall back to 1D SSWT, Smooth Morlet, or classic STFT/Multi-Res) |
| `--bpo <N>` | `48` \| `72` \| `96` (alias `--wavelet-bpo`) | `72` | Wavelet pitch grid density in bins per octave |
| `--wavelet-q <Q>` | `4` – `48` | `24` | Wavelet Q factor (GUI presets: `12 / 16 / 24 / 32 / 48`) |
| `--vqt-gamma <Hz>` | `0` – `40` | `12` | Full-band dual-bounded VQT aggressiveness (`0` = Off / Constant-Q, `6` = Mild, `12` = Balanced, `20` = Aggressive) |
| `--backend <name>` | `auto` \| `dgpu` \| `igpu` \| `cpu` | `auto` | Select compute backend (`dgpu` = Vulkan Discrete, `igpu` = Vulkan Integrated UMA, `cpu` = AVX2+FMA/PFFFT) |
| `--cpu` | Flag | Off | Alias for `--backend cpu` |
| `--scale <name>` | `mel` \| `linear` (`lin`) \| `log` | `mel` | Vertical frequency scale |
| `--palette <name>` | `inferno` \| `magma` \| `plasma` \| `rx_classic` (`rx`) \| `viridis` \| `turbo` \| `ice` \| `sox` \| `grayscale` (`gray`) | `inferno` | Color palette |
| `--channel <name>` | `mono` (`mono_mix`) \| `stereo_pan` (`pan`) \| `mid` \| `side` \| `left` (`l`) \| `right` (`r`) | `mono` | Channel / soundstage rendering mode (`stereo_pan` maps L/C/R to cyan/gold/magenta) |
| `--width <px>` | `128` – `4096` | `1280` | Image width in pixels |
| `--height <px>` | `64` – `2160` | `600` | Image height in pixels |
| `--floor <dB>` | Number (dBFS) | `-110` | Dynamic range floor |
| `--ceiling <dB>` | Number (dBFS) | `0` | Dynamic range ceiling |
| `--gamma <val>` | Positive number | `1.0` | Contrast gamma |
| `--start <sec>` | `≥ 0` | `0` | Start time in seconds |
| `--end <sec>` | `> start` | Full duration | End time in seconds |
| `--fmin <Hz>` | `≥ 0` (`≥ 20` for `log`) | `0` (`20` for `log`) | Minimum frequency (Hz) |
| `--fmax <Hz>` | `> fmin` | Nyquist | Maximum frequency (Hz) |
| `--json` | Flag | Off | Emit JSON render receipt to stdout |
| `--pretty` | Flag | Off | Pretty-print JSON receipt (implies `--json`) |

**Examples:**

```bash
# 1. Default HD spectrogram (2D Reassigned VQT Wavelet, 72 BPO, Q=24, γ=12 Hz + Mel + Inferno + 1280x600)
tonemap render song.flac -o spec.png

# 2. Inspect suspect Hi-Res brickwall cutoff (smooth Linear STFT, 14–48 kHz crop)
tonemap render suspect.flac -o hf_check.png --mode stft --no-reassigned-2d --scale linear --fmin 14000 --fmax 48000

# 3. Stereo Pan soundstage crop (30s–60s chorus, ultra-dense 96 BPO wavelet) with JSON receipt
tonemap render mix.wav -o chorus_pan.png --channel stereo_pan --bpo 96 --wavelet-q 32 --start 30 --end 60 --width 1920 --height 800 --json

# 4. Inspect flat-top clipping transient at sample resolution (4× Lanczos-3 curve + red clipped dots)
tonemap render hot_master.flac -o clip_zoom.png --mode waveform --start 48.120 --end 48.130 --width 1280 --height 480 --json

# 5. Instant 2D spectrum cross-section at 45.2s (+4.5 dB/oct mastering tilt, ±3 dB corridor, φ phase strip & JSON peak table)
tonemap render master.flac -o slice_45s.png --mode slice --time 45.2 --tilt 4.5 --json
```

**`--json` Receipt Example:**

```json
{
  "ok": true,
  "version": "1.3.1",
  "command": "render",
  "input": "D:\\audio\\Studio_Master_96kHz.flac",
  "output": "spec.png",
  "width": 1280,
  "height": 600,
  "lod": 0,
  "windowSize": 0,
  "reassigned2d": true,
  "backend": {
    "kind": "vulkan_discrete",
    "device": "NVIDIA GeForce RTX 4080",
    "apiVersion": "1.3.289"
  },
  "tilesRendered": 3,
  "startSec": 0.0,
  "endSec": 254.52,
  "fminHz": 0.0,
  "fmaxHz": 48000.0,
  "bytes": 1111246,
  "elapsedMs": 118.42
}
```

---

### 3.4 `tonemap open` — Launch Desktop GUI

**Windows only** (on Linux/macOS, prints a message and exits with code `1`). Launches `tonemap-gui.exe` from the same directory or `PATH`, optionally opening a target audio file:

```powershell
# Open empty window
tonemap open

# Open and load a track directly
tonemap open .\master.flac
```

---

### 3.5 `tonemap skill` — Print or Export Official Agent Skill

Outputs the bundled [`SKILL.md`](../skills/tonemap/SKILL.md) embedded directly inside the `tonemap` binary (100% offline, cross-platform), ready for any AI Agent to read on demand or export to its own skills directory:

```bash
# Print to stdout (AI Agents can read directly)
tonemap skill

# Export to your Agent's skills directory (auto-creates parent directories)
tonemap skill -o ~/.agents/skills/tonemap/SKILL.md
```

---

### 3.6 `tonemap version` — Version & Compute Backend Probe

Prints the installed Tonemap version, or structured JSON including the auto-probed compute backend (`vulkan_discrete` / `vulkan_integrated` / `cpu`, device name, and Vulkan API version):

```bash
tonemap version
tonemap version --json
tonemap version --pretty
```

---

## 4. Batch Processing & AI Agent Integration

### Installing the Official Agent Skill (Optional)

Tonemap ships an open Agent Skills specification file ([`skills/tonemap/SKILL.md`](../skills/tonemap/SKILL.md)) compatible with Antigravity, Claude Code, Codex, Cursor, Gemini CLI, and more:

```bash
# Option 1: Print or export offline directly from the installed CLI
tonemap skill
tonemap skill -o ~/.agents/skills/tonemap/SKILL.md

# Option 2: Install from GitHub via the Open Agent Skills CLI
npx skills add kingsznhone/tonemap
```

### Avoiding Stdout Truncation on Large Batches

When auditing dozens or hundreds of files, shell pipes and Agent tool buffers may truncate long stdout streams. **Always pass `-o <file.json>`** to write the complete UTF-8 report directly to disk:

```bash
tonemap analyze "./AudioLibrary" -r --json -o "./audit.json"
```

### Multimodal AI "Metrics + Vision" Audit Pattern

Give any multimodal AI Agent mastering-engineer-level awareness in two steps:

1. **Quantitative Audit**: Run `tonemap analyze <file> --pretty -o analysis.json` to inspect LUFS, LRA, per-channel True Peak & clipping (`channels[]` / `clippedChannels[]`), clipping timestamps, Hi-Res verdict, and 8-band spectral balance.
2. **Visual Verification**: When anomalies appear (e.g., `suspect_transcode` / `suspect_upsampled` or `clippedTimesSec[0]`), render a targeted crop with `tonemap render` and inspect the PNG directly:

```bash
# Example: zoom ±2 s around the first clipping event on a linear spectrogram
tonemap render mix.wav -o clip_inspect.png --mode reassigned --scale linear --start 10.3 --end 14.3 --width 1280 --height 600 --json
```

### Python Batch Screening Example

```python
import json, subprocess

subprocess.run(
    ["tonemap", "analyze", "./album", "-r", "--json", "-o", "report.json"],
    check=True,
)
report = json.load(open("report.json", encoding="utf-8"))
for item in report["results"]:
    if not item["ok"]:
        continue
    verdict = item["authenticity"]["verdict"]
    tp = item["loudness"]["truePeakDbtp"]
    if verdict.startswith("suspect_") or tp > -1.0:
        print(f"[WARN] {item['meta']['path']} | verdict={verdict} | TP={tp} dBTP")
```
