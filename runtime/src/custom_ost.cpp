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
    // First 9 keep the historical order (existing playlists/P2P slots do not move).
    {"263_ga_boss.pac", "CHSL_BGM_263_GA_BOSS", "MOSL_MainMenuBGMV136"},
    {"271_ga_status_1.pac", "CHSL_BGM_271_GA_STATUS_1", "MOSL_MainMenuBGMV137"},
    {"272_ga_status_2.pac", "CHSL_BGM_272_GA_STATUS_2", "MOSL_MainMenuBGMV138"},
    {"262_ga_little_boss.pac", "CHSL_BGM_262_GA_LITTLE_BOSS", "MOSL_MainMenuBGMV135"},
    {"269_margaret.pac", "CHSL_BGM_269_MARGARET", "MOSL_MainMenuBGMV45"},
    {"270_lastboss.pac", "CHSL_BGM_270_LASTBOSS", "MOSL_MainMenuBGMV46"},
    {"268_marie.pac", "CHSL_BGM_268_MARIE", "MOSL_MainMenuBGMV44"},
    {"267_adachi.pac", "CHSL_BGM_267_ADACHI", "MOSL_MainMenuBGMV43"},
    {"266_rise.pac", "CHSL_BGM_266_RISE", "MOSL_MainMenuBGMV42"},
    // Every remaining BGM with both a Main Menu BGM option and a battle BGM selector title (86 slots total).
    {"000_opening.pac", "CHSL_BGM_000_OPENING", "MOSL_MainMenuBGMV0"},
    {"001_title.pac", "CHSL_BGM_001_TITLE", "MOSL_MainMenuBGMV1"},
    {"014_title_p4u2.pac", "CHSL_BGM_014_TITLE_P4U2", "MOSL_MainMenuBGMV13"},
    {"248_battle_random_p3.pac", "CHSL_BGM_248_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV21"},
    {"200_p4men.pac", "CHSL_BGM_200_P4MEN", "MOSL_MainMenuBGMV24"},
    {"201_yosuke.pac", "CHSL_BGM_201_YOSUKE", "MOSL_MainMenuBGMV25"},
    {"202_chie.pac", "CHSL_BGM_202_CHIE", "MOSL_MainMenuBGMV26"},
    {"203_yukiko.pac", "CHSL_BGM_203_YUKIKO", "MOSL_MainMenuBGMV27"},
    {"204_kanji.pac", "CHSL_BGM_204_KANJI", "MOSL_MainMenuBGMV28"},
    {"205_kuma.pac", "CHSL_BGM_205_KUMA", "MOSL_MainMenuBGMV29"},
    {"206_naoto.pac", "CHSL_BGM_206_NAOTO", "MOSL_MainMenuBGMV30"},
    {"207_mitsuru.pac", "CHSL_BGM_207_MITSURU", "MOSL_MainMenuBGMV31"},
    {"208_akihiko.pac", "CHSL_BGM_208_AKIHIKO", "MOSL_MainMenuBGMV32"},
    {"216_elizabeth.pac", "CHSL_BGM_216_ELIZABETH", "MOSL_MainMenuBGMV36"},
    {"220_yukari.pac", "CHSL_BGM_220_YUKARI", "MOSL_MainMenuBGMV37"},
    {"223_minazuki_o.pac", "CHSL_BGM_223_MINAZUKI_O", "MOSL_MainMenuBGMV39"},
    {"222_minazuki_u.pac", "CHSL_BGM_222_MINAZUKI_U", "MOSL_MainMenuBGMV40"},
    {"265_amada.pac", "CHSL_BGM_265_AMADA", "MOSL_MainMenuBGMV41"},
    {"227_yousuke_s.pac", "CHSL_BGM_227_YOUSUKE_S", "MOSL_MainMenuBGMV48"},
    {"229_yukiko_s.pac", "CHSL_BGM_229_YUKIKO_S", "MOSL_MainMenuBGMV50"},
    {"230_kanji_s.pac", "CHSL_BGM_230_KANJI_S", "MOSL_MainMenuBGMV51"},
    {"232_naoto_s.pac", "CHSL_BGM_232_NAOTO_S", "MOSL_MainMenuBGMV53"},
    {"233_mitsuru_s.pac", "CHSL_BGM_233_MITSURU_S", "MOSL_MainMenuBGMV54"},
    {"234_akihiko_s.pac", "CHSL_BGM_234_AKIHIKO_S", "MOSL_MainMenuBGMV55"},
    {"235_aigis_s.pac", "CHSL_BGM_235_AIGIS_S", "MOSL_MainMenuBGMV56"},
    {"218_stboss.pac", "CHSL_BGM_218_STBOSS", "MOSL_MainMenuBGMV57"},
    {"236_yukari_s.pac", "CHSL_BGM_236_YUKARI_S", "MOSL_MainMenuBGMV58"},
    {"237_junpei_s.pac", "CHSL_BGM_237_JUNPEI_S", "MOSL_MainMenuBGMV59"},
    {"238_battle_random_p4.pac", "CHSL_BGM_238_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV63"},
    {"240_battle_random_p4.pac", "CHSL_BGM_240_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV64"},
    {"243_battle_random_p4.pac", "CHSL_BGM_243_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV65"},
    {"249_battle_random_p3.pac", "CHSL_BGM_249_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV66"},
    {"253_battle_random_p3.pac", "CHSL_BGM_253_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV68"},
    {"254_battle_random_p3.pac", "CHSL_BGM_254_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV69"},
    {"257_battle_random_p3.pac", "CHSL_BGM_257_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV70"},
    {"258_kanji_skanji.pac", "CHSL_BGM_258_KANJI_SKANJI", "MOSL_MainMenuBGMV72"},
    {"259_p4same_p4u2.pac", "CHSL_BGM_259_P4SAME_P4U2", "MOSL_MainMenuBGMV73"},
    {"214_p4same.pac", "CHSL_BGM_214_P4SAME", "MOSL_MainMenuBGMV74"},
    {"260_p3same_vsshadow.pac", "CHSL_BGM_260_P3SAME_VSSHADOW", "MOSL_MainMenuBGMV75"},
    {"261_p3same_p4u2.pac", "CHSL_BGM_261_P3SAME_P4U2", "MOSL_MainMenuBGMV76"},
    {"215_p3same.pac", "CHSL_BGM_215_P3SAME", "MOSL_MainMenuBGMV77"},
    {"264_p4u_cs_op.pac", "CHSL_BGM_264_P4U_CS_OP", "MOSL_MainMenuBGMV78"},
    {"252_battle_random_p3.pac", "CHSL_BGM_252_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV80"},
    {"273_battle.pac", "CHSL_BGM_273_BATTLE", "MOSL_MainMenuBGMV81"},
    {"247_battle_random_p4.pac", "CHSL_BGM_247_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV82"},
    {"275_battle.pac", "CHSL_BGM_275_BATTLE", "MOSL_MainMenuBGMV83"},
    {"276_battle.pac", "CHSL_BGM_276_BATTLE", "MOSL_MainMenuBGMV84"},
    {"250_battle_random_p3.pac", "CHSL_BGM_250_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV85"},
    {"277_battle.pac", "CHSL_BGM_277_BATTLE", "MOSL_MainMenuBGMV86"},
    {"278_battle.pac", "CHSL_BGM_278_BATTLE", "MOSL_MainMenuBGMV87"},
    {"279_battle.pac", "CHSL_BGM_279_BATTLE", "MOSL_MainMenuBGMV88"},
    {"280_battle.pac", "CHSL_BGM_280_BATTLE", "MOSL_MainMenuBGMV89"},
    {"281_battle.pac", "CHSL_BGM_281_BATTLE", "MOSL_MainMenuBGMV90"},
    {"239_battle_random_p4.pac", "CHSL_BGM_239_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV91"},
    {"282_battle.pac", "CHSL_BGM_282_BATTLE", "MOSL_MainMenuBGMV92"},
    {"255_battle_random_p3.pac", "CHSL_BGM_255_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV93"},
    {"256_battle_random_p3.pac", "CHSL_BGM_256_BATTLE_RANDOM_P3", "MOSL_MainMenuBGMV94"},
    {"241_battle_random_p4.pac", "CHSL_BGM_241_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV95"},
    {"284_battle.pac", "CHSL_BGM_284_BATTLE", "MOSL_MainMenuBGMV96"},
    {"244_battle_random_p4.pac", "CHSL_BGM_244_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV97"},
    {"285_battle.pac", "CHSL_BGM_285_BATTLE", "MOSL_MainMenuBGMV98"},
    {"286_battle.pac", "CHSL_BGM_286_BATTLE", "MOSL_MainMenuBGMV99"},
    {"287_battle.pac", "CHSL_BGM_287_BATTLE", "MOSL_MainMenuBGMV100"},
    {"245_battle_random_p4.pac", "CHSL_BGM_245_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV101"},
    {"242_battle_random_p4.pac", "CHSL_BGM_242_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV103"},
    {"289_battle.pac", "CHSL_BGM_289_BATTLE", "MOSL_MainMenuBGMV104"},
    {"246_battle_random_p4.pac", "CHSL_BGM_246_BATTLE_RANDOM_P4", "MOSL_MainMenuBGMV105"},
    {"299_rise.pac", "CHSL_BGM_299_RISE", "MOSL_MainMenuBGMV106"},
    {"291_battle.pac", "CHSL_BGM_291_BATTLE", "MOSL_MainMenuBGMV107"},
    {"292_battle.pac", "CHSL_BGM_292_BATTLE", "MOSL_MainMenuBGMV108"},
    {"293_battle.pac", "CHSL_BGM_293_BATTLE", "MOSL_MainMenuBGMV109"},
    {"294_battle.pac", "CHSL_BGM_294_BATTLE", "MOSL_MainMenuBGMV110"},
    {"295_battle.pac", "CHSL_BGM_295_BATTLE", "MOSL_MainMenuBGMV111"},
    {"296_battle.pac", "CHSL_BGM_296_BATTLE", "MOSL_MainMenuBGMV112"},
    {"230_dlcmusic.pac", "CHSL_BGM_230_dlcmusic", "MOSL_MainMenuBGMV113"},
    {"231_dlcmusic.pac", "CHSL_BGM_231_dlcmusic", "MOSL_MainMenuBGMV114"},
    {"232_dlcmusic.pac", "CHSL_BGM_232_dlcmusic", "MOSL_MainMenuBGMV115"},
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

struct OstLabelText {
    const char* lang;
    const char* title;
    const char* tip;
};

constexpr OstLabelText kOstLabels[] = {
    {"eng", "OST Volume", "Adjusts the volume of the custom OST."},
    {"fre", "Volume de l'OST", "R\u00e8gle le volume de l'OST personnalis\u00e9."},
    {"ger", "OST-Lautst\u00e4rke", "Stellt die Lautst\u00e4rke des eigenen OST ein."},
    {"ita", "Volume OST", "Regola il volume dell'OST personalizzato."},
    {"spa", "Volumen del OST", "Ajusta el volumen de la m\u00fasica personalizada."},
};

// Append the new localization pairs used by the native Sound & Language OST slider. The game's idlist is a flat
// sequence of UTF-16 lines (key, value), so extra pairs at EOF add new keys without touching any original text.
std::string append_ost_labels_idlist(const std::string& raw, const char* lang) {
    if (raw.size() < 2 || raw.size() % 2) return raw;
    const OstLabelText* label = nullptr;
    for (const auto& l : kOstLabels)
        if (std::strcmp(l.lang, lang) == 0) label = &l;
    if (!label) label = &kOstLabels[0];
    std::string out = raw;
    auto ends_with_lf = [&](const std::string& s) {
        return s.size() >= 2 && static_cast<unsigned char>(s[s.size() - 2]) == 0x0a &&
               static_cast<unsigned char>(s[s.size() - 1]) == 0x00;
    };
    if (!ends_with_lf(out)) out += utf8_to_utf16le("\r\n");
    out += utf8_to_utf16le(std::string("MOSL_OstVolume\r\n") + label->title + "\r\n");
    out += utf8_to_utf16le(std::string("MOSL_OstVolumeT\r\n") + label->tip + "\r\n");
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
        // P3R original AWB streams use the same base key multiplied by the 16-bit AWB subkey (LE at AFS2 +0x0e):
        // bgm.awb (0xfdb4), bgm_01.awb (0xc2e0), bgm_02.awb (0x2368). Extracted standalone .hca files keep no
        // subkey, so list these derived keys (e.g. tracks copied straight from the game's bgm.awb).
        add(0x00B43C8F15106BA8ull);
        add(0x008A71C07C68CF48ull);
        add(0x001927E2DCF7B908ull);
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
    int slot = -1;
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

struct ShareInfo {
    bool valid = false;
    std::string name;
    std::string path;
    std::shared_ptr<const std::vector<uint8_t>> bytes;
    uint8_t sha256[32]{};
    uint32_t size = 0;
    int slot = -1;
    bool peer = false;
};

struct Player {
    std::mutex m;
    std::condition_variable cv;
    std::thread worker;
    bool started = false;
    bool stopping = false;

    std::string folder;
    std::vector<std::string> playlist;
    std::set<std::string> failed;
    std::shared_ptr<Track> current;
    int current_slot = -1;
    int active_slot = -1;    // mapped BGM slot the music decoder is actually playing (-1 = original BGM)
    int selected_slot = -1;  // last mapped BGM .pac the game opened (what P1 shares with the peer)
    int64_t music_decoder = -1;
    size_t pos = 0;  // frames into current
    float fade = 0.0f;  // 0..1 fade-in, avoids a click when original BGM is muted
    bool was_active = false;

    ShareInfo shared[kSlotCount];  // local tracks ready to announce, one per mapped BGM slot

    // Peer override: the other player's track replaces the local playlist for its BGM slot this session.
    bool peer_present = false;
    std::shared_ptr<const std::vector<uint8_t>> peer_bytes;
    uint8_t peer_sha[32]{};
    uint32_t peer_size = 0;
    std::string peer_name;
    int peer_slot = -1;
    uint64_t peer_gen = 0;
    bool peer_used = false;
    std::shared_ptr<Track> peer_track;
    uint64_t peer_track_gen = 0;
    bool peer_decode_failed = false;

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
    } else if (enabled()) {
        ::nx::log("ost: enabled but no .mp3/.wav/.hca found in %s", p.folder.c_str());
    }
}

std::string basename_of(const std::string& path) {
    const size_t s = path.find_last_of("/\\");
    return s == std::string::npos ? path : path.substr(s + 1);
}

// ---- localized titles ------------------------------------------------------------------------------------------
// The game loads the *_idlist.idlist files once at boot into a global table (main.bin .bss at NX_BASE+0x1b5ff40,
// 20000-entry open-addressing layout): sorted int32 indices at +0x4e210, key pointers at +0x10 + idx*8, value
// (UTF-16LE) pointers at +0x27110 + idx*8, count at +0x61a90. Patches the titles in place so P2 shows the peer
// track's name in the character-select/sync screens without waiting for a download or a restart.
constexpr uint64_t kLocaleTable = NX_BASE + 0x1b5ff40ull;
constexpr uint32_t kLocaleMax = 20000;

std::mutex g_locale_m;
std::map<int, std::string> g_locale_pending;
std::atomic<bool> g_locale_dirty{false};

bool locale_table_ready() {
    const uint32_t count = nx::ld<uint32_t>(kLocaleTable + 0x61a90);
    return count >= 1000 && count <= kLocaleMax;
}

bool valid_guest_ptr(uint64_t p) { return p >= 0x10000ull && p < 0x8000000000ull; }

int locale_find_key(const char* key) {
    const uint32_t count = nx::ld<uint32_t>(kLocaleTable + 0x61a90);
    for (uint32_t i = 0; i < count; i++) {
        const int32_t idx = nx::ld<int32_t>(kLocaleTable + 0x4e210 + uint64_t(i) * 4);
        if (idx < 0 || uint32_t(idx) >= kLocaleMax) continue;
        const uint64_t kp = nx::ld<uint64_t>(kLocaleTable + 0x10 + uint64_t(idx) * 8);
        if (!valid_guest_ptr(kp)) continue;
        if (std::strcmp(reinterpret_cast<const char*>(kp), key) == 0) return idx;
    }
    return -1;
}

bool patch_locale_keys(const char* const* keys, size_t count, const std::string& label) {
    if (!locale_table_ready()) return false;
    std::vector<int> ids;
    for (size_t i = 0; i < count; i++) {
        const int id = locale_find_key(keys[i]);
        if (id >= 0) ids.push_back(id);
    }
    if (ids.empty()) return false;
    std::string text = utf8_to_utf16le(label);
    // The table stores NUL-terminated UTF-16LE strings (kept alive for the whole process: old pointers may still be
    // cached by a screen).
    text.push_back('\0');
    text.push_back('\0');
    text.push_back('\0');
    text.push_back('\0');
    const uint64_t mem = nx::kernel_alloc(uint64_t(text.size()), 16);
    std::memcpy(reinterpret_cast<void*>(mem), text.data(), text.size());
    for (int id : ids) {
        const uint64_t addr = kLocaleTable + 0x27110 + uint64_t(id) * 8;
        __atomic_store_n(reinterpret_cast<uint64_t*>(addr), mem, __ATOMIC_RELEASE);
    }
    return true;
}

bool patch_locale_slot(int slot, const std::string& label) {
    if (slot < 0 || size_t(slot) >= kSlotCount) return false;
    const char* keys[2] = {kSlots[slot].battle_key, kSlots[slot].menu_key};
    return patch_locale_keys(keys, 2, label);
}

void apply_locale_pending() {
    if (!g_locale_dirty.exchange(false)) return;
    if (!locale_table_ready()) {
        g_locale_dirty.store(true);
        return;
    }
    std::map<int, std::string> copy;
    {
        std::lock_guard lk(g_locale_m);
        copy = g_locale_pending;
    }
    for (const auto& [slot, label] : copy)
        if (patch_locale_slot(slot, label)) ::nx::log("ost: UI title for slot %d -> '%s'", slot, label.c_str());
}

void set_locale_slot(int slot, const std::string& label) {
    if (slot < 0 || size_t(slot) >= kSlotCount || std::getenv("NX_OST_NO_LOCALE")) return;
    {
        std::lock_guard lk(g_locale_m);
        g_locale_pending[slot] = label;
    }
    g_locale_dirty.store(true);
    apply_locale_pending();
}

// ---- BGM .pac first-packet signatures ---------------------------------------------------------------------------
// Each data/sound/bgm/*.pac holds a PSI-wrapped FPAC whose single *.opus stream starts with a 48-byte header and
// then the same Opus packet stream the game feeds to hwopus. Matching the first packet of each hwopus decoder
// against these signatures tells which BGM is actually playing (preloads, VS themes and Knockout variants all
// open files, but only the stream really decoded is the active one).
struct BgmInfo {
    bool matched = false;
    bool jingle = false;  // short cut-in music (instant kill / finisher) that must stay audible over a custom OST
    std::string pac;
    int slot = -1;
};

bool is_jingle_bgm(const std::string& lower_basename) {
    return lower_basename.find("ichigeki") != std::string::npos;
}

struct BgmSigKey {
    uint32_t size = 0;
    uint64_t hash = 0;
    bool operator<(const BgmSigKey& o) const { return size != o.size ? size < o.size : hash < o.hash; }
};

std::mutex g_bgm_m;
std::map<std::string, BgmInfo> g_bgm_pacs;  // lower-case .pac basename -> info
std::map<BgmSigKey, std::string> g_bgm_sigs;  // (first packet size, fnv64) -> lower-case .pac basename
std::map<uint64_t, BgmInfo> g_decoder_bgm;
BgmInfo g_last_bgm;  // last data/sound/bgm/*.pac opened (fallback when a pac has no parseable signature)

uint64_t fnv64(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

uint32_t read_be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

void register_bgm_pac(const std::string& base) {
    const std::string low = lower_ascii(base);
    {
        std::lock_guard lk(g_bgm_m);
        if (g_bgm_pacs.count(low)) return;
    }
    BgmInfo info;
    info.pac = base;
    info.slot = slot_for_pac(base);
    info.jingle = is_jingle_bgm(low);
    const std::string head = nx::read_game_file_range("data/sound/bgm/" + base, 0, 0x1000);
    if (head.size() >= 0x200) {
        const uint8_t* d = reinterpret_cast<const uint8_t*>(head.data());
        for (size_t off = 0; off + 0x40 <= head.size(); off += 4) {
            if (std::memcmp(d + off, "FPAC", 4) != 0) continue;
            const uint32_t data_off = rd32(d + off + 4);
            const uint32_t count = rd32(d + off + 12);
            const uint32_t namelen = rd32(d + off + 20);
            if (count != 1 || namelen == 0 || namelen > 64 || off + 32 + namelen + 12 > head.size()) continue;
            const uint8_t* ent = d + off + 32;
            std::string name(reinterpret_cast<const char*>(ent), namelen);
            const size_t nul = name.find('\0');
            if (nul != std::string::npos) name.resize(nul);
            if (name.find(".opus") == std::string::npos) continue;
            const uint32_t foff = rd32(ent + namelen + 4);
            const uint64_t blob = uint64_t(off) + data_off + foff;
            if (blob + 0x30 > head.size()) continue;
            const uint8_t* b = d + blob;
            if (rd32(b) != 0x80000001u) continue;
            const uint32_t psize = read_be32(b + 0x28);
            if (psize < 8 || psize > 4096 || blob + 0x30 + psize > head.size()) continue;
            const uint64_t phash = fnv64(b + 0x30, psize);
            BgmSigKey key{psize, phash};
            info.matched = true;
            std::lock_guard lk(g_bgm_m);
            g_bgm_sigs[key] = low;
            g_bgm_pacs[low] = info;
            return;
        }
    }
    info.matched = false;
    std::lock_guard lk(g_bgm_m);
    g_bgm_pacs[low] = info;
    ::nx::log("ost: no opus signature in %s", base.c_str());
}

void update_ready(Player& p) {
    bool ok = false;
    if (p.current && !p.current->pcm.empty() && p.active_slot >= 0 && p.current->slot == p.active_slot) {
        const bool peer_expected = p.peer_present && p.peer_slot == p.active_slot;
        if (peer_expected) {
            ok = p.current->peer && p.current->generation == p.peer_gen;
        } else if (!p.current->peer && enabled() && size_t(p.active_slot) < p.playlist.size() &&
                   p.current->path == p.playlist[size_t(p.active_slot)]) {
            ok = true;
        }
    }
    g_player_ready.store(ok, std::memory_order_relaxed);
}

void worker_loop() {
    Player& p = player();
    for (;;) {
        enum Task { kNone, kActivePeer, kActiveLocal, kPeerPrefetch, kShareRead };
        Task task = kNone;
        int slot = -1;
        std::string path, name;
        uint64_t gen = 0;
        std::shared_ptr<const std::vector<uint8_t>> bytes;
        {
            std::unique_lock lk(p.m);
            p.cv.wait_for(lk, std::chrono::milliseconds(80), [&] { return p.stopping; });
            if (p.stopping) return;
            if (g_locale_dirty.load(std::memory_order_relaxed)) apply_locale_pending();
            if (p.active_slot >= 0 && p.peer_present && p.peer_slot == p.active_slot && p.peer_track &&
                p.peer_track_gen == p.peer_gen && p.peer_track->slot == p.active_slot) {
                if (p.current != p.peer_track) {
                    p.current = p.peer_track;
                    p.current_slot = p.active_slot;
                    p.pos = 0;
                    p.fade = 0.0f;
                    p.was_active = false;
                    update_ready(p);
                    ::nx::log("ost: peer track ready: %s (slot %d, %zu frames)", p.current->name.c_str(),
                              p.active_slot, p.current->frames());
                }
            }
            auto expected = [&](int s) -> int {  // 0 none, 1 local playlist, 2 peer track
                if (s < 0) return 0;
                if (p.peer_present && p.peer_slot == s) return 2;
                if (enabled() && size_t(s) < p.playlist.size() && !p.failed.count(p.playlist[size_t(s)])) return 1;
                return 0;
            };
            if (p.active_slot >= 0) {
                const int s = p.active_slot;
                const int kind = expected(s);
                bool have = false;
                if (p.current && p.current_slot == s) {
                    if (kind == 2) have = p.current->peer && p.current->generation == p.peer_gen;
                    else if (kind == 1) have = !p.current->peer && p.current->path == p.playlist[size_t(s)];
                }
                if (!have && kind == 2) {
                    if (p.peer_bytes && !(p.peer_decode_failed && p.peer_track_gen == p.peer_gen)) {
                        task = kActivePeer;
                        slot = s;
                        gen = p.peer_gen;
                        bytes = p.peer_bytes;
                        name = p.peer_name;
                    }
                } else if (!have && kind == 1) {
                    task = kActiveLocal;
                    slot = s;
                    path = p.playlist[size_t(s)];
                    name = path_utf8(fs::u8path(path).filename());
                    if (size_t(s) < kSlotCount && p.shared[s].valid && p.shared[s].path == path)
                        bytes = p.shared[s].bytes;
                }
            }
            if (task == kNone && p.peer_present && p.peer_bytes && p.peer_gen && p.peer_track_gen != p.peer_gen &&
                !p.peer_decode_failed) {
                task = kPeerPrefetch;
                slot = p.peer_slot;
                gen = p.peer_gen;
                bytes = p.peer_bytes;
                name = p.peer_name;
            }
            if (task == kNone && !p.peer_present && enabled()) {
                // Preload/hash the tracks for sharing in the background, selected slot first, up to a budget:
                // the net worker can announce the chosen track the instant the game opens its BGM .pac.
                const size_t max_slots = std::min(p.playlist.size(), kSlotCount);
                size_t preloaded = 0;
                for (size_t k = 0; k < kSlotCount && k < max_slots; k++)
                    if (p.shared[k].valid && p.shared[k].path == p.playlist[k]) preloaded += p.shared[k].size;
                auto want_slot = [&](size_t k) {
                    return k < max_slots && (!p.shared[k].valid || p.shared[k].path != p.playlist[k]);
                };
                if (p.selected_slot >= 0 && want_slot(size_t(p.selected_slot))) {
                    task = kShareRead;
                    slot = p.selected_slot;
                    path = p.playlist[size_t(slot)];
                } else if (preloaded < 64u * 1024u * 1024u) {
                    for (size_t k = 0; k < max_slots; k++) {
                        if (!want_slot(k)) continue;
                        task = kShareRead;
                        slot = int(k);
                        path = p.playlist[k];
                        break;
                    }
                }
            }
        }
        if (task == kNone) continue;
        if (task == kShareRead) {
            auto b = std::make_shared<std::vector<uint8_t>>();
            const bool ok = read_file(path, *b);
            ShareInfo si;
            if (ok) {
                si.valid = true;
                si.name = track_display_name(path);
                si.path = path;
                si.bytes = b;
                si.size = uint32_t(b->size());
                si.slot = slot;
                nxi::sha256(b->data(), b->size(), si.sha256);
            }
            std::lock_guard lk(p.m);
            if (p.stopping) return;
            if (ok && slot >= 0 && size_t(slot) < kSlotCount && size_t(slot) < p.playlist.size() &&
                p.playlist[size_t(slot)] == path) {
                p.shared[slot] = si;
                char hex[65];
                sha256_hex(si.sha256, hex);
                ::nx::log("ost: track to share: '%s' (slot %d, %u bytes, sha=%s...)", si.name.c_str(), slot, si.size,
                          hex);
            } else if (!ok) {
                ::nx::log("ost: cannot read %s", path.c_str());
            }
            continue;
        }
        const bool peer = task == kActivePeer || task == kPeerPrefetch;
        auto t = decode_track(name, path, bytes, peer, gen);
        std::lock_guard lk(p.m);
        if (p.stopping) return;
        if (peer) {
            if (p.peer_present && p.peer_gen == gen && p.peer_slot == slot) {
                if (!t) {
                    p.peer_track_gen = gen;
                    p.peer_decode_failed = true;
                    ::nx::log("ost: cannot decode peer track %s", name.c_str());
                    continue;
                }
                t->slot = slot;
                p.peer_track = t;
                p.peer_track_gen = gen;
                p.peer_decode_failed = false;
                if (task == kPeerPrefetch) {
                    ::nx::log("ost: peer track decoded: %s (%zu frames)", t->name.c_str(), t->frames());
                    if (p.active_slot == slot) {
                        p.current = t;
                        p.current_slot = slot;
                        p.pos = 0;
                        p.fade = 0.0f;
                        p.was_active = false;
                        update_ready(p);
                        ::nx::log("ost: peer track ready: %s (slot %d, %zu frames)", t->name.c_str(), slot,
                                  t->frames());
                    }
                } else if (p.active_slot == slot) {
                    p.current = t;
                    p.current_slot = slot;
                    p.pos = 0;
                    p.fade = 0.0f;
                    p.was_active = false;
                    update_ready(p);
                    ::nx::log("ost: peer track ready: %s (slot %d, %zu frames)", t->name.c_str(), slot, t->frames());
                }
            }
        } else {
            const bool still_wanted = p.active_slot == slot && size_t(slot) < p.playlist.size() &&
                                      p.playlist[size_t(slot)] == path && !(p.peer_present && p.peer_slot == slot);
            if (!t) {
                if (!path.empty()) p.failed.insert(path);
            } else if (still_wanted) {
                t->slot = slot;
                p.current = t;
                p.current_slot = slot;
                p.pos = 0;
                p.fade = 0.0f;
                p.was_active = false;
                update_ready(p);
                ::nx::log("ost: BGM slot %d ready: %s (%zu frames, loop %zu..%zu)", slot, t->name.c_str(),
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
std::atomic<uint64_t> g_jingle_last_ns{0};  // last packet decoded by an instant-kill/finisher BGM decoder
std::atomic<int64_t> g_music_decoder{-1};
std::atomic<uint64_t> g_bgm_file_ns{0};
std::atomic<uint64_t> g_last_music_log{0};

void on_music_decoder_changed(int64_t id) {
    BgmInfo info;
    {
        std::lock_guard lk(g_bgm_m);
        auto it = g_decoder_bgm.find(uint64_t(id));
        if (it != g_decoder_bgm.end() && it->second.matched) info = it->second;
        else info = g_last_bgm;  // unmatched signature: fall back to the last opened BGM .pac
    }
    Player& p = player();
    bool restart = false;
    {
        std::unique_lock lk(p.m);
        if (playback_wanted()) ensure_started(p);
        // The game can recreate its music decoder while playing the same BGM (e.g. when its native loop restarts:
        // decoder 1 -> decoder 2 for the same .pac slot). Only a different BGM slot means a different track; a new
        // decoder id on the same slot must keep the custom track position so its own loop (HCA loop chunk or full
        // track) continues instead of jumping back to the start every time the game reopens the stream.
        restart = info.slot != p.active_slot;
        p.active_slot = info.slot;
        p.music_decoder = id;
        if (restart) {
            p.pos = 0;
            p.fade = 0.0f;
            p.was_active = false;
            p.cv.notify_all();
        }
        update_ready(p);
    }
    if (restart)
        ::nx::log("ost: music decoder %lld plays BGM '%s' -> %s", (long long)id, info.pac.c_str(),
                  info.slot >= 0 ? "custom slot" : "original");
}

// ---- custom OST volume and native Sound & Language snippet ------------------------------------------------
constexpr int kDefaultOstVolume = 70;
constexpr uint64_t kOffGlobalRowsPtr = 0x6850f0ull;    // main .data -> 12-row array of the Sound & Language screen
constexpr uint64_t kOffGameSettings = 0x12ef630ull;    // main_000C21E0(): volumes at +0x4c (master), +0x50 (BGM)
constexpr uint64_t kRowStride = 0x128ull;
constexpr int kVanillaRowCount = 12;
constexpr int kOstRowIndex = 5;  // visually right after the five native volume sliders; native rows shift by one below
constexpr float kOstGainCalibration = 0.55f;  // raw OST gain matching the game's default BGM bus loudness

std::atomic<int> g_ost_volume{-1};
std::mutex g_ost_volume_m;
uint64_t g_main_base = 0;
uint64_t g_ost_rows = 0;       // 13 display entries: 0..4 native, 5 OST, 6..12 native 5..11 (hidden native rows stay)
uint64_t g_canonical_rows = 0;  // scratch copy in native row order for the Default action
uint64_t g_orig_screen_enter = 0;
uint64_t g_orig_screen_changed = 0;
uint64_t g_orig_screen_confirm = 0;
std::atomic<bool> g_ost_row_logged{false};

std::string volume_file_path() { return nx::plat::data_root() + "/custom_ost/volume.txt"; }

int parse_volume_text(const char* s) {
    if (!s) return -1;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    char* end = nullptr;
    long v = std::strtol(s, &end, 10);
    if (end == s || v < 0 || v > 100) return -1;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    return *end ? -1 : int(v);
}

int load_initial_volume() {
    FILE* f = nx::plat::fopen_utf8(volume_file_path(), "rb");
    if (f) {
        char buf[64] = {};
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        if (n) {
            const int v = parse_volume_text(buf);
            if (v >= 0) return v;
        }
    }
    if (const char* e = std::getenv("NX_OST_VOLUME")) {
        const int v = parse_volume_text(e);
        if (v >= 0) return v;
    }
    return kDefaultOstVolume;
}

int current_volume() {
    int v = g_ost_volume.load(std::memory_order_relaxed);
    if (v >= 0) return v;
    const int init = load_initial_volume();
    int expected = -1;
    if (g_ost_volume.compare_exchange_strong(expected, init)) return init;
    return expected >= 0 ? expected : g_ost_volume.load(std::memory_order_relaxed);
}

float game_volume_factor() {
    int master = 70, bgm = 70;
    if (g_main_base) {
        const int m = nx::ld<int32_t>(g_main_base + kOffGameSettings + 0x4c);
        const int b = nx::ld<int32_t>(g_main_base + kOffGameSettings + 0x50);
        if (m >= 0 && m <= 100) master = m;
        if (b >= 0 && b <= 100) bgm = b;
    }
    return (float(master) / 100.0f) * (float(bgm) / 100.0f);
}

float current_gain() {
    return (float(current_volume()) / 100.0f) * game_volume_factor() * kOstGainCalibration;
}

void save_volume(int value) {
    std::lock_guard lk(g_ost_volume_m);
    const std::string path = volume_file_path();
    std::error_code ec;
    fs::create_directories(fs::u8path(path).parent_path(), ec);
    FILE* f = nx::plat::fopen_utf8(path, "wb");
    if (!f) return;
    std::fprintf(f, "%d\n", value);
    std::fclose(f);
}

void set_user_volume(int value, bool persist) {
    value = std::clamp(value, 0, 100);
    g_ost_volume.store(value, std::memory_order_relaxed);
    if (persist) save_volume(value);
    ::nx::log("ost: volume %d%% (master*BGM %.2f, gain %.3f)", value, game_volume_factor(),
              (float(value) / 100.0f) * game_volume_factor() * kOstGainCalibration);
}

const char* ost_volume_label() {
    const std::string langs = lower_ascii(nx::plat::system_language());
    if (langs.rfind("es", 0) == 0) return "Volumen del OST";
    if (langs.rfind("fr", 0) == 0) return "Volume de l'OST";
    if (langs.rfind("de", 0) == 0) return "Lautst\u00e4rke des OST";
    if (langs.rfind("it", 0) == 0) return "Volume OST";
    return "OST Volume";
}

const char* ost_volume_tip() {
    const std::string langs = lower_ascii(nx::plat::system_language());
    if (langs.rfind("es", 0) == 0) return "Ajusta el volumen de la m\u00fasica personalizada.";
    if (langs.rfind("fr", 0) == 0) return "R\u00e8gle le volume de l'OST personnalis\u00e9.";
    if (langs.rfind("de", 0) == 0) return "Stellt die Lautst\u00e4rke des eigenen OST ein.";
    if (langs.rfind("it", 0) == 0) return "Regola il volume dell'OST personalizzato.";
    return "Adjusts the volume of the custom OST.";
}

const char* ensure_ost_label_key() {
    static const char* kOstKey = "MOSL_OstVolume";
    if (locale_table_ready() && locale_find_key(kOstKey) >= 0) return kOstKey;
    // When the generated idlist mod is unavailable (OST disabled while accepting a peer track), reuse an unused
    // PS3-era category key and its tooltip key ("<key>T") in the live localization table.
    static const char* kFallbackKey = "MOP_Ranking";
    static const char* kFallbackTipKey = "MOP_RankingT";
    static std::atomic<bool> patched{false};
    if (locale_table_ready()) {
        if (!patched.exchange(true)) {
            const bool ok = patch_locale_keys(&kFallbackKey, 1, ost_volume_label());
            const bool tip_ok = patch_locale_keys(&kFallbackTipKey, 1, ost_volume_tip());
            ::nx::log("ost: volume label key fallback '%s'+/'T' -> %s (%s/%s)", kFallbackKey, ost_volume_label(),
                      ok ? "patched" : "failed", tip_ok ? "patched" : "failed");
        }
    }
    return kFallbackKey;
}

void add_ost_row(uint64_t screen, uint64_t global_rows) {
    if (!g_ost_rows) {
        g_ost_rows = nx::kernel_alloc(uint64_t(kVanillaRowCount + 1) * kRowStride, 16);
        if (!g_ost_rows) return;
    }
    if (!g_canonical_rows) {
        g_canonical_rows = nx::kernel_alloc(uint64_t(kVanillaRowCount) * kRowStride, 16);
        if (!g_canonical_rows) return;
    }
    if (!screen || !global_rows) return;
    auto row_at = [&](uint64_t base, int i) { return base + uint64_t(i) * kRowStride; };
    // Build the display-order array: native sliders 0..4, the new OST slider at 5, then native rows 5..11.
    for (int i = 0; i < 5; i++) std::memcpy(reinterpret_cast<void*>(row_at(g_ost_rows, i)),
                                           reinterpret_cast<const void*>(row_at(global_rows, i)), size_t(kRowStride));
    for (int i = 5; i < kVanillaRowCount; i++)
        std::memcpy(reinterpret_cast<void*>(row_at(g_ost_rows, i + 1)),
                    reinterpret_cast<const void*>(row_at(global_rows, i)), size_t(kRowStride));
    const uint64_t row = row_at(g_ost_rows, kOstRowIndex);
    // Start from the Master Volume slider row: same native widget flags, style and empty dynamic string.
    std::memcpy(reinterpret_cast<void*>(row), reinterpret_cast<const void*>(g_ost_rows), size_t(kRowStride));
    const char* key = ensure_ost_label_key();
    std::memset(reinterpret_cast<void*>(row + 0x14), 0, 64);
    std::strncpy(reinterpret_cast<char*>(row + 0x14), key, 63);
    const int vol = current_volume();
    nx::st<int32_t>(row + 0x04, vol);
    nx::st<int32_t>(row + 0x54, kDefaultOstVolume);  // reset-to-default value
    nx::st<int32_t>(row + 0x58, 100);                 // max
    nx::st<int32_t>(row + 0x5c, 0);                   // min
    // Rebuild the circular up/down links and row indices for all 13 display entries.
    for (int i = 0; i < kVanillaRowCount + 1; i++) {
        const uint64_t r = row_at(g_ost_rows, i);
        const int prev = (i + kVanillaRowCount) % (kVanillaRowCount + 1);
        const int next = (i + 1) % (kVanillaRowCount + 1);
        nx::st<int32_t>(r + 0x60, i);
        nx::st<int32_t>(r + 0x6c, prev);
        nx::st<int32_t>(r + 0x70, next);
    }
    nx::st<uint64_t>(screen + 0x150, g_ost_rows);
    nx::st<uint32_t>(screen + 0x158, uint32_t(kVanillaRowCount + 1));
    nx::st<uint32_t>(screen + 0x08, nx::ld<uint32_t>(screen + 0x08) | 2u);
    if (!g_ost_row_logged.exchange(true))
        ::nx::log("ost: Sound & Language OST volume row added (value %d%%, key %s)", vol, key);
}

void hook_sound_enter(CPU& c) {
    const uint64_t screen = c.x[0];
    const uint64_t global_rows = g_main_base ? nx::ld<uint64_t>(g_main_base + kOffGlobalRowsPtr) : 0;
    const bool want = playback_wanted();
    if (screen && global_rows && want) {
        if (nx::ld<uint64_t>(screen + 0x150) == g_ost_rows) {
            nx::st<uint64_t>(screen + 0x150, global_rows);
            nx::st<uint32_t>(screen + 0x158, uint32_t(kVanillaRowCount));
        }
    }
    if (g_orig_screen_enter) call(c, g_orig_screen_enter);
    if (screen && global_rows && want) add_ost_row(screen, global_rows);
}

void hook_option_changed(CPU& c) {
    const uint64_t screen = c.x[0];
    const uint32_t index = uint32_t(c.x[1]);
    const uint64_t rows = screen ? nx::ld<uint64_t>(screen + 0x150) : 0;
    if (screen && rows == g_ost_rows) {
        if (index == uint32_t(kOstRowIndex)) {
            const int val = nx::ld<int32_t>(g_ost_rows + uint64_t(kOstRowIndex) * kRowStride + 0x04);
            set_user_volume(val, true);
            c.x[0] = 0;
            return;
        }
        if (index > uint32_t(kOstRowIndex) && index <= uint32_t(kOstRowIndex + 5) && g_orig_screen_changed) {
            // Native rows 5..9 moved down by one in display order: call the original callback with its own index
            // and a rows pointer shifted by one so it reads the moved row's value and applies the right setting.
            nx::st<uint64_t>(screen + 0x150, g_ost_rows + kRowStride);
            c.x[1] = index - 1;
            call(c, g_orig_screen_changed);
            c.x[1] = index;
            nx::st<uint64_t>(screen + 0x150, rows);
            return;
        }
    }
    if (g_orig_screen_changed) call(c, g_orig_screen_changed);
}

void hook_confirm(CPU& c) {
    const uint64_t screen = c.x[0];
    const uint32_t cursor = screen ? nx::ld<uint32_t>(screen + 0x15c) : 0;
    const uint64_t rows = screen ? nx::ld<uint64_t>(screen + 0x150) : 0;
    if (!screen || rows != g_ost_rows) {
        if (g_orig_screen_confirm) call(c, g_orig_screen_confirm);
        return;
    }
    // Native actions that inspect the cursor: 5 (MainMenuBGM preview), 10 (Default), 11 (Exit). In display order
    // they sit at 6, 11 and 12 because the OST slider is at 5.
    if (cursor == uint32_t(kOstRowIndex)) {
        c.x[0] = 0;
        return;
    }
    if (cursor == uint32_t(kOstRowIndex + 1)) {  // native MainMenuBGM row
        nx::st<uint64_t>(screen + 0x150, g_ost_rows + kRowStride);
        nx::st<uint32_t>(screen + 0x15c, uint32_t(kOstRowIndex));
        if (g_orig_screen_confirm) call(c, g_orig_screen_confirm);
        nx::st<uint32_t>(screen + 0x15c, cursor);
        nx::st<uint64_t>(screen + 0x150, rows);
        return;
    }
    if (cursor == 11) {  // native Default row: original writes native-order rows 0..9 into the rows pointer
        auto row_at = [&](uint64_t base, int i) { return base + uint64_t(i) * kRowStride; };
        for (int i = 0; i < 5; i++)
            std::memcpy(reinterpret_cast<void*>(row_at(g_canonical_rows, i)),
                        reinterpret_cast<const void*>(row_at(g_ost_rows, i)), size_t(kRowStride));
        for (int i = 5; i < kVanillaRowCount; i++)
            std::memcpy(reinterpret_cast<void*>(row_at(g_canonical_rows, i)),
                        reinterpret_cast<const void*>(row_at(g_ost_rows, i + 1)), size_t(kRowStride));
        nx::st<uint64_t>(screen + 0x150, g_canonical_rows);
        nx::st<uint32_t>(screen + 0x15c, 10);
        if (g_orig_screen_confirm) call(c, g_orig_screen_confirm);
        for (int i = 0; i < 5; i++)
            std::memcpy(reinterpret_cast<void*>(row_at(g_ost_rows, i)),
                        reinterpret_cast<const void*>(row_at(g_canonical_rows, i)), size_t(kRowStride));
        for (int i = 5; i < kVanillaRowCount; i++)
            std::memcpy(reinterpret_cast<void*>(row_at(g_ost_rows, i + 1)),
                        reinterpret_cast<const void*>(row_at(g_canonical_rows, i)), size_t(kRowStride));
        nx::st<int32_t>(row_at(g_ost_rows, kOstRowIndex) + 0x04, kDefaultOstVolume);
        set_user_volume(kDefaultOstVolume, true);
        nx::st<uint32_t>(screen + 0x15c, cursor);
        nx::st<uint64_t>(screen + 0x150, rows);
        return;
    }
    if (cursor == 12) {  // native Exit row
        nx::st<uint32_t>(screen + 0x15c, 11);
        if (g_orig_screen_confirm) call(c, g_orig_screen_confirm);
        nx::st<uint32_t>(screen + 0x15c, cursor);
        return;
    }
    if (g_orig_screen_confirm) call(c, g_orig_screen_confirm);
}

}  // namespace

size_t slot_count() { return kSlotCount; }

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

void install_game_hooks(uint64_t main_base) {
    if (!main_base) return;
    g_main_base = main_base;
    static std::once_flag once;
    std::call_once(once, [main_base] {
        // P4AU 1.0.0 vtable methods of the Sound & Language option screen: entry/refresh (slot 0), option value
        // changed (slot 14, called after slider edits) and confirm/reset (slot 2). Hooking the vtable entries works
        // in both recompiled builds and native NCE (Android).
        g_orig_screen_enter = nx::hook_function(main_base + 0x27aa84ull, hook_sound_enter);
        g_orig_screen_changed = nx::hook_function(main_base + 0x27ac64ull, hook_option_changed);
        g_orig_screen_confirm = nx::hook_function(main_base + 0x27ae48ull, hook_confirm);
        if (!g_orig_screen_enter || !g_orig_screen_changed || !g_orig_screen_confirm)
            ::nx::log("ost: Sound & Language menu hooks incomplete (%llx/%llx/%llx)",
                      (unsigned long long)g_orig_screen_enter, (unsigned long long)g_orig_screen_changed,
                      (unsigned long long)g_orig_screen_confirm);
    });
}

bool mix_into(int32_t* stereo, int frames) {
    if (!playback_wanted() || !stereo || frames <= 0) return false;
    const uint64_t now = now_ns();
    const uint64_t last = g_music_last_ns.load(std::memory_order_relaxed);
    const uint64_t jingle_last = g_jingle_last_ns.load(std::memory_order_relaxed);
    const bool jingle = jingle_last && now - jingle_last < 350'000'000ull;
    const bool active = !jingle && last && now - last < 350'000'000ull &&
                        g_player_ready.load(std::memory_order_relaxed);
    Player& p = player();
    bool mixed = false;
    {
        std::lock_guard lk(p.m);
        ensure_started(p);
        if (!active || !p.ready() || !g_player_ready.load(std::memory_order_relaxed)) {
            if (p.was_active) {
                // Music stopped, decoder paused or the instant-kill jingle took over: pause the track and fade in
                // again from where it stopped if the custom music comes back.
                p.fade = 0.0f;
                p.was_active = false;
            }
            return false;
        }
        if (!p.was_active) {
            p.was_active = true;
            p.fade = 0.0f;
            ::nx::log("ost: music decoder %lld -> custom OST '%s' (vol %d%%, gain %.3f)",
                      (long long)g_music_decoder.load(), p.current ? p.current->name.c_str() : "?", current_volume(),
                      current_gain());
        }
        const float volume = current_gain();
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
    init();
    std::lock_guard lk(g_dec_m);
    g_decs[id] = DecState{};
}

void on_opus_decoder_closed(uint64_t id) {
    {
        std::lock_guard lk(g_dec_m);
        g_decs.erase(id);
    }
    std::lock_guard lk(g_bgm_m);
    g_decoder_bgm.erase(id);
}

void note_opus_packet(uint64_t id, const uint8_t* data, size_t size) {
    if (!data || size == 0 || size > 65535) return;
    const uint64_t h = fnv64(data, size);
    BgmInfo info;
    std::lock_guard lk(g_bgm_m);
    auto it = g_bgm_sigs.find(BgmSigKey{uint32_t(size), h});
    if (it != g_bgm_sigs.end()) {
        auto pit = g_bgm_pacs.find(it->second);
        if (pit != g_bgm_pacs.end()) info = pit->second;
    }
    g_decoder_bgm[id] = info;
}

bool custom_track_available(int slot) {
    if (slot < 0) return false;
    Player& p = player();
    std::lock_guard lk(p.m);
    if (p.peer_present && p.peer_slot == slot && p.peer_bytes) return true;
    return enabled() && size_t(slot) < p.playlist.size() && !p.failed.count(p.playlist[size_t(slot)]);
}

bool on_opus_decoded(uint64_t id, int channels, int samples) {
    (void)channels;
    (void)samples;
    init();
    if (g_locale_dirty.load(std::memory_order_relaxed)) apply_locale_pending();
    const uint64_t now = now_ns();
    bool is_selected = false;
    int64_t selected = -1;
    int64_t changed_to = -1;
    int my_slot = -1;
    std::set<uint64_t> jingle_decs;
    {
        std::lock_guard lk(g_bgm_m);
        for (const auto& [did, info] : g_decoder_bgm)
            if (info.jingle) {
                jingle_decs.insert(did);
                if (did == id) g_jingle_last_ns.store(now, std::memory_order_relaxed);
            }
        auto mit = g_decoder_bgm.find(id);
        if (mit != g_decoder_bgm.end() && mit->second.matched && !mit->second.jingle && mit->second.slot >= 0)
            my_slot = mit->second.slot;
    }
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
            if (jingle_decs.count(did)) continue;  // short cut-in jingles never replace the music stream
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
                changed_to = selected;
                uint64_t last_log = g_last_music_log.exchange(now, std::memory_order_relaxed);
                if (!last_log || now - last_log > 500'000'000ull)
                    ::nx::log("ost: music decoder candidate %lld", (long long)selected);
            }
        } else if (now - g_music_last_ns.load(std::memory_order_relaxed) > 350'000'000ull) {
            g_music_decoder.store(-1, std::memory_order_relaxed);
        }
        is_selected = selected >= 0 && selected == int64_t(id);
    }
    if (changed_to >= 0) on_music_decoder_changed(changed_to);
    if (!playback_wanted()) return false;
    // Mute the original stream as soon as this decoder's BGM signature maps to a slot that actually has a custom
    // track, even before the decoder becomes the selected music stream (no original snippet while it decodes).
    if (my_slot >= 0 && custom_track_available(my_slot)) {
        // The game can recreate its BGM decoder on the same slot when its native loop restarts. While the new
        // decoder accumulates the packets needed to be classified as the music stream (up to ~500 ms), the old
        // one stops decoding; without this keep-alive the 350 ms watchdog in mix_into() marked the OST inactive,
        // producing a ~0.4 s silence/fade every ~30 s. Refresh the watchdog as soon as the same active custom slot
        // decodes again; on_music_decoder_changed() will then update the decoder id without resetting the track.
        Player& p = player();
        std::lock_guard lk(p.m);
        if (p.active_slot == my_slot && p.current && p.current->slot == my_slot)
            g_music_last_ns.store(now, std::memory_order_relaxed);
        return true;
    }
    if (!is_selected) return false;
    if (g_player_ready.load(std::memory_order_relaxed)) return true;
    int selected_slot = -1;
    {
        std::lock_guard lk(g_bgm_m);
        auto dit = g_decoder_bgm.find(uint64_t(selected));
        if (dit != g_decoder_bgm.end() && dit->second.matched && !dit->second.jingle && dit->second.slot >= 0)
            selected_slot = dit->second.slot;
    }
    return selected_slot >= 0 && custom_track_available(selected_slot);
}

void note_bgm_file(const char* path) {
    if (!path) return;
    std::string pth(path);
    if (pth.find("sound/bgm/") == std::string::npos || !has_ext(pth, ".pac")) return;
    const std::string base = basename_of(pth);
    register_bgm_pac(base);
    const int slot = slot_for_pac(base);
    {
        std::lock_guard lk(g_bgm_m);
        g_bgm_file_ns.store(now_ns(), std::memory_order_relaxed);
        auto pit = g_bgm_pacs.find(lower_ascii(base));
        g_last_bgm.pac = base;
        g_last_bgm.slot = slot;
        g_last_bgm.matched = pit != g_bgm_pacs.end() && pit->second.matched;
        g_last_bgm.jingle = pit != g_bgm_pacs.end() ? pit->second.jingle : is_jingle_bgm(lower_ascii(base));
    }
    ::nx::log("ost: game opened BGM %s", base.c_str());
    if (playback_wanted()) init();
    if (slot >= 0) {
        Player& p = player();
        std::lock_guard lk(p.m);
        if (p.selected_slot != slot) {
            p.selected_slot = slot;
            p.cv.notify_all();
        }
    }
}

TrackInfo current_track() {
    TrackInfo info;
    if (!playback_wanted()) return info;
    Player& p = player();
    std::lock_guard lk(p.m);
    ensure_started(p);
    if (p.peer_present && p.peer_bytes && (p.selected_slot < 0 || p.peer_slot == p.selected_slot)) {
        info.valid = true;
        info.name = p.peer_name;
        std::memcpy(info.sha256, p.peer_sha, 32);
        info.size = p.peer_size;
        info.bytes = p.peer_bytes;
        info.slot = p.peer_slot;
        return info;
    }
    if (enabled() && p.selected_slot >= 0 && size_t(p.selected_slot) < kSlotCount) {
        const ShareInfo& si = p.shared[p.selected_slot];
        if (si.valid && si.bytes) {
            info.valid = true;
            info.name = si.name;
            std::memcpy(info.sha256, si.sha256, 32);
            info.size = si.size;
            info.bytes = si.bytes;
            info.slot = p.selected_slot;
        }
    }
    return info;
}

void use_peer_track(const std::string& name, std::shared_ptr<const std::vector<uint8_t>> bytes, int slot) {
    if (!bytes || bytes->empty()) return;
    const std::string label = track_display_name(name.empty() ? "peer-track" : name);
    g_peer_used.store(true, std::memory_order_relaxed);
    uint8_t sha[32];
    nxi::sha256(bytes->data(), bytes->size(), sha);
    Player& p = player();
    int used_slot = slot;
    {
        std::lock_guard lk(p.m);
        ensure_started(p);
        if (used_slot < 0) used_slot = p.selected_slot;
        if (used_slot < 0) used_slot = 0;
        if (used_slot >= int(kSlotCount)) used_slot = -1;
        p.peer_present = true;
        p.peer_bytes = bytes;
        p.peer_size = uint32_t(bytes->size());
        std::memcpy(p.peer_sha, sha, 32);
        p.peer_name = label;
        p.peer_slot = used_slot;
        p.peer_gen++;
        p.peer_decode_failed = false;
        p.was_active = false;
        p.fade = 0.0f;
        update_ready(p);
        p.cv.notify_all();
        ::nx::log("ost: adopting peer track '%s' for slot %d (%zu bytes)", p.peer_name.c_str(), used_slot,
                  bytes->size());
    }
    if (used_slot >= 0) set_locale_slot(used_slot, label);
}

void note_peer_meta(const std::string& name, int slot) {
    if (slot < 0 || slot >= int(kSlotCount)) return;
    set_locale_slot(slot, track_display_name(name.empty() ? "peer-track" : name));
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
        const std::string patched = append_ost_labels_idlist(patch_idlist_utf16(raw, replacements), lang);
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
