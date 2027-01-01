// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026-2027 deltaphoenix78
// preset_files.h - which preset file on the MPC's drives holds the settings the plugin has right now?
//
// The MPC hands a plugin the settings of a preset, but never its name; the name is only the name of the .xpl file.
// So after a load or a save the plugin looks for the .xpl whose settings are its own. Runs on a thread of its own:
// the first search walks the drives, later ones only look at folders that are known to hold presets.
//
// An .xpl is XML; <state64> (ordinary base 64) or <state> (JUCE's: "size.data", low bits first) holds a VST bank:
// 160 bytes of header with the plugin's id at 16, then what the framework saved: "MPCP", version, count and per
// setting its id, its value and its normalised value (little-endian).
#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#if !defined(_WIN32)
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace modreseq {

typedef std::map<std::string, float> Values;      // setting id -> value

inline std::vector<uint8_t> decode64(const std::string& text, bool juce)
{
    static const char* const plain = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static const char* const own   = ".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";
    size_t from = 0, size = text.size();
    if (juce)
    {
        from = text.find('.');
        if (from == std::string::npos) return {};
        size = (size_t)std::strtoul(text.c_str(), nullptr, 10); ++from;
    }
    std::vector<uint8_t> out;
    uint32_t bits = 0; int have = 0;
    for (size_t i = from; i < text.size() && out.size() < size; ++i)
    {
        const char* at = text[i] ? std::strchr(juce ? own : plain, text[i]) : nullptr;
        if (!at) continue;                        // line ends, padding
        const uint32_t v = (uint32_t)(at - (juce ? own : plain));
        if (juce) { bits |= v << have; have += 6; if (have >= 8) { out.push_back((uint8_t)bits); bits >>= 8; have -= 8; } }
        else      { bits = (bits << 6 | v) & 0xffffff; have += 6; if (have >= 8) { have -= 8; out.push_back((uint8_t)(bits >> have)); } }
    }
    return out;
}

// The settings in an .xpl, or nothing if it belongs to another plugin.
inline Values readPreset(const std::string& path, uint32_t uid)
{
    std::ifstream in(path, std::ios::binary);
    const std::string xml((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<uint8_t> b;
    for (const char* tag : {"state64>", "state>"})
    {
        const size_t a = xml.find(std::string("<") + tag), z = xml.find(std::string("</") + tag);
        if (a == std::string::npos || z == std::string::npos || z < a) continue;
        const size_t start = a + 1 + std::strlen(tag);
        b = decode64(xml.substr(start, z - start), tag[5] == '>');
        break;
    }
    Values out;
    if (b.size() < 172 || std::memcmp(&b[0], "CcnK", 4) || std::memcmp(&b[8], "FBCh", 4) || std::memcmp(&b[160], "MPCP", 4)) return out;
    if (((uint32_t)b[16] << 24 | (uint32_t)b[17] << 16 | (uint32_t)b[18] << 8 | b[19]) != uid) return out;
    size_t at = 164;
    auto word = [&] { const uint32_t v = b[at] | (uint32_t)b[at + 1] << 8 | (uint32_t)b[at + 2] << 16 | (uint32_t)b[at + 3] << 24; at += 4; return v; };
    if (word() != 2) return out;
    for (uint32_t n = word(); n > 0; --n)
    {
        if (at >= b.size() || at + 1 + b[at] + 8 > b.size()) return Values();
        const size_t length = b[at++];
        const std::string id(b.begin() + (std::ptrdiff_t)at, b.begin() + (std::ptrdiff_t)(at + length)); at += length;
        const uint32_t bits = word(); word();
        std::memcpy(&out[id], &bits, 4);
    }
    return out;
}

class PresetFiles
{
public:
    typedef std::function<bool(const Values&)> Same;
    PresetFiles(uint32_t uid, const std::atomic<bool>& quit, const std::string& factory) : uid_(uid), quit_(quit), factory_(factory) { homes_.insert(factory); }

    // The name of the newest preset of this plugin with the same settings, or "". Looks in the known folders and, with
    // `everywhere`, on all drives after that, which may take seconds.
    std::string find(const Same& same, bool everywhere)
    {
#if defined(_WIN32)
        (void)same; (void)everywhere; return "";
#else
        std::string name = lookIn(std::vector<std::string>(homes_.begin(), homes_.end()), 4, same);
        return name.empty() && everywhere && !quit_.load() ? lookIn(drives(), 7, same) : name;
#endif
    }
    // Is a folder known in which the player's own presets may be (not one that comes with a plugin)?
    bool knowsFolders() const { return std::any_of(homes_.begin(), homes_.end(), [this](const std::string& h) { return h != factory_ && h.find("/VST2 Plugins/") == std::string::npos; }); }

private:
#if !defined(_WIN32)
    struct File { long long time = 0, size = 0; Values values; };

    // "014-Modulated Reverbs-Slow Tide" is number, folder and name; a player's own file is only a name.
    static std::string title(const std::string& stem)
    {
        const size_t digits = stem.find_first_not_of("0123456789");
        return digits == 0 || digits == std::string::npos || stem[digits] != '-' ? stem : stem.substr(stem.rfind('-') + 1);
    }
    static std::string lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }

    static std::vector<std::string> drives()
    {
        std::vector<std::string> out;
        if (const char* test = std::getenv("MODRESEQ_TEST_DRIVE")) return {test};
        static const char* const real[] = {"ext2", "ext3", "ext4", "vfat", "exfat", "ntfs", "ntfs3", "fuseblk", "hfsplus", "btrfs", "f2fs", "xfs", "fuse"};
        std::ifstream mounts("/proc/mounts");
        for (std::string line; std::getline(mounts, line); )
        {
            std::istringstream words(line); std::string device, raw, type, dir;
            words >> device >> raw >> type;
            if (std::none_of(std::begin(real), std::end(real), [&](const char* t) { return type == t; })) continue;
            for (size_t i = 0; i < raw.size(); ++i)      // a space is written as \040
                if (raw[i] == '\\' && i + 3 < raw.size()) { dir += (char)std::strtol(raw.substr(i + 1, 3).c_str(), nullptr, 8); i += 3; } else dir += raw[i];
            if (dir != "/" && std::find(out.begin(), out.end(), dir) == out.end()) out.push_back(dir);
        }
        return out;
    }

    std::string lookIn(const std::vector<std::string>& roots, int depth, const Same& same)
    {
        std::deque<std::pair<std::string, int>> todo;
        for (const std::string& r : roots) todo.push_back({r, depth});
        std::set<std::pair<unsigned long long, unsigned long long>> seen;
        std::string best; long long bestTime = -1;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!todo.empty() && !quit_.load() && std::chrono::steady_clock::now() < end)
        {
            const std::string dir = todo.front().first; const int deeper = todo.front().second; todo.pop_front();
            struct stat st;
            if (stat(dir.c_str(), &st) != 0 || !seen.insert({(unsigned long long)st.st_dev, (unsigned long long)st.st_ino}).second) continue;
            if (lower(dir.substr(dir.rfind('/') + 1)).find("preset") != std::string::npos) homes_.insert(dir);
            DIR* d = opendir(dir.c_str());
            if (!d) continue;
            while (dirent* e = readdir(d))
            {
                const std::string n = e->d_name, path = dir + "/" + n, small = lower(n);
                if (n[0] == '.' || quit_.load()) continue;
                const bool xpl = small.size() > 4 && small.compare(small.size() - 4, 4, ".xpl") == 0;
                if (!xpl && e->d_type != DT_DIR && e->d_type != DT_UNKNOWN) continue;
                if (lstat(path.c_str(), &st) != 0) continue;
                if (S_ISDIR(st.st_mode))
                {
                    if (deeper <= 0) continue;
                    // Folders that sound like presets first, so a big sample drive does not hold up the answer.
                    if (small.find("preset") != std::string::npos || small.find("modreseq") != std::string::npos || small.find("deltaphoenix78") != std::string::npos) todo.push_front({path, deeper - 1});
                    else todo.push_back({path, deeper - 1});
                }
                else if (xpl && S_ISREG(st.st_mode) && st.st_size < (1 << 20))
                {
                    File& f = files_[path];
                    if (f.time != (long long)st.st_mtime || f.size != (long long)st.st_size) { f.time = st.st_mtime; f.size = st.st_size; f.values = readPreset(path, uid_); }
                    if (f.values.empty()) continue;
                    homes_.insert(dir);
                    if (f.time > bestTime && same(f.values)) { best = title(n.substr(0, n.size() - 4)); bestTime = f.time; }
                }
            }
            closedir(d);
        }
        return best;
    }

    std::map<std::string, File> files_;           // what was read, so each file is read once
#endif
    std::set<std::string> homes_;                 // folders named after presets, or with presets of this plugin
    const uint32_t uid_;
    const std::atomic<bool>& quit_;
    const std::string factory_;
};

} // namespace modreseq
