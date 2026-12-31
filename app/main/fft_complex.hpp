// fft_complex.hpp — the complex FFT the reverb's convolution runs on
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The chip uses espressif/esp-dsp's optimised float radix-2 FFT
// (dsps_fft2r_fc32, unscaled: output = the DFT). The host test builds run
// the small double-precision reference below, unscaled the same way.
// The array is 2N floats: Re[0], Im[0], ... Re[N-1], Im[N-1], natural
// order on entry and exit.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#if defined(ESP_PLATFORM)
#include "dsps_fft2r.h"
#endif

#if defined(ESP_PLATFORM)
// Once, for the largest N that will be used.
inline void fft_complex_init(int n) {
    dsps_fft2r_init_fc32(nullptr, n);
}
inline void fft_complex(float *data, int n) {
    dsps_fft2r_fc32(data, n);
    dsps_bit_rev_fc32(data, n);
}
#else
inline void fft_complex_init(int) {}
inline void fft_complex(float *data, int n) {
    // Radix-2 DIT in double precision; the result is the unscaled DFT.
    std::vector<double> re(n), im(n);
    for (int i = 0; i < n; i++) {
        re[i] = data[2 * i];
        im[i] = data[2 * i + 1];
    }
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const double angle = -2.0 * 3.14159265358979323846 / len;
        for (int start = 0; start < n; start += len) {
            for (int k = 0; k < len / 2; k++) {
                const double wr = std::cos(angle * k);
                const double wi = std::sin(angle * k);
                const int a     = start + k;
                const int b     = a + len / 2;
                const double xr = re[b] * wr - im[b] * wi;
                const double xi = re[b] * wi + im[b] * wr;
                re[b]           = re[a] - xr;
                im[b]           = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        data[2 * i]     = static_cast<float>(re[i]);
        data[2 * i + 1] = static_cast<float>(im[i]);
    }
}
#endif

// The DFT of 2N real samples by an N-point complex FFT. The samples, two
// to a point, are the even ones as the real parts and the odd ones as the
// imaginary parts; the spectra of the two halves come apart by the
// symmetry of a real sequence's, and the odd half's is turned by half a
// bin on the way together. It takes half the points and half the working
// memory of a complex FFT over the same samples.
class RealFft {
public:
    // max_points is the largest N this will be asked for; a smaller N
    // must divide it.
    explicit RealFft(std::size_t max_points)
        : max_points_(max_points), turn_(max_points + 2) {
        fft_complex_init(static_cast<int>(max_points));
        for (std::size_t k = 0; k <= max_points / 2; k++) {
            const double angle = 3.14159265358979323846 * static_cast<double>(k)
                                 / static_cast<double>(max_points);
            turn_[2 * k]     = static_cast<float>(std::cos(angle));
            turn_[2 * k + 1] = static_cast<float>(-std::sin(angle));
        }
    }

    // data holds 2N samples on entry and the bins 0..N on exit, real and
    // imaginary parts in turn: 2N + 2 floats.
    void forward(float *data, std::size_t points) const {
        fft_complex(data, static_cast<int>(points));
        const std::size_t stride = max_points_ / points;
        const float even0        = data[0];
        const float odd0         = data[1];
        data[0]                  = even0 + odd0;
        data[1]                  = 0.0f;
        data[2 * points]         = even0 - odd0;
        data[2 * points + 1]     = 0.0f;
        for (std::size_t k = 1; k < points / 2; k++) {
            const std::size_t m = points - k;
            const float a = data[2 * k], b = data[2 * k + 1];
            const float c = data[2 * m], d = data[2 * m + 1];
            const float even_re = 0.5f * (a + c), even_im = 0.5f * (b - d);
            const float odd_re = 0.5f * (b + d), odd_im = 0.5f * (c - a);
            const float turn_re = turn_[2 * k * stride];
            const float turn_im = turn_[2 * k * stride + 1];
            const float re      = turn_re * odd_re - turn_im * odd_im;
            const float im      = turn_re * odd_im + turn_im * odd_re;
            data[2 * k]         = even_re + re;
            data[2 * k + 1]     = even_im + im;
            data[2 * m]         = even_re - re;
            data[2 * m + 1]     = im - even_im;
        }
        data[points + 1] = -data[points + 1];
    }

    // bins holds the bins 0..N; data gets the 2N samples they are the DFT
    // of, N times too large. The two must not overlap.
    void inverse(const float *bins, float *data, std::size_t points) const {
        const std::size_t stride = max_points_ / points;
        // The conjugate of the N-point spectrum goes in, and the
        // conjugate of its FFT is N times the inverse.
        data[0] = 0.5f * (bins[0] + bins[2 * points]);
        data[1] = 0.5f * (bins[2 * points] - bins[0]);
        for (std::size_t k = 1; k < points / 2; k++) {
            const std::size_t m = points - k;
            const float a = bins[2 * k], b = bins[2 * k + 1];
            const float c = bins[2 * m], d = bins[2 * m + 1];
            const float even_re = 0.5f * (a + c), even_im = 0.5f * (b - d);
            const float half_re = 0.5f * (a - c), half_im = 0.5f * (b + d);
            const float turn_re = turn_[2 * k * stride];
            const float turn_im = turn_[2 * k * stride + 1];
            const float odd_re  = turn_re * half_re + turn_im * half_im;
            const float odd_im  = turn_re * half_im - turn_im * half_re;
            data[2 * k]         = even_re - odd_im;
            data[2 * k + 1]     = -(even_im + odd_re);
            data[2 * m]         = even_re + odd_im;
            data[2 * m + 1]     = even_im - odd_re;
        }
        data[points]     = bins[points];
        data[points + 1] = bins[points + 1];
        fft_complex(data, static_cast<int>(points));
        for (std::size_t n = 0; n < points; n++) {
            data[2 * n + 1] = -data[2 * n + 1];
        }
    }

private:
    std::size_t max_points_;
    // The half-bin turns for max_points: cos and -sin of pi k / N, k from
    // 0 to N/2.
    std::vector<float> turn_;
};
