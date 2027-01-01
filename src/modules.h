// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026-2027 deltaphoenix78
// modules.h - the Serge modules that move the EQ (shared with Kraken). Each one is updated once per control tick (16 samples).
//
// Signals are plain numbers where 0 .. 1 stands for the Serge's 0 .. 5 V. Sent to a band at 100 %, a full-scale signal
// turns its knob all the way from one end to the other. A signal counts as "high" (a gate or pulse) above 0.5, and as low again below 0.4, so slow
// voltages can clock things too, as they can on the real panels.
#ifndef MODRESEQ_MODULES_H
#define MODRESEQ_MODULES_H

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace modreseq {

struct Edge   // a pulse input: true once per rising edge
{
    bool high = false;
    bool rise(float v) { if (high) { if (v < 0.4f) high = false; return false; } if (v > 0.5f) { high = true; return true; } return false; }
    bool gate(float v) { rise(v); return high; }
};

struct Pulse  // a pulse output: high for 10 ms
{
    float left = 0.0f;
    void fire() { left = 0.010f; }
    float tick(float dt) { const float v = left > 0.0f ? 1.0f : 0.0f; left = std::max(0.0f, left - dt); return v; }
};

struct Rng
{
    uint32_t s = 0x9E3779B9u;
    float next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (float)(s >> 8) * (1.0f / 16777216.0f); }
};

inline float toward(float v, float target, float step) { return v < target ? std::min(target, v + step) : std::max(target, v - step); }

// Universal Slope Generator (DSG, one half). Follows IN with separate rise and fall times; a trigger runs one full
// rise and fall. Triggers during a rise or fall are ignored, so a slow slope divides a fast clock. END pulses when a
// slope finishes; cycling, it starts again by itself, for an LFO or clock.
struct Slope
{
    float out = 0.0f; bool running = false, rising = false; Edge trig; Pulse end;
    float endOut = 0.0f;
    void tick(float dt, float in, float trigIn, float rise, float fall, bool cycle)
    {
        const bool t = trig.rise(trigIn);
        if (!running && (t || cycle)) { running = true; rising = true; }
        if (running && rising) { out += dt / rise; if (out >= 1.0f) { out = 1.0f; rising = false; } }
        else if (running)
        {
            out -= dt / fall;
            if (out <= in) { out = in; running = false; end.fire(); }
        }
        else out = toward(out, in, in > out ? dt / rise : dt / fall);
        endOut = end.tick(dt);
    }
};

// Smooth and Stepped Generator (SSG). Smooth: a slew limiter with Hold, or a triangle when cycling. Stepped: a sample
// and hold whose Rate limits the size of each step, or an up/down staircase when cycling. Coupler: high while Stepped
// is above Smooth.
struct SmoothStepped
{
    float smooth = 0.0f, stepped = 0.0f, coupler = 0.0f; bool up = true, stairUp = true; Edge hold, sample;
    void tick(float dt, float sIn, float sHold, float sTime, bool sCycle, float tIn, float tSample, float stepSize, bool tCycle)
    {
        if (!hold.gate(sHold))
        {
            if (sCycle)
            {
                smooth += (up ? dt : -dt) / sTime;
                if (smooth >= 1.0f) { smooth = 1.0f; up = false; } else if (smooth <= 0.0f) { smooth = 0.0f; up = true; }
            }
            else smooth = toward(smooth, sIn, dt / sTime);
        }
        if (sample.rise(tSample))
        {
            if (tCycle)
            {
                stepped += stairUp ? stepSize : -stepSize;
                if (stepped >= 1.0f) { stepped = 1.0f; stairUp = false; } else if (stepped <= 0.0f) { stepped = 0.0f; stairUp = true; }
            }
            else stepped = toward(stepped, tIn, stepSize);
        }
        coupler = stepped > smooth ? 1.0f : 0.0f;
    }
};

// Analog Shift Register (ASR), ten stages long. Each pulse passes the held values one stage along, so a value that enters
// at one end of the EQ ripples across its bands.
struct ShiftRegister
{
    static constexpr int kStages = 10;
    float out[kStages] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f}; Edge pulse;
    void tick(float in, float pulseIn)
    {
        if (!pulse.rise(pulseIn)) return;
        for (int i = kStages - 1; i > 0; --i) out[i] = out[i - 1];
        out[0] = in;
    }
};

// Envelope Detector. Follows how loud the audio is, 0 .. 1. Hit fires once per attack: when the sound passes Threshold and
// is clearly louder than it was a moment before. Gate is high for as long as it stays above Threshold.
struct Detector
{
    float env = 0.0f, fast = 0.0f, slow = 0.0f, since = 1.0f, hitOut = 0.0f, gateOut = 0.0f; bool armed = true; Pulse hit;
    bool tick(float dt, float peak, float rise, float fall, float threshold)
    {
        const float level = std::min(1.0f, peak);
        env += (level - env) * std::min(1.0f, dt / (level > env ? rise : fall));
        fast = std::max(peak, fast * (1.0f - std::min(1.0f, dt / 0.030f)));
        since += dt;
        const bool now = fast > threshold && fast > 1.6f * slow && armed && since > 0.045f;
        if (now) { hit.fire(); armed = false; since = 0.0f; }
        if (fast < 1.3f * slow || fast < 0.7f * threshold) armed = true;
        slow += (fast - slow) * std::min(1.0f, dt / 0.040f);
        gateOut = fast > (gateOut > 0.5f ? 0.7f * threshold : threshold) ? 1.0f : 0.0f;
        hitOut = hit.tick(dt);
        return now;
    }
};

// Random Source (RS). New random values at Rate (or on each trigger): stepped, smoothed, and a random on/off signal.
struct RandomSource
{
    float stepped = 0.5f, smooth = 0.5f, gate = 0.0f, phase = 0.0f; Edge trig;
    void tick(float dt, float hz, float trigIn, bool triggered, Rng& r)
    {
        bool now = false;
        if (triggered) now = trig.rise(trigIn);
        else { phase += dt * hz; if (phase >= 1.0f) { phase -= std::floor(phase); now = true; } }
        if (now) { stepped = r.next(); gate = r.next() > 0.5f ? 1.0f : 0.0f; }
        smooth = toward(smooth, stepped, dt * std::max(0.2f, hz));
    }
};

} // namespace modreseq
#endif
