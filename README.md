<div align="center">
  <img src="./web/src/assets/tonemap-icon.png" alt="Tonemap" width="112" height="112" />
  <h1>Tonemap</h1>
  <p>
    <em>See what sound actually looks like.</em>
  </p>
  <p>
    <strong>High-Performance GPU Audio Spectrogram, Mastering Analyzer &amp; AI-Ready Acoustic CLI</strong>
  </p>

  <p>
    <strong>English</strong> &nbsp;|&nbsp; <a href="./README.zh-CN.md">简体中文</a>
  </p>

  <p>
    <a href="https://github.com/kingsznhone/tonemap/releases"><img src="https://img.shields.io/badge/version-v1.3.1-f59e0b?style=flat-square" alt="Version v1.3.1" /></a>
    <a href="./LICENSE"><img src="https://img.shields.io/badge/license-GPLv3-10b981?style=flat-square" alt="License GPLv3" /></a>
    <img src="https://img.shields.io/badge/Windows-10%20%2F%2011%20x64-0284c7?style=flat-square&logo=windows&logoColor=white" alt="Windows 10/11" />
    <img src="https://img.shields.io/badge/Linux-x64%20CLI-475569?style=flat-square&logo=linux&logoColor=white" alt="Linux x64 CLI" />
    <img src="https://img.shields.io/badge/i18n-8%20Languages-8b5cf6?style=flat-square" alt="8 Languages" />
    <img src="https://img.shields.io/badge/privacy-100%25%20Offline-0f172a?style=flat-square" alt="100% Offline" />
  </p>

  <p>
    <a href="https://apps.microsoft.com/detail/9NBNGCPGL5B7">
      <img src="https://get.microsoft.com/images/en-us%20dark.svg" alt="Get it from Microsoft" width="200" />
    </a>
  </p>
</div>

> [!TIP]
> **Free & Open Source · Support Ongoing Development**
> Tonemap is 100% free and open source under **GPLv3** — standalone ~23 MB portable builds are always available on [GitHub Releases](https://github.com/kingsznhone/tonemap/releases).
> If Tonemap helps your audio workflow, consider supporting continued development by purchasing it on the [**Microsoft Store**](https://apps.microsoft.com/detail/9NBNGCPGL5B7), which also includes **automatic updates** and **out-of-the-box global `tonemap` CLI registration**.

---

<div align="center">
  <img src="./docs/images/overview.webp" alt="Tonemap main view: 2D Reassigned VQT spectrogram, 2D spectrum slice with Tilt corridor, φ phase strip, and EBU R128 health" width="100%" />
  <p><sub>60–240 fps Vulkan + WebGL2 Spectrogram · 2D Reassigned VQT · Live 2D Slice &amp; φ Phase Strip · 91/91 Lab-Calibrated EBU R128 Health</sub></p>
</div>

<table>
  <tr>
    <td width="50%" align="center">
      <img src="./docs/images/waveform.webp" alt="Hardware WebGL2 precision waveform with dBFS axis, Peak+RMS, and Aurora spatial view" width="100%" /><br />
      <sub><strong>WebGL2 Precision Waveform (Tab) &amp; Aurora Spatial View</strong><br />Zero-dFdx GPU waveform with Linear/dBFS axis, 4× Lanczos-3 sample zoom &amp; clip highlights</sub>
    </td>
    <td width="50%" align="center">
      <img src="./docs/images/stereo-pan.webp" alt="Stereo Pan soundstage coloring, Aurora spatial ribbon, and live Lissajous phase vectorscope" width="100%" /><br />
      <sub><strong>Stereo Pan Coloring (V) &amp; Lissajous Phase Scope</strong><br />Left-cyan / center-gold / right-magenta soundstage hue with 240 Hz Aurora spatial ribbon</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" align="center">
      <img src="./docs/images/hires-harmonics.webp" alt="Hi-Res & lossless authenticity check with brickwall cutoff detection and 2D peak pins" width="100%" /><br />
      <sub><strong>Hi-Res / Lossless Check &amp; 2D Peak Pins</strong><br />Spot 24.7 kHz upsampled brickwall cutoffs instantly with Top 1–3 peak tracking</sub>
    </td>
    <td width="50%" align="center">
      <img src="./docs/images/bandpass-solo.webp" alt="Live 48 dB/oct bandpass solo sweep with 0.1 BPM selection HUD and 96 BPO VQT" width="100%" /><br />
      <sub><strong>Stepless Bandpass Solo &amp; 0.1 BPM Selection HUD</strong><br />12/24/48 dB/oct live frequency stethoscope with A-B averaged 2D slice &amp; 96 BPO VQT</sub>
    </td>
  </tr>
</table>

---

## Highlights

- **Auto-Probed Vulkan Compute GPU Backend (with Zero-Dependency CPU Fallback)**
  - Dynamically probes hardware GPUs at runtime via `volk` (**Discrete GPU → Integrated GPU → CPU AVX2+FMA / vDSP / PFFFT fallback**, strictly filtering out software renderers such as `llvmpipe` and D3D12 translation layers) with zero external `vulkan-1.dll` dependency, **async full-stack startup prewarm**, and **disk-persisted `VkPipelineCache`**.
  - Powered by `VkFFT`, **512 MB multi-entry VRAM PCM LRU caching with GPU in-shader stereo mixing** (0-byte PCIe upload on `W/A/S/D/X/V` switches), embedded GLSL 450 compute shaders, and a **Direct-FFT sparse coarse LOD 0/1 fast path**, delivering **10×–28× end-to-end speedups** with a live hardware badge (`VK · <GPU>` / `CPU`) in the status bar.
- **Full-Band Dual-Bounded VQT Wavelet & Symmetric 2D Reassignment (`T` to toggle)**
  - **2D Reassigned Variable-Q Wavelet (VQT + 2D Reassignment, default)**: Full-band dual-bounded VQT with continuous per-octave `sr_oct` transitions and 4 monotonic tiers (`0` Off / `6` Mild / `12` Balanced [default] / `20` Aggressive), configurable pitch grid (`48 / 72 [default] / 96 BPO`), Q presets (`12 / 24 [default] / 36 / 48`), close-zoom LOD 8–9 (`~0.24 ms`) with `±45 ms` physical-time halo, and **2D Time-Frequency Reassignment** (ON by default for Wavelet, switchable to Smooth Morlet and persisted independently from STFT).
  - **Symmetric STFT Family**: Includes **3-Band Relative Multi-Resolution STFT** (`<750 Hz: 2×`, `750 Hz–3 kHz: 1×`, `>3 kHz: ½×`) and **Classic STFT** — with **Per-LOD zoom-adaptive windowing** & **Auger–Flandrin 2D Reassignment** (Smooth by default for STFT, persisted independently from Wavelet), sample-rate-normalized defaults, `128–32768` window sizes, up to **`8×` zero-padding (`262144` FFT)** via compact 2048-row Mel tiles, and 5 window functions.
- **Zero-Latency WebGL2 GPU Tonemapping & Multi-Hour Recording Ready**
  - Map-grade **240 fps non-linear smooth zooming & panning** (`ViewportAnimator`, toggleable in Preferences `⚙` and honoring `prefers-reduced-motion`, auto-sleeping at 0% GPU render when idle) with **Playhead Follow** (**Smooth Lock** `10%–90%` & **Page Turn** via `F` / `Shift+F`), **zero-black-screen dual-generation tile swaps**, bounded LRU caches (**1 GB C++ tile cache + 512 MB PCM cache + 512 MB WebGL2 tile budget**) and seamless cross-tile boundary stitching; adjust `Floor`, `Ceiling`, `Gamma`, and 9 scientific & mastering colormaps (Inferno, Magma, Plasma, RX Classic, Viridis, Turbo, Ice, SoX, Grayscale) with zero recomputation latency, and export WYSIWYG high-resolution PNG spectrograms.
  - Engineered for **multi-hour recordings** (3 h – 24 h+): 28-level LOD pyramid, persistent random-access seek decoder, Direct-FFT coarse-LOD fast paths (`< 0.5 MB` RAM/tile), and a responsive `H:MM:SS` time ruler with collision-free ticks.
  - Instant switching between **Mel / Linear / Log** frequency scales (`1 / 2 / 3`), piano pitch grid, interactive **Harmonic Overtone Cursor** (`H` toggle, `Ctrl+H` 12-TET semitone snap, `Shift+H` pin for `½f` and `2f–8f`), and **`Tab` High-Precision Time-Domain Waveform View** (world-locked Peak + dissolving RMS trilinear mipmap, vertical amplitude zoom via `Alt+Wheel` / `Alt+↑↓`, `±0 dBFS` red ceiling & float over-0 dBFS highlight, and sample-rate-adaptive deep zoom down to individual PCM sample dots + 4× Lanczos-3 inter-sample true-peak curves).
- **Aurora Spatial Spectrogram, Phase Correlation Strip & Bandpass-Linked Metering**
  - **Aurora Spatial Spectrogram (`L–C–R × Frequency`, `C` hotkey)**: One-click or `C`-key switch on the 2D pane between classic **2D RTA Slice** and **Aurora** — featuring dual **Frequency Rainbow / Stereo Pan L·C·R** coloring (matched 1:1 to the Stereo Pan heatmap), configurable **Fast / Normal / Slow** ping-pong zero-ghosting trail decay, Aurora Glow toggle, and continuous center-pull ribbon.
  - **2D Spectrum Slice & Per-Frequency Phase Correlation Strip**: Live & average curves for Mid `(L+R)`, Side `(L−R)`, `L`, and `R`, **unified tri-state main curves** (live during playback, instant hover on spectrogram, automatic **A-B selection average** in Single / `L/R` / `M/S` when paused with a selection or dragging with `Ctrl`/`Alt`, plus 240 fps bandpass highlight veil), compact grouped envelope matrix & **Top 1/2/3 auto peak pins**, an aligned `8 px` **per-frequency phase correlation strip (`φ`)**, **Tilt compensation** (`0..+7.5 dB/oct`) with automatic vertical `±3 dB` reference corridor, direct hover readout (`Freq · Pitch · dBFS · φ`), and cross-track **Freeze** snapshots.
  - **3-Column Spatial Channel Monitor Matrix & Bandpass-Linked Vectorscope**: `W / A / S / D / X` lock-free audio routing (`L` | `Mid` / `Mix` / `Side` | `R`), **120 Hz Lissajous Phase Vectorscope** that automatically follows `Alt+Drag` bandpass selections (`12 / 24 / 48 dB/oct`), and a bottom-docked **Level Meter** sharing a unified playback RTA feed beneath the spectrogram.
- **Unified Overview Rail, EBU R128 LRA & In-Place Isomorphic Audio Health**
  - A 48 px top rail combines spectrogram minimap, Peak/RMS waveform, EBU R128 short-term LUFS (3s window), `-14 LUFS` reference line, and **channel-colored clipping pins** (`L` cyan / `R` magenta / `L+R` white) with toggleable overview red lines — scroll to zoom, and click any clip marker to jump straight to the distortion transient.
  - **AVX2+FMA accelerated single-pass background audit** (~0.35 s for a 4-min 48 kHz track, ~1.45 s for a 4-min 192 kHz Hi-Res master) displays a spacious **2×2 core metrics grid** (**Integrated LUFS**, **EBU R128 LRA**, **Crest Factor**, **TT-DR**), an always-on **5-band energy distribution bar**, a **`Peak & Clip` table** (`CH | RMS | True Peak ⇄ Peak | Clips` with click-to-toggle peak display), and advisory **Hi-Res / Lossless Authenticity** (effective bit depth, measured bandwidth, brickwall cutoff, and ultrasonic peaks).
- **Interactive Auditioning, Multi-Core Local Selection Analysis & Precision Navigation**
  - Click anywhere to play, `Alt+Drag` box selection for **A-B loops with stepless live `12 / 24 / 48 dB/oct` Butterworth bandpass sweep** (also editable directly on the 2D pane via `Alt/Ctrl+Drag` and direct frequency wheel), `Ctrl+Drag` for time-only selection, **3×3 modifier double-click matrix** (`Ctrl+Double-Click` visible time range, `Alt+Double-Click` visible time & freq solo), and **live drag tracking with 5 ms anti-click ramp**.
  - Selecting an A-B range **overwrites the Audio Health card in-place** (cyan highlight, zero layout jump) via **multi-core chunked scanning + full-band selection caching** (~36 ms for a 30 s 192 kHz selection, isolated worker for long videos) with local LUFS, LRA & DR (`≥ 3 s`), Crest/Clips, per-channel RMS & peaks, 5-band shares, and isolated bandpass share/LUFS/True Peak.
  - Full mastering ergonomics: `200% (+6 dB)` volume slider with `%` ↔ `dB` toggle, `R` loop toggle, `F` / `Shift+F` playhead follow, `I / O / P` layout panel toggles, `← / →` seek (`Ctrl+Arrow` smooth 2D pan, `Alt+Arrow` time/freq zoom), visual **Keyboard Shortcuts** dialog, live status-bar hover guide, and an automatic measurement HUD showing `Δt`, frequency, half/double `0.1 BPM`, and musical intervals.
- **8 Languages · Full Format Support · 100% Offline**
  - Built-in **English, 简体中文, 繁體中文, 日本語, 한국어, Deutsch, Français, Español** with automatic OS language detection.
  - Supports virtually all studio, audiophile, cinema, and consumer audio formats via FFmpeg (FLAC, WAV, AIFF, CAF, W64/RF64, ALAC, APE, WV, TAK, TTA, SHN, DSF/DFF, AC3/EAC3, DTS, TrueHD/MLP, MP3, AAC, Opus, OGG, WMA, and major video/media containers — 39 audio extensions) completely offline with zero telemetry.

---

## Laboratory Acoustic Calibration (71/71 Passed)

Tonemap's DSP core is continuously verified against an automated 71-test laboratory calibration suite ([`scripts/lab_calibration.py`](./scripts/lab_calibration.py)):

- **Official EBU Tech 3341 / 3342 Compliance**: **100% pass** across integrated LUFS (within `±0.05 LU`, including 5.0 & 5.1 surround at `-0.02 LU`), Loudness Range LRA (`±0.02 LU` on broadcast clips and `0.00 LU` on 5 / 10 / 15 / 20 LU reference vectors), and 8× 24-tap Kaiser-windowed True Peak ISP (`9/9` pass: `0.00 dBTP` on `seq-3341-15..18`, `+3.01 dBTP` on `seq-3341-19`, within `±0.13 dBTP` across all 9 vectors).
- **Multi-Rate & Spectral Accuracy**: K-weighting invariance across `44.1 / 48 / 96 / 192 kHz` within `±0.04 LU`; Pink / Brown noise spectral slope error `+0.04 dB` / `0.00 dB`.
- **GPU–CPU Bit Parity, Float32/64 Hardening & Authenticity**: **Vulkan GPU vs CPU AVX2+FMA 2D-VQT pixel MAE = `0.00`**; **16/16** IEEE `f32`/`f64` checks (`+3 dBFS` Over-0dBFS accuracy, `NaN/±Inf` neighbor-interpolation immunity, `64-bit float` precision, `16-in-32f` padding detection); **6/6** Hi-Res & forgery authenticity verdict accuracy.

---

## AI-Ready Acoustic CLI (`tonemap`)

Tonemap includes a native command-line engine sharing the exact same C++20 DSP core — giving multimodal AI agents, automated QC pipelines, and batch scripts structured acoustic sight and hearing:

```bash
# Check version and auto-probed compute backend (Vulkan GPU vs CPU AVX2+FMA/vDSP/PFFFT)
tonemap version --pretty

# Fast header-only metadata probe (< 5 ms)
tonemap info track.flac --json

# Full mastering & Hi-Res audit (LUFS, LRA, L/R peaks & clips, 8-band energy, low-end M/S) to JSON
tonemap analyze ./album -r --pretty -o report.json

# Render a headless high-resolution PNG spectrogram (2D Reassignment ON by default)
tonemap render track.flac -o spec.png --mode reassigned --bpo 72 --vqt-gamma 12 --scale mel --palette inferno

# Print or export the bundled official Agent Skill (SKILL.md) offline
tonemap skill
tonemap skill -o ~/.agents/skills/tonemap/SKILL.md
```

See the full command reference and JSON schemas in [**CLI Guide**](./docs/cli.md).

---

## Download & Install

| Channel | Included | Highlights |
| :--- | :--- | :--- |
| [**Microsoft Store**](https://apps.microsoft.com/detail/9NBNGCPGL5B7) *(Recommended)* | Windows Desktop GUI + `tonemap` CLI | **Supports ongoing development**, automatic Store updates, and auto-registers `tonemap` & `tonemap-gui` in user `PATH` |
| [**GitHub Releases**](https://github.com/kingsznhone/tonemap/releases) | Windows Portable EXEs (GUI & CLI) · Linux x64 CLI Tarball | **100% free**, ~23 MB standalone single-file binaries with zero external DLL dependencies |

---

## Developer & Technical Documentation

All engineering specifications, build instructions, and architecture notes live in [`docs/`](./docs/) *(currently written in Chinese)*:

| Document | Scope |
| :--- | :--- |
| [Development, Build & Packaging](./docs/development.md) | Repository layout, unified versioning (`VERSION` / `TONEMAP_VERSION`), Windows build/MSIX scripts, and CI workflows |
| [System Architecture](./docs/architecture.md) | Three-layer C++20 / WebView2 / WebGL2 architecture, concurrency model, and RAM/VRAM LRU caches |
| [DSP & GPU Rendering](./docs/dsp-and-rendering.md) | Vulkan Compute / CPU AVX2+FMA & vDSP & PFFFT, Dual-Bounded VQT, 2D Reassignment, Multi-Res STFT, WebGL2 shaders, and Hi-Res audit |
| [Wire & RPC Protocol](./docs/protocol.md) | JSON-RPC control plane and `tonemap://` binary tile / meter / waveform (`TMT1` / `TMT2` / `TMS1` / `TMR1` / `TMW1`) specifications |
| [CLI Guide](./docs/cli.md) | Complete `analyze` / `info` / `render` / `open` / `skill` / `version` usage, JSON schemas, and AI Agent workflows |
| [Coding Standards](./docs/coding-standards.md) | C++20 / TypeScript conventions, cross-platform boundaries, and testing baselines |
| [Changelog](./CHANGELOG.md) | Release history from v1.0.0 to v1.3.1 |
| [Roadmap & Backlog](./docs/roadmap.md) | Candidate future ideas & backlog (A/B compare, 5.1/7.1 surround monitor, Batch QC, macOS/Linux — unscheduled) |

---

## License & Acknowledgements

Released under the **GNU General Public License v3.0 (GPLv3)** — see [LICENSE](./LICENSE). The maintainer retains the right to distribute official store/commercial builds under separate licenses; see [CONTRIBUTING.md](./CONTRIBUTING.md) before submitting a pull request.

Built with gratitude on top of [FFmpeg](https://ffmpeg.org/), [PFFFT](https://bitbucket.org/jpommier/pffft/), [VkFFT](https://github.com/DTolm/VkFFT), [volk](https://github.com/zeux/volk), [glslang](https://github.com/KhronosGroup/glslang), [miniaudio](https://miniaud.io/), [libpng](http://www.libpng.org/), [Svelte 5](https://svelte.dev/), and [Tailwind CSS](https://tailwindcss.com/).

---

## Star History

<div align="center">
  <p>
    <a href="https://github.com/kingsznhone/tonemap/stargazers">
      <img src="https://img.shields.io/github/stars/kingsznhone/tonemap?style=for-the-badge&logo=github&color=f59e0b" alt="GitHub Stars" />
    </a>
  </p>
  <a href="https://www.star-history.com/#kingsznhone/tonemap&Date">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/svg?repos=kingsznhone/tonemap&type=Date&theme=dark" />
      <source media="(prefers-color-scheme: light)" srcset="https://api.star-history.com/svg?repos=kingsznhone/tonemap&type=Date" />
      <img alt="Star History Chart" src="https://api.star-history.com/svg?repos=kingsznhone/tonemap&type=Date" />
    </picture>
  </a>
</div>
