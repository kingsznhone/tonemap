#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "tonemap/engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

constexpr double kTwoPi = 6.2831853071795864769;

struct ScopeFixture {
    std::filesystem::path path;
    uint32_t sample_rate;
    std::vector<int16_t> pcm;

    ScopeFixture(uint32_t sr, const std::string& mode) : sample_rate(sr) {
        path = std::filesystem::temp_directory_path() /
            ("tonemap_scope_" + std::to_string(sr) + "_" + mode + ".wav");
        const uint32_t count = sr / 10u;
        pcm.resize(static_cast<size_t>(count) * 2u);
        uint32_t random = 42u;
        for (uint32_t i = 0; i < count; ++i) {
            const double phase = kTwoPi * (mode == "high" ? 8000.0 : 1000.0) * i / sr;
            double l = 0.9 * std::sin(phase);
            double r = l;
            if (mode == "anti") r = -l;
            if (mode == "quadrature") r = 0.9 * std::cos(phase);
            if (mode == "left") r = 0.0;
            if (mode == "silence") l = r = 0.0;
            if (mode == "noise") {
                random = random * 1664525u + 1013904223u;
                l = 0.9 * (static_cast<double>(random) / 2147483648.0 - 1.0);
                random = random * 1664525u + 1013904223u;
                r = 0.9 * (static_cast<double>(random) / 2147483648.0 - 1.0);
            }
            pcm[i * 2u] = static_cast<int16_t>(std::lround(l * 32767.0));
            pcm[i * 2u + 1u] = static_cast<int16_t>(std::lround(r * 32767.0));
        }
        std::ofstream out(path, std::ios::binary);
        auto u16 = [&out](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
        auto u32 = [&out](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
        out.write("RIFF", 4);
        u32(36u + count * 4u);
        out.write("WAVEfmt ", 8);
        u32(16);
        u16(1);
        u16(2);
        u32(sr);
        u32(sr * 4u);
        u16(4);
        u16(16);
        out.write("data", 4);
        u32(count * 4u);
        out.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(pcm.size() * sizeof(int16_t)));
    }

    ~ScopeFixture() {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }

    std::string utf8_path() const {
        const auto utf8 = path.u8string();
        return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
    }
};

template <typename T>
T field(const std::vector<uint8_t>& bytes, size_t offset) {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

void require_consecutive(const ScopeFixture& fixture, const std::vector<uint8_t>& scope,
                         uint32_t expected_count, size_t start) {
    REQUIRE(scope.size() == 16u + static_cast<size_t>(expected_count) * 8u);
    REQUIRE(std::memcmp(scope.data(), "TMS1", 4) == 0);
    REQUIRE(field<uint32_t>(scope, 4) == expected_count);
    for (size_t i = 0; i < static_cast<size_t>(expected_count) * 2u; ++i) {
        const float expected = static_cast<float>(fixture.pcm[start * 2u + i]) / 32768.0f;
        REQUIRE(field<float>(scope, 16u + i * 4u) == Catch::Approx(expected).margin(1e-7));
    }
}

}  // namespace

TEST_CASE("Stereo scope preserves consecutive PCM at common and high sample rates", "[scope]") {
    for (uint32_t sr : {44100u, 48000u, 96000u, 192000u, 384000u, 768000u}) {
        CAPTURE(sr);
        ScopeFixture fixture(sr, "high");
        tonemap::Engine engine;
        const auto meta = engine.open_document(fixture.utf8_path(), nullptr, false);
        REQUIRE(meta.has_value());
        const auto count = std::clamp(sr / 40u, 64u, 16384u);
        const size_t start = sr / 20u - count / 2u;
        const auto full = engine.sample_stereo_scope(meta->doc_id, 0.05);
        require_consecutive(fixture, full, count, start);

        // Small callers receive the centered consecutive segment, never skipped samples.
        const auto limited = engine.sample_stereo_scope(meta->doc_id, 0.05, 256);
        require_consecutive(fixture, limited, 256, start + (count - 256u) / 2u);
        REQUIRE(field<float>(limited, 8) == field<float>(full, 8));
        REQUIRE(field<float>(limited, 12) == field<float>(full, 12));
        const auto minimum = engine.sample_stereo_scope(meta->doc_id, 0.05, 0);
        require_consecutive(fixture, minimum, 64, start + (count - 64u) / 2u);

        require_consecutive(fixture, engine.sample_stereo_scope(meta->doc_id, 0.0), count, 0);
        REQUIRE(engine.close_document(meta->doc_id));
    }
}

TEST_CASE("Stereo scope metering matches known stereo signals", "[scope]") {
    for (const std::string mode : {"mono", "anti", "quadrature", "left", "silence", "noise"}) {
        CAPTURE(mode);
        ScopeFixture fixture(48000, mode);
        tonemap::Engine engine;
        const auto meta = engine.open_document(fixture.utf8_path(), nullptr, false);
        REQUIRE(meta.has_value());
        const auto scope = engine.sample_stereo_scope(meta->doc_id, 0.05);
        require_consecutive(fixture, scope, 1200, 1800);
        const float corr = field<float>(scope, 8);
        const float bal = field<float>(scope, 12);
        REQUIRE(std::isfinite(corr));
        REQUIRE(std::isfinite(bal));
        const float expected_corr = mode == "mono" ? 1.0f : mode == "anti" ? -1.0f : 0.0f;
        REQUIRE(corr == Catch::Approx(expected_corr).margin(mode == "noise" ? 0.1 : 0.001));
        REQUIRE(bal == Catch::Approx(mode == "left" ? -1.0f : 0.0f).margin(mode == "noise" ? 0.1 : 0.001));
        REQUIRE(engine.close_document(meta->doc_id));
    }
}
