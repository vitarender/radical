// Native PS Vita system on-screen keyboard (SceImeDialog) bridge for Radical.Vita icalls.
#pragma once

#include <string>

namespace radical::input::vita_keyboard {

// Opens the PS Vita system keyboard. Returns false if unavailable (non-Vita) or already open.
bool open(const std::string& title_utf8, const std::string& initial_utf8, int max_len);

// Polls the active keyboard dialog:
//   -2 = idle (not open)
//    0 = running (still waiting for user)
//    1 = submitted (out_utf8 contains entered text)
//   -1 = canceled or failed
int poll(std::string& out_utf8);

// True while the PS Vita system keyboard dialog is active on screen.
bool is_open();

}  // namespace radical::input::vita_keyboard
