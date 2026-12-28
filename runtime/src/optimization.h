// Optimization mode (NX_OPTIMIZED=1): a bundle of lighter settings for PCs with weak or integrated GPUs.
// Turn it off (NX_OPTIMIZED=0) to tune the individual NX_* switches by hand.
#pragma once

#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#include <stdlib.h>
#endif

namespace nx::opt {

inline bool enabled() {
    const char* e = std::getenv("NX_OPTIMIZED");
    if (!e || !*e) return false;
    return std::strcmp(e, "0") != 0 && std::strcmp(e, "false") != 0 && std::strcmp(e, "off") != 0;
}

inline bool set_value(const char* key, const char* value) {
#ifdef _WIN32
    return _putenv_s(key, value) == 0;
#else
    return setenv(key, value, 1) == 0;
#endif
}

inline void apply() {
    if (!enabled()) return;
    set_value("NX_SCENE_SCALE", "0.5");    // 3D scene at half resolution, UI stays sharp
    set_value("NX_LOD_BIAS", "1");         // smaller mip levels: less texture bandwidth
    set_value("NX_DISABLE_BLOOM", "1");    // skip the bloom/blur chain
    set_value("NX_SHADOWS", "0");          // skip depth-only shadow map draws
    set_value("NX_FRAMESKIP", "1");        // when a frame is late, skip the next picture (game logic stays at 60 Hz)
    set_value("NX_SHOW_FPS", "0");         // no present-pass overlay
}

inline const char* summary() {
    return "NX_OPTIMIZED=1: scene 50%, LOD +1, bloom off, shadows off, frame skip auto, FPS overlay off";
}

}  // namespace nx::opt
