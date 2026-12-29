// Thin adapter connecting Radical's SceGxm host to the standalone VitaRenderGxmOverlay addon.
#include "vren_overlay_gxm.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/log.h"
#include "gfx/device.h"
#include "gfx/gxm/gxm.h"

extern "C" void radical_vita_set_rear_triggers(bool enabled) __attribute__((weak));

#ifdef RADICAL_HAS_VREN_GXM_OVERLAY
#include <vren_gxm_overlay.h>
#endif

namespace radical::vren_overlay {

namespace {

std::string g_ini_path;
std::string g_game_title = "VitaRender";
bool g_initialized = false;
int g_host_vsync = -1;
uint64_t g_prev_draws = 0;
uint64_t g_prev_scenes = 0;
uint32_t g_ram_total_mb = 365u;

int g_pending_cheat_action = 0;
bool g_cheat_place_anywhere = false;
bool g_opt_rear_triggers = false;
std::string g_game_opts_ini;

void load_game_options() {
    g_opt_rear_triggers = false;
    if (g_game_opts_ini.empty()) return;
    if (std::FILE* f = std::fopen(g_game_opts_ini.c_str(), "r")) {
        char line[128];
        while (std::fgets(line, sizeof(line), f)) {
            char k[64];
            int v = 0;
            if (std::sscanf(line, "%63[^=]=%d", k, &v) == 2) {
                if (std::strcmp(k, "rear_triggers") == 0) g_opt_rear_triggers = (v != 0);
            }
        }
        std::fclose(f);
    }
    if (radical_vita_set_rear_triggers) radical_vita_set_rear_triggers(g_opt_rear_triggers);
}

void save_game_options() {
    if (g_game_opts_ini.empty()) return;
    if (std::FILE* f = std::fopen(g_game_opts_ini.c_str(), "w")) {
        std::fprintf(f, "rear_triggers=%d\n", g_opt_rear_triggers ? 1 : 0);
        std::fclose(f);
    }
}

#ifdef RADICAL_HAS_VREN_GXM_OVERLAY

void cb_set_vsync(int mode, void*) {
    g_host_vsync = mode;
    gfx::gxm::set_vsync_override(mode);
}

void cb_get_stats(VrenGxmOverlayStats* out, void*) {
    if (!out) return;
    const gfx::gxm::MemoryStats ms = gfx::gxm::memory_stats();
    const gfx::gxm::FreeMemory fm = gfx::gxm::free_memory();
    out->frame_draws = (ms.draws >= g_prev_draws) ? uint32_t(ms.draws - g_prev_draws) : 0u;
    out->frame_scenes = (ms.scenes >= g_prev_scenes) ? uint32_t(ms.scenes - g_prev_scenes) : 0u;
    g_prev_draws = ms.draws;
    g_prev_scenes = ms.scenes;
    out->vp_count = uint32_t(ms.vertex_programs);
    out->fp_count = uint32_t(ms.fragment_programs);

    const float os_free_mb = float(fm.kernel_user) / (1024.0f * 1024.0f);
    if (uint32_t(os_free_mb) > g_ram_total_mb) g_ram_total_mb = uint32_t(os_free_mb);
    out->ram_used_mb = std::max(0.0f, float(g_ram_total_mb) - os_free_mb);
    out->os_free_mb = os_free_mb;
    out->sys_vram_tot_mb = 128u;
    out->sys_ram_tot_mb = g_ram_total_mb;

    const float cdram_kernel_used = std::max(0.0f, 128.0f - float(fm.kernel_cdram) / (1024.0f * 1024.0f));
    out->vram_used_mb = std::max(float(ms.cdram.used) / (1024.0f * 1024.0f), cdram_kernel_used);
    out->tex_mb = float(ms.textures) / (1024.0f * 1024.0f);
    out->buf_mb = float(ms.buffers) / (1024.0f * 1024.0f);
}

const void* cb_get_backbuffer_rgba(uint32_t* out_w, uint32_t* out_h, uint32_t* out_stride_px, void*) {
    return gfx::gxm::front_buffer_rgba(out_w, out_h, out_stride_px);
}

void cb_splash_begin(void*) {
    gfx::gxm::begin_backbuffer_scene();
}

void cb_splash_end(bool wait_vblank, void* user) {
    gfx::gxm::forget_state_for_tests();
    if (auto* dev = static_cast<gfx::Device*>(user)) {
        dev->present(wait_vblank ? 1 : 0);
    }
}

void cb_cheat_normal(void*) {
    g_pending_cheat_action = 1;
    vrenGxmOverlaySetToast("Completing level (Normal Star)...");
}

void cb_cheat_dark(void*) {
    g_pending_cheat_action = 2;
    vrenGxmOverlaySetToast("Completing level (Dark Star)...");
}

void cb_cheat_place_changed(void*) {
    vrenGxmOverlaySetToast(g_cheat_place_anywhere ? "Place Anywhere: ON" : "Place Anywhere: OFF");
}

void cb_cheat_stickers(void*) {
    g_pending_cheat_action = 3;
    vrenGxmOverlaySetToast("Unlocked all stickers!");
}

void cb_opt_rear_triggers_changed(void*) {
    if (radical_vita_set_rear_triggers) radical_vita_set_rear_triggers(g_opt_rear_triggers);
    save_game_options();
    vrenGxmOverlaySetToast(g_opt_rear_triggers ? "Rear Touch L2/R2: ON" : "Rear Touch L2/R2: OFF");
}

void cb_reset_defaults(void*) {
    g_cheat_place_anywhere = false;
    g_opt_rear_triggers = false;
    if (radical_vita_set_rear_triggers) radical_vita_set_rear_triggers(false);
    save_game_options();
}

bool ensure_init(gfx::Device* dev) {
    if (g_initialized) return true;
    auto* ctx = static_cast<SceGxmContext*>(gfx::gxm::context_for_tests());
    auto* patcher = static_cast<SceGxmShaderPatcher*>(gfx::gxm::shader_patcher());
    if (!dev || !ctx || !patcher) return false;

    VrenGxmOverlayConfig cfg;
    vrenGxmOverlayDefaultConfig(&cfg);
    cfg.gxm_ctx = ctx;
    cfg.patcher = patcher;
    cfg.width = 960u;
    cfg.height = 544u;
    cfg.msaa_mode = SCE_GXM_MULTISAMPLE_NONE;
    cfg.game_title = g_game_title.c_str();
    cfg.ini_path = g_ini_path.empty() ? nullptr : g_ini_path.c_str();
    cfg.theme_color_rgb = 0xB692F6u;
    cfg.set_vsync = cb_set_vsync;
    cfg.get_stats = cb_get_stats;
    cfg.splash_begin_frame = cb_splash_begin;
    cfg.splash_end_frame = cb_splash_end;
    cfg.get_backbuffer_rgba = cb_get_backbuffer_rgba;
    cfg.user_data = dev;

    if (!vrenGxmOverlayInit(&cfg)) return false;

    vrenGxmOverlayRegisterOptionSection("Controls");
    vrenGxmOverlayRegisterOptionBool("Rear Touch L2 / R2", &g_opt_rear_triggers, cb_opt_rear_triggers_changed, nullptr);

    vrenGxmOverlayRegisterCheatSection("Level");
    vrenGxmOverlayRegisterCheatAction("Complete Level (Normal Star)", cb_cheat_normal, nullptr);
    vrenGxmOverlayRegisterCheatAction("Complete Level (Dark Star)", cb_cheat_dark, nullptr);
    vrenGxmOverlayRegisterCheatBool("Place Anywhere", &g_cheat_place_anywhere, cb_cheat_place_changed, nullptr);
    vrenGxmOverlayRegisterCheatAction("Unlock Stickers", cb_cheat_stickers, nullptr);
    vrenGxmOverlayAddResetDefaultsCallback(cb_reset_defaults, nullptr);

    if (radical_vita_set_rear_triggers) radical_vita_set_rear_triggers(g_opt_rear_triggers);

    g_initialized = true;
    RLOG("vren", "VitaRenderGxmOverlay initialized (title=%s)", g_game_title.c_str());
    return true;
}

#endif

}  // namespace

void init(const std::string& ini_path, const std::string& game_title) {
    g_ini_path = ini_path;
    if (!game_title.empty()) g_game_title = game_title;
    const size_t slash = ini_path.find_last_of("/\\");
    g_game_opts_ini = (slash != std::string::npos) ? (ini_path.substr(0, slash + 1) + "game_options.ini") : "game_options.ini";
    load_game_options();
}

void run_splash(gfx::Device* dev) {
#ifdef RADICAL_HAS_VREN_GXM_OVERLAY
    if (!ensure_init(dev)) return;
    gfx::gxm::set_vsync_override(1);
    vrenGxmOverlayRunSplash();
    const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const gfx::Viewport vp{0, 0, 960, 544};
    for (int i = 0; i < 2; ++i) {
        dev->set_render_target(nullptr, nullptr);
        dev->set_viewport(vp);
        dev->clear(true, black, false, 1.0f, false, 0);
        dev->present(1);
    }
    gfx::gxm::finish_for_tests();
    gfx::gxm::set_vsync_override(g_host_vsync);
#else
    (void)dev;
#endif
}

void draw(gfx::Device* dev) {
#ifdef RADICAL_HAS_VREN_GXM_OVERLAY
    if (!ensure_init(dev)) return;
    vrenGxmOverlayDraw();
    gfx::gxm::forget_state_for_tests();
#else
    (void)dev;
#endif
}

void shutdown() {
#ifdef RADICAL_HAS_VREN_GXM_OVERLAY
    if (g_initialized) {
        vrenGxmOverlayShutdown();
        g_initialized = false;
    }
#endif
}

}  // namespace radical::vren_overlay

extern "C" bool radical_vita_overlay_blocking_input() {
#ifdef RADICAL_HAS_VREN_GXM_OVERLAY
    return vrenGxmOverlayIsInputBlocked();
#else
    return false;
#endif
}

extern "C" bool radical_vita_overlay_blocking_touch() {
#ifdef RADICAL_HAS_VREN_GXM_OVERLAY
    return vrenGxmOverlayIsTouchBlocked();
#else
    return false;
#endif
}

extern "C" int radical_vita_poll_cheat_action() {
    const int a = radical::vren_overlay::g_pending_cheat_action;
    radical::vren_overlay::g_pending_cheat_action = 0;
    return a;
}

extern "C" bool radical_vita_get_cheat_flag(int id) {
    return (id == 0) ? radical::vren_overlay::g_cheat_place_anywhere : false;
}

extern "C" void radical_vita_set_cheat_flag(int id, bool value) {
    if (id == 0) radical::vren_overlay::g_cheat_place_anywhere = value;
}
