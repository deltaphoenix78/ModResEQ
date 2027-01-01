// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026-2027 deltaphoenix78
// eq.h - the resonant equalizer: ten bands at the Serge VCResEQ's frequencies.
//
//   in --> 10 band-pass filters --> gain per band --> ODD bands  = the Lower comb (29, 115, 411, 1.5k, 5.2k)
//    '--> what the bands leave out --.             '-> EVEN bands = the Upper comb (61, 218, 777, 2.8k, 11k)
//                                    '-----------------> ODD + EVEN + the rest = MAIN
//
// A second, fixed copy of the bank works out "the rest", so that with every knob at the centre MAIN is exactly the input.
// Cutting the lowest two bands together also removes the part of the rest below them, and cutting the highest two the
// part above, so that all ten knobs down is silence.
//
// Filters: trapezoidal state variable (Zavalishin), stable while the settings move. Bands run four at a time with the
// compiler's vector types (NEON on the MPC).
#ifndef MODRESEQ_EQ_H
#define MODRESEQ_EQ_H

#include <algorithm>
#include <cmath>

namespace modreseq {

constexpr int kBands = 10;
constexpr float kBandHz[kBands] = {29, 61, 115, 218, 411, 777, 1500, 2800, 5200, 11000};

// The knob, -1 .. 1, turns 270 degrees: 9 and 3 o'clock are at -2/3 and 2/3.
constexpr float kNine = 2.0f / 3.0f;
// Each band is a two-pole band-pass: 6 dB per octave either side. Its width stays the same up to 3 o'clock; beyond that it
// narrows until, fully up, it is close to oscillating: 777 Hz rings for about 0.4 s, 115 Hz for about 3 s.
constexpr float kFlatQ = 1.5f, kMaxQ = 150.0f;
constexpr float kOuterQ = 1.0f, kOuterMaxQ = 100.0f;    // 29 Hz and 11 kHz are wider, to cover the ends of the spectrum
constexpr float kTopDb = 26.0f;      // level at the band's frequency, fully up
inline float flatQ(int band) { return band == 0 || band == kBands - 1 ? kOuterQ : kFlatQ; }
constexpr float kShare = 0.69f;      // a flat band's share of the level at its own frequency; its neighbours give the rest

inline float knobDb(float k)         // level at the band's frequency, with its neighbours flat
{
    if (k > kNine) return 12.0f + (kTopDb - 12.0f) * (k - kNine) / (1.0f - kNine);
    if (k >= -kNine) return 12.0f * k / kNine;
    return -12.0f - 36.0f * (-kNine - k) / (1.0f - kNine);
}

typedef float V4 __attribute__((vector_size(16)));
inline V4 splat(float x) { return V4{x, x, x, x}; }

class Equalizer
{
public:
    static constexpr int kTick = 16;               // samples between two calls of set()

    void prepare(double sampleRate)
    {
        for (int i = 0; i < 12; ++i)
        {
            const float hz = i < kBands ? kBandHz[i] : 1000.0f;
            w_[i] = std::tan(3.14159265f * std::min(hz, 0.45f * (float)sampleRate) / (float)sampleRate);
            const float d = 1.0f / flatQ(i);
            coef(flat_, i, d);
            coef(live_, i, d);
            d_[i] = d; drive_[i / 4][i % 4] = d; gain0_[i / 4][i % 4] = i < kBands ? kShare : 0.0f;
            out0_[i / 4][i % 4] = i < kBands ? kShare * d : 0.0f;
        }
        for (int j = 0; j < kBands; ++j) for (int k = 0; k < kBands; ++k) apart_[j][k] = w_[j] / w_[k] - w_[k] / w_[j];
        for (int n = 0; n <= kTable; ++n)
        {
            const float k = -1.0f + 2.0f * (float)n / kTable;
            level_[n] = n == 0 ? 0.0f : std::pow(10.0f, 0.05f * knobDb(k));
            const float b = std::max(0.0f, (k - kNine) / (1.0f - kNine));
            damp_[n] = std::pow(kFlatQ / kMaxQ, b);           // of the flat width; the outer bands have the same ratio
        }
        split_ = 1.0f - std::exp(-2.0f * 3.14159265f * 600.0f / (float)sampleRate);
        reset();
    }

    void reset()
    {
        for (int c = 0; c < 2; ++c)
        {
            for (int v = 0; v < 3; ++v) a_[c][v] = b_[c][v] = fa_[c][v] = fb_[c][v] = splat(0.0f);
            restLow_[c] = 0.0f;
        }
        for (int v = 0; v < 3; ++v) { gain_[v] = gain0_[v]; step_[v] = driveStep_[v] = splat(0.0f); }
        for (int i = 0; i < kBands; ++i) { const float d = 1.0f / flatQ(i); d_[i] = d; goal_[i] = kShare; drive_[i / 4][i % 4] = d; coef(live_, i, d); }
        low_ = high_ = 1.0f; lowStep_ = highStep_ = 0.0f;
    }

    // New knob positions (-1 .. 1), reached over the next kTick samples.
    void set(const float* knob)
    {
        float t[kBands];
        for (int i = 0; i < kBands; ++i)
        {
            const float x = (std::min(1.0f, std::max(-1.0f, knob[i])) + 1.0f) * 0.5f * kTable;
            const int n = std::min(kTable - 1, (int)x); const float f = x - (float)n;
            t[i] = level_[n] + f * (level_[n + 1] - level_[n]);
            const float d = (damp_[n] + f * (damp_[n + 1] - damp_[n])) / flatQ(i);
            if (d != d_[i])
            {
                // A band that starts to resonate must not blow up what it already holds: scale that down with the width. The
                // gain takes over at the same moment, so nothing is heard of the change.
                if (d < d_[i])
                {
                    const float s = d / d_[i];
                    for (int c = 0; c < 2; ++c) { a_[c][i / 4][i % 4] *= s; b_[c][i / 4][i % 4] *= s; }
                    gain_[i / 4][i % 4] /= s; drive_[i / 4][i % 4] *= s;
                }
                d_[i] = d; coef(live_, i, d);
            }
        }
        for (int i = 0; i < kBands; ++i)
        {
            // The knob sets its own band and nothing else: its marks are true while the neighbours are flat, and turning
            // a neighbour moves this band's level too, as the overlapping filters do on the module.
            float g = 1.0f + (t[i] - 1.0f) / kShare;
            if (g < 0.0f)
            {
                // A deep cut (from 9 o'clock down) cancels what leaks in from the neighbours. It can only cancel what is
                // there: with the neighbours down as well it fades out, so ten knobs down is silence, not an inverted copy.
                // An outer band has one neighbour; beyond it lies the rest.
                const float in = i == 0 ? std::min(1.0f, t[1]) : i == kBands - 1 ? std::min(1.0f, t[kBands - 2]) : 0.5f * (std::min(1.0f, t[i - 1]) + std::min(1.0f, t[i + 1]));
                g *= i == 0 || i == kBands - 1 ? 0.42f * in + 0.58f * std::min(1.0f, std::max(t[i], in)) : in;
            }
            goal_[i] = g * kShare;
            driveStep_[i / 4][i % 4] = (d_[i] - drive_[i / 4][i % 4]) * (1.0f / kTick);
            step_[i / 4][i % 4] = (g * kShare - gain_[i / 4][i % 4]) * (1.0f / kTick);
        }
        lowStep_ = (std::min(1.0f, std::max(t[0], t[1])) - low_) * (1.0f / kTick);
        highStep_ = (std::min(1.0f, std::max(t[kBands - 1], t[kBands - 2])) - high_) * (1.0f / kTick);
    }

    // The highest level MAIN reaches at any band's frequency, with the knobs as they are now (1 when flat). Feedback uses it.
    float peakGain() const
    {
        float best = 0.0f;
        for (int j = 0; j < kBands; ++j)
        {
            const float rest = j < kBands / 2 ? low_ : high_;
            float re = rest, im = 0.0f;
            for (int k = 0; k < kBands; ++k)
            {
                const float x = apart_[j][k], q = flatQ(k), y = x / d_[k], z = x * q;       // a band-pass is 1 / (1 + i y)
                const float live = goal_[k] / (1.0f + y * y), flat = rest * kShare / (1.0f + z * z);
                re += live - flat; im += flat * z - live * y;
            }
            // The loop is one sample long, which at 11 kHz is a quarter turn: that band adds little to it.
            const float size = re * re + im * im;
            best = std::max(best, j == kBands - 1 ? std::min(3.0f, 0.16f * size) : size);
        }
        return std::sqrt(best);
    }

    void advance() { for (int v = 0; v < 3; ++v) { gain_[v] += step_[v]; drive_[v] += driveStep_[v]; } low_ += lowStep_; high_ += highStep_; }   // once per sample

    void process(int c, float in, float& lower, float& upper, float& rest)
    {
        const V4 x = splat(in);                    // the live bands are driven in proportion to their width, so a
                                                   // band that stops resonating dies away without a jump
        V4 sum = splat(0.0f), flat = sum;
        for (int v = 0; v < 3; ++v)
        {
            sum += run(live_, v, x * drive_[v], a_[c][v], b_[c][v]) * gain_[v];
            flat += run(flat_, v, x, fa_[c][v], fb_[c][v]) * out0_[v];
        }
        lower = sum[0] + sum[2];                   // bands alternate between the combs
        upper = sum[1] + sum[3];
        const float r = in - (flat[0] + flat[1] + flat[2] + flat[3]);
        restLow_[c] += split_ * (r - restLow_[c]);
        rest = restLow_[c] * low_ + (r - restLow_[c]) * high_;
    }

private:
    struct Coefs { V4 a1[3], a2[3], a3[3]; };
    void coef(Coefs& k, int i, float d)
    {
        const float g = w_[i], a1 = 1.0f / (1.0f + g * (g + d));
        k.a1[i / 4][i % 4] = a1; k.a2[i / 4][i % 4] = g * a1; k.a3[i / 4][i % 4] = g * g * a1;
    }
    static V4 run(const Coefs& k, int v, V4 x, V4& a, V4& b)
    {
        const V4 v3 = x - b, v1 = k.a1[v] * a + k.a2[v] * v3, v2 = b + k.a2[v] * a + k.a3[v] * v3;
        a = v1 + v1 - a; b = v2 + v2 - b;
        return v1;
    }

    static constexpr int kTable = 384;             // knob positions worked out in advance
    float level_[kTable + 1] = {}, damp_[kTable + 1] = {}, w_[12] = {}, d_[12] = {}, goal_[12] = {}, apart_[kBands][kBands] = {}, split_ = 0.1f;
    Coefs live_ = {}, flat_ = {};
    V4 a_[2][3] = {}, b_[2][3] = {}, fa_[2][3] = {}, fb_[2][3] = {};
    V4 gain_[3] = {}, step_[3] = {}, drive_[3] = {}, driveStep_[3] = {}, gain0_[3] = {}, out0_[3] = {};
    float restLow_[2] = {}, low_ = 1.0f, high_ = 1.0f, lowStep_ = 0.0f, highStep_ = 0.0f;
};

// Soft clipping for the feedback path: straight through when quiet, never above 1.
inline float softClip(float x)
{
    x = std::min(3.0f, std::max(-3.0f, x));
    return x * (27.0f + x * x) / (27.0f + 9.0f * x * x);
}

} // namespace modreseq
#endif
