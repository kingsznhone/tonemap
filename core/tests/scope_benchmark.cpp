#include "tonemap/engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: tonemap_scope_benchmark <audio-file>\n";
        return 2;
    }
    using Clock = std::chrono::steady_clock;
    tonemap::Engine engine;
    std::string error;
    const auto doc = engine.open_document(argv[1], &error, false);
    if (!doc) {
        std::cerr << error << '\n';
        return 1;
    }
    const double position = std::min(180.0, doc->duration_sec * 0.75);
    auto sample = [&](double time) {
        const auto start = Clock::now();
        const auto payload = engine.sample_stereo_scope(doc->doc_id, time);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        if (payload.empty()) std::cerr << "Empty scope payload at " << time << '\n';
        return ms;
    };
    const double cold_ms = sample(position);
    std::vector<double> warm;
    warm.reserve(600);
    for (int i = 0; i < 600; ++i) warm.push_back(sample(position + i / 6000.0));
    std::sort(warm.begin(), warm.end());
    double sum = 0;
    for (double value : warm) sum += value;
    std::cout << "{\"sampleRate\":" << doc->sample_rate
              << ",\"positionSec\":" << position
              << ",\"coldSeekMs\":" << cold_ms
              << ",\"warmMeanMs\":" << sum / static_cast<double>(warm.size())
              << ",\"warmP95Ms\":" << warm[570]
              << ",\"warmMaxMs\":" << warm.back() << "}\n";
}
