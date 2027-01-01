// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026-2027 deltaphoenix78
// Runs ModResEQ inside a pretend MPC and measures it.
//   c++ -std=c++17 -O2 -Iframework plugins/ModResEQ/tests/modreseq_test.cpp -lpthread -o /tmp/mt && /tmp/mt
#define MODRESEQ_TEST
#include "../src/ModResEQ.cpp"
#include <cstdio>
#include <functional>
#include <memory>

static VstTimeInfo gTi;
static VstIntPtr host(AEffect*, VstInt32 op, VstInt32, VstIntPtr, void*, float) { return op == audioMasterGetTime ? reinterpret_cast<VstIntPtr>(&gTi) : 0; }
static int gFail = 0;
static void check(bool ok, const std::string& what) { std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str()); if (!ok) ++gFail; }

typedef std::function<float(long long)> Sig;
struct Rig
{
    ModResEQ k; AEffect fx; double ppq = 0, sr; bool playing = true; double bpm = 120; int block = 128; long long n = 0;
    std::vector<float> l, r;
    Rig(int program = 0, double rate = 44100) : sr(rate) { std::memset(&fx, 0, sizeof fx); k.effect_ = &fx; k.host_ = host; k.internalSetSampleRate((float)sr); k.internalSetBlockSize(512); k.setProgram(program); k.internalResume(); }
    int find(const std::string& s) { for (int i = 0; i < k.numParams(); ++i) if (k.param(i).name == s) return i; std::printf("no param %s\n", s.c_str()); std::exit(2); }
    void set(const std::string& s, float v) { k.set(find(s), v); }
    void choose(const std::string& s, const char* c) { const int i = find(s); for (size_t x = 0; x < k.param(i).choices.size(); ++x) if (k.param(i).choices[x] == c) { k.set(i, (float)x); return; } std::printf("no choice %s\n", c); std::exit(2); }
    void run(double sec, const Sig& left, const Sig& right)
    {
        l.clear(); r.clear();
        for (long long end = n + (long long)(sec * sr); n < end;)
        {
            std::memset(&gTi, 0, sizeof gTi); gTi.sampleRate = sr; gTi.tempo = bpm; gTi.ppqPos = ppq; gTi.timeSigNumerator = gTi.timeSigDenominator = 4;
            gTi.flags = kVstTempoValid | kVstPpqPosValid | kVstTimeSigValid | (playing ? kVstTransportPlaying : 0);
            static float b[2][512]; for (int i = 0; i < block; ++i) { b[0][i] = left(n + i); b[1][i] = right(n + i); }
            float* p[2] = {b[0], b[1]}; k.internalProcess(p, p, block);
            l.insert(l.end(), b[0], b[0] + block); r.insert(r.end(), b[1], b[1] + block);
            if (playing) ppq += block * bpm / 60 / sr;
            n += block;
        }
    }
    void run(double sec, const Sig& s) { run(sec, s, s); }
    Sig sine(double hz, double a) { const double w = 2 * M_PI * hz / sr; return [w, a](long long i) { return (float)(a * std::sin(w * (double)i)); }; }
    double db(double hz, double a = 0.02, double settle = 1.0) { run(settle, sine(hz, a)); run(0.5, sine(hz, a)); return 20 * std::log10(1e-9 + rms(l) / (a * M_SQRT1_2)); }
    static double rms(const std::vector<float>& v) { double s = 0; for (float x : v) s += (double)x * x; return std::sqrt(s / (double)v.size()); }
    static double peak(const std::vector<float>& v) { double m = 0; for (float x : v) m = std::isfinite(x) ? std::max(m, (double)std::fabs(x)) : 1e9; return m; }
};
static Sig noise(float a, uint32_t seed = 1) { auto r = std::make_shared<Rng>(); r->s = seed * 2654435761u; return [r, a](long long) { return a * (2 * r->next() - 1); }; }
static float zero(long long) { return 0.0f; }
static bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

int main(int argc, char**)
{
    const bool sweeps = argc < 2;       // any argument: skip the slow frequency sweeps
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    { Rig r; auto s = noise(0.9f); std::vector<float> in; r.run(1, [&](long long) { in.push_back(s(0)); return in.back(); }, zero);
      double e = 0; for (size_t i = 0; i < in.size(); ++i) e = std::max(e, (double)std::fabs(r.l[i] - in[i])); std::printf("      largest difference %.1e\n", e); check(e < 1e-4 && Rig::peak(r.r) == 0, "all knobs centred: output is the input"); }
    if (sweeps) for (double sr : {44100.0, 48000.0})
    {
        bool up = true, down = true, res = true, cut = true, there = true;
        std::printf("      %.0f Hz   +12 dB   -12 dB   reso   cut   peak at\n", sr);
        for (int b = 0; b < kBands; ++b)
        {
            const double hz = kBandHz[b]; double v[4]; const float at[4] = {66.667f, -66.667f, 100, -100}; double best = -99, bestHz = 0;
            for (int q = 0; q < 4; ++q) { Rig r(0, sr); r.set(kBandNames[b], at[q]); v[q] = r.db(hz, 0.02, std::max(1.0, 500 / hz)); }
            for (int c = -30; c <= 30; c += 1) { Rig r(0, sr); r.set(kBandNames[b], 100); const double f = hz * std::pow(2, c / 1200.0); const double d = r.db(f, 0.02, std::max(0.3, 250 / hz)); if (d > best) { best = d; bestHz = f; } c += hz < 100 ? 9 : 2; }
            std::printf("      %7.0f %8.1f %8.1f %8.1f %8.1f   %.1f\n", hz, v[0], v[1], v[2], v[3], bestHz);
            up &= near(v[0], 12, 0.5); down &= near(v[1], -12, 0.5); res &= near(v[2], 26, 0.7); cut &= v[3] < -20; there &= near(bestHz / hz, 1, 0.006);
        }
        check(up, "3 o'clock is +12 dB at every band's frequency"); check(down, "9 o'clock is -12 dB"); check(res, "fully up peaks at +26 dB"); check(cut, "fully down rejects more than 20 dB"); check(there, "every band peaks at the module's frequency (within 10 cents)");
    }
    if (sweeps)
    {   // the shape of the filters, against the notes on the module's circuit
        auto alone = [](int band, float k, double hz) { Rig r; for (auto b : kBandNames) r.set(b, -100); r.set(kBandNames[band], k); return r.db(hz, 0.02, 0.5); };
        const double s1 = alone(5, 60, 777 / 4.0) - alone(5, 60, 777 / 8.0), s2 = alone(5, 60, 777 * 4.0) - alone(5, 60, 777 * 8.0);
        std::printf("      777 Hz alone falls %.1f dB per octave below, %.1f above\n", s1, s2); check(near(s1, 6, 0.7) && near(s2, 6, 1.6), "slopes of 6 dB per octave");
        auto width = [&](int band, float k, double drop) { const double top = alone(band, k, kBandHz[band]); double w = 0; for (int side : {-1, 1}) for (int c = 0; c < 400; ++c) { const double o = side * 0.01 * c, f = kBandHz[band] * std::pow(2, o); if (alone(band, k, f) < top - drop) { w += std::fabs(o); break; } } return w; };
        const double w1 = width(5, 60, 3), w2 = width(5, 85, 3), w3 = width(5, 66, 3), low = width(0, 60, 3);
        std::printf("      777 Hz is %.2f octaves wide at +11 dB, %.2f at 3 o'clock, %.2f halfway to the top; 29 Hz %.2f\n", w1, w3, w2, low); check(near(w1, w3, 0.03) && w2 < 0.3 * w1 && low > 1.3 * w1, "broad up to 3 o'clock, then narrow; 29 Hz wider than the inner bands");
        Rig ring; ring.set("777 Hz", 100); ring.run(1, ring.sine(777, 0.02)); const double from = Rig::rms(ring.l); ring.run(0.2, zero); ring.run(0.05, zero); const double t60 = 60 * 0.225 / (20 * std::log10(from / Rig::rms(ring.l))); std::printf("      777 Hz fully up rings for %.2f s\n", t60); check(t60 > 0.3 && t60 < 0.6, "resonance close to oscillating, but it stops");
        Rig n; n.set("411 Hz", 66.667f); const double up = n.db(777), down = n.db(218); std::printf("      411 Hz at +12 dB: 218 Hz moves %.1f dB, 777 Hz %.1f dB\n", down, up); check(up > 1 && down > 1, "a boost moves its neighbours");
        auto pair = [](float a, float b, float at) { Rig r; r.set("411 Hz", a); r.set("777 Hz", b); return r.db(at); };
        const double u1 = pair(66.667f, 0, 411), u2 = pair(66.667f, 66.667f, 411), d1 = pair(-66.667f, 0, 411), d2 = pair(-66.667f, -66.667f, 411), m = pair(-66.667f, 66.667f, 411), h1 = pair(-33, 0, 411), h2 = pair(-33, -33, 411);
        std::printf("      411 Hz at 3 o'clock %.1f dB, with 777 Hz there too %.1f; at 9 o'clock %.1f, with 777 Hz at 9 too %.1f, with 777 Hz at 3 %.1f; halfway %.1f, both %.1f\n", u1, u2, d1, d2, m, h1, h2);
        check(u2 > u1 + 1 && std::fabs(d2 - d1) > 1 && m > d1 + 2 && h2 < h1 - 0.5, "neighbouring knobs affect each other");
        Rig nine; for (auto b : kBandNames) nine.set(b, -66.667f); std::printf("      all at 9 o'clock: 411 Hz %.1f dB\n", nine.db(411));
        auto notch = [](float k, double drop) { double w = 0; for (int side : {-1, 1}) for (int c = 0; c < 300; ++c) { Rig r; r.set("777 Hz", k); const double o = side * 0.01 * c; if (r.db(777 * std::pow(2, o), 0.02, 0.2) > -drop) { w += std::fabs(o); break; } } return w; };
        std::printf("      777 Hz fully down: 3 dB down over %.2f octaves, 20 dB down over %.2f\n", notch(-100, 3), notch(-100, 20));
    }
    {   // resonance switched on and off by steps must not jump louder than the resonance itself
        Rig r; r.choose("777 Hz In", "Stepped"); r.set("777 Hz Amt", 100); r.set("777 Hz", 0); r.choose("Stepped", "Stairs"); r.choose("Tempo Rate", "1/16"); r.set("Level", -20); r.run(6, r.sine(777, 0.02)); std::printf("      resonance in steps: peak %.3f (steady %.3f)\n", Rig::peak(r.l) * 10, 0.02 * 20); check(Rig::peak(r.l) * 10 < 0.02 * 20 * 1.1, "leaving resonance does not jump"); }
    { Rig r; for (auto b : kBandNames) r.set(b, -100); r.run(1, noise(0.5f)); r.run(1, noise(0.5f)); check(Rig::rms(r.l) < 1e-4, "all bands down: silence"); }
    { Rig u, l; u.choose("Output", "Even"); l.choose("Output", "Odd"); bool ok = true; for (int b = 1; b < 9; ++b) { const double a = u.db(kBandHz[b]), c = l.db(kBandHz[b]); std::printf("      %5.0f Hz: even %5.1f dB, odd %5.1f dB\n", kBandHz[b], a, c); ok &= b & 1 ? a > c + 3 : c > a + 3; } check(ok, "EVEN holds 61, 218, 777, 2.8k (11k), ODD 115, 411, 1.5k, 5.2k (29)"); }
    { Rig m, s; m.set("411 Hz", 80); s.set("411 Hz", 80); s.choose("Output", "Stereo"); m.run(1, noise(0.1f)); s.run(1, noise(0.1f)); double e = 0; for (size_t i = 200; i < m.l.size(); ++i) e = std::max(e, (double)std::fabs(s.l[i] + s.r[i] - 0.5f * (m.l[i] + m.r[i]))); check(e < 1e-4 && Rig::rms(s.l) > 0.01 && Rig::rms(s.r) > 0.01, "stereo combs add up to MAIN"); }
    { Rig r; r.set("777 Hz", 80); r.set("Feedback", 96); r.run(0.05, noise(0.1f)); r.run(3, zero); r.run(1, zero); int c = 0; for (size_t i = 1; i < r.l.size(); ++i) c += r.l[i - 1] < 0 && r.l[i] >= 0; std::printf("      howls at %d Hz, peak %.2f\n", c, Rig::peak(r.l)); check(near(c, 777, 60) && Rig::peak(r.l) <= 1.0, "feedback howls at the resonant band and stays under full scale");
      r.set("Feedback", 0); r.run(3, zero); r.run(0.2, zero); check(Rig::peak(r.l) < 1e-4, "and stops when it is turned down"); }
    {   // where the Feedback knob starts to howl
        auto howls = [](const char* band, float k, float fb, float mod) { Rig r; r.set(band, k); r.set("Feedback", fb); r.choose("B Function", "Glide"); r.choose("B Input", "Gate"); r.set("Threshold", 1); r.set("B Rise", 1); r.set("B Fall", 20000); r.set("Slope B>Feedback", mod);
            r.run(0.3, noise(0.1f)); r.run(2, zero); r.run(0.25, zero); const double a = Rig::rms(r.l); r.run(1, zero); r.run(0.25, zero); return a > 1e-4 && Rig::rms(r.l) > 0.7 * a; };
        struct Case { const char* band; float k, quiet, loud; };
        for (const Case& c : {Case{"411 Hz", 0, 90, 96}, Case{"61 Hz", 66.667f, 88, 95}, Case{"411 Hz", 66.667f, 88, 95}, Case{"2.8 kHz", 66.667f, 88, 95}, Case{"411 Hz", 83, 84, 92}, Case{"777 Hz", 100, 80, 90}})
            check(!howls(c.band, c.k, c.quiet, 0) && howls(c.band, c.k, c.loud, 0), std::string(c.band) + " at " + std::to_string((int)c.k) + ": quiet at " + std::to_string((int)c.quiet) + " %, howls by " + std::to_string((int)c.loud) + " %");
        check(!howls("411 Hz", 66.667f, 50, 20) && howls("411 Hz", 66.667f, 50, 75), "modulating Feedback moves it as the knob does: 50 + 20 % is quiet, 50 + 75 % howls"); }
    { Rig r; bool ok = true; for (auto b : kBandNames) r.set(b, 100); r.set("Feedback", 100); r.set("Input", 24); r.run(4, noise(1.0f)); ok = Rig::peak(r.l) <= 1.0001; r.set("Limiter", 0); r.run(2, noise(1.0f)); std::printf("      without the limiter: %.0f\n", Rig::peak(r.l)); check(ok && Rig::peak(r.l) < 1000, "everything at maximum: limited, finite"); }
    {   // a hit every half second, on a quiet bed: count the hits
        Rig r; int hits = 0; r.choose("Env To", "Off"); bool was = false; auto bed = noise(0.01f);
        for (int i = 0; i < 1000; ++i) { r.run(0.0029, [&](long long n) { const double t = std::fmod((double)n / 44100, 0.5); return bed(n) + (float)(0.7 * std::exp(-t * 12) * std::sin(2 * M_PI * 90 * t)); }); (void)was; }
        // drive a slope from Hit and watch the 11 kHz band's light follow it
        Rig s; s.choose("A Input", "Hit"); s.set("A Rise", 1); s.set("A Fall", 60); s.choose("A To", "11 kHz"); s.set("A Amt", 100); double last = 0; std::vector<double> at; s.block = 64;
        while (s.n < 44100 * 4) { s.run(0.0014, [&](long long n) { const double t = std::fmod((double)n / 44100, 0.5); return bed(n) + (float)(0.7 * std::exp(-t * 12) * std::cos(2 * M_PI * 90 * t)); }); const double v = s.k.testKnob(9); if (v > 0.5 && last <= 0.5) { ++hits; at.push_back((double)s.n / 44100); } last = v; }
        bool ok = hits == 8; for (size_t i = 0; i < at.size(); ++i) ok &= near(at[i], 0.5 * (double)i, 0.012); std::printf("      %d hits in 4 s\n", hits); check(ok, "8 drum hits make 8 slopes, each within 12 ms"); }
    { Rig r; r.choose("Listen To", "All"); r.choose("A To", "11 kHz"); r.set("A Amt", 100); r.set("A Rise", 1); int n = 0; double last = 0; while (r.n < 88200) { r.run(0.0014, r.sine(55, 0.8)); const double v = r.k.testKnob(9); if (v > 0.3 && last <= 0.3) ++n; last = v; } std::printf("      %d hit(s)\n", n); check(n == 1, "a held bass note is one hit, not many"); }
    for (int bs : {32, 128, 512})
    {   // an eighth-note ripple: a value takes 1 step per band
        Rig r; r.block = bs; r.set("Ripple", 100); r.set("Ripple Glide", 1); r.choose("Shift Input", "Noise"); std::vector<std::vector<float>> snaps;
        for (int i = 0; i < 24; ++i) { while (r.ppq < 0.5 * i + 0.25) r.run(1e-4, zero); std::vector<float> v; for (int b = 0; b < kBands; ++b) v.push_back((float)r.k.testKnob(b)); snaps.push_back(v); }
        bool ok = true; for (int i = 12; i < 24; ++i) for (int b = 1; b < kBands; ++b) ok &= near(snaps[i][b], snaps[i - 1][b - 1], 0.02);
        ok &= !near(snaps[20][0], snaps[21][0], 1e-4) || !near(snaps[21][0], snaps[22][0], 1e-4); check(ok, "ripple climbs one band per tempo step, blocks of " + std::to_string(bs)); }
    for (int p = 0; p < 8; ++p)
    {
        Rig r(p); auto n = noise(0.3f, 5); Sig drums = [&](long long i) { const double t = std::fmod((double)i / 44100, 0.25), u = std::fmod((double)i / 44100, 0.5); return (float)(0.5 * std::sin(2 * M_PI * 60 * u) * std::exp(-u * 9)) + n(i) * (float)std::exp(-t * 25) + 0.08f * (float)(std::fmod((double)i * 110 / 44100, 1.0) - 0.5); };
        r.run(8, drums); const double a = Rig::rms(r.l), pk = std::max(Rig::peak(r.l), Rig::peak(r.r)); double in = 0; for (int i = 0; i < 88200; ++i) { const double x = drums(i); in += x * x; } in = std::sqrt(in / 88200);
        double jump = 0; for (size_t i = 1; i < r.l.size(); ++i) jump = std::max(jump, (double)std::fabs(r.l[i] - r.l[i - 1]));
        r.run(4, zero); r.run(1, zero); std::printf("      program %d: level %+.1f dB against the input, peak %.2f, 5 s after the music %.1e\n", p, 20 * std::log10(a / in), pk, Rig::peak(r.l));
        check(pk <= 1.42 && a > 0.01, "program " + std::to_string(p) + " plays"); }
    {   // clicks: a steady sine through fast steps
        Rig r; r.choose("29 Hz In", "Off"); r.choose("777 Hz In", "Stepped"); r.set("777 Hz Amt", 100); r.set("777 Hz", -60); r.choose("Tempo Rate", "1/32"); r.run(4, r.sine(200, 0.3)); double j = 0; for (size_t i = 2; i < r.l.size(); ++i) j = std::max(j, (double)std::fabs(r.l[i] - 2 * r.l[i - 1] + r.l[i - 2])); std::printf("      roughest bend %.4f (the sine alone %.4f)\n", j, 0.3 * std::pow(2 * M_PI * 200 / 44100, 2)); check(j < 0.008, "stepping a band does not click"); }
    {   Rig a; a.set("411 Hz", 40); a.choose("B To", "Mix"); std::vector<uint8_t> st; check(a.k.numParams() > 0, std::to_string(a.k.numParams()) + " parameters"); }
    { Rig r(2); auto t0 = std::chrono::steady_clock::now(); r.run(sweeps ? 20 : 2, [](long long i) { return (float)((i * 7919) % 1000) * 0.0005f; }); const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); std::printf("      CPU: %.2f %% of one core here\n", s / (sweeps ? 20 : 2) * 100); }
    std::printf(gFail ? "%d FAILED\n" : "all passed\n", gFail); return gFail ? 1 : 0;
}
