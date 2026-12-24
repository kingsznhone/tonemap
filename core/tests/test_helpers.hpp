#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace tonemap::test_helpers {

inline constexpr double kTwoPi = 6.283185307179586476925286766559;

inline std::string path_to_utf8(const std::filesystem::path& path) {
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

inline std::vector<float> make_sine(uint32_t sample_rate, double freq_hz, double amp_linear, size_t n) {
    std::vector<float> s(n);
    for (size_t i = 0; i < n; ++i) {
        s[i] = static_cast<float>(
            amp_linear * std::sin(kTwoPi * freq_hz * static_cast<double>(i) / static_cast<double>(sample_rate)));
    }
    return s;
}

inline void write_test_wav_16bit(
    const std::filesystem::path& path,
    uint32_t sample_rate,
    double seconds,
    double freq_hz) {
    const uint32_t num_samples = static_cast<uint32_t>(sample_rate * seconds);
    const uint16_t channels = 2;
    const uint16_t bits_per_sample = 16;
    const uint32_t data_bytes = num_samples * channels * (bits_per_sample / 8);
    const uint32_t riff_size = 36 + data_bytes;

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    auto write_u16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
    auto write_u32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };

    ofs.write("RIFF", 4);
    write_u32(riff_size);
    ofs.write("WAVEfmt ", 8);
    write_u32(16);
    write_u16(1);  // PCM
    write_u16(channels);
    write_u32(sample_rate);
    write_u32(sample_rate * channels * (bits_per_sample / 8));
    write_u16(channels * (bits_per_sample / 8));
    write_u16(bits_per_sample);
    ofs.write("data", 4);
    write_u32(data_bytes);

    for (uint32_t i = 0; i < num_samples; ++i) {
        const double val =
            0.5 * std::sin(kTwoPi * freq_hz * static_cast<double>(i) / static_cast<double>(sample_rate));
        const int16_t s = static_cast<int16_t>(std::lround(val * 32767.0));
        ofs.write(reinterpret_cast<const char*>(&s), 2);
        ofs.write(reinterpret_cast<const char*>(&s), 2);
    }
}

inline void write_test_wav_signal_16bit(
    const std::filesystem::path& path,
    uint32_t sample_rate,
    double seconds,
    const std::function<double(double)>& signal) {
    const uint32_t num_samples = static_cast<uint32_t>(sample_rate * seconds);
    const uint16_t channels = 2;
    const uint32_t data_bytes = num_samples * channels * 2u;
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    auto write_u16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
    auto write_u32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
    ofs.write("RIFF", 4);
    write_u32(36u + data_bytes);
    ofs.write("WAVEfmt ", 8);
    write_u32(16);
    write_u16(1);
    write_u16(channels);
    write_u32(sample_rate);
    write_u32(sample_rate * channels * 2u);
    write_u16(channels * 2u);
    write_u16(16);
    ofs.write("data", 4);
    write_u32(data_bytes);
    for (uint32_t i = 0; i < num_samples; ++i) {
        const double value = std::clamp(signal(static_cast<double>(i) / sample_rate), -1.0, 1.0);
        const auto sample = static_cast<int16_t>(std::lround(value * 32767.0));
        ofs.write(reinterpret_cast<const char*>(&sample), 2);
        ofs.write(reinterpret_cast<const char*>(&sample), 2);
    }
}

inline void write_mono_i16_wav(
    const std::filesystem::path& path,
    uint32_t sample_rate,
    const std::vector<int16_t>& pcm) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    const uint32_t data_bytes = static_cast<uint32_t>(pcm.size() * sizeof(int16_t));
    const uint32_t riff_sz = 36u + data_bytes;
    const uint32_t fmt_sz = 16u;
    const uint16_t audio_fmt = 1u;
    const uint16_t channels = 1u;
    const uint32_t byte_rate = sample_rate * sizeof(int16_t);
    const uint16_t block_align = sizeof(int16_t);
    const uint16_t bits = 16u;
    ofs.write("RIFF", 4);
    ofs.write(reinterpret_cast<const char*>(&riff_sz), 4);
    ofs.write("WAVEfmt ", 8);
    ofs.write(reinterpret_cast<const char*>(&fmt_sz), 4);
    ofs.write(reinterpret_cast<const char*>(&audio_fmt), 2);
    ofs.write(reinterpret_cast<const char*>(&channels), 2);
    ofs.write(reinterpret_cast<const char*>(&sample_rate), 4);
    ofs.write(reinterpret_cast<const char*>(&byte_rate), 4);
    ofs.write(reinterpret_cast<const char*>(&block_align), 2);
    ofs.write(reinterpret_cast<const char*>(&bits), 2);
    ofs.write("data", 4);
    ofs.write(reinterpret_cast<const char*>(&data_bytes), 4);
    ofs.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(data_bytes));
}

inline void write_stereo_float_wav(
    const std::filesystem::path& path,
    uint32_t sample_rate,
    uint16_t bits,
    const std::vector<double>& ch_l,
    const std::vector<double>& ch_r) {
    const uint32_t n = static_cast<uint32_t>(ch_l.size());
    const uint16_t bytes_per_sample = bits / 8u;
    const uint32_t data_bytes = n * 2u * bytes_per_sample;
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    auto wu16 = [&ofs](uint16_t v) { ofs.write(reinterpret_cast<const char*>(&v), 2); };
    auto wu32 = [&ofs](uint32_t v) { ofs.write(reinterpret_cast<const char*>(&v), 4); };
    ofs.write("RIFF", 4);
    wu32(48u + data_bytes);
    ofs.write("WAVEfmt ", 8);
    wu32(16u);
    wu16(3u);  // IEEE float
    wu16(2u);
    wu32(sample_rate);
    wu32(sample_rate * 2u * bytes_per_sample);
    wu16(2u * bytes_per_sample);
    wu16(bits);
    ofs.write("fact", 4);
    wu32(4u);
    wu32(n);
    ofs.write("data", 4);
    wu32(data_bytes);
    for (uint32_t i = 0; i < n; ++i) {
        if (bits == 32u) {
            const float l = static_cast<float>(ch_l[i]);
            const float r = static_cast<float>(ch_r[i]);
            ofs.write(reinterpret_cast<const char*>(&l), 4);
            ofs.write(reinterpret_cast<const char*>(&r), 4);
        } else {
            const double l = ch_l[i];
            const double r = ch_r[i];
            ofs.write(reinterpret_cast<const char*>(&l), 8);
            ofs.write(reinterpret_cast<const char*>(&r), 8);
        }
    }
}

}  // namespace tonemap::test_helpers
