// reverb_test.cpp — the FDN plate reverb on the host
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <vector>

#include "reverb_core.hpp"

namespace {
int errors = 0;
void check(bool ok, const char *what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) {
        errors++;
    }
}
} // namespace

int main() {
    using effects::Reverb;
    // 1. an impulse through the default plate decays smoothly
    {
        Reverb rv;
        rv.build(1.5f, 400);
        const std::size_t n = 48000 * 3;
        std::vector<int32_t> il(n, 0), ir(n, 0), ol(n, 0), orr(n, 0);
        il[0] = effects::one_q14;
        ir[0] = effects::one_q14;
        rv.process(il.data(), ir.data(), ol.data(), orr.data(), n);
        double e1 = 0, e2 = 0, e3 = 0;
        for (std::size_t i = 0; i < n; i++) {
            if (!(ol[i] == ol[i])) {
                errors++;
            }
            double v = (double) ol[i] * ol[i] / (16384.0 * 16384.0);
            if (i >= 4800 && i < 14400) {
                e1 += v;
            }
            if (i >= 19200 && i < 28800) {
                e2 += v;
            }
            if (i >= 38400 && i < 45600) {
                e3 += v;
            }
        }
        std::printf(
                "  energies: 0.1-0.3s %.4g, 0.4-0.6s %.4g, 0.8-0.95s %.4g\n",
                e1, e2, e3);
        check(e1 > 0.0 && e2 > 0.0, "the tail is sounding at 0.5 s");
        check(e2 < e1, "the tail decays");
        check(e3 < e2, "the tail keeps decaying");
        int32_t pk = 0;
        for (std::size_t i = 0; i < n; i++) {
            pk = std::max(pk, std::abs(ol[i]));
        }
        const float pkf = static_cast<float>(pk) / 16384.0f;
        check(pkf > 0.01f && pkf < 10.0f, "the wet has sensible level");
        double el = 0, er = 0, dot = 0;
        for (std::size_t i = 0; i < n; i++) {
            el += ol[i] * ol[i];
            er += orr[i] * orr[i];
            dot += ol[i] * orr[i];
        }
        check(el > 0 && er > 0, "both channels sound");
        check(std::fabs(dot) < 0.5 * sqrt(el * er),
              "the channels are decorrelated");
    }
    // 2. echo density: early response is dense (no sparse taps)
    {
        Reverb rv;
        rv.build(1.5f, 400);
        const std::size_t n = 48000;
        std::vector<int32_t> il(n, 0), ir(n, 0), ol(n, 0), orr(n, 0);
        il[0] = effects::one_q14;
        ir[0] = effects::one_q14;
        rv.process(il.data(), ir.data(), ol.data(), orr.data(), n);
        int nonzero = 0;
        for (std::size_t i = 4800; i < 7200; i++) {
            if (std::abs(ol[i]) > 1e-5f) {
                nonzero++;
            }
        }
        std::printf("  density 0.1-0.15s: %d%% of samples nonzero\n",
                    nonzero * 100 / 2400);
        check(nonzero > 1800, "echo density is full in the early tail");
    }
    // 3. tone: little bass, keeps mids
    {
        Reverb rv;
        rv.build(1.5f, 400);
        auto measure = [&](float freq) {
            const std::size_t n = 96000; // 2 s: the tank takes a second to fill
            std::vector<int32_t> il(n), ir(n), ol(n), orr(n, 0);
            for (std::size_t i = 0; i < n; i++) {
                il[i] = ir[i] = static_cast<int32_t>(
                        effects::one_q14
                        * std::sin(2 * 3.14159265f * freq * i / 48000.0f));
            }
            rv.reset();
            rv.process(il.data(), ir.data(), ol.data(), orr.data(), n);
            double s = 0;
            for (std::size_t i = 24000; i < n; i++) {
                s += (double) ol[i] * ol[i];
            }
            return std::sqrt(s / 24000.0) / 16384.0;
        };
        const double lo = measure(50.0f);
        const double hi = measure(1000.0f);
        std::printf("  wet RMS: 50 Hz %.4f, 1 kHz %.4f\n", lo, hi);
        check(hi > 3.0 * lo, "the wet keeps little of 50 Hz");
        check(hi > 0.01, "the 1 kHz wet is not silent");
    }
    // 4. silence in, silence out
    {
        Reverb rv;
        std::vector<int32_t> z(4800, 0.0f), ol(4800), orr(4800);
        rv.process(z.data(), z.data(), ol.data(), orr.data(), 4800);
        bool silent = true;
        for (int i = 0; i < 4800; i++) {
            if (ol[i] != 0.0f || orr[i] != 0.0f) {
                silent = false;
            }
        }
        check(silent, "silence in, silence out");
    }
    std::printf("\nreverb: %s\n", errors == 0 ? "ALL PASS" : "FAIL");
    return errors == 0 ? 0 : 1;
}
