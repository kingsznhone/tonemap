<div align="center">
  <img src="./web/src/assets/tonemap-icon.png" alt="Tonemap" width="112" height="112" />
  <h1>Tonemap</h1>
  <p>
    <strong>High-Performance GPU Audio Spectrogram, Mastering Analyzer &amp; AI-Ready Acoustic CLI</strong>
  </p>

  <p>
    <strong>English</strong> &nbsp;|&nbsp; <a href="./README.zh-CN.md">简体中文</a>
  </p>

  <p>
    <a href="https://github.com/kingsznhone/tonemap/releases"><img src="https://img.shields.io/badge/version-v1.1.0-f59e0b?style=flat-square" alt="Version v1.1.0" /></a>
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
  <img src="./docs/images/overview.webp" alt="Tonemap main view: SSWT super-resolution spectrogram, unified loudness rail, clipping pins, and Hi-Res check" width="100%" />
  <p><sub>60–240 fps WebGL2 Spectrogram · Synchrosqueezed Wavelet (SSWT) · Unified EBU R128 Rail &amp; Clipping Pins · Hi-Res Authenticity Check</sub></p>
</div>

<table>
  <tr>
    <td width="50%" align="center">
      <img src="./docs/images/hires-harmonics.webp" alt="Hi-Res & lossless authenticity check with harmonic overtone cursor" width="100%" /><br />
      <sub><strong>Hi-Res / Lossless Check &amp; Harmonic Cursor (H)</strong><br />Spot 24.7 kHz upsampled brickwall cutoffs instantly with live ½f–8f overtone tracking</sub>
    </td>
    <td width="50%" align="center">
      <img src="./docs/images/stereo-pan.webp" alt="Stereo Pan soundstage coloring and live Lissajous phase vectorscope" width="100%" /><br />
      <sub><strong>Stereo Pan Coloring &amp; Lissajous Phase Scope</strong><br />Left-cyan / center-gold / right-magenta soundstage hue with phase correlation &amp; 2D slice</sub>
    </td>
  </tr>
</table>

---

## Highlights

- **Auto-Probed Vulkan Compute GPU Backend (with Zero-Dependency CPU Fallback)**
  - Automatically detects hardware GPUs at runtime via dynamic `volk` loading (**Discrete GPU → Integrated GPU → CPU FFTW3 fallback**, strictly filtering out software renderers and D3D12 translation layers) with zero external `vulkan-1.dll` dependency.
  - Powered by `VkFFT` + 8 embedded GLSL 450 compute shaders, delivering **10×–28× end-to-end speedups** on 2D Reassignment, Multi-Res STFT, and VQT Wavelet tiles, with a live hardware badge (`VK · <GPU>` / `CPU`) in the status bar.
- **Four High-Precision Time-Frequency Engines (`Ctrl+1..4`)**
  - **2D Reassigned Variable-Q Wavelet (VQT + 2D Reassignment, default)**: Combines ERB Variable-Q Morlet filtering (default `γ = 12 Hz` for crisp sub-100 Hz kick transients), close-zoom LOD 8–9 (`~0.24 ms`) with `±45 ms` physical-time halo, and **2D Time-Frequency Reassignment ON by default** (switchable to 1D SSWT or Smooth Morlet).
  - Also includes **3-Band Relative Multi-Resolution STFT** (`<750 Hz: 2×`, `750 Hz–3 kHz: 1×`, `>3 kHz: ½×`) and **Classic STFT** — with **Per-LOD zoom-adaptive window sizing** & **Auger–Flandrin 2D Reassignment** ON by default, sample-rate-normalized defaults, `128–32768` window sizes, up to **`8×` zero-padding (`262144` FFT)** via compact 2048-row Mel tiles, and 5 window functions.
- **Zero-Latency WebGL2 GPU Tonemapping & Multi-Hour Recording Ready**
  - Map-grade smooth zooming at 60–240 fps with **1 GB RAM + 1 GB VRAM** tile LRU caches and seamless cross-tile boundary stitching; adjust `Floor`, `Ceiling`, `Gamma`, and 6 scientific colormaps with zero recomputation latency, and export WYSIWYG high-resolution PNG spectrograms.
  - Engineered for **multi-hour recordings** (3 h – 24 h+): 28-level LOD pyramid, persistent random-access seek decoder + sparse coarse-LOD fast paths (`< 0.5 MB` RAM/tile), and responsive `H:MM:SS` time axis with collision-free ticks.
  - Instant switching between **Mel / Linear / Log** frequency scales (`1 / 2 / 3`), piano pitch grid, and interactive **Harmonic Overtone Cursor** (`H` key for `½f` and `2f–8f`).
- **Mastering-Grade Stereo Field, Phase & 2D Spectrum Slice**
  - **Stereo Pan Coloring**, live **Lissajous Phase Vectorscope**, phase correlation meter, and one-click `Mix / Pan / Mid / Side / L / R` channel matrix.
  - Live **2D Spectrum Slice** with Peak / Average / Side (`L−R`) envelopes, Tilt slope compensation (`0 / +3 / +4.5 dB/oct`), and cross-track **Freeze** comparison snapshots.
- **Unified Overview Rail & Hi-Res / Lossless Audit**
  - A 48 px top rail combines spectrogram minimap, Peak/RMS waveform, EBU R128 short-term LUFS (3s window), `-14 LUFS` reference line, and crimson clipping pins — scroll to zoom, and click any clip marker to jump straight to the distortion transient.
  - Single-pass background audit computes **Integrated LUFS**, **4× Oversampled True Peak (dBTP)**, **Dynamic Range (TT-DR)**, and advisory **Hi-Res / Lossless Authenticity** (effective bit depth, measured bandwidth, brickwall cutoff, and ultrasonic peaks).
- **Interactive Auditioning & Precision Measurement**
  - Click anywhere to play, or `Alt+Drag` to set **A-B loops with real-time 24 dB/oct Butterworth bandpass solo** — listen to any exact frequency region in isolation.
  - Drag selections automatically activate a precision measurement HUD showing `Δt`, frequency, BPM, and musical intervals (semitones / octaves).
- **8 Languages · Full Format Support · 100% Offline**
  - Built-in **English, 简体中文, 繁體中文, 日本語, 한국어, Deutsch, Français, Español** with automatic OS language detection.
  - Supports virtually all major lossless and lossy audio formats (FLAC, WAV, ALAC, APE, MP3, AAC, Opus, OGG, WV, and more) completely offline with zero telemetry.

---

## AI-Ready Acoustic CLI (`tonemap`)

Tonemap includes a native command-line engine sharing the exact same C++20 DSP core — giving multimodal AI agents, automated QC pipelines, and batch scripts structured acoustic sight and hearing:

```bash
# Fast header-only metadata probe (< 5 ms)
tonemap info track.flac --json

# Full mastering & Hi-Res audit + 8-band spectral energy + low-end M/S balance to JSON
tonemap analyze ./album -r --pretty -o report.json

# Render a headless high-resolution PNG spectrogram for multimodal AI inspection
tonemap render track.flac -o spec.png --mode reassigned --scale mel --palette inferno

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
| [DSP & GPU Rendering](./docs/dsp-and-rendering.md) | SSWT / Morlet / Multi-Res / STFT engines, LOD hysteresis, WebGL2 shaders, and Hi-Res authenticity algorithms |
| [Wire & RPC Protocol](./docs/protocol.md) | JSON-RPC control plane and `tonemap://` binary tile (`TMT1` / `TMT2` / `TMS1`) specifications |
| [CLI Guide](./docs/cli.md) | Complete `analyze` / `info` / `render` / `open` / `skill` usage, JSON schemas, and AI Agent workflows |
| [Coding Standards & Roadmap](./docs/coding-standards.md) | C++20 / TypeScript conventions, cross-platform boundaries, and testing baselines |

---

## License & Acknowledgements

Released under the **GNU General Public License v3.0 (GPLv3)** — see [LICENSE](./LICENSE).

Built with gratitude on top of [FFmpeg](https://ffmpeg.org/), [FFTW3](https://www.fftw.org/), [VkFFT](https://github.com/DTolm/VkFFT), [volk](https://github.com/zeux/volk), [glslang](https://github.com/KhronosGroup/glslang), [miniaudio](https://miniaud.io/), [libpng](http://www.libpng.org/), [Svelte 5](https://svelte.dev/), and [Tailwind CSS](https://tailwindcss.com/).
