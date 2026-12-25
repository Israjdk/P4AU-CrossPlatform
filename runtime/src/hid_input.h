// Per-player input for the npads the game reads (hle_hid.cpp).
// Player k is npad id k (No1, No2); a connected player reports the full-key style.
//
// Sources of player 1: the host pads (XInput pad 0 + keyboard on Windows; game controllers + touch on Android),
// the NX_INPUT frame lane and the NX_INPUT_SCRIPT wall-clock lane. Player 2: XInput pad 1 (Windows), the NX_INPUT_P2
// frame lane and the NX_INPUT_SCRIPT_P2 wall-clock lane. Player 2 is connected while one of those exists;
// NX_P2=1 / NX_P2=0 forces it on or off.
#pragma once

#include <cstdint>

#include "platform.h"

namespace nx::hid {

constexpr int kPlayers = 2;

bool connected(int player);  // whether the game sees the player's controller (player 1: always)

}  // namespace nx::hid
