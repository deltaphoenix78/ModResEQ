// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026-2027 deltaphoenix78
// ModResEQ - a ten-band resonant equalizer for the Akai MPC, after the Serge VC Resonant Equalizer (VCResEQ), with the
// Serge modules that suit moving it. Original code; the band frequencies are the module's.
//
// Signal flow, per sample:
//
//   in --> Input level --(+)--> ten bands (eq.h) --> MAIN / EVEN / ODD / STEREO --> Limiter --> Mix with in --> Level
//                         ^          |
//                         '- Feedback (soft clipped MAIN)
//
// Modulation, once per control tick (16 samples, 0.36 ms):
//
//   The incoming audio --> Envelope Detector --.
//   The MPC's tempo ------> Tempo pulses ------+--> Slopes A and B, Smooth, Stepped, Random, Shift Register (modules.h)
//
//   Every band has its own input with an amount, every module one destination (To) with an amount, and an 8 x 12 matrix
//   joins them all. Whatever reaches a band is added to its knob: 100 % moves it from one end to the other.
//   The Shift Register also has Ripple, which sends its ten stages to the ten bands.
//
// An MPC effect receives no MIDI, so modules are started by hits in the audio or by the tempo. Modules read the previous
// tick's signals, so patching them in a circle is safe.
#include "eq.h"
#include "modules.h"
#include "mpc_plugin.h"
#include "mpc_resources.h"
#include "preset_files.h"

#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#if defined(__linux__)
#include <sys/resource.h>
#endif

using namespace modreseq;

namespace {

constexpr int kTick = Equalizer::kTick;
const char* const kBandNames[kBands] = {"29 Hz", "61 Hz", "115 Hz", "218 Hz", "411 Hz", "777 Hz", "1.5 kHz", "2.8 kHz", "5.2 kHz", "11 kHz"};

// ----- sources and destinations: their order is saved in projects, so only ever add at the end -------------------
enum Source
{
    sOff, sTempo, sHit,
    sEnv, sSlopeA, sSlopeB, sSmooth, sStepped, sRandom, sShift, sGate,       // the matrix rows, in this order
    sCoupler, sNoise, sEndA, sEndB,
    kNumSources
};
const std::vector<std::string> kSources = {
    "Off", "Tempo", "Hit", "Envelope", "Slope A", "Slope B", "Smooth", "Stepped", "Random", "Shift", "Gate",
    "Coupler", "Noise", "Slope A End", "Slope B End"};

enum Dest
{
    dOff, dBand1, dBand10 = dBand1 + kBands - 1, dFeedback, dAll,            // 1 .. 12 are the matrix columns
    dUpper, dLower, dSlopeA, dSlopeB, dSmooth, dStepSize, dRndRate, dRipple, dMix,
    kNumDests
};
const std::vector<std::string> kDests = {
    "Off", "29 Hz", "61 Hz", "115 Hz", "218 Hz", "411 Hz", "777 Hz", "1.5 kHz", "2.8 kHz", "5.2 kHz", "11 kHz", "Feedback", "All Bands",
    "Even Bands", "Odd Bands", "Slope A Spd", "Slope B Spd", "Smooth Spd", "Step Size", "Random Rate", "Ripple", "Mix"};
constexpr int kRows = 8, kCols = 12;
const char* const kRowNames[kRows] = {"Envelope", "Slope A", "Slope B", "Smooth", "Stepped", "Random", "Shift", "Gate"};

// ----- tempo divisions (length in quarter notes) -----------------------------------------------------------------
const std::vector<std::string> kRates = {"4/1", "2/1", "1/1", "1/2", "1/2T", "1/4", "1/4T", "1/8", "1/8T", "1/16", "1/16T", "1/32"};
const double kRateQn[] = {16.0, 8.0, 4.0, 2.0, 4.0 / 3.0, 1.0, 2.0 / 3.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125};

mpc::PluginInfo makeInfo()
{
    mpc::PluginInfo i;
    i.name = "ModResEQ"; i.vendor = "deltaphoenix78"; i.uniqueId = MPC_FOURCC('D', 'p', 'M', 'r'); i.version = 1001;
    i.isInstrument = false; i.numInputs = 2; i.numOutputs = 2;
    return i;
}

} // namespace

class ModResEQ : public mpc::Plugin
{
public:
    // The framework's effect, with three of its calls passing through here first: loads, saves and program names.
    static AEffect* create(audioMasterCallback host)
    {
        AEffect* e = mpc::detail::createEffect(new ModResEQ(), host);
        if (e) { e->dispatcher = &fromHost; e->setParameter = &setFromHost; }
        return e;
    }

    ModResEQ() : mpc::Plugin(makeInfo())
    {
        using namespace mpc;
        auto in = [this](const std::string& id, const std::string& name, int def = sOff) { return addParam(choiceParam(id.c_str(), name.c_str(), kSources, def)); };
        auto amount = [this](const std::string& id, const std::string& name, float def) { const int p = addParam(floatParam(id.c_str(), name.c_str(), -100, 100, def, "", 0)); amounts_.push_back(p); return p; };
        // where a module goes, and how much
        auto to = [&](const std::string& id, const std::string& name) { Send s; s.dest = addParam(choiceParam((id + "_to").c_str(), (name + " To").c_str(), kDests, 0)); s.amt = amount(id + "_amt", name + " Amt", 50); return s; };
        auto time = [this](const std::string& id, const std::string& name, float lo, float hi, float def) { const int p = addParam(logParam(id.c_str(), name.c_str(), lo, hi, def, "", 0)); times_.push_back(p); return p; };

        // ----- the equalizer. Parameter 0 is nudged by the MPC on every load: an output level is harmless -----
        pLevel = addParam(floatParam("level", "Level", -48, 12, 0, "dB", 1));
        for (int i = 0; i < kBands; ++i)                    // centre flat, 9 and 3 o'clock +-12 dB, beyond 3 o'clock resonant
            pBand[i] = addParam(floatParam(("band" + std::to_string(i + 1)).c_str(), kBandNames[i], -100, 100, 0, "", 0));
        pFeedback = addParam(floatParam("feedback", "Feedback", 0, 100, 0, "%", 0));   // MAIN back into the input
        pAll = amount("all", "All Bands", 0);                                          // moves every band knob together
        pInput = addParam(floatParam("input", "Input", -24, 24, 0, "dB", 1));
        pMix = addParam(floatParam("mix", "Mix", 0, 100, 100, "%", 0));
        pOutput = addParam(choiceParam("output", "Output", {"Main", "Even", "Odd", "Stereo"}, 0));   // the manual's Upper and Lower comb. Stereo: ODD left, EVEN right

        // ----- each band's own modulation input, then Feedback's and All Bands' -----
        for (int i = 0; i < kCols; ++i)
        {
            const std::string n = i < kBands ? kBandNames[i] : i == kBands ? "Feedback" : "All", id = "cv" + std::to_string(i + 1);
            pCv[i].in = in(id + "_in", n + " In"); pCv[i].amt = amount(id + "_amt", n + " Amt", 0);
        }

        // ----- the modules -----
        pRate = addParam(choiceParam("rate", "Tempo Rate", kRates, 7));               // the Tempo source
        pSens = addParam(floatParam("env_sens", "Sensitivity", -12, 36, 6, "dB", 1));
        pListen = addParam(choiceParam("env_listen", "Listen To", {"All", "Lows", "Highs"}, 0));   // Lows: below 150 Hz, Highs: above 3 kHz
        pEnvRise = time("env_rise", "Env Rise", 0.5f, 500, 2);
        pEnvFall = time("env_fall", "Env Fall", 5, 5000, 200);
        pThresh = addParam(floatParam("env_thresh", "Threshold", 1, 100, 25, "%", 0));
        pEnvTo = to("env", "Env");
        for (int k = 0; k < 2; ++k)
        {
            const std::string i = k ? "slb" : "sla", n = k ? "B" : "A";
            SlopeParams& s = pSl[k];
            s.fn = addParam(choiceParam((i + "_fn").c_str(), (n + " Function").c_str(), {"Env", "LFO", "Clock", "Glide"}, k));
            s.in = in(i + "_in", n + " Input", k ? sOff : sHit);
            s.rise = time(i + "_rise", n + " Rise", 1, 20000, k ? 2000.0f : 20.0f);
            s.fall = time(i + "_fall", n + " Fall", 1, 20000, k ? 2000.0f : 400.0f);
            s.to = to(i, n);
        }
        pSmFn = addParam(choiceParam("sm_fn", "Smooth", {"Glide", "LFO"}, 0));
        pSmIn = in("sm_in", "Smooth Input", sRandom);
        pSmTime = time("sm_time", "Smooth Time", 1, 20000, 500);
        pSmTo = to("sm", "Smooth");
        pStFn = addParam(choiceParam("st_fn", "Stepped", {"Sample", "Stairs"}, 0));
        pStIn = in("st_in", "Stepped Input", sNoise);
        pStClock = in("st_clock", "Stepped Clock", sTempo);
        pStSize = addParam(floatParam("st_size", "Step Size", 1, 100, 100, "%", 0));
        pStTo = to("st", "Stepped");
        pRsType = addParam(choiceParam("rs_type", "Random Type", {"Smooth", "Step", "Gate"}, 1));
        pRsRate = addParam(logParam("rs_rate", "Random Rate", 0.05f, 50.0f, 2.0f, "Hz", 2));
        pRsClock = in("rs_clock", "Random Clock");                                      // Off: runs at its own rate
        pRsTo = to("rs", "Random");
        pAsrIn = in("asr_in", "Shift Input", sRandom);
        pAsrClock = in("asr_clock", "Shift Clock", sTempo);
        pRipple = amount("ripple", "Ripple", 0);                                       // stage n to band n, both ways from the knob
        pRipDir = addParam(choiceParam("ripple_dir", "Ripple Way", {"Up", "Down", "Out", "In"}, 0));
        pRipGlide = time("ripple_glide", "Ripple Glide", 1, 5000, 30);                 // how slowly each band follows its stage

        // ----- the matrix mixer: row (source) by row -----
        for (int r = 0; r < kRows; ++r)
            for (int c = 0; c < kCols; ++c)
                pMx[r][c] = addParam(floatParam(("mx" + std::to_string(r + 1) + "_" + std::to_string(c + 1)).c_str(),
                                                (std::string(kRowNames[r]) + ">" + kDests[(size_t)c + 1]).c_str(), -100, 100, 0, "", 0));
        const int lastSetting = numParams();

        // ----- the set-up switches, and the screen's lights (set by ModResEQ, not by the user) -----
        pLimiter = addParam(boolParam("limiter", "Limiter", true));
        pLights = addParam(boolParam("lights", "Lights", true));
        for (int i = 0; i < kBands; ++i) { Param p = floatParam(("show" + std::to_string(i + 1)).c_str(), ("Show " + std::to_string(i + 1)).c_str(), 0, 1, 0.5f, "", 2); p.automatable = false; pShow[i] = addParam(p); }
        { Param p = boolParam("hit_led", "Hit Light", false); p.automatable = false; pHitLed = addParam(p); }

        addPrograms(lastSetting);
        logs_.assign(times_.size() + 1, LogCache());
        for (size_t i = 0; i < times_.size(); ++i) logs_[i].param = times_[i];
        logs_.back().param = pRsRate;
    }

    ~ModResEQ() override
    {
        quit_.store(true);
        if (worker_.joinable()) worker_.join();
        if (names_.joinable()) names_.join();
    }

    void prepare(double sampleRate, int) override
    {
        sr_ = sampleRate > 0 ? sampleRate : 44100.0;
        dt_ = (float)(kTick / sr_);
        eq_.prepare(sr_);
        dc_ = 1.0f - 2.0f * 3.14159265f * 20.0f / (float)sr_;
        lowCoef_ = 1.0f - std::exp(-2.0f * 3.14159265f * 150.0f / (float)sr_);
        highCoef_ = 1.0f - std::exp(-2.0f * 3.14159265f * 3000.0f / (float)sr_);
        limitRelease_ = std::exp(-1.0f / (0.15f * (float)sr_));
        knobCoef_ = 1.0f - std::exp(-dt_ / 0.003f);
        if (!worker_.joinable()) worker_ = std::thread([this] { work(); });
        if (!names_.joinable()) names_ = std::thread([this] { nameWork(); });
    }

#ifdef MODRESEQ_TEST
    float testKnob(int i) const { return knob_[i]; }
#endif
    void reset() override
    {
        eq_.reset();
        for (int c = 0; c < 2; ++c) main_[c] = dcIn_[c] = dcOut_[c] = 0.0f;
        limit_ = 0.0f; low_ = high_ = peak_ = 0.0f; tickLeft_ = 0; peakTurn_ = 0; lastTick_ = kNoTick; fresh_ = true;
        for (float& s : sig_) s = 0.0f;
        slopes_[0] = slopes_[1] = Slope(); ssg_ = SmoothStepped(); asr_ = ShiftRegister(); rs_ = RandomSource(); det_ = Detector();
        for (float& r : ripple_) r = 0.0f;
    }

    bool formatValue(int i, float v, std::string& out) override
    {
        char b[24];
        for (int p : pBand) if (i == p)
        {
            const float k = v * 0.01f;
            if (std::fabs(k) < 0.002f) out = "Flat";
            else if (std::fabs(k) <= kNine + 0.001f) { std::snprintf(b, sizeof b, "%+.1f dB", (double)knobDb(k)); out = b; }
            else out = (k > 0 ? "Reso " : "Cut ") + std::to_string(std::max(1, (int)std::lround(100.0f * (std::fabs(k) - kNine) / (1.0f - kNine))));
            return true;
        }
        for (int p : times_) if (i == p)
        {
            if (v >= 1000.0f) std::snprintf(b, sizeof b, "%.2f s", (double)v * 0.001); else std::snprintf(b, sizeof b, v < 10.0f ? "%.1f ms" : "%.0f ms", (double)v);
            out = b; return true;
        }
        const int n = (int)std::lround(v);
        for (int p : amounts_) if (i == p) { out = (n > 0 ? "+" : "") + std::to_string(n) + " %"; return true; }
        if (i >= pMx[0][0] && i <= pMx[kRows - 1][kCols - 1]) { out = n == 0 ? "-" : std::to_string(n); return true; }
        return false;
    }

    void process(mpc::ProcessContext& ctx) override
    {
        readSettings();
        const mpc::Transport& t = ctx.transport;
        const double bpm = t.tempoValid && t.bpm > 1.0 ? t.bpm : 120.0;
        const bool hostPos = t.playing && t.ppqValid;
        const double perSample = bpm / 60.0 / sr_;
        if (hostPos != hadPos_) { hadPos_ = hostPos; lastTick_ = kNoTick; }

        const float* inL = ctx.inputs[0]; const float* inR = ctx.inputs[ctx.numInputs > 1 ? 1 : 0];
        float* outL = ctx.outputs[0]; float* outR = ctx.numOutputs > 1 ? ctx.outputs[1] : nullptr;
        for (int f = 0; f < ctx.numFrames; ++f)
        {
            if (tickLeft_-- <= 0)
            {
                tickLeft_ = kTick - 1;
                // song position of this tick; a loop that ends inside the block wraps here, as it will in the next block
                double pos = free_;
                if (hostPos)
                {
                    pos = t.ppqPos + f * perSample;
                    if (t.cycling && t.cycleEndPpq > t.cycleStartPpq && t.ppqPos < t.cycleEndPpq && pos >= t.cycleEndPpq)
                        pos = t.cycleStartPpq + (pos - t.cycleEndPpq);
                }
                free_ = pos + kTick * perSample;
                tick(tempoTick(pos));
            }

            const float dry[2] = {inL[f], inR[f]};           // read both before writing: the buffers may be shared
            listen(0.5f * (dry[0] + dry[1]), std::max(std::fabs(dry[0]), std::fabs(dry[1])));

            eq_.advance();
            for (int k = 0; k < kNumGains; ++k) gain_[k] += gainStep_[k];
            float lower[2], upper[2], rest[2];
            for (int c = 0; c < 2; ++c)
            {
                const float m = main_[c];                      // the last sample's MAIN, without its DC
                dcOut_[c] = m - dcIn_[c] + dc_ * dcOut_[c]; dcIn_[c] = m;
                const float x = dry[c] * gain_[gIn] + gain_[gFeedback] * 0.5f * softClip(2.0f * dcOut_[c]);
                eq_.process(c, x, lower[c], upper[c], rest[c]);
                main_[c] = lower[c] + upper[c] + rest[c];
            }
            const float midLow = 0.5f * (lower[0] + lower[1] + rest[0] + rest[1]), midUp = 0.5f * (upper[0] + upper[1]);   // Stereo: the rest goes with LOWER, so left + right is MAIN
            float wet[2] = {gain_[gLower] * lower[0] + gain_[gUpper] * upper[0] + gain_[gRest] * rest[0] + gain_[gStereo] * midLow,
                            gain_[gLower] * lower[1] + gain_[gUpper] * upper[1] + gain_[gRest] * rest[1] + gain_[gStereo] * midUp};
            // Limiter: turns down only what would pass full scale, and recovers in about a sixth of a second.
            limit_ = std::max(std::max(std::fabs(wet[0]), std::fabs(wet[1])), limit_ * limitRelease_);
            if (c_.limiter && limit_ > 1.0f) { const float g = 1.0f / limit_; wet[0] *= g; wet[1] *= g; }

            const float l = dry[0] * gain_[gDry] + wet[0] * gain_[gWet], r = dry[1] * gain_[gDry] + wet[1] * gain_[gWet];
            if (outR) { outL[f] = l; outR[f] = r; } else outL[f] = 0.5f * (l + r);
        }
    }

private:
    static constexpr long long kNoTick = -(1LL << 60);
    enum Gain { gIn, gFeedback, gLower, gUpper, gRest, gStereo, gDry, gWet, kNumGains };
    struct Send { int dest = 0, amt = 0; };
    struct CvParams { int in, amt; };
    struct SlopeParams { int fn, in, rise, fall; Send to; };
    struct LogCache { int param = 0; float norm = -1.0f, plain = 0.0f; };
    // settings read once per block
    struct Settings
    {
        float band[kBands], feedback, all, in, mix, level, sens, thresh, envRise, envFall, smTime, stSize, rsRate, ripple, ripGlide;
        int output, rate, listen, smIn, stIn, stClock, rsType, rsClock, asrIn, asrClock, ripDir;
        bool limiter, smLfo, stStairs;
        struct { int fn, in; float rise, fall; } sl[2];
        struct { int src, dest; float amt; } route[kCols + 6 + kRows * kCols]; int routes;      // everything that is sent somewhere
    } c_{};

    static float fromDb(float db) { return std::pow(10.0f, 0.05f * db); }

    void readSettings()
    {
        // Converting a logarithmic knob costs a pow(); do it only for knobs that moved.
        for (LogCache& l : logs_) { const float n = getNormalised(l.param); if (n != l.norm) { l.norm = n; l.plain = param(l.param).toPlain(n); } }
        size_t k = 0;
        c_.envRise = 0.001f * logs_[k++].plain; c_.envFall = 0.001f * logs_[k++].plain;
        for (int i = 0; i < 2; ++i) { c_.sl[i].rise = 0.001f * logs_[k++].plain; c_.sl[i].fall = 0.001f * logs_[k++].plain; }
        c_.smTime = 0.001f * logs_[k++].plain; c_.ripGlide = 0.001f * logs_[k++].plain; c_.rsRate = logs_[k++].plain;

        for (int i = 0; i < kBands; ++i) c_.band[i] = centred(pBand[i]);
        c_.feedback = get(pFeedback) * 0.01f; c_.all = centred(pAll); c_.mix = get(pMix) * 0.01f;
        c_.in = fromDb(get(pInput)); c_.level = get(pLevel) <= -47.9f ? 0.0f : fromDb(get(pLevel)); c_.sens = fromDb(get(pSens));
        c_.output = getInt(pOutput); c_.rate = getInt(pRate); c_.listen = getInt(pListen); c_.thresh = get(pThresh) * 0.01f;
        c_.smLfo = getInt(pSmFn) == 1; c_.smIn = getInt(pSmIn); c_.stStairs = getInt(pStFn) == 1; c_.stIn = getInt(pStIn); c_.stClock = getInt(pStClock);
        c_.stSize = get(pStSize) * 0.01f; c_.rsType = getInt(pRsType); c_.rsClock = getInt(pRsClock);
        c_.asrIn = getInt(pAsrIn); c_.asrClock = getInt(pAsrClock); c_.ripple = centred(pRipple); c_.ripDir = getInt(pRipDir);
        c_.limiter = getBool(pLimiter);
        for (int i = 0; i < 2; ++i) { c_.sl[i].fn = getInt(pSl[i].fn); c_.sl[i].in = getInt(pSl[i].in); }

        c_.routes = 0;
        auto route = [this](int src, int dest, float amt) { if (src != sOff && dest != dOff && amt != 0.0f) c_.route[c_.routes++] = {src, dest, amt}; };
        for (int i = 0; i < kCols; ++i) route(getInt(pCv[i].in), dBand1 + i, centred(pCv[i].amt));
        const Send* sends[6] = {&pEnvTo, &pSl[0].to, &pSl[1].to, &pSmTo, &pStTo, &pRsTo};
        for (int i = 0; i < 6; ++i) route(sEnv + i, getInt(sends[i]->dest), centred(sends[i]->amt));
        for (int r = 0; r < kRows; ++r) for (int q = 0; q < kCols; ++q) route(sEnv + r, dBand1 + q, centred(pMx[r][q]));
    }
    float centred(int p) const { const float v = get(p); return std::fabs(v) < 0.5f ? 0.0f : v * 0.01f; }      // a knob a hair off centre is centred

    // The part of the audio the Envelope Detector hears.
    void listen(float mono, float peak)
    {
        low_ += lowCoef_ * (mono - low_); high_ += highCoef_ * (mono - high_);
        const float x = c_.listen == 0 ? peak : std::fabs(c_.listen == 1 ? low_ : mono - high_);
        if (x > peak_) peak_ = x;
    }

    // True when the tempo reaches the next step. The step number comes from the song position, so loops stay on the grid.
    bool tempoTick(double pos)
    {
        const double t = pos / kRateQn[c_.rate] + 1e-6;
        const long long n = (long long)std::floor(t);
        if (n == lastTick_) return false;
        const bool first = lastTick_ == kNoTick;
        if (!first && n == lastTick_ - 1 && (double)lastTick_ - t < 0.02) return false;       // a hair backwards
        lastTick_ = n;
        return !first || t - (double)n < 0.05;                                                 // started between steps: wait for the next one
    }

    // The Feedback knob, as the gain once round the loop: howling starts at 1, which is 90 % on the knob. What a boosted
    // band adds to the loop is taken off again (nearly all of it: a resonant band still howls a little sooner), so the
    // knob's whole travel is useful whatever the bands do.
    static float loopGain(float knob) { return knob <= 0.9f ? std::pow(knob * (1.0f / 0.9f), 1.5f) : 1.0f + 5.0f * (knob - 0.9f); }
    static constexpr float kLoopTrim = 0.90f;                  // so that a band at 3 o'clock (gain 4) is the 90 % case

    float in(int src) const { return sig_[src]; }
    // -1..1 to a time multiplier, 1/32 .. 32
    static float timesFor(float x) { return x == 0.0f ? 1.0f : std::exp2(5.0f * mpc::clamp(x, -1.0f, 1.0f)); }

    void tick(bool tempo)
    {
        const float dt = dt_;
        // ----- 1. add up what every destination receives, from the last tick's signals -----
        float mod[kNumDests] = {};
        for (int i = 0; i < c_.routes; ++i) mod[c_.route[i].dest] += c_.route[i].amt * sig_[c_.route[i].src];

        // ----- 2. the modules -----
        if (tempo) tempoPulse_.fire();
        if (det_.tick(dt, peak_ * c_.sens, c_.envRise, c_.envFall, c_.thresh)) shownHit_.store(true, std::memory_order_relaxed);
        peak_ = 0.0f;
        const float shiftIn = asrPrev_;                    // the value from before this pulse, as a real sample and hold catches it
        asrPrev_ = in(c_.asrIn);
        for (int k = 0; k < 2; ++k)
        {
            // The DUSG's function switch. Env: one rise and fall per pulse at Input. LFO: over and over. Clock: a pulse
            // at the end of each slope, free running, or (with an Input) once per slope that the Input starts, which
            // delays and divides it. Glide: follows Input, no faster than Rise and Fall allow.
            auto& s = c_.sl[k];
            const float mul = timesFor(-mod[dSlopeA + k]);   // more voltage: faster
            const float x = in(s.in);
            slopes_[k].tick(dt, s.fn == 3 ? x : 0.0f, s.fn == 0 || s.fn == 2 ? x : 0.0f, std::max(0.0005f, s.rise * mul),
                            std::max(0.0005f, s.fall * mul), s.fn == 1 || (s.fn == 2 && s.in == sOff));
        }
        ssg_.tick(dt, in(c_.smIn), 0.0f, std::max(0.0005f, c_.smTime * timesFor(-mod[dSmooth])), c_.smLfo, in(c_.stIn), in(c_.stClock),
                  mpc::clamp(c_.stSize + mod[dStepSize], 0.01f, 1.0f), c_.stStairs);
        rs_.tick(dt, c_.rsRate * timesFor(mod[dRndRate]), in(c_.rsClock), c_.rsClock != sOff, rng_);
        asr_.tick(shiftIn, in(c_.asrClock));

        // ----- 3. the bands: knob + All Bands + modulation + ripple -----
        const float ripple = mpc::clamp(c_.ripple + mod[dRipple], -1.0f, 1.0f), glide = std::min(1.0f, dt / c_.ripGlide);
        for (int i = 0; i < kBands; ++i)
        {
            const int fromMiddle = i < 5 ? 4 - i : i - 5;      // 0 .. 4
            const int stage = c_.ripDir == 0 ? i : c_.ripDir == 1 ? kBands - 1 - i : c_.ripDir == 2 ? fromMiddle : 4 - fromMiddle;
            ripple_[i] += glide * ((asr_.out[stage] - 0.5f) * 2.0f - ripple_[i]);
            const float target = mpc::clamp(c_.band[i] + c_.all + ripple * ripple_[i]
                                                + 2.0f * (mod[dBand1 + i] + mod[dAll] + mod[i & 1 ? dUpper : dLower]), -1.0f, 1.0f);
            knob_[i] = fresh_ ? target : knob_[i] + mpc::clamp(knobCoef_ * (target - knob_[i]), -0.08f, 0.08f);   // 3 ms, or 9 for the whole knob: no clicks
            shown_[i].store(knob_[i], std::memory_order_relaxed);
        }
        eq_.set(knob_);

        // ----- 4. levels, moved smoothly -----
        const float fb = mpc::clamp(c_.feedback + mod[dFeedback], 0.0f, 1.0f), mix = mpc::clamp(c_.mix + mod[dMix], 0.0f, 1.0f);
        if (--peakTurn_ < 0) { peakTurn_ = 3; peakGain_ = eq_.peakGain(); }
        const float want[kNumGains] = {c_.in, loopGain(fb) * std::pow(std::max(0.25f, peakGain_), -0.93f) * kLoopTrim, c_.output == 0 || c_.output == 2 ? 1.0f : 0.0f, c_.output <= 1 ? 1.0f : 0.0f,
                                       c_.output == 0 ? 1.0f : 0.0f, c_.output == 3 ? 1.0f : 0.0f, (1.0f - mix) * c_.level, mix * c_.level};
        for (int k = 0; k < kNumGains; ++k)
        {
            if (fresh_) gain_[k] = want[k];
            gainStep_[k] = (want[k] - gain_[k]) * (1.0f / (kTick * 8.0f));
        }
        fresh_ = false;

        // ----- 5. the new signals -----
        float* s = sig_;
        s[sTempo] = tempoPulse_.tick(dt); s[sHit] = det_.hitOut; s[sEnv] = det_.env; s[sGate] = det_.gateOut;
        for (int k = 0; k < 2; ++k) { s[sSlopeA + k] = c_.sl[k].fn == 2 ? slopes_[k].endOut : slopes_[k].out; s[sEndA + k] = slopes_[k].endOut; }
        s[sSmooth] = ssg_.smooth; s[sStepped] = ssg_.stepped; s[sCoupler] = ssg_.coupler;
        s[sRandom] = c_.rsType == 0 ? rs_.smooth : c_.rsType == 1 ? rs_.stepped : rs_.gate;
        s[sShift] = asr_.out[0]; s[sNoise] = rng_.next();
    }

    // ----- the worker thread: moves the pictures on the main page, at most 12 times a second -------------------------
    void work()
    {
        onWorker() = true;
        std::vector<int> order(pShow, pShow + kBands);                   // after a load the MPC hears of these in this order: the lights, then page by page
        for (int p = 0; p < numParams(); ++p) if (p < pShow[0] || p > pShow[kBands - 1]) order.push_back(p);
        size_t told = order.size();
        int ms = 0, loads = 0;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if ((ms += 10) < 80) continue;
            ms = 0;
            // The MPC only reads a value again when it is told to, so a load leaves the old knobs on the screen without this.
            if (const int now = loads_.load(); now != loads) { loads = now; told = 0; }
            if (told < order.size())
            {
                for (int i = told < 36 ? 12 : 24; i > 0 && told < order.size(); --i) notifyHostParameterChanged(order[told++]);
                if (told == order.size()) redraw_.store(true);
            }
            else if (redraw_.exchange(false)) requestDisplayUpdate();       // also when the name of the preset was found
            const bool lights = getBool(pLights);
            for (int i = 0; i < kBands; ++i)
            {
                const float k = lights ? shown_[i].load(std::memory_order_relaxed) : mpc::clamp((get(pBand[i]) + get(pAll)) * 0.01f, -1.0f, 1.0f);
                show(pShow[i], std::round(12.0f * k) / 24.0f + 0.5f);
            }
            show(pHitLed, shownHit_.exchange(false) && lights ? 1.0f : 0.0f);
        }
    }
    void show(int p, float plain) { if (std::fabs(get(p) - plain) > 0.01f) { set(p, plain); notifyHostParameterChanged(p); } }

    // ----- the name of the preset -----------------------------------------------------------------------------------
    // The MPC loads and saves a player's own preset without telling the plugin its name. So there is one program more
    // than the built-in ones, for the player's own sound, and nameWork() finds the file that holds the same settings.
    typedef std::vector<float> Snapshot;
    Snapshot snapshot() const { Snapshot v; for (int p = 0; p < pShow[0]; ++p) v.push_back(get(p)); return v; }
    bool close(int p, float a, float b) const { return p == pLevel ? std::fabs(a - b) < 0.3f : std::fabs(param(p).toNormalised(a) - param(p).toNormalised(b)) < 1.0e-3f; }

    static bool& onWorker() { static thread_local bool on = false; return on; }
    // What the worker tells the MPC can come straight back; by then a newer preset may have been loaded.
    static void setFromHost(AEffect* e, VstInt32 i, float v) { if (!onWorker()) mpc::detail::setParameter(e, i, v); }
    static VstIntPtr fromHost(AEffect* e, VstInt32 op, VstInt32 index, VstIntPtr value, void* ptr, float opt)
    {
        ModResEQ* k = static_cast<ModResEQ*>(mpc::detail::self(e));
        if (k) switch (op)
        {
            case effSetProgram: k->chooseProgram((int)value); return 0;
            case effGetProgram: return k->program_.load();
            case effGetProgramName: k->copyProgramName(k->program_.load(), ptr); return 0;
            case effGetProgramNameIndexed: if (index != k->ownProgram()) break; k->copyProgramName(index, ptr); return 1;
            case effSetChunk: { const VstIntPtr ok = mpc::detail::dispatcher(e, op, index, value, ptr, opt); if (ok) k->stateLoaded(); return ok; }
            case effGetChunk: k->stateSaved(); break;
            default: break;
        }
        return mpc::detail::dispatcher(e, op, index, value, ptr, opt);
    }

    int ownProgram() const { return numPrograms() - 1; }
    void copyProgramName(int i, void* to)
    {
        std::lock_guard<std::mutex> hold(nameLock_);
        std::string n = i == ownProgram() ? title_ : programName(i);
        size_t end = std::min(n.size(), (size_t)kVstMaxProgNameLen);
        while (end > 0 && end < n.size() && ((unsigned char)n[end] & 0xC0) == 0x80) --end;       // no half characters
        mpc::copyString(static_cast<char*>(to), kVstMaxProgNameLen + 1, n.substr(0, end).c_str());
    }
    void chooseProgram(int i)
    {
        if (i < 0 || i > ownProgram()) return;
        std::lock_guard<std::mutex> hold(nameLock_);
        if (i == ownProgram())
        {
            if (program_.load() == i) return;                            // already there: keep what was changed since
            for (size_t p = 0; p < own_.size(); ++p) set((int)p, own_[p]);
        }
        setProgram(i);                                                   // the player's own has no values, so this only restarts the sound
        program_.store(i); ++job_; wanted_ = kNothing; loads_.fetch_add(1);
    }
    void stateLoaded()
    {
        std::lock_guard<std::mutex> hold(nameLock_);
        mine_ = snapshot();
        int same = ownProgram();
        for (int i = 0; i < ownProgram() && same == ownProgram(); ++i)
        {
            const std::vector<float>& v = programs_[(size_t)i].plainValues; bool equal = true;
            for (size_t p = 0; p < v.size() && equal; ++p) equal = close((int)p, v[p], mine_[p]);
            if (equal) same = i;
        }
        if (same == ownProgram()) { own_ = mine_; title_ = kNoName; }
        program_.store(same); ++job_; wanted_ = kLoad; loads_.fetch_add(1);
    }
    void stateSaved() { std::lock_guard<std::mutex> hold(nameLock_); mine_ = snapshot(); ++job_; wanted_ = kSave; }

    void nameWork()
    {
#if defined(__linux__)
        setpriority(PRIO_PROCESS, 0, 10);                                // on Linux: this thread only
#endif
        typedef std::chrono::steady_clock Clock;
        modreseq::PresetFiles files((uint32_t)info().uniqueId, quit_, mpc::pluginFolder() + "/Presets");
        int job = 0, tries = 0; Wanted wanted = kNothing; Snapshot mine, walked; Clock::time_point next;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            {
                std::lock_guard<std::mutex> hold(nameLock_);
                if (job_ != job)
                {
                    // The MPC asks for the settings first and writes the file after that, so look more than once.
                    if (wanted_ != kSave) next = Clock::now(); else if (tries == 0) next = Clock::now() + std::chrono::milliseconds(500);
                    job = job_; wanted = wanted_; mine = mine_; tries = wanted == kNothing ? 0 : wanted == kLoad ? 1 : 4;
                }
            }
            if (tries == 0 || Clock::now() < next) continue;
            --tries; next = Clock::now() + std::chrono::milliseconds(1500);
            const auto same = [&](const modreseq::Values& v)
            {
                for (size_t p = 0; p < mine.size(); ++p) { const auto it = v.find(param((int)p).id); if (it == v.end() || !close((int)p, it->second, mine[p])) return false; }
                return true;
            };
            // All the drives only for a load, for the first save, and once for a save that is in no known folder.
            const bool all = wanted == kLoad || (tries == 2 && !files.knowsFolders()) || (tries == 0 && walked != mine);
            const std::string found = files.find(same, all);
            if (all && wanted == kSave && tries == 0) walked = mine;
            if (found.empty()) continue;
            std::lock_guard<std::mutex> hold(nameLock_);
            if (job_ != job) continue;                                   // something else was loaded in the meantime
            tries = std::min(tries, 1);                                  // once more, in case an older file with the same sound was first
            if (program_.load() == ownProgram() && title_ == found) continue;
            own_ = mine; title_ = found; program_.store(ownProgram()); redraw_.store(true);
        }
    }

    // ----- built-in programs: the defaults plus a few changes each --------------------------------------------------
    void addPrograms(int count)
    {
        typedef std::map<int, float> Set;
        auto add = [this, count](const char* name, const Set& ch)
        {
            std::vector<float> v;
            for (int i = 0; i < count; ++i) { auto it = ch.find(i); v.push_back(it != ch.end() ? it->second : param(i).def); }
            addProgram(name, v);
        };
        auto bands = [this](Set& s, std::initializer_list<float> v) { int i = 0; for (float x : v) s[pBand[i++]] = x; };
        auto matrix = [this](Set& s, int row, std::initializer_list<float> v) { int i = 0; for (float x : v) s[pMx[row][i++]] = x; };

        add("Flat", {});                                                                   // nothing until you turn something
        { Set s{{pRipple, 65}, {pRate, 9}, {pRipGlide, 40}, {pLevel, -3}}; add("Ripple", s); }                                // random levels climb the bands in sixteenths
        { Set s{{pSmTime, 900}, {pRsRate, 0.8f}, {pSl[1].rise, 5000}, {pSl[1].fall, 7000}, {pLevel, -1.5f}};                    // three formants drift against each other
          bands(s, {-60, -20, 0, 20, 45, 30, 40, 20, -30, -60});
          matrix(s, 3, {0, 0, 0, 0, 20, -30, 25, 0, 0, 0, 0, 0}); matrix(s, 2, {0, 0, 0, 25, -25, 15, 0, 25, 0, 0, 0, 0}); add("Talking", s); }
        { Set s{{pEnvFall, 260}, {pSens, 9}, {pLevel, -4}};                                                                  // louder playing opens the higher bands
          bands(s, {0, 10, 10, 0, -40, -70, -90, -100, -100, -100});
          matrix(s, 0, {0, 0, 0, 15, 50, 75, 90, 85, 75, 60, 0, 0}); add("Touch Climb", s); }
        { Set s{{pOutput, 3}, {pSl[1].rise, 3500}, {pSl[1].fall, 3500}, {pSl[1].to.dest, dUpper}, {pSl[1].to.amt, 35}, {pLevel, 3}};   // the combs left and right, the right one breathing
          bands(s, {10, -10, 25, -10, 30, -10, 30, -10, 30, -10}); add("Comb Stereo", s); }
        { Set s{{pStSize, 100}, {pRate, 9}, {pStTo.dest, dUpper}, {pStTo.amt, 45}, {pLevel, -2}};   // sample and hold, the combs in opposite directions
          bands(s, {0, -45, 45, -45, 45, -45, 45, -45, 35, -45}); matrix(s, 4, {0, 0, -40, 0, -40, 0, -40, 0, -35, 0, 0, 0}); add("Step Combs", s); }
        { Set s{{pRipple, 80}, {pAsrIn, sEnv}, {pAsrClock, sTempo}, {pRate, 10}, {pRipDir, 2}, {pRipGlide, 25}, {pSens, 12}, {pEnvFall, 90}, {pLevel, -3}};   // the track's own loudness runs outwards from the middle
          add("Echo Out", s); }
        { Set s{{pFeedback, 75}, {pSmTime, 1500}, {pRsRate, 0.5f}, {pInput, -3}, {pLevel, -3}};                               // on the edge of howling, pushed over by hits
          bands(s, {-80, -50, 10, 40, -20, 50, 10, -30, -60, -80});
          matrix(s, 1, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 25, 0}); matrix(s, 3, {0, 0, 20, -20, 25, -25, 25, 0, 0, 0, 0, 0}); add("Howl", s); }
        addProgram(kNoName, {});                                                           // the player's own preset: see "the name of the preset"
    }

    // parameter indices
    int pLevel, pBand[kBands], pFeedback, pAll, pInput, pMix, pOutput; CvParams pCv[kCols];
    int pRate, pSens, pListen, pEnvRise, pEnvFall, pThresh; SlopeParams pSl[2];
    int pSmFn, pSmIn, pSmTime, pStFn, pStIn, pStClock, pStSize, pRsType, pRsRate, pRsClock;
    int pAsrIn, pAsrClock, pRipple, pRipDir, pRipGlide, pMx[kRows][kCols], pLimiter, pLights, pShow[kBands], pHitLed;
    Send pEnvTo, pSmTo, pStTo, pRsTo;
    std::vector<int> amounts_, times_;                      // signed percentages, and times in ms: they share a value text
    std::vector<LogCache> logs_;

    // audio thread
    double sr_ = 44100.0, free_ = 0.0;
    float dt_ = 16.0f / 44100.0f, dc_ = 0.997f, lowCoef_ = 0.02f, highCoef_ = 0.35f, limitRelease_ = 0.9998f, knobCoef_ = 0.1f;
    float main_[2] = {}, dcIn_[2] = {}, dcOut_[2] = {}, limit_ = 0.0f, low_ = 0.0f, high_ = 0.0f, peak_ = 0.0f, asrPrev_ = 0.5f;
    float gain_[kNumGains] = {}, gainStep_[kNumGains] = {}, knob_[kBands] = {}, ripple_[kBands] = {}, sig_[kNumSources] = {};
    long long lastTick_ = kNoTick; int tickLeft_ = 0, peakTurn_ = 0; float peakGain_ = 1.0f; bool hadPos_ = false, fresh_ = true;
    Equalizer eq_; Detector det_; Slope slopes_[2]; SmoothStepped ssg_; ShiftRegister asr_; RandomSource rs_; Rng rng_; Pulse tempoPulse_;

    // shared with the worker
    std::atomic<float> shown_[kBands] = {}; std::atomic<bool> shownHit_{false}, quit_{false};
    std::atomic<int> loads_{0}, program_{0}; std::atomic<bool> redraw_{false};
    std::thread worker_, names_;

    // the name of the preset, under nameLock_
    static constexpr const char* kNoName = "Own Sound";
    enum Wanted { kNothing, kLoad, kSave };
    std::mutex nameLock_; std::string title_ = kNoName; Snapshot mine_, own_; int job_ = 0; Wanted wanted_ = kNothing;
};

#ifndef MODRESEQ_TEST
// MPC_PLUGIN_ENTRY(ModResEQ), but made by ModResEQ::create.
extern "C" MPC_EXPORT AEffect* VSTPluginMain(audioMasterCallback host)
{
    if (host != nullptr && host(nullptr, audioMasterVersion, 0, 0, nullptr, 0.0f) == 0) return nullptr;
    return ModResEQ::create(host);
}
#endif
