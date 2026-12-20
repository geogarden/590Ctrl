#pragma once

#include <fftw3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

namespace pan {
constexpr int rate = 2048000;
constexpr int size = 65536;
constexpr double binHz = double(rate) / size;
constexpr bool direct(int hz) { return hz < 25000000; }
constexpr int minimumHz = 100000;
constexpr int maximumHz = 1750000000;
constexpr bool valid(int hz) { return hz >= minimumHz && hz <= maximumHz; }
constexpr int captureCenter(int hz) {
    const int upper = hz + 320000;
    return valid(upper) && direct(hz) == direct(upper) ? upper : hz - 320000;
}
constexpr bool recapture(int center, int view) {
    return !center || direct(center) != direct(view) || std::abs(view - center) > 500000;
}

struct Frame {
    int center = 0;
    std::vector<float> db;

    // Max pooling preserves narrow CW carriers even on a wide panorama.
    std::vector<float> pixels(int view, int span, int width) const {
        if (width <= 0 || db.size() != size || recapture(center, view))
            return {};
        std::vector<float> result(width);
        auto edge = [&](int x) {
            return int(std::ceil(size / 2 + (view - center + span * (double(x) / width - .5)) / binHz));
        };
        for (int x = 0; x < width; ++x) {
            int a = edge(x), b = edge(x + 1);
            if (a == b) {
                a = int(std::round(size / 2 + (view - center + span * ((x + .5) / width - .5)) / binHz));
                b = a + 1;
            }
            if (a < 0 || b > size) return {};
            result[x] = *std::max_element(db.begin() + a, db.begin() + b);
        }
        return result;
    }
};

class Spectrum {
    fftwf_complex *data = fftwf_alloc_complex(size);
    fftwf_plan plan = data ? fftwf_plan_dft_1d(size, data, data, FFTW_FORWARD, FFTW_ESTIMATE) : nullptr;
    std::vector<float> window = std::vector<float>(size);
public:
    Spectrum() {
        for (int i = 0; i < size; ++i)
            window[i] = (.5 - .5 * std::cos(2 * std::numbers::pi * i / size)) / 128.;
    }
    Spectrum(const Spectrum &) = delete;
    Spectrum &operator=(const Spectrum &) = delete;
    ~Spectrum() {
        if (plan) fftwf_destroy_plan(plan);
        fftwf_free(data);
    }
    bool ready() const { return plan != nullptr; }
    Frame transform(const uint8_t *iq, int center) {
        double re = 0, im = 0;
        for (int i = 0; i < size; ++i) {
            re += iq[i*2];
            im += iq[i*2+1];
        }
        for (int i = 0; i < size; ++i) {
            data[i][0] = (iq[i*2] - re / size) * window[i];
            data[i][1] = (iq[i*2+1] - im / size) * window[i];
        }
        fftwf_execute(plan);
        Frame out{center, std::vector<float>(size)};
        for (int i = 0; i < size; ++i) {
            const auto &v = data[(i + size / 2) % size];
            out.db[i] = 10.f * std::log10((v[0]*v[0] + v[1]*v[1]) * (4.f / size / size) + 1e-16f);
        }
        return out;
    }
};
}
