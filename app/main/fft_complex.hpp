// fft_complex.hpp — the complex FFT the reverb's convolution runs on
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// A plain radix-2 Cooley-Tukey in float, unscaled: output = the DFT of
// the input, complex interleaved (Re[0], Im[0], ... Re[N-1], Im[N-1]),
// natural order in and out. Written here rather than esp-dsp's fc32: on
// the chip that one was given a correctly sized table and 16-byte-aligned
// buffers and still returned inf and corrupted memory on a plain cosine,
// so the convolution it fed was garbage (the metallic tail).
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace fft_detail {

// The twiddle table, built once for the largest transform used (N/2
// complex entries: e^(−2πik/N)).
inline void fft_twiddles(int n, float *re, float *im) {
    static constexpr float two_pi = 6.283185307179586f;
    for (int k = 0; k < n / 2; k++) {
        const float a = -two_pi * static_cast<float>(k) / static_cast<float>(n);
        re[k]         = std::cos(a);
        im[k]         = std::sin(a);
    }
}

} // namespace fft_detail

inline void fft_complex_init(int) {}

inline void fft_complex(float *data, int n) {
    static constexpr int max_n = 4096;
    static float tw_re[max_n / 2];
    static float tw_im[max_n / 2];
    static int tw_n = 0;
    if (n > tw_n) {
        fft_detail::fft_twiddles(n, tw_re, tw_im);
        tw_n = n;
    }
    // Bit-reversal permutation.
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            const float tr  = data[2 * i];
            const float ti  = data[2 * i + 1];
            data[2 * i]     = data[2 * j];
            data[2 * i + 1] = data[2 * j + 1];
            data[2 * j]     = tr;
            data[2 * j + 1] = ti;
        }
    }
    // Butterflies.
    for (int len = 2; len <= n; len <<= 1) {
        const int half = len / 2;
        const int step = n / len;
        for (int start = 0; start < n; start += len) {
            for (int k = 0; k < half; k++) {
                const float wr = tw_re[k * step];
                const float wi = tw_im[k * step];
                const int a    = 2 * (start + k);
                const int b    = a + 2 * half;
                const float xr = data[b] * wr - data[b + 1] * wi;
                const float xi = data[b] * wi + data[b + 1] * wr;
                data[b]        = data[a] - xr;
                data[b + 1]    = data[a + 1] - xi;
                data[a] += xr;
                data[a + 1] += xi;
            }
        }
    }
}
