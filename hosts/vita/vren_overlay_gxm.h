// VitaRender 3.0s 2D Engine Card splash and L+R+SELECT telemetry/options overlay over Radical's GXM device.
#pragma once

#include <string>

namespace radical::gfx {
class Device;
}

namespace radical::vren_overlay {

// Loads persisted overlay settings from `ini_path` and applies saved clock/vsync presets.
void init(const std::string& ini_path, const std::string& game_title);

// Plays the 3.0s VitaRender studio splash card + stereo QOA boot chime (if enabled in config).
void run_splash(gfx::Device* dev);

// Renders the active Performance HUD and/or L+R+SELECT in-game menu onto the current backbuffer scene.
void draw(gfx::Device* dev);

// Releases GPU resources before shutdown.
void shutdown();

}  // namespace radical::vren_overlay
