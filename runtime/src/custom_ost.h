// Custom OST: user MP3/WAV/HCA tracks from <data_root>/custom_ost (playlist.txt or every *.mp3 / *.wav / *.hca in
// it, sorted) mapped to selectable BGM slots while enabled. A generated localization mod renames them and the
// runtime plays the custom file when the game opens that slot, so they are selectable in Options -> Sound &
// Language -> Main Menu BGM and in the battle BGM selector. Original BGM files are never modified; disabling the
// OST restores the original titles/music. HCA files are decoded with clHCA keeping their loop chunk. Online, the
// same track id is announced to the peer and a peer missing it fetches the original file directly over the P2P UDP
// socket (custom_ost_net.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nx::ost {

bool enabled();
void init();
// Number of mapped BGM slots available for custom tracks (kSlots in custom_ost.cpp).
size_t slot_count();
// Hooks P4AU's Sound & Language screen (vtable methods, so it works in both recompiler and NCE builds) to add an
// "OST Volume" slider row in its native style. Call once after the main module is loaded (game::after_init).
void install_game_hooks(uint64_t main_base);
// Called before the game's RomFS mounts are scanned: maps custom tracks to unused BGM slots and generates a
// LayeredFS mod with the localized titles so they appear in the Main Menu BGM and battle BGM selectors.
void prepare_fs_mods();

// Adds the current custom track to a 5 ms stereo s32 mix frame (PCM16 range) while the game's music decoder is
// active and the custom track is ready. Returns true when custom samples were mixed (original music is muted).
bool mix_into(int32_t* stereo, int frames);

// hwopus tracking: P4AU decodes BGM and voices with nn::codec::HardwareOpusDecoder. The decoder that keeps decoding
// continuously is the music stream; while the custom track replaces it, its PCM is silenced (returns true).
void on_opus_decoder_open(uint64_t id);
void on_opus_decoder_closed(uint64_t id);
bool on_opus_decoded(uint64_t id, int channels, int samples);
// First Opus packet of a decoder (and after a reset): matched against the BGM .pac signatures opened by the game.
void note_opus_packet(uint64_t id, const uint8_t* data, size_t size);
// Called when the game opens a data/sound/bgm/*.pac file (records its signature and, for a mapped slot, the track
// selected to share with the peer).
void note_bgm_file(const char* path);

// Current track info for the P2P side, and a peer-provided track (already verified original MP3 bytes).
struct TrackInfo {
    bool valid = false;
    std::string name;
    uint8_t sha256[32] = {};
    uint32_t size = 0;
    std::shared_ptr<const std::vector<uint8_t>> bytes;
    int slot = -1;  // BGM slot index (kSlots)
};
TrackInfo current_track();
// Shows the peer's title in the game's localized BGM selectors right away (before the download finishes).
void note_peer_meta(const std::string& name, int slot);
void use_peer_track(const std::string& name, std::shared_ptr<const std::vector<uint8_t>> bytes, int slot);
// True when the peer track differs from the local default playlist (it stays for the session and is cached on disk).
bool using_peer_track();
// Persist a downloaded peer track under custom_ost/cache/<sha>.{mp3,wav,hca} (cached path or empty on failure).
std::string cache_peer_track(const uint8_t sha256[32], const std::vector<uint8_t>& bytes);

// Deterministic winner when two peers have different tracks: the one with the smaller SHA-256 wins.
bool sha256_less(const uint8_t a[32], const uint8_t b[32]);
void sha256_hex(const uint8_t digest[32], char out[65]);
bool sha256_bytes(const void* data, size_t size, uint8_t out[32]);

}  // namespace nx::ost
