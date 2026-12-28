// Custom OST player: decodes the user's MP3/WAV/HCA playlist with dr_mp3 / a small WAV reader / clHCA and mixes it
// into the final 48 kHz stereo mix while the game's music decoder (hwopus) is silenced. Original game files are
// never modified: disabling NX_OST_ENABLED restores the game BGM unchanged. HCA loop chunks are preserved: the
// intro plays once and the [loopStartSample, loopEndSample) region repeats seamlessly.
#define DR_MP3_IMPLEMENTATION
#include "../../third_party/dr_libs/dr_mp3.h"

extern "C" {
#include "../../third_party/clhca/clhca.h"
}

#include "custom_ost.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../../android/importer/nxcrypto.h"
#include <nx/runtime.h>

#include "platform.h"

namespace nx::ost {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

uint64_t now_ns() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

bool truthy(const char* e) {
    return e && (e[0] == '1' || std::strcmp(e, "true") == 0 || std::strcmp(e, "on") == 0 ||
                 std::strcmp(e, "yes") == 0);
}

bool read_file(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = nx::plat::fopen_utf8(path, "rb");
    if (!f) return false;
    bool ok = nx::plat::fseek64(f, 0, SEEK_END) == 0;
    const int64_t sz = ok ? nx::plat::ftell64(f) : 0;
    ok = ok && sz > 0 && sz <= 64 * 1024 * 1024 && nx::plat::fseek64(f, 0, SEEK_SET) == 0;
    if (ok) {
        out.resize(size_t(sz));
        ok = std::fread(out.data(), 1, out.size(), f) == out.size();
    }
    std::fclose(f);
    return ok;
}

bool has_ext(const std::string& path, const char* ext) {
    if (path.size() < std::strlen(ext)) return false;
    std::string tail = path.substr(path.size() - std::strlen(ext));
    for (char& c : tail) c = char(std::tolower(static_cast<unsigned char>(c)));
    return tail == ext;
}

uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint16_t rd16(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(p[1]) << 8; }

std::string path_utf8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

// Selectable BGM slots re-assigned to custom tracks while NX_OST_ENABLED is on: the generated localization mod
// changes their names in both the Main Menu BGM setting (MOSL_MainMenuBGMV%d) and the battle BGM selector
// (CHSL_BGM_<id>), and the runtime plays the custom file instead of the original when the game opens that .pac.
// Original BGM files are untouched; disabling the custom OST restores the original titles and music.
struct BgmSlot {
    const char* pac;
    const char* battle_key;
    const char* menu_key;
};
constexpr BgmSlot kSlots[] = {
    {"263_ga_boss.pac", "CHSL_BGM_263_GA_BOSS", "MOSL_MainMenuBGMV136"},
    {"271_ga_status_1.pac", "CHSL_BGM_271_GA_STATUS_1", "MOSL_MainMenuBGMV137"},
    {"272_ga_status_2.pac", "CHSL_BGM_272_GA_STATUS_2", "MOSL_MainMenuBGMV138"},
    {"262_ga_little_boss.pac", "CHSL_BGM_262_GA_LITTLE_BOSS", "MOSL_MainMenuBGMV135"},
    {"269_margaret.pac", "CHSL_BGM_269_MARGARET", "MOSL_MainMenuBGMV45"},
    {"270_lastboss.pac", "CHSL_BGM_270_LASTBOSS", "MOSL_MainMenuBGMV46"},
    {"268_marie.pac", "CHSL_BGM_268_MARIE", "MOSL_MainMenuBGMV44"},
    {"267_adachi.pac", "CHSL_BGM_267_ADACHI", "MOSL_MainMenuBGMV43"},
    {"266_rise.pac", "CHSL_BGM_266_RISE", "MOSL_MainMenuBGMV42"},
};
constexpr size_t kSlotCount = sizeof(kSlots) / sizeof(kSlots[0]);

std::string lower_ascii(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

int slot_for_pac(const std::string& basename) {
    const std::string lower = lower_ascii(basename);
    for (size_t i = 0; i < kSlotCount; i++)
        if (lower == kSlots[i].pac) return int(i);
    return -1;
}

std::string track_display_name(const std::string& path) {
    std::string s = path_utf8(fs::u8path(path).filename());
    const size_t dot = s.rfind('.');
    if (dot != std::string::npos && dot > 0) s.resize(dot);
    for (char& c : s)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    if (s.empty()) s = "OST";
    return s;
}

std::string utf8_to_utf16le(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = '?';
        size_t n = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xe0) == 0xc0 && i + 1 < s.size()) {
            cp = uint32_t(c & 0x1f) << 6 | (static_cast<unsigned char>(s[i + 1]) & 0x3f);
            n = 2;
        } else if ((c & 0xf0) == 0xe0 && i + 2 < s.size()) {
            cp = uint32_t(c & 0x0f) << 12 | (uint32_t(static_cast<unsigned char>(s[i + 1]) & 0x3f) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3f);
            n = 3;
        } else if ((c & 0xf8) == 0xf0 && i + 3 < s.size()) {
            cp = uint32_t(c & 0x07) << 18 | (uint32_t(static_cast<unsigned char>(s[i + 1]) & 0x3f) << 12) |
                 (uint32_t(static_cast<unsigned char>(s[i + 2]) & 0x3f) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3f);
            n = 4;
        }
        i += n;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            const uint16_t hi = uint16_t(0xd800 | (cp >> 10)), lo = uint16_t(0xdc00 | (cp & 0x3ff));
            out.push_back(char(hi & 0xff));
            out.push_back(char(hi >> 8));
            out.push_back(char(lo & 0xff));
            out.push_back(char(lo >> 8));
        } else {
            const uint16_t u = uint16_t(cp);
            out.push_back(char(u & 0xff));
            out.push_back(char(u >> 8));
        }
    }
    return out;
}

bool is_idlist_key(const std::string& s) {
    if (s.empty()) return false;
    for (unsigned char c : s)
        if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    return true;
}

// The *.idlist files are UTF-16LE text with alternating key and value lines. Replace the values of the mapped
// keys, preserving everything else (BOM, CRLF and the other languages).
std::string patch_idlist_utf16(const std::string& raw,
                               const std::vector<std::pair<std::string, std::string>>& replacements) {
    if (raw.size() < 2 || raw.size() % 2) return raw;
    std::vector<uint16_t> u(raw.size() / 2);
    std::memcpy(u.data(), raw.data(), u.size() * 2);
    auto line_ascii = [&](size_t a, size_t b) {
        std::string s;
        for (size_t i = a; i < b; i++) {
            if (u[i] >= 0x80) return std::string();
            s.push_back(char(u[i]));
        }
        return s;
    };
    std::string out;
    out.reserve(raw.size() + 256);
    bool expecting_value = false;
    std::string current_key;
    size_t pos = 0;
    while (pos < u.size()) {
        size_t nl = pos;
        while (nl < u.size() && u[nl] != u'\n') nl++;
        const size_t end = nl < u.size() ? nl + 1 : u.size();
        const size_t content_end = (nl > pos && u[nl - 1] == u'\r') ? nl - 1 : nl;
        const std::string text = line_ascii(pos, content_end);
        if (expecting_value) {
            bool replaced = false;
            for (const auto& [key, val] : replacements) {
                if (key == current_key) {
                    out += utf8_to_utf16le(val);
                    replaced = true;
                    break;
                }
            }
            if (!replaced)
                out.append(reinterpret_cast<const char*>(u.data() + pos), (content_end - pos) * 2);
            expecting_value = false;
        } else {
            out.append(reinterpret_cast<const char*>(u.data() + pos), (content_end - pos) * 2);
            if (is_idlist_key(text)) {
                current_key = text;
                expecting_value = true;
            }
        }
        // Keep the original line ending exactly.
        out.append(reinterpret_cast<const char*>(u.data() + content_end), (end - content_end) * 2);
        pos = end;
    }
    return out;
}

std::vector<std::string> list_tracks_in(const std::string& folder_utf8) {
    std::vector<std::string> tracks;
    const fs::path folder = fs::u8path(folder_utf8);
    std::error_code ec;
    const fs::path list = folder / "playlist.txt";
    if (fs::is_regular_file(list, ec)) {
        std::vector<uint8_t> raw;
        if (read_file(list.string(), raw)) {
            std::string text(raw.begin(), raw.end());
            size_t pos = 0;
            while (pos <= text.size()) {
                size_t end = text.find('\n', pos);
                if (end == std::string::npos) end = text.size();
                std::string line = text.substr(pos, end - pos);
                pos = end + 1;
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
                size_t a = 0;
                while (a < line.size() && (line[a] == ' ' || line[a] == '\t')) a++;
                line = line.substr(a);
                if (line.empty() || line[0] == '#') continue;
                fs::path fp = folder / fs::u8path(line);
                if (!fs::is_regular_file(fp, ec)) fp = fs::u8path(line);
                if (fs::is_regular_file(fp, ec)) tracks.push_back(path_utf8(fp));
                else ::nx::log("ost: playlist entry not found: %s", line.c_str());
            }
        }
    }
    if (tracks.empty() && fs::is_directory(folder, ec)) {
        std::vector<std::string> found;
        for (const auto& e : fs::directory_iterator(folder, ec)) {
            if (!e.is_regular_file()) continue;
            const std::string name = path_utf8(e.path().filename());
            if (has_ext(name, ".mp3") || has_ext(name, ".wav") || has_ext(name, ".hca"))
                found.push_back(path_utf8(e.path()));
        }
        std::sort(found.begin(), found.end());
        tracks = std::move(found);
    }
    return tracks;
}

// Source PCM (any common rate, 1+ channels) resampled with a 4-point cubic to 48 kHz stereo s16.
void resample_to_48k_stereo(const std::vector<int16_t>& src, int channels, int rate, std::vector<int16_t>& dst) {
    dst.clear();
    if (src.empty() || channels <= 0 || rate <= 0) return;
    if (rate == 48000 && channels == 2) {
        dst = src;
        return;
    }
    const size_t frames = src.size() / size_t(channels);
    if (!frames) return;
    const double step = double(rate) / 48000.0;
    const size_t out_frames = size_t(double(frames) / step) + 1;
    dst.reserve(out_frames * 2);
    auto at = [&](int64_t f, int c) -> float {
        if (f < 0) f = 0;
        if (f >= int64_t(frames)) f = int64_t(frames) - 1;
        int cc = c < channels ? c : 0;
        if (channels == 1) cc = 0;
        return float(src[size_t(f) * size_t(channels) + size_t(cc)]);
    };
    for (size_t i = 0; i < out_frames; i++) {
        const double sp = double(i) * step;
        const int64_t i0 = int64_t(std::floor(sp));
        const float t = float(sp - double(i0));
        for (int c = 0; c < 2; c++) {
            const float y0 = at(i0 - 1, c), y1 = at(i0, c), y2 = at(i0 + 1, c), y3 = at(i0 + 2, c);
            const float a0 = -0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3;
            const float a1 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
            const float a2 = -0.5f * y0 + 0.5f * y2;
            const float a3 = y1;
            float v = ((a0 * t + a1) * t + a2) * t + a3;
            v = std::clamp(v, -32768.0f, 32767.0f);
            dst.push_back(int16_t(std::lround(v)));
        }
    }
}

bool decode_mp3(const std::vector<uint8_t>& bytes, std::vector<int16_t>& pcm, int& out_rate, int& out_channels) {
    drmp3 mp3{};
    if (!drmp3_init_memory(&mp3, bytes.data(), bytes.size(), nullptr)) return false;
    const int ch = std::clamp(int(mp3.channels), 1, 2);
    const int rate = int(mp3.sampleRate);
    std::vector<int16_t> raw;
    std::vector<int16_t> chunk(size_t(4096) * size_t(mp3.channels));
    for (;;) {
        const drmp3_uint64 n = drmp3_read_pcm_frames_s16(&mp3, 4096, chunk.data());
        if (!n) break;
        raw.insert(raw.end(), chunk.begin(), chunk.begin() + size_t(n) * size_t(mp3.channels));
    }
    drmp3_uninit(&mp3);
    if (raw.empty() || rate <= 0) return false;
    out_rate = rate;
    out_channels = ch;
    resample_to_48k_stereo(raw, int(mp3.channels), rate, pcm);
    return !pcm.empty();
}

bool decode_wav(const std::vector<uint8_t>& bytes, std::vector<int16_t>& pcm) {
    if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
        return false;
    int channels = 0, rate = 0, bits = 0, format = 0;
    const uint8_t* data = nullptr;
    size_t data_size = 0;
    size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        const uint8_t* id = bytes.data() + pos;
        const uint32_t sz = rd32(bytes.data() + pos + 4);
        pos += 8;
        if (pos + sz > bytes.size()) break;
        if (std::memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
            format = rd16(bytes.data() + pos);
            channels = rd16(bytes.data() + pos + 2);
            rate = int(rd32(bytes.data() + pos + 4));
            bits = rd16(bytes.data() + pos + 14);
        } else if (std::memcmp(id, "data", 4) == 0) {
            data = bytes.data() + pos;
            data_size = sz;
        }
        pos += sz + (sz & 1);
    }
    if (!data || channels <= 0 || channels > 8 || rate <= 0 || bits != 16 || (format != 1 && format != 0xfffe))
        return false;
    const size_t frames = data_size / (size_t(channels) * 2);
    std::vector<int16_t> src(frames * size_t(channels));
    std::memcpy(src.data(), data, src.size() * 2);
    std::vector<int16_t> tmp;
    resample_to_48k_stereo(src, channels, rate, tmp);
    pcm.swap(tmp);
    return !pcm.empty();
}

bool is_hca_magic(const std::vector<uint8_t>& b) {
    return b.size() >= 8 && (b[0] & 0x7f) == 'H' && (b[1] & 0x7f) == 'C' && (b[2] & 0x7f) == 'A' &&
           (b[3] & 0x7f) == 0;
}

uint64_t parse_hca_key(const std::string& text) {
    size_t a = 0, b = text.size();
    while (a < b && (text[a] == ' ' || text[a] == '\t' || text[a] == '\r' || text[a] == '\n')) a++;
    while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\t' || text[b - 1] == '\r' || text[b - 1] == '\n')) b--;
    if (a >= b) return 0;
    std::string s = text.substr(a, b - a);
    if (s[0] == '#') return 0;
    int base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s = s.substr(2);
    } else if (s.find_first_of("abcdefABCDEF") != std::string::npos) {
        base = 16;
    }
    char* end = nullptr;
    const unsigned long long v = std::strtoull(s.c_str(), &end, base);
    return end && end != s.c_str() ? uint64_t(v) : 0;
}

const std::vector<uint64_t>& hca_key_candidates() {
    static const std::vector<uint64_t> keys = [] {
        std::vector<uint64_t> out;
        auto add = [&](uint64_t k) {
            if (k && std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
        };
        if (const char* env = std::getenv("NX_OST_HCA_KEY")) add(parse_hca_key(env));
        std::vector<uint8_t> raw;
        if (read_file(nx::plat::data_root() + "/custom_ost/hca_key.txt", raw)) {
            std::string text(raw.begin(), raw.end());
            size_t pos = 0;
            while (pos <= text.size()) {
                size_t end = text.find('\n', pos);
                if (end == std::string::npos) end = text.size();
                add(parse_hca_key(text.substr(pos, end - pos)));
                pos = end + 1;
            }
        }
        // Persona 3 Reload (PC) HCA key, used by P3R mods such as the FES music update, and the common CRI default.
        add(0x0000000000B5DE48ull);
        add(0xCC55463930DBE1ABull);
        return out;
    }();
    return keys;
}

bool hca_decodes_with_key(clHCA* h, const std::vector<uint8_t>& bytes, const clHCA_stInfo& info, uint64_t key) {
    clHCA_SetKey(h, key);
    clHCA_DecodeReset(h);
    std::vector<uint8_t> blk(info.blockSize);
    const uint32_t limit = std::min<uint32_t>(info.blockCount, 64);
    for (uint32_t b = 0; b < limit; b++) {
        const size_t off = size_t(info.headerSize) + size_t(b) * info.blockSize;
        if (off + info.blockSize > bytes.size()) break;
        std::memcpy(blk.data(), bytes.data() + off, info.blockSize);
        const int score = clHCA_TestBlock(h, blk.data(), info.blockSize);
        if (score > 0) return true;
        if (score < 0) return false;
    }
    return false;
}

// CRI HCA (P3R/P5R/etc. mods, often encrypted and with a loop chunk). The loop chunk's start/end sample
// coordinates are kept so the track loops exactly where the encoder intended, without converting the file.
bool decode_hca(const std::vector<uint8_t>& bytes, std::vector<int16_t>& pcm, size_t& loop_start, size_t& loop_end) {
    loop_start = loop_end = 0;
    if (!is_hca_magic(bytes)) return false;
    const int header_size = clHCA_isOurFile(bytes.data(), unsigned(bytes.size()));
    if (header_size < 8 || size_t(header_size) > bytes.size()) return false;
    clHCA* h = static_cast<clHCA*>(std::calloc(1, size_t(clHCA_sizeof())));
    if (!h) return false;
    struct HcaGuard {
        clHCA* h;
        ~HcaGuard() {
            clHCA_done(h);
            std::free(h);
        }
    } guard{h};
    clHCA_clear(h);
    if (clHCA_DecodeHeader(h, bytes.data(), unsigned(header_size)) < 0) return false;
    clHCA_stInfo info{};
    if (clHCA_getInfo(h, &info) < 0) return false;
    if (info.channelCount < 1 || info.channelCount > 8 || info.blockSize < 8 || info.blockSize > 4096 ||
        info.blockCount == 0 || info.samplingRate < 8000 || info.samplingRate > 192000)
        return false;
    const uint64_t need = uint64_t(info.headerSize) + uint64_t(info.blockCount) * info.blockSize;
    if (need > bytes.size()) return false;
    if (info.encryptionEnabled) {
        uint64_t key = 0;
        bool found = false;
        for (uint64_t cand : hca_key_candidates()) {
            if (!hca_decodes_with_key(h, bytes, info, cand)) continue;
            key = cand;
            found = true;
            break;
        }
        if (!found) {
            ::nx::log("ost: HCA decryption key not found (set NX_OST_HCA_KEY or custom_ost/hca_key.txt)");
            return false;
        }
        clHCA_SetKey(h, key);
    }
    clHCA_DecodeReset(h);
    const uint64_t total_raw = uint64_t(info.blockCount) * 1024;
    const uint64_t trim_start = std::min<uint64_t>(info.encoderDelay, total_raw);
    const uint64_t trim_end = std::min<uint64_t>(trim_start + info.sampleCount, total_raw);
    const size_t frames_wanted = size_t(trim_end - trim_start);
    if (!frames_wanted) return false;
    const bool direct = info.samplingRate == 48000 && info.channelCount == 2;
    std::vector<int16_t> raw;
    if (direct) {
        pcm.clear();
        pcm.reserve(frames_wanted * 2);
    } else {
        raw.reserve(frames_wanted * info.channelCount);
    }
    std::vector<int16_t> block(size_t(info.channelCount) * 1024);
    std::vector<uint8_t> src(info.blockSize);
    for (uint32_t b = 0; b < info.blockCount; b++) {
        std::memcpy(src.data(), bytes.data() + size_t(info.headerSize) + size_t(b) * info.blockSize, info.blockSize);
        if (clHCA_DecodeBlock(h, src.data(), info.blockSize) < 0) return false;
        clHCA_ReadSamples16(h, block.data());
        const uint64_t b0 = uint64_t(b) * 1024;
        const uint64_t lo = std::max(b0, trim_start);
        const uint64_t hi = std::min(b0 + 1024, trim_end);
        if (lo >= hi) continue;
        const size_t off = size_t(lo - b0) * info.channelCount;
        const size_t count = size_t(hi - lo) * info.channelCount;
        if (direct) {
            const size_t at = pcm.size();
            pcm.resize(at + count);
            std::memcpy(pcm.data() + at, block.data() + off, count * sizeof(int16_t));
        } else {
            raw.insert(raw.end(), block.begin() + off, block.begin() + off + count);
        }
    }
    if (!direct) resample_to_48k_stereo(raw, int(info.channelCount), int(info.samplingRate), pcm);
    if (pcm.empty()) return false;
    if (info.loopEnabled) {
        const size_t out_frames = pcm.size() / 2;
        const double ratio = 48000.0 / double(info.samplingRate);
        const size_t ls = size_t(std::llround(double(info.loopStartSample) * ratio));
        const size_t le = size_t(std::llround(double(info.loopEndSample) * ratio));
        if (le > ls && le <= out_frames) {
            loop_start = ls;
            loop_end = le;
        }
    }
    return true;
}

struct Track {
    std::string name;
    std::string path;
    std::vector<int16_t> pcm;  // 48 kHz stereo
    std::shared_ptr<const std::vector<uint8_t>> bytes;
    uint8_t sha256[32]{};
    bool peer = false;
    uint64_t generation = 0;
    size_t loop_start = 0;
    size_t loop_end = 0;  // exclusive end of the looped/playable region (0 = whole track)
    size_t frames() const { return pcm.size() / 2; }
    size_t play_end() const { return loop_end && loop_end <= frames() ? loop_end : frames(); }
};

std::shared_ptr<Track> decode_track(const std::string& name, const std::string& path,
                                    std::shared_ptr<const std::vector<uint8_t>> bytes, bool peer, uint64_t gen) {
    auto t = std::make_shared<Track>();
    t->name = name;
    t->path = path;
    t->peer = peer;
    t->generation = gen;
    if (!bytes) {
        auto b = std::make_shared<std::vector<uint8_t>>();
        if (!read_file(path, *b)) {
            ::nx::log("ost: cannot read %s", path.c_str());
            return nullptr;
        }
        bytes = b;
    }
    if (!bytes) return nullptr;
    t->bytes = bytes;
    t->sha256[0] = 0;
    nxi::sha256(bytes->data(), bytes->size(), t->sha256);
    const bool wav = bytes->size() >= 12 && std::memcmp(bytes->data(), "RIFF", 4) == 0 &&
                     std::memcmp(bytes->data() + 8, "WAVE", 4) == 0;
    if (wav) {
        if (decode_wav(*bytes, t->pcm)) return t;
        ::nx::log("ost: cannot decode WAV %s", name.c_str());
        return nullptr;
    }
    if (is_hca_magic(*bytes)) {
        if (!decode_hca(*bytes, t->pcm, t->loop_start, t->loop_end)) {
            ::nx::log("ost: cannot decode HCA %s", name.c_str());
            return nullptr;
        }
        ::nx::log("ost: decoded HCA %s: %zu frames, loop %zu..%zu", name.c_str(), t->frames(), t->loop_start,
                  t->loop_end);
        return t;
    }
    int rate = 0, ch = 0;
    if (!decode_mp3(*bytes, t->pcm, rate, ch)) {
        ::nx::log("ost: cannot decode %s", name.c_str());
        return nullptr;
    }
    return t;
}

struct Player {
    std::mutex m;
    std::condition_variable cv;
    std::thread worker;
    bool started = false;
    bool stopping = false;

    std::string folder;
    std::vector<std::string> playlist;
    std::set<std::string> failed;
    std::shared_ptr<Track> current, next;
    size_t cur_idx = 0, next_idx = 0;
    int active_slot = -1;  // placeholder BGM slot selected by the game, -1 = original BGM
    size_t pos = 0;  // frames into current
    float fade = 0.0f;  // 0..1 fade-in, avoids a click when original BGM is muted
    bool was_active = false;

    // Peer override: a downloaded track replaces the local playlist for this session.
    std::shared_ptr<const std::vector<uint8_t>> peer_bytes;
    std::string peer_name;
    uint64_t peer_gen = 0;
    bool peer_active = false;
    bool peer_used = false;

    bool ready() const { return current && !current->pcm.empty(); }
};

Player& player() {
    static Player* p = new Player();  // lives for the process: its worker is detached
    return *p;
}

std::atomic<bool> g_player_ready{false};
std::atomic<bool> g_peer_used{false};

bool playback_wanted() { return enabled() || g_peer_used.load(std::memory_order_relaxed); }

void scan_playlist(Player& p) {
    p.folder = nx::plat::data_root() + "/custom_ost";
    p.playlist = list_tracks_in(p.folder);
    if (!p.playlist.empty()) {
        ::nx::log("ost: %zu track(s) in %s (selectable in the game BGM menus)", p.playlist.size(),
                  p.folder.c_str());
        for (size_t k = 0; k < p.playlist.size() && k < 8; k++)
            ::nx::log("ost:  [%zu] %s -> %s", k + 1, path_utf8(fs::u8path(p.playlist[k]).filename()).c_str(),
                      k < kSlotCount ? kSlots[k].battle_key : "(no slot)");
    } else {
        ::nx::log("ost: enabled but no .mp3/.wav/.hca found in %s", p.folder.c_str());
    }
}

void update_ready(Player& p) {
    bool ok = false;
    if (p.ready()) {
        if (p.current->peer) ok = true;
        else if (p.active_slot >= 0 && size_t(p.active_slot) < p.playlist.size() &&
                 p.cur_idx == size_t(p.active_slot))
            ok = true;
    }
    g_player_ready.store(ok, std::memory_order_relaxed);
}

void worker_loop() {
    Player& p = player();
    for (;;) {
        std::shared_ptr<const std::vector<uint8_t>> bytes;
        std::string name, path;
        bool peer = false;
        uint64_t gen = 0;
        int target_slot = -2;  // -2 = initial preload for P2P metadata, >= 0 = selected custom BGM slot
        bool want = false;
        {
            std::unique_lock lk(p.m);
            p.cv.wait_for(lk, std::chrono::milliseconds(80), [&] { return p.stopping; });
            if (p.stopping) return;
            if (p.peer_active) {
                const bool have = p.current && p.current->peer && p.current->generation == p.peer_gen;
                if (!have && p.peer_bytes) {
                    bytes = p.peer_bytes;
                    name = p.peer_name;
                    peer = true;
                    gen = p.peer_gen;
                    want = true;
                }
            } else if (!p.playlist.empty()) {
                if (p.active_slot >= 0) {
                    if (size_t(p.active_slot) < p.playlist.size()) {
                        const size_t idx = size_t(p.active_slot);
                        if (!p.failed.count(p.playlist[idx]) &&
                            (!p.current || p.cur_idx != idx || p.current->peer)) {
                            path = p.playlist[idx];
                            name = path_utf8(fs::u8path(path).filename());
                            target_slot = p.active_slot;
                            want = true;
                        }
                    }
                } else if (!p.current && p.failed.size() < p.playlist.size()) {
                    while (p.cur_idx < p.playlist.size() && p.failed.count(p.playlist[p.cur_idx])) p.cur_idx++;
                    if (p.cur_idx < p.playlist.size()) {
                        path = p.playlist[p.cur_idx];
                        name = path_utf8(fs::u8path(path).filename());
                        want = true;
                    }
                }
            }
        }
        if (!want) continue;
        auto t = decode_track(name, path, bytes, peer, gen);
        std::lock_guard lk(p.m);
        if (p.stopping) return;
        if (peer) {
            if (p.peer_active && p.peer_gen == gen) {
                if (t) {
                    p.current = t;
                    p.next.reset();
                    p.pos = 0;
                    p.fade = 0.0f;
                    p.was_active = false;
                    update_ready(p);
                    ::nx::log("ost: peer track ready: %s (%zu frames)", t->name.c_str(), t->frames());
                }
            }
        } else {
            if (!t) {
                if (!path.empty()) p.failed.insert(path);
                continue;
            }
            size_t idx = 0;
            for (size_t i = 0; i < p.playlist.size(); i++)
                if (p.playlist[i] == path) { idx = i; break; }
            if (target_slot == -2) {
                if (!p.current) {
                    p.current = t;
                    p.cur_idx = idx;
                    p.pos = 0;
                    update_ready(p);
                    ::nx::log("ost: track ready: %s (%zu frames)", t->name.c_str(), t->frames());
                }
            } else if (target_slot >= 0 && p.active_slot == target_slot) {
                p.current = t;
                p.cur_idx = idx;
                p.next.reset();
                p.pos = 0;
                p.fade = 0.0f;
                p.was_active = false;
                update_ready(p);
                ::nx::log("ost: BGM slot %d ready: %s (%zu frames, loop %zu..%zu)", target_slot, t->name.c_str(),
                          t->frames(), t->loop_start, t->loop_end);
            }
        }
    }
}

void ensure_started(Player& p) {
    if (p.started) return;
    p.started = true;
    scan_playlist(p);
    p.worker = std::thread(worker_loop);
    p.worker.detach();
}

std::string basename_of(const std::string& path) {
    const size_t s = path.find_last_of("/\\");
    return s == std::string::npos ? path : path.substr(s + 1);
}

// ---- hwopus music decoder classification ---------------------------------------------------------------------
struct DecState {
    uint64_t last = 0;
    uint64_t active_since = 0;
    uint32_t active_packets = 0;
    uint32_t total = 0;
    bool music = false;
};

std::mutex g_dec_m;
std::map<uint64_t, DecState> g_decs;
std::atomic<uint64_t> g_music_last_ns{0};
std::atomic<int64_t> g_music_decoder{-1};
std::atomic<uint64_t> g_bgm_file_ns{0};
std::string g_bgm_name;  // guarded by g_dec_m
std::atomic<uint64_t> g_last_music_log{0};

}  // namespace

bool enabled() {
    static const bool on = [] {
        const char* e = std::getenv("NX_OST_ENABLED");
        if (e && *e) return truthy(e);
        const char* e2 = std::getenv("NX_OST");
        return truthy(e2);
    }();
    return on;
}

void init() {
    if (!playback_wanted()) return;
    Player& p = player();
    std::lock_guard lk(p.m);
    ensure_started(p);
}

bool mix_into(int32_t* stereo, int frames) {
    if (!playback_wanted() || !stereo || frames <= 0) return false;
    const uint64_t now = now_ns();
    const uint64_t last = g_music_last_ns.load(std::memory_order_relaxed);
    const bool active = last && now - last < 350'000'000ull && g_player_ready.load(std::memory_order_relaxed);
    Player& p = player();
    bool mixed = false;
    {
        std::lock_guard lk(p.m);
        ensure_started(p);
        if (!active || !p.ready()) {
            if (p.was_active) {
                // Music stopped or decoder paused: restart the playlist from where it is (or start fresh on the
                // next track start) and fade in again next time.
                p.fade = 0.0f;
                p.was_active = false;
            }
            return false;
        }
        if (!p.was_active) {
            p.was_active = true;
            p.fade = 0.0f;
            ::nx::log("ost: music decoder %lld -> custom OST '%s'", (long long)g_music_decoder.load(),
                      p.current ? p.current->name.c_str() : "?");
        }
        static float volume = [] {
            const char* e = std::getenv("NX_OST_VOLUME");
            int v = e && *e ? std::atoi(e) : 80;
            return float(std::clamp(v, 0, 100)) / 100.0f;
        }();
        static bool dbg_once = std::getenv("NX_OST_LOG") != nullptr;
        if (dbg_once) {
            dbg_once = false;
            ::nx::log("ost: mix begin pos=%zu frames=%zu pcm=%zu fade=%.2f vol=%.2f first=%d,%d", p.pos,
                      p.current ? p.current->frames() : 0, p.current ? p.current->pcm.size() : 0, p.fade, volume,
                      p.current && p.current->pcm.size() > 1 ? p.current->pcm[0] : 0,
                      p.current && p.current->pcm.size() > 1 ? p.current->pcm[1] : 0);
        }
        int s = 0;
        while (s < frames) {
            if (!p.current || p.current->pcm.empty()) break;
            const size_t end = p.current->play_end();
            if (p.pos >= end) {
                // A selected custom slot (or the peer's online track) loops its own loop region / full track.
                const size_t back = p.current->loop_start < end ? p.current->loop_start : 0;
                static const bool log_loops = std::getenv("NX_OST_LOG") != nullptr;
                if (log_loops)
                    ::nx::log("ost: loop [%zu..%zu) -> %zu (%s)", p.current->loop_start, end, back,
                              p.current->name.c_str());
                p.pos = back;
                continue;
            }
            const size_t take = std::min<size_t>(size_t(frames - s), end - p.pos);
            const int16_t* src = p.current->pcm.data() + p.pos * 2;
            for (size_t k = 0; k < take; k++) {
                p.fade = std::min(1.0f, p.fade + 0.012f);  // ~200 ms at 5 ms frames
                const float g = p.fade * volume;
                stereo[2 * (size_t(s) + k)] += int32_t(std::lround(float(src[2 * k]) * g));
                stereo[2 * (size_t(s) + k) + 1] += int32_t(std::lround(float(src[2 * k + 1]) * g));
            }
            p.pos += take;
            s += int(take);
            mixed = true;
        }
    }
    return mixed;
}

void on_opus_decoder_open(uint64_t id) {
    if (!playback_wanted()) return;
    init();
    std::lock_guard lk(g_dec_m);
    g_decs[id] = DecState{};
}

void on_opus_decoder_closed(uint64_t id) {
    std::lock_guard lk(g_dec_m);
    g_decs.erase(id);
}

bool on_opus_decoded(uint64_t id, int channels, int samples) {
    (void)channels;
    (void)samples;
    if (!playback_wanted()) return false;
    init();
    const uint64_t now = now_ns();
    bool mute = false;
    int64_t selected = -1;
    {
        std::lock_guard lk(g_dec_m);
        DecState& d = g_decs[id];
        if (!d.last || now - d.last > 150'000'000ull) {
            d.active_since = now;
            d.active_packets = 1;
        } else {
            d.active_packets++;
        }
        d.last = now;
        d.total++;
        const uint64_t bgm_age = now - g_bgm_file_ns.load(std::memory_order_relaxed);
        const bool recent_bgm = g_bgm_file_ns.load(std::memory_order_relaxed) && bgm_age < 4'000'000'000ull;
        const uint64_t need_age = recent_bgm ? 120'000'000ull : 500'000'000ull;
        const uint32_t need_packets = recent_bgm ? 4 : 12;
        uint64_t best_since = UINT64_MAX;
        for (auto& [did, st] : g_decs) {
            if (now - st.last > 150'000'000ull) continue;
            if (st.active_packets >= need_packets && now - st.active_since >= need_age) {
                if (st.active_since < best_since) {
                    best_since = st.active_since;
                    selected = int64_t(did);
                }
            }
        }
        if (selected >= 0) {
            const int64_t prev = g_music_decoder.exchange(selected, std::memory_order_relaxed);
            g_music_last_ns.store(now, std::memory_order_relaxed);
            if (prev != selected) {
                uint64_t last_log = g_last_music_log.exchange(now, std::memory_order_relaxed);
                if (!last_log || now - last_log > 500'000'000ull)
                    ::nx::log("ost: music decoder candidate %lld (bgm '%s')", (long long)selected, g_bgm_name.c_str());
            }
        } else if (now - g_music_last_ns.load(std::memory_order_relaxed) > 350'000'000ull) {
            g_music_decoder.store(-1, std::memory_order_relaxed);
        }
        mute = selected >= 0 && selected == int64_t(id) && g_player_ready.load(std::memory_order_relaxed);
    }
    return mute;
}

void note_bgm_file(const char* path) {
    if (!playback_wanted() || !path) return;
    std::string pth(path);
    if (pth.find("sound/bgm/") == std::string::npos || !has_ext(pth, ".pac")) return;
    const std::string base = basename_of(pth);
    const int slot = slot_for_pac(base);
    {
        std::lock_guard lk(g_dec_m);
        g_bgm_file_ns.store(now_ns(), std::memory_order_relaxed);
        g_bgm_name = base;
        ::nx::log("ost: game opened BGM %s", base.c_str());
    }
    init();
    Player& p = player();
    std::lock_guard lk(p.m);
    int new_slot = -1;
    if (slot >= 0) {
        if (p.peer_active && p.peer_bytes) new_slot = slot;
        else if (size_t(slot) < p.playlist.size()) new_slot = slot;
    }
    if (new_slot != p.active_slot) {
        p.active_slot = new_slot;
        p.was_active = false;
        p.fade = 0.0f;
        if (new_slot >= 0) {
            p.pos = 0;
            p.cv.notify_all();
            if (size_t(new_slot) < p.playlist.size())
                ::nx::log("ost: BGM slot %d (%s) -> custom track '%s'", new_slot, base.c_str(),
                          track_display_name(p.playlist[new_slot]).c_str());
            else
                ::nx::log("ost: BGM slot %d (%s) -> peer track '%s'", new_slot, base.c_str(), p.peer_name.c_str());
        } else if (slot >= 0) {
            ::nx::log("ost: BGM slot %d (%s) has no custom track", slot, base.c_str());
        }
    }
    update_ready(p);
}

TrackInfo current_track() {
    TrackInfo info;
    if (!playback_wanted()) return info;
    Player& p = player();
    std::lock_guard lk(p.m);
    ensure_started(p);
    if (!p.current || !p.current->bytes) return info;
    info.valid = true;
    info.name = p.current->name;
    std::memcpy(info.sha256, p.current->sha256, 32);
    info.size = uint32_t(p.current->bytes->size());
    info.bytes = p.current->bytes;
    return info;
}

void use_peer_track(const std::string& name, std::shared_ptr<const std::vector<uint8_t>> bytes) {
    if (!bytes || bytes->empty()) return;
    g_peer_used.store(true, std::memory_order_relaxed);
    Player& p = player();
    std::lock_guard lk(p.m);
    ensure_started(p);
    p.peer_active = true;
    p.peer_used = true;
    p.peer_name = name.empty() ? "peer-track" : name;
    p.peer_bytes = bytes;
    p.peer_gen++;
    p.next.reset();
    // Keep the old track playing until the new one is decoded; the worker swaps it in when ready.
    update_ready(p);
    p.cv.notify_all();
    ::nx::log("ost: adopting peer track %s (%zu bytes)", p.peer_name.c_str(), bytes->size());
}

bool using_peer_track() { return g_peer_used.load(std::memory_order_relaxed); }

void prepare_fs_mods() {
    const std::string data = nx::plat::data_root();
    const std::string rel_dir = "mods/OstCustomNames/romfs/data/localize";
    const std::string mod_dir = data + "/" + rel_dir;
    static const char* kLangs[] = {"eng", "fre", "ger", "ita", "spa"};
    std::error_code ec;
    // Remove our previous generated files first: read_game_file() may still see them through a mod scan from an
    // earlier mount, and we always want to patch the original idlist.
    for (const char* lang : kLangs) {
        const std::string out = mod_dir + "/" + lang + "_idlist.idlist";
        fs::remove(fs::u8path(out), ec);
    }
    if (!enabled()) return;
    const std::string folder = data + "/custom_ost";
    const std::vector<std::string> tracks = list_tracks_in(folder);
    if (tracks.empty()) return;
    std::vector<std::pair<std::string, std::string>> replacements;
    const size_t n = std::min(tracks.size(), kSlotCount);
    for (size_t i = 0; i < n; i++) {
        const std::string label = track_display_name(tracks[i]);
        replacements.emplace_back(kSlots[i].menu_key, label);
        replacements.emplace_back(kSlots[i].battle_key, label);
        ::nx::log("ost: BGM slot %zu (%s): '%s' (menu key %s, battle key %s)", i, kSlots[i].pac, label.c_str(),
                  kSlots[i].menu_key, kSlots[i].battle_key);
    }
    fs::create_directories(fs::u8path(mod_dir), ec);
    bool wrote = false;
    for (const char* lang : kLangs) {
        const std::string rel = std::string("data/localize/") + lang + "_idlist.idlist";
        const std::string raw = read_game_file(rel);
        if (raw.empty()) continue;
        const std::string patched = patch_idlist_utf16(raw, replacements);
        if (patched.empty() || patched == raw) continue;
        const std::string out = mod_dir + "/" + lang + "_idlist.idlist";
        FILE* f = nx::plat::fopen_utf8(out, "wb");
        if (!f) continue;
        const bool ok = std::fwrite(patched.data(), 1, patched.size(), f) == patched.size();
        std::fclose(f);
        wrote = wrote || ok;
    }
    if (wrote) ::nx::log("ost: localization mod updated (%s)", mod_dir.c_str());
}

std::string cache_peer_track(const uint8_t sha256[32], const std::vector<uint8_t>& bytes) {
    char hex[65];
    sha256_hex(sha256, hex);
    const std::string dir = nx::plat::data_root() + "/custom_ost/cache";
    std::error_code ec;
    fs::create_directories(fs::u8path(dir), ec);
    const bool wav = bytes.size() >= 12 && std::memcmp(bytes.data(), "RIFF", 4) == 0 &&
                     std::memcmp(bytes.data() + 8, "WAVE", 4) == 0;
    const bool hca = bytes.size() >= 8 && (bytes[0] & 0x7f) == 'H' && (bytes[1] & 0x7f) == 'C' &&
                     (bytes[2] & 0x7f) == 'A' && (bytes[3] & 0x7f) == 0;
    const std::string path = dir + "/" + hex + (wav ? ".wav" : hca ? ".hca" : ".mp3");
    FILE* f = nx::plat::fopen_utf8(path, "wb");
    if (!f) return {};
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    std::fclose(f);
    return ok ? path : std::string();
}

bool sha256_less(const uint8_t a[32], const uint8_t b[32]) {
    return std::memcmp(a, b, 32) < 0;
}

void sha256_hex(const uint8_t digest[32], char out[65]) {
    static const char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[2 * i] = kHex[digest[i] >> 4];
        out[2 * i + 1] = kHex[digest[i] & 15];
    }
    out[64] = 0;
}

bool sha256_bytes(const void* data, size_t size, uint8_t out[32]) {
    nxi::sha256(data, size, out);
    return true;
}

}  // namespace nx::ost
