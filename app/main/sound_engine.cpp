// sound_engine.cpp — the Noaidi's graph wired, and its parameters, events and voices as the CSP's words
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// Words are Q4.14; pitch, cutoff and resonance are octaves, so a semitone of
// the tree's is a twelfth of a word's 1.0.

#include "sound_engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

#include "csp/envelope.hpp"
#include "csp/lfo.hpp"
#include "preset_units.hpp"

namespace {

using Graph    = csp::DspGraph;
using Field    = Graph::Field;
using Width    = Graph::Width;
using Overflow = Graph::Overflow;
using Wiring   = SoundEngine::Wiring;
using Wire     = Wiring::Wire;
using Record   = Wiring::Record;
using Write    = SoundEngine::Write;
using Writes   = std::vector<Write>;

constexpr int channel_count      = SoundEngine::channel_count;
constexpr int voice_count        = SoundEngine::voice_count;
constexpr int partials_per_voice = SoundEngine::partials_per_voice;

// ---- the wiring ---------------------------------------------------------------------------------

// A number as a raw word, to the nearest: a constant of the graph's.
constexpr int32_t raw_word(double value) {
    return static_cast<int32_t>(value * csp::word_one
                                + (value < 0 ? -0.5 : 0.5));
}

constexpr int32_t full =
        raw_word(1.0); // an envelope's level at the attack's end

// A glide's knee is half the time of the shortest glide the CC map reaches
// (31.25 ms). The curve's progress runs 0 … glide_scale, so its scaled
// quadratic coefficient stays inside a word for the longest glide too.
constexpr float glide_knee_seconds = 0.015625f;
// The knee's share of the glide is capped at 35%: a knee's clamped distance,
// squared in a word, saturates above that fraction and bends the curve's
// landing on the shortest glide settings.
constexpr float glide_knee_max_fraction = 0.35f;
// The progress runs 0 … glide_scale. Its top equals the word maximum, so a
// saturated dword holds the progress at 8.0 and the glide stays on its note.
constexpr float glide_scale       = 8.0f;
constexpr int32_t glide_scale_raw = (1 << 17) - 2;

// The waves' scales, and the sine's constants: the parabola's, and the
// correction's.
constexpr int32_t eighth  = raw_word(0.125);
constexpr int32_t quarter = raw_word(0.25);
// The shape word's thresholds: the shape is a value, and a compare takes its
// constant as a word.
constexpr int32_t two                  = 2 * full;
constexpr int32_t three                = 3 * full;
constexpr int32_t four                 = raw_word(4.0);
constexpr int32_t minus_four           = raw_word(-4.0);
constexpr int32_t correction           = raw_word(0.225);
constexpr int32_t one_minus_correction = raw_word(1.0) - correction;

// A segment's fields in its record, and a channel's fields behind its
// segments. Behind those are the fields of each LFO the wiring has move
// anything, its fade's step and then its swings, and the pulse widths' bases
// where an LFO moves the pulse width.
enum { field_target, field_rate };
enum {
    field_bend = Wiring::envelope_count * Wiring::stage_count,
    field_cutoff,
    field_mod_cut_amount,
    field_mod_pit_amount,
    field_key_track,
    field_glide_step,
    field_lfos
};

// The field of the step of a voice's fade for an LFO: the first of the
// LFO's fields.
int fade_step_field(const Wiring::Paths &paths, size_t lfo) {
    int field = field_lfos;
    for (size_t l = 0; l < lfo; ++l) {
        if (paths.moves[l].any()) {
            field += 1 + static_cast<int>(paths.moves[l].count());
        }
    }
    return field;
}

// The field of an LFO's swing of what it moves, which the wiring has.
int swing_field(const Wiring::Paths &paths, size_t lfo, int what) {
    int field = fade_step_field(paths, lfo) + 1;
    for (int k = 0; k < what; ++k) {
        field += paths.moves[lfo][static_cast<size_t>(k)];
    }
    return field;
}

// The field of an oscillator's pulse width, behind the LFOs' fields.
int duty_field(const Wiring::Paths &paths, size_t oscillator) {
    return fade_step_field(paths, Wiring::channel_lfo_count)
           + static_cast<int>(oscillator);
}

// An LFO record's fields: its step, a depth onto each of what it moves, and
// its shape.
constexpr int lfo_field_step  = 0;
constexpr int lfo_field_depth = 1;
constexpr int lfo_field_shape = lfo_field_depth + Wiring::moved_count;

// The record of a channel's LFO: what its knobs set.
void wire_lfo(Graph &graph, Wiring::Lfo &lfo) {
    lfo.step  = graph.source(Width::dword);
    lfo.shape = graph.source();
    for (Wire &depth : lfo.depth) {
        depth = graph.source();
    }
    std::vector<Field> fields{lfo.step};
    for (const Wire depth : lfo.depth) {
        fields.emplace_back(depth);
    }
    fields.emplace_back(lfo.shape);
    lfo.record = graph.record(fields);
}

// The four waves at a phase, each at full scale, and the shape word's pick
// among them: the saw and the triangle scale the phase, the square is its
// sign from 1.0 to the negative constant, and the sine is a parabola and a
// correction by its own square. The square's 1.0 is a word, a row holding one
// constant already.
Wire wave_at(Graph &graph, const Wiring &wiring, Wire phase, Wire shape) {
    const Wire saw      = graph.multiply(phase, graph.constant(eighth));
    const Wire square   = graph.select(phase, {}, csp::Condition::negative,
                                       wiring.one, graph.constant(-full));
    const Wire triangle = graph.sum(
            graph.multiply(graph.absolute(phase), graph.constant(quarter)),
            graph.constant(-full));
    Wire t       = graph.multiply(graph.absolute(saw), saw);
    t            = graph.multiply(t, graph.constant(minus_four));
    t            = graph.multiply_add(t, saw, graph.constant(four));
    const Wire z = graph.multiply(t, graph.absolute(t));
    Wire sine    = graph.multiply(t, graph.constant(one_minus_correction));
    sine         = graph.multiply_add(sine, z, graph.constant(correction));
    // three compares deep, so that one of the four is the wave
    const Wire low  = graph.select(shape, graph.constant(full),
                                   csp::Condition::negative, square, saw);
    const Wire high = graph.select(shape, graph.constant(three),
                                   csp::Condition::negative, sine, triangle);
    return graph.select(shape, graph.constant(two), csp::Condition::negative,
                        high, low);
}

void wire_channel(Graph &graph, Wiring &wiring, int c) {
    Wiring::Channel &channel   = wiring.channels[static_cast<size_t>(c)];
    const Wiring::Paths &paths = wiring.paths;
    // every LFO is a record: where a channel's LFO wire can be plugged in
    std::vector<Record> lfo_records;
    for (const Wiring::Lfo &lfo : wiring.lfos) {
        lfo_records.push_back(lfo.record);
    }
    // each LFO's swing of each of what it moves: its wave by the depth its
    // record holds
    for (size_t l = 0; l < channel.lfo.size(); ++l) {
        if (paths.moves[l].none()) {
            continue;
        }
        channel.lfo[l]       = graph.pointer(lfo_records);
        channel.fade_step[l] = graph.source(Width::dword);
        // The phase is the channel's, and free-running: zero when the
        // program loads, and nothing writes it again.
        const Wire before = graph.delay(Width::dword);
        channel.phase[l]  = before;
        // −8 … +8, wrapping: one cycle
        const Wire phase =
                graph.sum(before, graph.through(channel.lfo[l], lfo_field_step),
                          {}, Overflow::wrap);
        graph.connect(before, phase);
        const Wire wave =
                wave_at(graph, wiring, phase,
                        graph.through(channel.lfo[l], lfo_field_shape));
        for (size_t k = 0; k < channel.swing[l].size(); ++k) {
            if (!paths.moves[l][k]) {
                continue;
            }
            const Wire depth = graph.through(
                    channel.lfo[l], lfo_field_depth + static_cast<int>(k));
            // The gain only dips: the wave from −2 to 0, by half the dip.
            // The pipeline holds a voice's gain at unity, so a swing above
            // the envelope's level would be cut off at a full level. The
            // pulse width only leaves the preset's, to one side of it: the
            // wave from 0 to 2, by half the way. A width and its mirror in
            // the square sound alike, so a swing to both sides of a square
            // is no modulation at all.
            const Wire offset = k == Wiring::moves_gain ? graph.constant(-full)
                                : k == Wiring::moves_duty ? graph.constant(full)
                                                          : Wire{};
            channel.swing[l][k] = graph.multiply(
                    offset.node < 0 ? wave : graph.sum({}, wave, offset),
                    depth);
        }
    }
    channel.bend           = graph.source();
    channel.cutoff_base    = graph.source();
    channel.key_track      = graph.source();
    channel.mod_cut_amount = graph.source();
    channel.mod_pit_amount = graph.source();
    channel.glide_step     = graph.source(Width::dword);
    // the cutoff and the tracking of the bend
    channel.cutoff = graph.sum(graph.multiply(channel.bend, channel.key_track),
                               channel.cutoff_base);

    // the record a voice reaches: the envelopes' segments, then the fields
    std::vector<Field> fields;
    for (auto &envelope : channel.segments) {
        for (Wiring::Segment &segment : envelope) {
            segment.target = graph.source(Width::dword);
            segment.rate   = graph.source(Width::dword);
            const std::vector<Field> pair{segment.target, segment.rate};
            segment.record = graph.record(pair);
            fields.push_back(segment.record);
        }
    }
    fields.push_back(channel.bend);
    fields.push_back(channel.cutoff);
    fields.push_back(channel.mod_cut_amount);
    fields.push_back(channel.mod_pit_amount);
    fields.push_back(channel.key_track);
    fields.push_back(channel.glide_step);
    for (size_t l = 0; l < channel.swing.size(); ++l) {
        if (paths.moves[l].none()) {
            continue;
        }
        fields.push_back(channel.fade_step[l]);
        for (size_t k = 0; k < channel.swing[l].size(); ++k) {
            if (paths.moves[l][k]) {
                fields.push_back(channel.swing[l][k]);
            }
        }
    }
    // The pulse widths are a voice's sums where an LFO moves them, around
    // these; where none does they are the channel's sink words.
    if (paths.moved(Wiring::moves_duty)) {
        for (Wire &base : channel.duty_base) {
            base = graph.source();
            fields.push_back(base);
        }
    }
    channel.record = graph.record(fields);
}

void wire_voice(Graph &graph, Wiring &wiring, int v) {
    Wiring::Voice &voice       = wiring.voices[static_cast<size_t>(v)];
    const Wiring::Paths &paths = wiring.paths;
    std::vector<Record> channel_records;
    for (const Wiring::Channel &channel : wiring.channels) {
        channel_records.push_back(channel.record);
    }
    voice.channel = graph.pointer(channel_records);
    voice.note    = graph.source();
    // The voice's glided note: a straight ramp in the log pitch from where
    // it stands to the note, with a soft quadratic knee at each end, like a
    // compressor's knee. Progress is a dword the engine restarts at every
    // note on; a pass adds the channel's step, scaling it from 0 to
    // glide_scale over the glide time. Where the progress is zero the start
    // is the pitch already sounding. The curve is
    //   B + A q + D (K − q)² − D (q − E)²
    // with the squared terms clamped at zero, so its slope is zero at both
    // ends and constant through the middle.
    voice.glide_from  = graph.source();
    voice.glide_phase = graph.delay(Width::dword);
    voice.glide_a     = graph.source();
    voice.glide_b     = graph.source();
    voice.glide_d     = graph.source();
    voice.glide_knee  = graph.source();
    const Wire q      = graph.multiply(voice.glide_phase, graph.constant(full));
    const Wire start  = graph.maximum(graph.difference(voice.glide_knee, q),
                                      graph.constant(0));
    const Wire end    = graph.maximum(
            graph.sum(q, voice.glide_knee, graph.constant(-glide_scale_raw)),
            graph.constant(0));
    const Wire start2 = graph.multiply(start, start);
    const Wire end2   = graph.multiply(end, end);
    const Wire base   = graph.multiply_add(voice.glide_b, q, voice.glide_a);
    const Wire shape  = graph.multiply_add(base, graph.difference(start2, end2),
                                           voice.glide_d);
    const Wire span   = graph.difference(voice.note, voice.glide_from);
    const Wire glided = graph.multiply_add(voice.glide_from, span, shape);
    const Wire phase =
            graph.multiply_add(voice.glide_phase, wiring.one,
                               graph.through(voice.channel, field_glide_step));
    graph.connect(voice.glide_phase, phase);
    const Wire note = glided;
    std::array<Wire, Wiring::envelope_count> envelope;
    for (size_t e = 0; e < envelope.size(); ++e) {
        voice.velocity[e] = graph.source();
        // the stage is the offset of a segment in the channel's record; the
        // attack ends when the level is full, and the decay is the next
        const Wire stage  = graph.delay();
        const Wire before = graph.delay(Width::dword);
        const Wire decay  = graph.offset_of(
                wiring.channels[0].segments[e][Wiring::stage_decay].record);
        const Wire now = graph.select(before, graph.constant(full),
                                      csp::Condition::negative,
                                      graph.maximum(stage, decay), stage);
        graph.connect(stage, now);
        voice.stage[e] = stage;
        // the level goes a rate's share of its distance to the target
        const Wire distance = graph.difference(
                graph.through(voice.channel, now, field_target), before);
        const Wire level = graph.multiply_add(
                before, distance,
                graph.through(voice.channel, now, field_rate));
        graph.connect(before, level);
        voice.level[e] = before;
        envelope[e]    = graph.multiply(level, voice.velocity[e]);
    }
    // How much the voice takes of each of its channel's LFOs. Its fade
    // rises from nothing at its note on, which the engine writes, by the
    // channel's step a pass, and counts for no more than 1.0; the voice
    // takes the square of that, so the LFO comes in slowly at first and is
    // all there when the delay has passed.
    std::array<Wire, Wiring::channel_lfo_count> taken;
    for (size_t l = 0; l < voice.fade.size(); ++l) {
        if (paths.moves[l].none()) {
            continue;
        }
        const Wire before = graph.delay(Width::dword);
        const Wire risen  = graph.sum(
                before, {},
                graph.through(voice.channel, fade_step_field(paths, l)));
        graph.connect(before, risen);
        voice.fade[l]      = before;
        const Wire reached = graph.minimum(risen, graph.constant(full));
        taken[l]           = graph.multiply(reached, reached);
    }
    // `value` and what the voice takes of the LFOs onto `what`: each one's
    // swing, by the voice's fade for that LFO.
    auto swung = [&](Wire value, int what) {
        for (size_t l = 0; l < voice.fade.size(); ++l) {
            if (paths.moves[l][static_cast<size_t>(what)]) {
                value = graph.multiply_add(
                        value, taken[l],
                        graph.through(voice.channel,
                                      swing_field(paths, l, what)));
            }
        }
        return value;
    };
    // The mod envelope's two amounts: the pitch's is taken as it stands, a
    // pitch depth staying inside a word's eight octaves; the cutoff's is a
    // quarter of itself in its word, a depth reaching 32 octaves where a
    // word holds 8, and its product is taken four times.
    const Wire pitch = graph.multiply_add(
            swung(graph.sum(note, graph.through(voice.channel, field_bend)),
                  Wiring::moves_pitch),
            envelope[Wiring::envelope_mod],
            graph.through(voice.channel, field_mod_pit_amount));
    Wire cutoff =
            graph.multiply(envelope[Wiring::envelope_mod],
                           graph.through(voice.channel, field_mod_cut_amount));
    cutoff = graph.multiply(cutoff, graph.constant(4 * csp::word_one));
    cutoff = graph.multiply_add(cutoff, note,
                                graph.through(voice.channel, field_key_track));
    cutoff = graph.sum(swung(cutoff, Wiring::moves_cutoff),
                       graph.through(voice.channel, field_cutoff));
    // the gain, less the LFOs' dips: each a share of the gain itself
    Wire gain = envelope[Wiring::envelope_amp];
    if (paths.moved(Wiring::moves_gain)) {
        gain = graph.multiply(gain, graph.sum(swung({}, Wiring::moves_gain),
                                              graph.constant(full)));
    }
    const int sinks = Wiring::VoiceSink::base + Wiring::VoiceSink::block * v;
    graph.sink(sinks + Wiring::VoiceSink::pitch, pitch);
    if (paths.moved(Wiring::moves_pitch_2)) {
        graph.sink(sinks + Wiring::VoiceSink::pitch_2,
                   graph.sum({}, pitch, swung({}, Wiring::moves_pitch_2)));
    }
    graph.sink(sinks + Wiring::VoiceSink::cutoff, cutoff);
    graph.sink(sinks + Wiring::VoiceSink::gain, gain);
    // the pulse widths: one swing, around each oscillator's own
    if (paths.moved(Wiring::moves_duty)) {
        const Wire swing = swung({}, Wiring::moves_duty);
        for (size_t oscillator = 0; oscillator < PRESET_NUM_OSC; ++oscillator) {
            graph.sink(sinks
                               + (oscillator == 0 ? Wiring::VoiceSink::duty_0
                                                  : Wiring::VoiceSink::duty_1),
                       graph.sum({}, swing,
                                 graph.through(voice.channel,
                                               duty_field(paths, oscillator))));
        }
    }
}

// ---- a unit as a word ---------------------------------------------------------------------------

constexpr int32_t word_one  = csp::word_one; // 1.0
constexpr int32_t word_max  = (1 << 17) - 1; // the largest word
constexpr int32_t word_min  = -(1 << 17);    // and the smallest
constexpr int64_t dword_one = int64_t{1} << csp::wide_fraction_bits;

constexpr float semitones_an_octave = 12.0f;
constexpr float decibels_an_octave  = 6.0205999f; // of gain: 20 log10(2)
constexpr int middle_c              = 60;         // the MIDI note
constexpr float middle_c_hz         = 261.62557f;

// The pulse width, in percent of the cycle: the square, and from there to
// the rail, which is 1.0 of the pulse width's word.
constexpr float square         = 50.0f;
constexpr float square_to_rail = 50.0f;

int32_t clamp_word(int64_t value) {
    return static_cast<int32_t>(std::clamp<int64_t>(value, word_min, word_max));
}

// A value as a word, to the nearest. It is clamped before it is rounded: an
// infinity is a value here (a resonance that self-oscillates).
int32_t word(float value) {
    constexpr float reach = 8.0f; // a word is Q4.14
    return clamp_word(std::lround(std::clamp(value, -reach, reach) * word_one));
}

// A number of semitones as a word of octaves.
int32_t octaves(float semitones) {
    return word(semitones / semitones_an_octave);
}

// A value as a dword, to the nearest.
int64_t dword(float value) {
    return std::llround(static_cast<double>(value) * dword_one);
}

// A gain in dB as an amplitude: nothing at minus infinity.
float amplitude(float decibels) {
    return std::exp2(decibels / decibels_an_octave);
}

// A dword's two words, the upper first.
void wide(Writes &writes, int address, int64_t raw36, bool force = false) {
    writes.push_back({address,
                      static_cast<int32_t>(csp::sign_extend(
                              raw36 >> csp::word_bits, csp::word_bits)),
                      force});
    writes.push_back(
            {address + 1,
             static_cast<int32_t>(csp::sign_extend(raw36, csp::word_bits)),
             force});
}

void put(Writes &writes, int address, int32_t raw, bool force = false) {
    writes.push_back({address, raw, force});
}

// The pitch word of a MIDI note, in octaves from middle C (Q4.14).
int32_t pitch_word(int note) {
    return word(static_cast<float>(note - middle_c) / semitones_an_octave);
}

// A glide's curve words for its time in seconds: the progress step per pass
// (zero when it does not glide), and the soft-knee curve's constants. The
// progress runs 0 … glide_scale; with k the knee's fraction of the time and
// v = 1/(1 − k), the curve is
//   B + A q + D (k·s − q)² − D (q − (1 − k)·s)²
// with the squares clamped at zero.
struct GlideCurveWords {
    int64_t step = 0;
    int32_t a = 0, b = 0, d = 0, knee = 0;
};

int64_t floor_shift(int64_t value, int shift) {
    if (value >= 0) {
        return value >> shift;
    }
    return -(((-value) + (int64_t{1} << shift) - 1) >> shift);
}

GlideCurveWords glide_curve_words(float glide_seconds) {
    GlideCurveWords out;
    const double glide = static_cast<double>(glide_seconds);
    const double k =
            glide > 0.0
                    ? std::min<double>(glide_knee_max_fraction,
                                       static_cast<double>(glide_knee_seconds)
                                               / glide)
                    : glide_knee_max_fraction;
    const double v = 1.0 / (1.0 - k);
    const double d = v / (2.0 * k * glide_scale * glide_scale);
    out.d          = word(static_cast<float>(d));
    out.knee       = word(static_cast<float>(k * glide_scale));
    // The linear part and offset are chosen to put the curve's endpoints
    // on 0 and 1 through the CSP's truncating word arithmetic, so the start
    // is exactly the pitch sounding and the end is the note. The CSP reads
    // the progress's saturated high word, one word short of 8.0.
    constexpr int64_t q_max     = (int64_t{1} << 17) - 1;
    constexpr int64_t full_word = 16384;
    const int64_t start2        = floor_shift(int64_t{out.knee} * out.knee, 14);
    const int64_t c0            = floor_shift(start2 * out.d, 14);
    const int64_t end_arg       = q_max + out.knee - glide_scale_raw;
    const int64_t end2          = floor_shift(end_arg * end_arg, 14);
    const int64_t nominal       = word(static_cast<float>(v / glide_scale));
    int64_t best_a              = nominal;
    int64_t best_b              = 0;
    int64_t best_err            = std::numeric_limits<int64_t>::max();
    for (int64_t a = nominal - 6; a <= nominal + 6; ++a) {
        const int64_t c_end =
                floor_shift(q_max * a, 14) + floor_shift(-end2 * out.d, 14);
        const double middle =
                static_cast<double>(-c0 + full_word - c_end) / 2.0;
        for (int delta = -1; delta <= 1; ++delta) {
            const int64_t b =
                    static_cast<int64_t>(std::llround(middle)) + delta;
            const int64_t error =
                    std::max(std::abs(b + c0), std::abs(b + c_end - full_word));
            if (error < best_err) {
                best_err = error;
                best_a   = a;
                best_b   = b;
            }
        }
    }
    out.a = static_cast<int32_t>(std::clamp<int64_t>(best_a, -131072, 131071));
    out.b = static_cast<int32_t>(std::clamp<int64_t>(best_b, -131072, 131071));
    if (glide > 0.0) {
        const double passes = glide * csp::pass_rate;
        out.step            = static_cast<int64_t>(std::ceil(
                static_cast<double>(glide_scale_raw)
                * static_cast<double>(int64_t{1} << csp::word_bits) / passes));
    }
    return out;
}

// The voice of a channel that played its last note: the one struck last
// among the channel's voices, held or still releasing; −1 for none.
int channel_voice(const std::array<SoundEngine::Voice, voice_count> &voices,
                  int c) {
    int pick = -1;
    for (int v = 0; v < voice_count; ++v) {
        const SoundEngine::Voice &voice = voices[static_cast<size_t>(v)];
        if (voice.state == SoundEngine::Voice::State::idle
            || voice.channel != c) {
            continue;
        }
        if (pick < 0
            || voice.struck > voices[static_cast<size_t>(pick)].struck) {
            pick = v;
        }
    }
    return pick;
}

// The loudness a note at the softest loses at a sensitivity of 100 %: ten
// octaves of gain, in proportion to the sensitivity and to how soft the
// note is (`param_conventions.md`). The pipeline's gain is linear, so
// the exponential is taken here, once per note: a soft note rises to a
// lower peak from the same floor.
constexpr float velocity_span = 10.0f * decibels_an_octave; // dB

// The amp envelope's amount for a note, as the amplitude the level is
// multiplied by. The velocity is linear, 1 at the hardest, and an envelope's
// sensitivity says how far a softer note scales its amount: not at all at
// 0 %, so that every note has the preset's full amount.
float amp_amount(const preset_t &preset, float velocity) {
    return amplitude(-velocity_span * (preset.amp_env.velocity / 100.0f)
                     * (1.0f - velocity));
}

// Velocity scales the mod envelope's amount more deeply than the amp's:
// at a sensitivity of 0 % the mod env is at full whatever the velocity, at
// 50 % the velocity scales it once, and at 100 % twice -- so a hard note
// opens the filter further. With a the sensitivity as a fraction and
// v the velocity, the three points (0, 1), (0.5, v), (1, 2v) are met by
//   (1 - a)(1 - 2a) + 2 a v,
// all products, no conditionals.
float mod_amount(const preset_t &preset, float velocity) {
    const float a = preset.mod_env.velocity / 100.0f;
    return (1.0f - a) * (1.0f - 2.0f * a) + 2.0f * a * velocity;
}

// The wiring's shape for a preset's LFO waveform.
int lfo_shape(waveform_t wave) {
    switch (wave) {
    case WAVE_SAW:
        return Wiring::shape_saw;
    case WAVE_PULSE:
        return Wiring::shape_square;
    case WAVE_TRI:
        return Wiring::shape_triangle;
    default:
        return Wiring::shape_sine;
    }
}

// What an LFO's destination moves, in the wiring.
int moved_by(lfo_dest_t destination) {
    switch (destination) {
    case LFO_DEST_PITCH:
        return Wiring::moves_pitch;
    case LFO_DEST_PITCH_2:
        return Wiring::moves_pitch_2;
    case LFO_DEST_CUTOFF:
        return Wiring::moves_cutoff;
    case LFO_DEST_AMPLITUDE:
        return Wiring::moves_gain;
    default:
        return Wiring::moves_duty;
    }
}

// What the wheel adds to one of its destinations, in that destination's
// unit: its position by the preset's amount where the preset routes it
// there, and nothing anywhere else.
float wheel_onto(const SoundEngine::Channel &channel,
                 wheel_dest_t destination) {
    return channel.wheel.destination == destination
                   ? channel.modulation * channel.wheel.amount
                   : 0.0f;
}

// The wheel's destination that is the depth of one of a channel's LFOs.
constexpr wheel_dest_t wheel_onto_lfo(size_t which) {
    return which == 0 ? WHEEL_DEST_LFO1_DEPTH : WHEEL_DEST_LFO2_DEPTH;
}

// ---- the voicing --------------------------------------------------------------------------------

// Unison offsets (symmetric, in steps of the preset's unison detune).
constexpr std::array<int8_t, 7> unison_7 = {-3, -2, -1, 0, 1, 2, 3};
constexpr std::array<int8_t, 4> unison_4 = {-3, -1, 1, 3};

// How the 8 partials of a voice sit on the two oscillators.
struct Voicing {
    uint8_t oscillator = 0;
    float detune       = 0.0f; // the unison spread, in semitones
    bool left          = false;
    bool right         = false;
    bool active        = false;
};

using VoicePlan = std::array<Voicing, partials_per_voice>;

// The plan for a voice structure and unison spread (semitones a step).
void voicing(voice_struct_t structure, float spread, VoicePlan &plan) {
    plan = VoicePlan{};
    switch (structure) {
    case VOICE_2_PLAIN:
        plan[0] = {0, 0.0f, true, true, true};
        plan[1] = {1, 0.0f, true, true, true};
        break;
    case VOICE_7_PLUS_1:
        for (size_t i = 0; i < unison_7.size(); ++i) {
            plan[i] = {0, unison_7[i] * spread, !(i & 1), (i & 1) != 0, true};
        }
        plan[7] = {1, 0.0f, true, true, true};
        break;
    case VOICE_4_PLUS_4:
        for (size_t i = 0; i < unison_4.size(); ++i) {
            plan[i] = {0, unison_4[i] * spread, !(i & 1), (i & 1) != 0, true};
            plan[i + 4] = {1, unison_4[i] * spread, !(i & 1), (i & 1) != 0,
                           true};
        }
        break;
    }
}

// The sink pointers of a voice's partial (its slot, 0–7, in the voice) on a
// channel. They change with the voice structure, which moves the slots
// between the oscillators, and with the paths: oscillator 2's own pitch and
// the pulse widths are the voice's where an LFO moves them.
SoundEngine::Pointers pointers_of(const Wiring::Paths &paths, int voice,
                                  int channel, int slot,
                                  const Voicing &partial) {
    auto index = [](int address) {
        return address - csp::sink_base;
    };
    using VoiceSink       = Wiring::VoiceSink;
    using ChannelSink     = Wiring::ChannelSink;
    const int voice_sinks = VoiceSink::base + voice * VoiceSink::block;
    const int sinks       = ChannelSink::base + channel * ChannelSink::block;
    const bool second     = partial.oscillator != 0;
    const int duty =
            paths.moved(Wiring::moves_duty)
                    ? voice_sinks
                              + (second ? VoiceSink::duty_1 : VoiceSink::duty_0)
                    : sinks
                              + (second ? ChannelSink::duty_1
                                        : ChannelSink::duty_0);
    return {
            index(voice_sinks
                  + (second && paths.moved(Wiring::moves_pitch_2)
                             ? VoiceSink::pitch_2
                             : VoiceSink::pitch)),
            index(sinks + ChannelSink::detune + slot),
            index(voice_sinks + VoiceSink::cutoff),
            index(voice_sinks + VoiceSink::gain),
            index(sinks + ChannelSink::gain_left + slot),
            index(sinks + ChannelSink::gain_right + slot),
            index(duty),
            index(sinks + ChannelSink::resonance),
            index(sinks + (second ? ChannelSink::mode_1 : ChannelSink::mode_0)),
            index(sinks + ChannelSink::send),
    };
}

// ---- the gains ----------------------------------------------------------------------------------
//
// A partial's gain on each side is the preset's gain and the channel's
// volume, less what the voicing takes off, summed in dB and made an
// amplitude once.
// With the gain and the volume at 0 dB a partial is at its full scale: one
// oscillator alone reaches 0 dBFS, and a sound of many partials is turned
// down by its preset's gain. Above 0 dB the word goes on to its own top,
// 8.0: the pipeline multiplies by a channel's gain of up to that
// (partial_pipeline.sv, S10), the mix sums in 32 bits and is held at the
// master limiter's input (synth_pkg.sv, limiter_input), so nothing wraps
// and the limiter takes it from there.

// What 100 % of the oscillator balance, the pan or the stereo spread takes
// off the side or the oscillator it turns down, in proportion below that;
// 100 % itself is a mute.
constexpr float turned_down_span = 63.0f / 16.0f * decibels_an_octave; // dB

float turned_down(float percent) {
    return percent / 100.0f * turned_down_span;
}

struct Gains {
    float left;
    float right;
};

Gains gains(const SoundEngine::Channel &channel, const Voicing &partial) {
    // the balance: + favours osc 2, − osc 1
    const float mix     = channel.voice.osc_mix;
    const float against = partial.oscillator == 0 ? mix : -mix;
    if (against >= 100.0f) {
        return {0.0f, 0.0f};
    }
    const float level = channel.part.gain + channel.strip.volume
                        - turned_down(std::max(against, 0.0f));
    // One side: `sits` is whether the partial sits on it (a centred partial
    // sits on both, a leaning unison partial on one), `away` how far the
    // pan turns from it. A leaning partial's far side loses the stereo
    // spread.
    const float spread = channel.voice.unison_stereo;
    auto side          = [&](bool sits, float away) {
        if (away >= 100.0f || (!sits && spread >= 100.0f)) {
            return 0.0f;
        }
        const float lost = turned_down(away + (sits ? 0.0f : spread));
        return amplitude(level - lost); // word() holds it inside the word
    };
    const float pan = channel.strip.pan;
    return {side(partial.left, std::max(pan, 0.0f)),
            side(partial.right, std::max(-pan, 0.0f))};
}

// ---- what changed -------------------------------------------------------------------------------

// Whether two tables of the tree hold the same. A table is floats and
// enumerations, four bytes each with nothing between them, so its bytes are
// its values.
template <typename Table>
bool same(const Table &a, const Table &b) {
    static_assert(std::is_trivially_copyable_v<Table>);
    return std::memcmp(&a, &b, sizeof(Table)) == 0;
}

} // namespace

// ---- the wiring ---------------------------------------------------------------------------------

SoundEngine::SoundEngine(Link &link) : link_(link) {}

// The paths the tree's program has: every one, whatever the tree holds. A
// knob loads no program, so what a knob reaches is wired once a program is
// loaded, and an LFO's depth, shape and destination are knobs.
Wiring::Paths SoundEngine::paths() const {
    return Wiring::Paths::every();
}

// The synth as a graph, with the paths named: a depth onto what an LFO does
// not move is not wired.
std::unique_ptr<SoundEngine::Wired>
SoundEngine::wired_for(const Wiring::Paths &paths) {
    auto wired     = std::make_unique<Wired>();
    Graph &graph   = wired->graph;
    Wiring &wiring = wired->wiring;
    wiring.paths   = paths;
    wiring.one     = graph.source();
    for (Wiring::Lfo &lfo : wiring.lfos) {
        wire_lfo(graph, lfo);
    }
    for (int c = 0; c < channel_count; ++c) {
        wire_channel(graph, wiring, c);
    }
    for (int v = 0; v < voice_count; ++v) {
        wire_voice(graph, wiring, v);
    }
    return wired;
}

void SoundEngine::wire(const Wiring::Paths &paths) {
    wired_  = wired_for(paths);
    loaded_ = false;
}

// A graph for `paths` and its program, in place of what runs. The engine
// goes on with the graph it has until the new one has built. The new
// program's memory is laid out anew, so the whole of the tree goes with it,
// and no level or phase of the last program's is carried over: every voice
// is silent and idle.
bool SoundEngine::reload(const Wiring::Paths &paths) {
    std::unique_ptr<Wired> next = wired_for(paths);
    if (!next->graph.build(next->program)) {
        issues_ = next->graph.issues();
        return false;
    }
    issues_.clear();
    wired_ = std::move(next);
    for (Voice &voice : voices_) {
        voice.state = Voice::State::idle;
    }
    held_count_.fill(0); // the voices are all silent: no key sounds
    // which sinks a partial reads follows the paths: every voice is pointed
    // anew
    pointed_.fill(std::nullopt);
    Writes writes;
    set_up(writes);
    for (int c = 0; c < channel_count; ++c) {
        commit_channel(c, true, writes);
    }
    link_.load(wired_->program, writes);
    for (int v = 0; v < voice_count; ++v) {
        point(v);
    }
    loaded_ = true;
    return true;
}

int SoundEngine::address(Wiring::Wire wire) const {
    return graph().address(wire);
}

// What a voice's stage word holds in a stage of an envelope: the offset of
// that segment in a channel's record, the same in every channel's.
int SoundEngine::stage_offset(int envelope, int stage) const {
    return graph().offset(wiring().channels[0]
                                  .segments[static_cast<size_t>(envelope)]
                                           [static_cast<size_t>(stage)]
                                  .record);
}

// ---- the commit ---------------------------------------------------------------------------------

bool SoundEngine::rewires() const {
    return !loaded_ || paths() != wiring().paths;
}

bool SoundEngine::commit() {
    if (rewires()) {
        return reload(paths());
    }
    Writes writes;
    for (int c = 0; c < channel_count; ++c) {
        commit_channel(c, false, writes);
    }
    if (!writes.empty()) {
        link_.write(writes);
    }
    for (int v = 0; v < voice_count; ++v) {
        point(v);
    }
    return true;
}

// Everything that is not a parameter: the words the graph has the engine set
// at load, every word the engine owns at zero, each LFO of every channel
// listening to one that runs for it, every voice on its channel, idle,
// and the sink that stays zero. A pointer or a stage nobody has written
// sends the program's reads anywhere, so the CSP is let go after these are
// in, which is the link's load. The boot's verify covers them.
void SoundEngine::set_up(Writes &writes) {
    // Every word the engine owns, at zero: a source the program reads is in
    // the image whatever the register file held before, so a channel nobody
    // plays on computes nothing the register file left it.
    for (const int at : csp::registers()) {
        if (graph().writer(at) == Graph::Writer::firmware) {
            put(writes, at, 0);
        }
    }
    for (const Graph::InitialValue &initial : graph().initial_values()) {
        put(writes, initial.address, initial.value);
    }
    // the square's high level, 1.0, for every LFO
    put(writes, address(wiring().one), word_one);
    // a channel's LFOs are its own: each of its wires points at the record
    // of one of its two
    const Wiring::Paths &paths = wiring().paths;
    for (int c = 0; c < channel_count; ++c) {
        const Wiring::Channel &wires =
                wiring().channels[static_cast<size_t>(c)];
        for (size_t l = 0; l < Wiring::channel_lfo_count; ++l) {
            if (paths.moves[l].none()) {
                continue;
            }
            put(writes, address(wires.lfo[l]),
                graph().address(wiring().lfo(c, static_cast<int>(l)).record));
        }
    }
    // a voice with no note is in release, at zero
    for (int v = 0; v < voice_count; ++v) {
        const Voice &voice = voices_[static_cast<size_t>(v)];
        put(writes, address(wiring().voices[static_cast<size_t>(v)].channel),
            graph().address(wiring().channels[voice.channel].record));
        silence(v, writes);
    }
    // the sink area's zero word: where a partial that points nowhere points
    put(writes, Wiring::zero_sink, 0);
}

void SoundEngine::commit_channel(int c, bool whole, Writes &writes) {
    const Channel &now = channel[static_cast<size_t>(c)];
    Channel &was       = committed_[static_cast<size_t>(c)];

    // The wheel turned, or the preset routes it elsewhere or by another
    // amount: a change to what it moves now and to what it moved.
    const bool wheel_changed =
            now.modulation != was.modulation || !same(now.wheel, was.wheel);
    auto wheel_changes = [&](wheel_dest_t destination) {
        return wheel_changed
               && (now.wheel.destination == destination
                   || was.wheel.destination == destination);
    };

    const bool amp_env_changed = whole || !same(now.amp_env, was.amp_env);
    const bool mod_env_changed = whole || !same(now.mod_env, was.mod_env);
    const bool cutoff_changed  = whole || now.filter.cutoff != was.filter.cutoff
                                || now.filter.key_track != was.filter.key_track
                                || wheel_changes(WHEEL_DEST_CUTOFF);
    const bool bend_changed = whole || now.bend != was.bend;
    const bool mode_changed = now.part.mode != was.part.mode;
    const bool glide_changed =
            whole || mode_changed || now.part.glide != was.part.glide;
    std::array<bool, Wiring::channel_lfo_count> lfo_changed;
    for (size_t l = 0; l < lfo_changed.size(); ++l) {
        lfo_changed[l] = whole || !same(now.lfo[l], was.lfo[l])
                         || wheel_changes(wheel_onto_lfo(l));
    }
    const bool sound_changed =
            whole || !same(now.voice, was.voice) || !same(now.osc, was.osc)
            || now.filter.type != was.filter.type
            || now.filter.slope != was.filter.slope
            || now.filter.resonance != was.filter.resonance
            || now.part.gain != was.part.gain || !same(now.strip, was.strip)
            || wheel_changes(WHEEL_DEST_PITCH_2);

    was = now;

    if (amp_env_changed) {
        amp_envelope(c, writes);
    }
    if (mod_env_changed) {
        mod_envelope(c, writes);
    }
    if (cutoff_changed) {
        cutoff(c, writes);
    }
    if (bend_changed) {
        pitch_bend(c, writes);
    }
    if (glide_changed) {
        glide_curve(c, writes);
    }
    if (mode_changed) {
        // A change of play mode ends the notes the old mode held; the stack
        // goes with them, so the new mode starts from the keys down next.
        held_count_[c] = 0;
        for (int v = 0; v < voice_count; ++v) {
            const Voice &voice = voices_[v];
            if (voice.state == Voice::State::held && voice.channel == c) {
                release(v, writes);
            }
        }
    }
    for (size_t l = 0; l < lfo_changed.size(); ++l) {
        if (lfo_changed[l]) {
            lfo(c, static_cast<int>(l), writes);
        }
    }
    if (sound_changed) {
        sound(c, writes);
    }
    // A held note keeps the velocity it was struck with, and its amounts
    // follow the sensitivities.
    if (amp_env_changed || mod_env_changed) {
        for (int v = 0; v < voice_count; ++v) {
            const Voice &voice = voices_[static_cast<size_t>(v)];
            if (voice.state == Voice::State::held && voice.channel == c) {
                velocity_amounts(v, writes);
            }
        }
    }
}

// ---- a channel's parameters as words ------------------------------------------------------------

// An envelope's segments: attack aims past full scale, decay at the sustain
// level, release at zero; each with the preset's time, as the time constant
// of its exponential (csp/envelope.hpp). The amp envelope's
// level is the voice's linear gain, so a decay or a release is an RC
// fall in amplitude — a constant number of dB a second, the analog envelope —
// and a released tail reaches the floor in the segment's time (60 dB down,
// `storage_format.md`); the mod envelope's level is the cutoff in octaves.
// `sustain` is the level the decay aims at, full scale being 1.
void SoundEngine::envelope(int c, int which, float attack, float decay,
                           float release, float sustain, Writes &writes) const {
    auto segment = [&](int stage, float target, float time_constant) {
        const Wiring::Segment &words =
                wiring().channels[static_cast<size_t>(c)]
                        .segments[static_cast<size_t>(which)]
                                 [static_cast<size_t>(stage)];
        wide(writes, address(words.target), dword(target));
        wide(writes, address(words.rate), csp::envelope_rate(time_constant));
    };
    segment(Wiring::stage_attack, csp::attack_aim,
            attack / csp::attack_time_constants);
    segment(Wiring::stage_decay, sustain, decay / csp::fall_time_constants);
    segment(Wiring::stage_release, 0.0f, release / csp::fall_time_constants);
}

void SoundEngine::amp_envelope(int c, Writes &writes) const {
    // the sustain is a loudness below the peak; the level it aims at is
    // that loudness as an amplitude, the gain being linear
    const amp_env_t &env = committed_[static_cast<size_t>(c)].amp_env;
    envelope(c, Wiring::envelope_amp, env.attack, env.decay, env.release,
             amplitude(env.sustain), writes);
}

void SoundEngine::mod_envelope(int c, Writes &writes) const {
    // linear in octaves of cutoff: the sustain is a share of the depth
    const mod_env_t &env = committed_[static_cast<size_t>(c)].mod_env;
    envelope(c, Wiring::envelope_mod, env.attack, env.decay, env.release,
             env.sustain / 100.0f, writes);
    // The cut amount: the envelope runs from 0 to 1, in octaves of cutoff.
    // The wiring takes it as a quarter of the depth and multiplies by four
    // after the envelope (a depth reaches 32 octaves, a word holds 8).
    // Written whole, Galaxy's 2.85 octaves became eleven, the cutoff pinned
    // at the top and the pad an octave brighter than the benchmark's (the
    // centroid 3960 Hz against 1561 on a C5, 729 with the word zeroed).
    // The pitch amount stays inside a word's eight octaves, so it
    // is written whole and its product is taken as it stands.
    put(writes,
        address(wiring().channels[static_cast<size_t>(c)].mod_cut_amount),
        octaves(env.depth / 4.0f));
    put(writes,
        address(wiring().channels[static_cast<size_t>(c)].mod_pit_amount),
        octaves(env.pitch));
}

// The cutoff, with what the wheel adds to it, and the key tracking.
void SoundEngine::cutoff(int c, Writes &writes) const {
    const Channel &parameters    = committed_[static_cast<size_t>(c)];
    const Wiring::Channel &wires = wiring().channels[static_cast<size_t>(c)];
    // The preset's cutoff is the frequency for middle C, and the word is the
    // octaves from middle C's own pitch: the note follows in the voices, at
    // the tracking's ratio.
    put(writes, address(wires.cutoff_base),
        word(std::log2(parameters.filter.cutoff / middle_c_hz)
             + wheel_onto(parameters, WHEEL_DEST_CUTOFF)
                       / semitones_an_octave));
    put(writes, address(wires.key_track),
        word(parameters.filter.key_track / 100.0f));
}

void SoundEngine::pitch_bend(int c, Writes &writes) const {
    put(writes, address(wiring().channels[static_cast<size_t>(c)].bend),
        octaves(committed_[static_cast<size_t>(c)].bend));
}

// The glide's channel step and the curve words of the voices sounding on
// the channel. New notes get the curve words with their own note.
void SoundEngine::glide_curve(int c, Writes &writes) const {
    const Channel &parameters    = committed_[c];
    const Wiring::Channel &wires = wiring().channels[c];
    const float glide =
            parameters.part.mode == PLAY_POLY ? 0.0f : parameters.part.glide;
    const GlideCurveWords curve = glide_curve_words(glide);
    wide(writes, address(wires.glide_step), curve.step);
    for (int v = 0; v < voice_count; ++v) {
        const Voice &voice = voices_[static_cast<size_t>(v)];
        if (voice.state == Voice::State::idle || voice.channel != c) {
            continue;
        }
        const Wiring::Voice &voice_wires =
                wiring().voices[static_cast<size_t>(v)];
        put(writes, address(voice_wires.glide_a), curve.a);
        put(writes, address(voice_wires.glide_b), curve.b);
        put(writes, address(voice_wires.glide_d), curve.d);
        put(writes, address(voice_wires.glide_knee), curve.knee);
    }
}

// A channel's LFO: the shape, rate, destination and depth. Its record is
// the channel's own, so every word of it is the channel's. Its delay is the
// channel's word, where a voice reaches it: what the voice's fade rises by a
// pass. The wheel's part of the depth is in the depth's word with the
// preset's, so a voice's fade lets both in alike: the delay is the LFO's,
// and the wheel sets how deep the LFO is once it is there.
void SoundEngine::lfo(int c, int which, Writes &writes) const {
    const Channel &parameters = committed_[static_cast<size_t>(c)];
    const lfo_t &l            = parameters.lfo[which];
    const Wiring::Lfo &wave   = wiring().lfo(c, which);
    // The wave the record's shape word names: the four run at the phase, and
    // the word chooses among them. Its output is ±1, which the channel
    // scales by the destination's depth.
    wide(writes, address(wave.step), csp::lfo_rate(l.rate));
    if (wiring().paths.moves[static_cast<size_t>(which)].any()) {
        wide(writes,
             address(wiring().channels[static_cast<size_t>(c)]
                             .fade_step[static_cast<size_t>(which)]),
             csp::fade_step(l.delay));
    }
    // the shape word is compared against Q14 constants in wave_at, so it is a
    // scaled word: written raw, 0..3 is always below 1.0 and every compare says
    // "less", which is the saw and only the saw, whatever the preset asked for.
    put(writes, address(wave.shape), lfo_shape(l.shape) * csp::word_one);
    // The depth swings its destination by ±depth, in the destination's
    // unit; `whole` is what makes 1.0 of the destination's word: an octave
    // of pitch or of cutoff in semitones, the pulse width's rail in
    // percentage points from the square, twice over, and for the gain
    // twice the whole level in percent, the wiring taking half the way and
    // half the dip. Only the chosen
    // destination carries the depth, and only what the wiring has this LFO
    // move has a word for it.
    constexpr std::array<float, Wiring::moved_count> whole = {
            semitones_an_octave, // moves_pitch
            semitones_an_octave, // moves_pitch_2
            semitones_an_octave, // moves_cutoff
            2 * square_to_rail,  // moves_duty
            200.0f,              // moves_gain
    };
    // The depth with the wheel's part stays inside the range a preset's
    // depth has: past it a dip would turn the level over.
    const preset_units::Range range = preset_units::lfo_depth(l.destination);
    const float depth               = std::clamp(
            l.depth
                    + wheel_onto(parameters,
                                               wheel_onto_lfo(static_cast<size_t>(which))),
            range.low, range.high);
    const auto &moves = wiring().paths.moves[static_cast<size_t>(which)];
    for (size_t moved = 0; moved < whole.size(); ++moved) {
        if (moves[moved]) {
            put(writes, address(wave.depth[moved]),
                static_cast<size_t>(moved_by(l.destination)) == moved
                        ? word(depth / whole[moved])
                        : 0);
        }
    }
}

// The preset's sound in the channel's sinks and registers: each partial's
// detune and gain on each side (the preset's gain and the strip's volume and pan are in these), which
// depend on the voice structure, the oscillators' modes and pulse widths,
// the resonance, the effects sends' amounts. What the wheel adds to
// oscillator 2's pitch is in the detune of that oscillator's partials.
void SoundEngine::sound(int c, Writes &writes) const {
    using ChannelSink            = Wiring::ChannelSink;
    const Channel &preset        = committed_[static_cast<size_t>(c)];
    const Wiring::Channel &wires = wiring().channels[static_cast<size_t>(c)];
    VoicePlan plan;
    voicing(preset.voice.structure, preset.voice.unison_detune, plan);
    const int sinks = ChannelSink::base + ChannelSink::block * c;
    for (int slot = 0; slot < partials_per_voice; ++slot) {
        const Voicing &partial = plan[static_cast<size_t>(slot)];
        const float wheel      = partial.oscillator == 1
                                         ? wheel_onto(preset, WHEEL_DEST_PITCH_2)
                                         : 0.0f;
        const float pitch = partial.active ? preset.osc[partial.oscillator].tune
                                                     + wheel + partial.detune
                                           : 0.0f;
        put(writes, sinks + ChannelSink::detune + slot, octaves(pitch));
        const Gains gain =
                partial.active ? gains(preset, partial) : Gains{0.0f, 0.0f};
        put(writes, sinks + ChannelSink::gain_left + slot, word(gain.left));
        put(writes, sinks + ChannelSink::gain_right + slot, word(gain.right));
    }
    // the effects sends: the pipeline multiplies by the word as it stands,
    // so it is kept here at 1.0 or under
    for (int send = 0; send < PRESET_NUM_SENDS; ++send) {
        put(writes, sinks + ChannelSink::send + send,
            word(amplitude(std::min(preset.strip.send[send], 0.0f))));
    }
    // the oscillators: the mode word (waveform [2:0], cascade [3], filter
    // type [5:4]) and the pulse width from the square, 1.0 being the rail.
    // Where an LFO moves the pulse width, the word is the base a voice's
    // swing is around; where none does, it is the channel's sink.
    const Wiring::Paths &paths = wiring().paths;
    const bool cascade = preset.filter.slope > 12.0f; // two sections: 24
    for (int oscillator = 0; oscillator < PRESET_NUM_OSC; ++oscillator) {
        const osc_t &osc = preset.osc[oscillator];
        const int mode = osc.wave | (cascade << 3) | (preset.filter.type << 4);
        put(writes,
            sinks + (oscillator ? ChannelSink::mode_1 : ChannelSink::mode_0),
            mode);
        put(writes,
            paths.moved(Wiring::moves_duty)
                    ? address(wires.duty_base[static_cast<size_t>(oscillator)])
                    : sinks
                              + (oscillator ? ChannelSink::duty_1
                                            : ChannelSink::duty_0),
            word((osc.pulse_width - square) / square_to_rail));
    }
    // the resonance, in octaves of Q above Butterworth
    constexpr float butterworth = 0.70710678f;
    put(writes, sinks + ChannelSink::resonance,
        word(std::max(std::log2(preset.filter.resonance / butterworth), 0.0f)));
}

// ---- a voice's words ----------------------------------------------------------------------------

// The velocity's amounts, by the sensitivities of the voice's channel.
void SoundEngine::velocity_amounts(int v, Writes &writes) const {
    const Voice &voice         = voices_[static_cast<size_t>(v)];
    const Wiring::Voice &wires = wiring().voices[static_cast<size_t>(v)];
    const preset_t &preset     = committed_[voice.channel];
    put(writes, address(wires.velocity[Wiring::envelope_amp]),
        word(amp_amount(preset, voice.velocity)));
    put(writes, address(wires.velocity[Wiring::envelope_mod]),
        word(mod_amount(preset, voice.velocity)));
}

// Both envelopes of a voice into a stage. The stages are the CSP's to change
// (an attack ends in decay at full scale), so the writes are forced: the
// chip may hold decay where the engine last wrote attack, and a retrigger
// must still go out.
void SoundEngine::enter(int v, int stage, Writes &writes) const {
    for (int envelope = 0; envelope < Wiring::envelope_count; ++envelope) {
        put(writes,
            address(wiring().voices[static_cast<size_t>(v)]
                            .stage[static_cast<size_t>(envelope)]),
            stage_offset(envelope, stage), true);
    }
}

// At once: both envelopes at zero, in release.
void SoundEngine::silence(int v, Writes &writes) const {
    // the levels too are the CSP's: send them whatever was last written
    for (const Wire level : wiring().voices[static_cast<size_t>(v)].level) {
        wide(writes, address(level), 0, true);
    }
    enter(v, Wiring::stage_release, writes);
}

// A note let go: both envelopes in release.
void SoundEngine::release(int v, Writes &writes) {
    Voice &voice   = voices_[static_cast<size_t>(v)];
    voice.state    = Voice::State::releasing;
    voice.released = ++order_;
    enter(v, Wiring::stage_release, writes);
}

// Point a voice's partials at its channel's sinks, by the channel's voice
// structure: which oscillator's pulse width and mode a partial reads depends
// on it. Nothing is sent while they point there already.
void SoundEngine::point(int v) {
    const int c                      = voices_[static_cast<size_t>(v)].channel;
    const preset_voice_t &parameters = committed_[static_cast<size_t>(c)].voice;
    const Pointing pointing{c, parameters.structure};
    if (pointed_[static_cast<size_t>(v)] == pointing) {
        return;
    }
    VoicePlan plan;
    voicing(parameters.structure, parameters.unison_detune, plan);
    for (int slot = 0; slot < partials_per_voice; ++slot) {
        link_.point(v * partials_per_voice + slot,
                    pointers_of(wiring().paths, v, c, slot,
                                plan[static_cast<size_t>(slot)]));
    }
    pointed_[static_cast<size_t>(v)] = pointing;
}

// ---- the voices ---------------------------------------------------------------------------------

// The voice for a new note: the idle voice struck longest ago; else the
// releasing voice whose key came up earliest, the least audible casualty;
// else the oldest held voice is stolen. A voice taken while it sounds starts
// its new attack from the level its tail is at; a held one is stolen
// only when every voice is held.
int SoundEngine::pick_voice() const {
    auto first = [&](Voice::State state, uint32_t Voice::*order) {
        std::optional<int> pick;
        for (int v = 0; v < voice_count; ++v) {
            const Voice &voice = voices_[static_cast<size_t>(v)];
            if (voice.state == state
                && (!pick
                    || voice.*order
                               < voices_[static_cast<size_t>(*pick)].*order)) {
                pick = v;
            }
        }
        return pick;
    };
    if (const auto idle = first(Voice::State::idle, &Voice::struck)) {
        return *idle;
    }
    if (const auto releasing =
                first(Voice::State::releasing, &Voice::released)) {
        return *releasing;
    }
    return *first(Voice::State::held, &Voice::struck);
}

// The note target, the glide's start pitch word, its progress and its
// soft-knee curve's words. Every note restarts the progress; the engine
// writes the start from the pitch the voice was sounding, using the audio
// clock for a glide already running. The progress's write is forced, as an
// envelope's level's, because the CSP has moved it since.
void SoundEngine::write_pitch(int v, int note, bool glide, int32_t from_word,
                              uint64_t now_frame, Writes &writes) {
    const Wiring::Voice &wires = wiring().voices[static_cast<size_t>(v)];
    Voice &voice               = voices_[static_cast<size_t>(v)];
    const int c                = voice.channel;
    const Channel &parameters  = committed_[static_cast<size_t>(c)];
    const float glide_seconds =
            parameters.part.mode == PLAY_POLY ? 0.0f : parameters.part.glide;
    const GlideCurveWords curve = glide_curve_words(glide_seconds);
    const int32_t target_word   = pitch_word(note);
    const int32_t start_word    = glide ? from_word : target_word;
    put(writes, address(wires.note), target_word);
    put(writes, address(wires.glide_from), start_word);
    wide(writes, address(wires.glide_phase), 0, true);
    put(writes, address(wires.glide_a), curve.a);
    put(writes, address(wires.glide_b), curve.b);
    put(writes, address(wires.glide_d), curve.d);
    put(writes, address(wires.glide_knee), curve.knee);
    voice.glide_from_word     = start_word;
    voice.glide_started_frame = now_frame;
    voice.gliding             = glide;
}

// Where the voice's pitch is at this audio frame, so a new note can start
// its glide from the pitch the old one had reached.
int32_t SoundEngine::sounding_pitch_word(int v, uint64_t frames) const {
    const Voice &voice        = voices_[static_cast<size_t>(v)];
    const int c               = voice.channel;
    const Channel &parameters = committed_[static_cast<size_t>(c)];
    const int32_t target      = pitch_word(voice.note);
    if (!voice.gliding || parameters.part.mode == PLAY_POLY
        || parameters.part.glide <= 0.0f) {
        return target;
    }
    const uint64_t elapsed = frames > voice.glide_started_frame
                                     ? frames - voice.glide_started_frame
                                     : 0;
    // The TDM bus's frames are half the CSP's samples (its word select is
    // half the design's sample rate); the CSP runs `samples_per_pass`
    // samples a pass. So an audio frame is half a pass.
    const double frame_rate = static_cast<double>(csp::sample_rate) / 2.0;
    const double passes =
            std::floor(static_cast<double>(elapsed)
                       * static_cast<double>(csp::pass_rate) / frame_rate);
    const GlideCurveWords curve = glide_curve_words(parameters.part.glide);
    const double finish_passes  = static_cast<double>(parameters.part.glide)
                                 * static_cast<double>(csp::pass_rate);
    if (passes >= finish_passes) {
        return target;
    }
    const int64_t phase =
            std::min<int64_t>(curve.step * static_cast<int64_t>(passes),
                              static_cast<int64_t>(glide_scale_raw) << 18);
    const int64_t q_raw = phase >> 18;
    const double q      = static_cast<double>(q_raw) / 16384.0;
    const double a      = static_cast<double>(curve.a) / 16384.0;
    const double b      = static_cast<double>(curve.b) / 16384.0;
    const double d      = static_cast<double>(curve.d) / 16384.0;
    const double knee   = static_cast<double>(curve.knee) / 16384.0;
    const double scale  = static_cast<double>(glide_scale_raw) / 16384.0;
    const double start  = std::max(knee - q, 0.0);
    const double end    = std::max(q + knee - scale, 0.0);
    const double shape  = b + a * q + d * (start * start - end * end);
    const double from   = static_cast<double>(voice.glide_from_word);
    const double span   = static_cast<double>(target) - from;
    return clamp_word(static_cast<int64_t>(std::llround(from + span * shape)));
}

// One of the channel's keys on a voice. `restart` is a new attack, with its
// velocity and the fades from nothing (Mono, a key struck alone, a voice
// taken while releasing); without it the envelopes, the fades and the
// velocity go on (Legato, an overlapping key).
void SoundEngine::move_voice(int v, int c, int note, float velocity,
                             bool restart, bool glide, Writes &writes) {
    Voice &voice               = voices_[static_cast<size_t>(v)];
    const Wiring::Voice &wires = wiring().voices[static_cast<size_t>(v)];
    const uint64_t now         = link_.audio_frames();
    const int32_t sounding     = sounding_pitch_word(v, now);
    if (!restart) {
        voice.note   = static_cast<uint8_t>(note);
        voice.struck = ++order_;
        write_pitch(v, note, glide, sounding, now, writes);
        return;
    }
    voice          = Voice{};
    voice.state    = Voice::State::held;
    voice.channel  = static_cast<uint8_t>(c);
    voice.note     = static_cast<uint8_t>(note);
    voice.velocity = velocity;
    voice.struck   = ++order_;
    point(v);
    // A voice taken from its last note is not the note: the stroke clears
    // its filter and limiter state, at whatever the partials now point at.
    // It goes with the pointers, before the attack's words, so the first
    // pass of the attack is already on a fresh filter.
    link_.stroke(v);
    put(writes, address(wires.channel),
        graph().address(wiring().channels[static_cast<size_t>(c)].record));
    write_pitch(v, note, glide, sounding, now, writes);
    velocity_amounts(v, writes);
    for (size_t l = 0; l < wires.fade.size(); ++l) {
        if (wiring().paths.moves[l].any()) {
            wide(writes, address(wires.fade[l]), 0, true);
        }
    }
    enter(v, Wiring::stage_attack, writes);
}

void SoundEngine::note_on(int c, int note, float velocity) {
    if (committed_[static_cast<size_t>(c)].part.mode != PLAY_POLY) {
        mono_note_on(c, note, velocity);
        return;
    }
    const int v    = pick_voice();
    Voice &voice   = voices_[static_cast<size_t>(v)];
    voice          = Voice{};
    voice.state    = Voice::State::held;
    voice.channel  = static_cast<uint8_t>(c);
    voice.note     = static_cast<uint8_t>(note);
    voice.velocity = velocity;
    voice.struck   = ++order_;

    point(v);
    link_.stroke(v);
    const Wiring::Voice &wires = wiring().voices[static_cast<size_t>(v)];
    Writes writes;
    put(writes, address(wires.channel),
        graph().address(wiring().channels[static_cast<size_t>(c)].record));
    write_pitch(v, note, false, 0, link_.audio_frames(), writes);
    velocity_amounts(v, writes);
    for (size_t l = 0; l < wires.fade.size(); ++l) {
        if (wiring().paths.moves[l].any()) {
            wide(writes, address(wires.fade[l]), 0, true);
        }
    }
    enter(v, Wiring::stage_attack, writes);
    link_.write(writes);
}

// Note offs pair with note ons first in, first out. A voice whose key was
// stolen carries another note by now, and its note off finds nothing.
void SoundEngine::note_off(int c, int note) {
    if (committed_[static_cast<size_t>(c)].part.mode != PLAY_POLY) {
        mono_note_off(c, note);
        return;
    }
    std::optional<int> pick;
    for (int v = 0; v < voice_count; ++v) {
        const Voice &voice = voices_[static_cast<size_t>(v)];
        if (voice.state == Voice::State::held && voice.channel == c
            && voice.note == note
            && (!pick
                || voice.struck < voices_[static_cast<size_t>(*pick)].struck)) {
            pick = v;
        }
    }
    if (!pick) {
        return;
    }
    Writes writes;
    release(*pick, writes);
    link_.write(writes);
}

// ---- the mono modes ------------------------------------------------------------------------------

void SoundEngine::push_held(int c, int note, uint8_t velocity) {
    auto &keys = held_[static_cast<size_t>(c)];
    int &count = held_count_[static_cast<size_t>(c)];
    if (count == voice_count) {
        // as deep as the voice pool: the oldest key goes
        std::shift_left(keys.begin(), keys.begin() + count, 1);
        --count;
    }
    keys[static_cast<size_t>(count++)] = {static_cast<uint8_t>(note), velocity,
                                          true};
}

void SoundEngine::mono_note_on(int c, int note, float velocity) {
    const Channel &parameters = committed_[static_cast<size_t>(c)];
    auto &keys                = held_[static_cast<size_t>(c)];
    const int count           = held_count_[static_cast<size_t>(c)];
    const bool overlapping    = std::any_of(keys.begin(), keys.begin() + count,
                                            [](const HeldKey &key) {
                                             return key.down;
                                         });
    push_held(c, note, static_cast<uint8_t>(std::lround(velocity * 127.0f)));
    int v               = channel_voice(voices_, c);
    const bool sounding = v >= 0;
    if (!sounding) {
        v = pick_voice();
    }
    // Legato holds the envelopes over an overlapping key; Mono, and every
    // key struck while no other is down, starts them again. Auto glides
    // only when the new key comes while another is held; without it the
    // slide starts from wherever the voice's pitch is.
    const bool smooth =
            parameters.part.mode == PLAY_LEGATO && overlapping
            && voices_[static_cast<size_t>(v)].state == Voice::State::held;
    const bool glide = parameters.part.glide > 0.0f && sounding
                       && !(parameters.part.glide_auto && !overlapping);
    Writes writes;
    move_voice(v, c, note, velocity, !smooth, glide, writes);
    link_.write(writes);
}

void SoundEngine::mono_note_off(int c, int note) {
    auto &keys = held_[static_cast<size_t>(c)];
    int &count = held_count_[static_cast<size_t>(c)];
    int at     = -1;
    for (int i = count - 1; i >= 0; --i) {
        if (keys[static_cast<size_t>(i)].note == note) {
            at = i;
            break;
        }
    }
    if (at < 0) {
        return;
    }
    if (sustain_[static_cast<size_t>(c)]) {
        keys[static_cast<size_t>(at)].down = false; // the pedal holds it
        return;
    }
    const bool was_top = at == count - 1;
    for (int i = at; i + 1 < count; ++i) {
        keys[static_cast<size_t>(i)] = keys[static_cast<size_t>(i + 1)];
    }
    --count;
    if (was_top) {
        settle(c);
    }
}

// The channel's voice when a top key comes off: the newest key still in the
// stack sounds (gliding from the note it leaves when the pitch slides), or
// the voice is released. One step, whatever the pedal let go with it.
void SoundEngine::settle(int c) {
    const auto i = static_cast<size_t>(c);
    const int v  = channel_voice(voices_, c);
    if (held_count_[i] == 0) {
        if (v >= 0
            && voices_[static_cast<size_t>(v)].state == Voice::State::held) {
            Writes writes;
            release(v, writes);
            link_.write(writes);
        }
        return;
    }
    const HeldKey &key = held_[i][static_cast<size_t>(held_count_[i] - 1)];
    const bool sounding =
            v >= 0
            && voices_[static_cast<size_t>(v)].state != Voice::State::idle;
    if (sounding && voices_[static_cast<size_t>(v)].state == Voice::State::held
        && voices_[static_cast<size_t>(v)].note == key.note) {
        return; // the voice already sounds it
    }
    const Channel &parameters = committed_[i];
    const bool smooth =
            parameters.part.mode == PLAY_LEGATO && sounding
            && voices_[static_cast<size_t>(v)].state == Voice::State::held;
    // another key is held by definition here: Auto glides too
    const bool glide = parameters.part.glide > 0.0f && sounding;
    const int picked = v >= 0 ? v : pick_voice();
    Writes writes;
    move_voice(picked, c, key.note, static_cast<float>(key.velocity) / 127.0f,
               !smooth, glide, writes);
    link_.write(writes);
}

// The pedal in the mono modes: while it is down the engine has the note offs
// themselves (sustain_pedal is called before them), so up is where the keys
// it let go fall out of the stack and the voice settles once.
void SoundEngine::sustain_pedal(int channel, bool down) {
    const auto c = static_cast<size_t>(channel);
    sustain_[c]  = down;
    if (down || committed_[c].part.mode == PLAY_POLY) {
        return;
    }
    auto &keys = held_[c];
    int kept   = 0;
    for (int i = 0; i < held_count_[c]; ++i) {
        if (keys[static_cast<size_t>(i)].down) {
            keys[static_cast<size_t>(kept++)] = keys[static_cast<size_t>(i)];
        }
    }
    held_count_[c] = kept;
    settle(channel);
}

void SoundEngine::all_notes_off(int c) {
    held_count_[static_cast<size_t>(c)] = 0;
    Writes writes;
    for (int v = 0; v < voice_count; ++v) {
        const Voice &voice = voices_[static_cast<size_t>(v)];
        if (voice.state == Voice::State::held && voice.channel == c) {
            release(v, writes);
        }
    }
    if (!writes.empty()) {
        link_.write(writes);
    }
}

void SoundEngine::all_sound_off(int c) {
    held_count_[static_cast<size_t>(c)] = 0;
    Writes writes;
    for (int v = 0; v < voice_count; ++v) {
        Voice &voice = voices_[static_cast<size_t>(v)];
        if (voice.state != Voice::State::idle && voice.channel == c) {
            voice.state = Voice::State::idle;
            silence(v, writes);
        }
    }
    if (!writes.empty()) {
        link_.write(writes);
    }
}
