// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026-2027 deltaphoenix78
// Plays the MPC's part when presets are loaded and saved: which name does it see, and is it told about every knob?
//   c++ -std=c++17 -O2 -Iframework plugins/ModResEQ/tests/presets_test.cpp -lpthread -o /tmp/pt && /tmp/pt
#define MODRESEQ_TEST
#include "../src/ModResEQ.cpp"
#include <cstdio>
#include <sys/stat.h>

static std::mutex gLock; static std::vector<int> gTold; static int gRedraws = 0, gFail = 0;
static VstIntPtr host(AEffect* e, VstInt32 op, VstInt32 i, VstIntPtr, void*, float v)
{
    if (op == audioMasterAutomate) { { std::lock_guard<std::mutex> h(gLock); gTold.push_back(i); } e->setParameter(e, i, v > 0.5f ? 0.1f : 0.9f); }      // an echo with a wrong value must not get in
    if (op == audioMasterUpdateDisplay) { std::lock_guard<std::mutex> h(gLock); ++gRedraws; }
    return 0;
}
static void check(bool ok, const std::string& what) { std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str()); if (!ok) ++gFail; }
static void wait(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
typedef std::vector<uint8_t> Bytes;

struct Mpc
{
    AEffect* e = ModResEQ::create(host);
    Mpc() { call(effSetSampleRate, 0, 0, nullptr, 44100); call(effSetBlockSize, 0, 512); call(effMainsChanged, 0, 1); }
    ~Mpc() { call(effClose); }
    VstIntPtr call(int op, int i = 0, VstIntPtr v = 0, void* p = nullptr, float f = 0) { return e->dispatcher(e, op, i, v, p, f); }
    int program() { return (int)call(effGetProgram); }
    std::string name() { char b[64] = ""; call(effGetProgramName, 0, 0, b); return b; }
    std::string nameOf(int i) { char b[64] = ""; call(effGetProgramNameIndexed, i, 0, b); return b; }
    Bytes save() { void* p = nullptr; const VstIntPtr n = call(effGetChunk, 0, 0, &p); return Bytes((uint8_t*)p, (uint8_t*)p + n); }
    void load(Bytes b) { call(effSetChunk, 0, (VstIntPtr)b.size(), b.data()); }
    float get(int i) { return e->getParameter(e, i); }
    void set(int i, float v) { e->setParameter(e, i, v); }
    std::string nameWithin(const std::string& want, int ms) { const auto t = std::chrono::steady_clock::now(); while (name() != want && std::chrono::steady_clock::now() - t < std::chrono::milliseconds(ms)) wait(20); return name(); }
};

// an .xpl as the MPC writes it (docs/presets.md section 4), in either base 64
static void writePreset(const std::string& path, const Bytes& chunk, bool juce, uint32_t uid = MPC_FOURCC('D', 'p', 'M', 'r'))
{
    Bytes b(160, 0); auto be = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = (uint8_t)(v >> (24 - 8 * i)); };
    std::memcpy(&b[0], "CcnK", 4); be(4, (uint32_t)(152 + chunk.size())); std::memcpy(&b[8], "FBCh", 4); be(12, 1); be(16, uid); be(20, 1000); be(24, 9); be(156, (uint32_t)chunk.size());
    b.insert(b.end(), chunk.begin(), chunk.end());
    const char* abc = juce ? ".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+" : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string t; if (juce) t = std::to_string(b.size()) + ".";
    for (size_t bit = 0; bit < b.size() * 8; bit += 6) { int v = 0; for (size_t k = 0; k < 6; ++k) { const size_t q = bit + k; const int x = q / 8 < b.size() ? (b[q / 8] >> (juce ? q % 8 : 7 - q % 8)) & 1 : 0; v |= x << (juce ? k : 5 - k); } t += abc[v]; }
    if (!juce) while (t.size() % 4) t += '=';
    const char* tag = juce ? "state" : "state64"; FILE* f = std::fopen(path.c_str(), "wb"); if (!f) { std::printf("cannot write %s\n", path.c_str()); std::exit(2); }
    std::fprintf(f, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n\n<pluginstate>\n  <preset>not this</preset>\n  <%s>%s</%s>\n</pluginstate>\n", tag, t.c_str(), tag); std::fclose(f);
}

int main()
{
    char tmp[] = "/tmp/modreseqXXXXXX"; const std::string drive = mkdtemp(tmp); setenv("MODRESEQ_TEST_DRIVE", drive.c_str(), 1);
    for (const char* d : {"/Samples", "/MPC Documents", "/MPC Documents/Plugin Presets"}) mkdir((drive + d).c_str(), 0755);
    const std::string user = drive + "/MPC Documents/Plugin Presets/";
    {
        Mpc m; const int count = m.e->numParams; check(m.e->numPrograms == 9 && m.name() == "Flat" && m.nameOf(1) == "Ripple" && m.nameOf(8) == "Own Sound", "eight built-in programs and a place for the player's own");
        m.set(3, 0.9f); m.set(5, 0.2f); m.set(40, 1.0f); const Bytes a = m.save(); wait(300); writePreset(user + "Low Growl.xpl", a, true); writePreset(user + "Stranger.xpl", a, true, 12345);
        check(m.nameWithin("Low Growl", 4000) == "Low Growl" && m.program() == 8, "a preset just saved shows its name");
        { std::lock_guard<std::mutex> h(gLock); gTold.clear(); gRedraws = 0; }
        m.call(effSetProgram, 0, 2); check(m.name() == "Talking" && m.program() == 2, "a built-in program shows its name"); std::vector<float> before; for (int i = 0; i < count; ++i) before.push_back(m.get(i));
        wait(1500); { std::lock_guard<std::mutex> h(gLock); std::set<int> all(gTold.begin(), gTold.end()); std::printf("      told about %d of %d, %d redraw(s)\n", (int)all.size(), count, gRedraws); check((int)all.size() == count && gRedraws == 1, "after a program the MPC hears of every knob, then redraws once"); }
        bool same = true; for (int i = 0; i < count - 11; ++i) same &= m.get(i) == before[(size_t)i]; check(same, "what the MPC sends straight back changes nothing");
        { std::lock_guard<std::mutex> h(gLock); gTold.clear(); } m.load(a); check(m.nameWithin("Low Growl", 1000) == "Low Growl" && m.program() == 8 && m.get(3) == 0.9f, "the preset loaded again shows its name");
        wait(1500); { std::lock_guard<std::mutex> h(gLock); std::set<int> all(gTold.begin(), gTold.end()); check((int)all.size() == count, "after a preset the MPC hears of every knob"); }
        m.set(3, 0.5f); m.call(effSetProgram, 0, 8); check(m.get(3) == 0.5f, "its own program selected again keeps what was changed"); m.call(effSetProgram, 0, 1); m.call(effSetProgram, 0, 8); check(m.get(3) == 0.9f && m.name() == "Low Growl", "back from Ripple, the player's own sound returns");
        m.set(3, 0.7f); const Bytes b = m.save(); m.load(b); wait(800); check(m.name() == "Own Sound", "settings that are in no file: Own Sound");
        m.call(effSetProgram, 0, 7); const Bytes howl = m.save(); m.call(effSetProgram, 0, 0); m.load(howl); check(m.program() == 7 && m.name() == "Howl", "a project saved with a built-in program shows that program");
        writePreset(user + "A name that is much longer than it may be.xpl", b, false); m.load(b); m.nameWithin("A name that is much long", 1500); check(m.name() == "A name that is much long", "ordinary base 64, and a long name is cut");
        m.load(a); m.call(effSetProgram, 0, 1); wait(600); check(m.name() == "Ripple", "a program chosen during the search stays");
    }
    { Mpc m; m.set(3, 0.9f); m.set(5, 0.2f); m.set(40, 1.0f); const Bytes a = m.save(); m.load(a); check(m.nameWithin("Low Growl", 1000) == "Low Growl", "a second copy, started later, finds the name too"); m.load(a); }   // and is removed while it searches
    std::printf(gFail ? "%d FAILED\n" : "all passed\n", gFail); return gFail ? 1 : 0;
}
