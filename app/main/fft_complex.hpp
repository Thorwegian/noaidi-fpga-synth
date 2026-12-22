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

#include <cstdint>

#if defined(ESP_PLATFORM)
#include "dsps_fft2r.h"
#else
#include <cmath>
#include <vector>
#endif

#if defined(ESP_PLATFORM)
// Once, for the largest N that will be used. esp-dsp's table must be
// sized to the configured maximum (CONFIG_DSP_MAX_FFT_SIZE), not to the
// transform actually used: a table sized to N=2048 is read past its end
// by the N=2048 transform, and the garbage twiddles gave a metallic tail.
inline void fft_complex_init(int n) {
    (void) n;
    dsps_fft2r_init_fc32(nullptr, CONFIG_DSP_MAX_FFT_SIZE);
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
