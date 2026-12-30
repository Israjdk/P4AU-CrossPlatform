// Unit test of the configurable keyboard map (runtime/src/keymap.cpp): the historical defaults, the keymap.txt round
// trip, and the rules for assigning/unbinding a key. Run by ctest (NX_TESTS=ON).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "keymap.h"
#include "platform.h"

using namespace nx;
using namespace nx::plat;  // kA..kDown, kStickMax

static int failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                   \
        }                                                                 \
    } while (0)

int main() {
    // Defaults: exactly the layout platform_linux.cpp had hardcoded before keymap.txt existed.
    keymap_reset_defaults();
    CHECK(keymap_bind_for(44).bit == kA);   // Space
    CHECK(keymap_bind_for(225).bit == kB);  // Left Shift
    CHECK(keymap_bind_for(229).bit == kB);  // Right Shift
    KeyBind w = keymap_bind_for(26);        // W
    CHECK(w.bit == kUp && w.axis == 2 && w.value == kStickMax);
    KeyBind left = keymap_bind_for(80);     // Left arrow
    CHECK(left.bit == kLeft && left.axis == 1 && left.value == -kStickMax);
    KeyAction a;
    CHECK(key_action_from_bind(key_action_bind(KeyAction::StickLeft), &a) && a == KeyAction::StickLeft);
    CHECK(!key_action_from_bind(KeyBind{}, &a));
    // L3 / R3 (stick click) are rebindable actions too, with their own pad bits and stable file names.
    CHECK(key_action_bind(KeyAction::StickL).bit == kStickL);
    CHECK(key_action_bind(KeyAction::StickR).bit == kStickR);
    CHECK(key_action_from_bind(key_action_bind(KeyAction::StickL), &a) && a == KeyAction::StickL);
    CHECK(key_action_from_bind(key_action_bind(KeyAction::StickR), &a) && a == KeyAction::StickR);
    CHECK(std::string(key_action_name(KeyAction::StickL)) == "L3");
    CHECK(std::string(key_action_name(KeyAction::StickR)) == "R3");

    // Save and load: every entry survives the file round trip, in order.
    auto path = std::filesystem::temp_directory_path() / "p4au_keymap_test.txt";
    CHECK(keymap_save(path.string()));
    auto before = keymap_entries();
    CHECK(!before.empty());
    keymap_reset_defaults();
    keymap_assign(KeyAction::A, 27);
    CHECK(keymap_load(path.string()));
    auto after = keymap_entries();
    CHECK(after.size() == before.size());
    for (size_t i = 0; i < after.size() && i < before.size(); i++) {
        CHECK(after[i].scancode == before[i].scancode);
        CHECK(after[i].bind == before[i].bind);
    }

    // A key assigned to another action moves: no scancode does two things.
    keymap_reset_defaults();
    keymap_assign(KeyAction::B, 27);  // X
    CHECK(keymap_bind_for(27).bit == kB);
    keymap_assign(KeyAction::A, 27);
    CHECK(keymap_bind_for(27).bit == kA);
    int matches = 0;
    for (const KeyEntry& e : keymap_entries()) matches += e.scancode == 27;
    CHECK(matches == 1);
    // Rebinding replaces the action's own keys: Space no longer means A once A is X.
    CHECK(keymap_bind_for(44).empty());

    // Unbinding an action removes its keys only (both Shifts go, Space stays A).
    keymap_reset_defaults();
    keymap_unbind(KeyAction::B);
    CHECK(keymap_bind_for(225).empty());
    CHECK(keymap_bind_for(229).empty());
    CHECK(keymap_bind_for(44).bit == kA);

    // A missing file keeps the map that is in use.
    keymap_reset_defaults();
    auto missing = std::filesystem::temp_directory_path() / "p4au_keymap_missing.txt";
    std::error_code ec;
    std::filesystem::remove(missing, ec);
    CHECK(!keymap_load(missing.string()));

    // The settings file's names round trip; unknown names are refused.
    uint32_t sc = 0;
    CHECK(key_scancode_parse("LSHIFT", &sc) && sc == 225);
    CHECK(key_scancode_parse("SPACE", &sc) && sc == 44);
    CHECK(!key_scancode_parse("NOTAKEY", &sc));
    CHECK(std::string(key_scancode_name(44)) == "SPACE");
    CHECK(std::string(key_scancode_display(225)) == "Left Shift");
    CHECK(key_scancode_windows_vk(44) == 0x20);
    CHECK(key_scancode_windows_vk(225) == 0xA0);
    CHECK(key_scancode_from_windows_vk(0x20) == 44);
    CHECK(key_scancode_from_windows_vk(0xA0) == 225);

    // Keyboard macros: one key presses several actions at once; trigger keys are owned by one binding.
    macro_reset_defaults();
    CHECK(macro_entries().size() == size_t(kMacroSlotCount));
    CHECK(!macro_set(-1, 10, key_action_bit(KeyAction::A)));
    CHECK(!macro_set(0, 0, key_action_bit(KeyAction::A)));
    CHECK(!macro_set(0, 10, 0));
    CHECK(!macro_set(0, 10, key_action_bit(KeyAction::StickLeft)));  // stick axes are not macro actions
    const uint32_t ab = key_action_bit(KeyAction::A) | key_action_bit(KeyAction::B);
    CHECK(macro_set(0, 10, ab));
    CHECK(macro_entry(0).scancode == 10);
    CHECK(macro_entry(0).actions == ab);
    CHECK(macro_actions_for_scancode(10) == ab);
    KeyEffect effect = keymap_effect_for(10);
    CHECK(effect.buttons == (kA | kB));
    CHECK(effect.lx == 0 && effect.ly == 0);

    // A macro steals its trigger key from keymap.txt and from another macro; rebinding an action clears it.
    keymap_reset_defaults();
    CHECK(macro_set(1, 44, ab));  // Space was A
    CHECK(keymap_bind_for(44).empty());
    CHECK(keymap_effect_for(44).buttons == (kA | kB));
    keymap_assign(KeyAction::A, 44);
    CHECK(macro_entry(1).scancode == 0);
    CHECK(keymap_bind_for(44).bit == kA);
    CHECK(macro_set(0, 10, key_action_bit(KeyAction::A) | key_action_bit(KeyAction::X)));
    const uint32_t bdownr = key_action_bit(KeyAction::B) | key_action_bit(KeyAction::Down) |
                            key_action_bit(KeyAction::StickR);
    CHECK(macro_set(2, 10, bdownr));
    CHECK(macro_entry(0).scancode == 0);
    CHECK(macro_entry(2).scancode == 10);
    effect = keymap_effect_for(10);
    CHECK(effect.buttons == (kB | kDown | kStickR));
    CHECK(effect.ly == -kStickMax);  // Down also pushes the left stick
    CHECK(macro_entry(2).actions == bdownr);

    // Macro file round trip and load conflict with the keyboard defaults.
    auto macpath = std::filesystem::temp_directory_path() / "p4au_macros_test.txt";
    CHECK(macro_save(macpath.string()));
    macro_reset_defaults();
    CHECK(macro_entry(2).scancode == 0);
    CHECK(macro_load(macpath.string()));
    CHECK(macro_entry(2).scancode == 10);
    CHECK(macro_entry(2).actions == bdownr);
    {
        std::ofstream f(macpath, std::ios::trunc);
        f << "# macro on Space (default A)\n1=SPACE:A+B\n";
    }
    keymap_reset_defaults();
    CHECK(keymap_bind_for(44).bit == kA);
    CHECK(macro_load(macpath.string()));
    CHECK(keymap_bind_for(44).empty());
    CHECK(keymap_effect_for(44).buttons == (kA | kB));
    keymap_reset_defaults();  // restoring defaults takes the default keys back
    CHECK(macro_entry(0).scancode == 0);
    CHECK(keymap_bind_for(44).bit == kA);
    macro_reset_defaults();
    std::filesystem::remove(macpath, ec);

    // Controller map: defaults, stealing a physical control from another action, save/load round trip.
    gamepad_reset_defaults();
    CHECK(gamepad_binding(KeyAction::A) == PadControl::A);
    CHECK(gamepad_binding(KeyAction::ZL) == PadControl::ZL);
    CHECK(gamepad_binding(KeyAction::StickLeft) == PadControl::Count);
    KeyBind gb;
    CHECK(gamepad_bind_for_control(PadControl::B, &gb) && gb == key_action_bind(KeyAction::B));
    CHECK(gamepad_assign(KeyAction::A, PadControl::B));
    CHECK(gamepad_binding(KeyAction::A) == PadControl::B);
    CHECK(gamepad_binding(KeyAction::B) == PadControl::Count);
    CHECK(gamepad_bind_for_control(PadControl::B, &gb) && gb == key_action_bind(KeyAction::A));
    CHECK(!gamepad_assign(KeyAction::Count, PadControl::A));
    auto padpath = std::filesystem::temp_directory_path() / "p4au_gamepad_test.txt";
    CHECK(gamepad_save(padpath.string()));
    gamepad_reset_defaults();
    CHECK(gamepad_load(padpath.string()));
    CHECK(gamepad_binding(KeyAction::A) == PadControl::B);
    CHECK(gamepad_binding(KeyAction::B) == PadControl::Count);

    // Player slot routing and the complete keymap/gamepad/controls file set.
    controls_reset_defaults();
    CHECK(gamepad_slot() == 2);
    CHECK(keyboard_slot() == 1);
    set_gamepad_slot(1);
    CHECK(gamepad_slot() == 1);
    CHECK(keyboard_slot() == 2);
    auto root = std::filesystem::temp_directory_path() / "p4au_controls_test";
    std::filesystem::create_directories(root, ec);
    keymap_assign(KeyAction::A, 19);  // P
    CHECK(macro_set(3, 10, ab));      // G = A+B
    CHECK(gamepad_assign(KeyAction::X, PadControl::Y));
    uint64_t gen = controls_generation();
    CHECK(controls_save(root.string()));
    CHECK(controls_generation() >= gen);
    controls_reset_defaults();
    CHECK(gamepad_slot() == 2);
    CHECK(keymap_bind_for(19).empty());
    CHECK(macro_entry(3).scancode == 0);
    controls_load(root.string());
    CHECK(gamepad_slot() == 1);
    CHECK(keyboard_slot() == 2);
    CHECK(keymap_bind_for(19).bit == kA);
    CHECK(macro_entry(3).scancode == 10);
    CHECK(macro_entry(3).actions == ab);
    CHECK(gamepad_binding(KeyAction::X) == PadControl::Y);
    std::filesystem::remove_all(root, ec);
    std::filesystem::remove(padpath, ec);
    std::filesystem::remove(path, ec);
    if (failures) {
        std::fprintf(stderr, "keymap: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("keymap: all checks passed\n");
    return 0;
}
