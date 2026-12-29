// The Vita's input devices: the built-in pad through sceCtrl and the front touch panel through
// sceTouch, in Unity's PSP2 layout (the one InControl's PS Vita profile and the T2D port read):
//
//   joystick 1 "PS Vita", always attached
//   buttons  0 Cross, 1 Circle, 2 Square, 3 Triangle, 4 L, 5 R, 6 Select, 7 Start,
//            8 D-pad up, 9 right, 10 down, 11 left
//   axes     0, 1 left stick (x right, y down); 3, 4 right stick; 5, 6 the D-pad (x right, y up)
//
// The front panel is Unity's touch screen (960x544 pixels, origin bottom-left): each contact,
// by its SceTouchReport id, is a finger in Input.touches. The mouse is simulated from touches as
// Unity does (input.h: touch_contact).
//
// The rear panel (SCE_TOUCH_PORT_BACK, when available — absent on PSTV) is tracked separately in
// normalized [0, 1] coordinates (origin bottom-left: x=0 left, y=0 bottom) and exposed through
// Radical.Input without simulating the mouse or mixing into Input.touches.
#include <psp2/ctrl.h>
#include <psp2/touch.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>

#include "core/log.h"
#include "input/devices.h"
#include "input/input.h"
#include "input/vita_keyboard.h"

extern "C" bool radical_vita_overlay_blocking_input() __attribute__((weak));
extern "C" bool radical_vita_overlay_blocking_touch() __attribute__((weak));

namespace radical::input {

namespace {

bool g_ready = false;
bool g_back_ready = false;
SceTouchPanelInfo g_panel{};
SceTouchPanelInfo g_back_panel{};
struct Contact {
    int id;
    float x, y;
};
struct ContactList {
    Contact items[SCE_TOUCH_MAX_REPORT];
    unsigned count = 0;
};
ContactList g_contacts;       // the front panel's contacts at the previous poll
ContactList g_back_contacts;  // the rear panel's contacts at the previous poll

enum class Pad { Vita, Ds4, Xbox };
int g_slot = 1;
Pad g_pad = Pad::Vita;
bool g_rear_l2 = false, g_rear_r2 = false;
bool g_rear_triggers = true;
bool g_rear_triggers_overridden = false;
bool g_rear_armed = false;
int g_raw_dpad_y = 0;
uint32_t g_raw_buttons = 0;
constexpr unsigned kRealButtons = SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_SQUARE | SCE_CTRL_TRIANGLE |
                                  SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START | SCE_CTRL_SELECT |
                                  SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT;

const char* pad_name() {
    return g_pad == Pad::Ds4 ? "Wireless Controller"
         : g_pad == Pad::Xbox ? "Controller (XBOX One For Windows)"
         : "PS Vita";
}

void choose_pad() {
    const char* e = std::getenv("RADICAL_VITA_PAD");
    const std::string v = e ? e : "";
    g_pad = v == "ds4" ? Pad::Ds4 : v == "xbox" ? Pad::Xbox : Pad::Vita;
    if (const char* sl = std::getenv("RADICAL_VITA_PAD_SLOT"); sl && *sl) {
        const int n = std::atoi(sl);
        if (n >= 1 && n <= 8) g_slot = n;
    }
    if (!g_rear_triggers_overridden) {
        const char* rt = std::getenv("RADICAL_VITA_REAR_TRIGGERS");
        g_rear_triggers = !(rt && *rt == '0');
    }
}

void update_touch_contacts(ContactList& prev, const Contact* now, unsigned now_count,
                           void (*report)(int, bool, float, float)) {
    now_count = std::min<unsigned>(now_count, SCE_TOUCH_MAX_REPORT);
    // Lifted contacts first, then the ones down (new, or moved).
    for (unsigned i = 0; i < prev.count; i++) {
        const Contact& c = prev.items[i];
        bool still = false;
        for (unsigned j = 0; j < now_count; j++) {
            if (now[j].id == c.id) {
                still = true;
                break;
            }
        }
        if (!still) report(c.id, false, c.x, c.y);
    }
    for (unsigned i = 0; i < now_count; i++) {
        report(now[i].id, true, now[i].x, now[i].y);
        prev.items[i] = now[i];
    }
    prev.count = now_count;
}

// A stick byte (0..255, 128 centre) to -1..1 with a small dead zone the hardware needs.
float stick(uint8_t v) {
    constexpr float kDead = 0.16f;
    float f = (float(v) - 127.5f) / 127.5f;
    if (std::fabs(f) < kDead) return 0.0f;
    f = (f - (f < 0 ? -kDead : kDead)) / (1.0f - kDead);
    return f < -1 ? -1.0f : f > 1 ? 1.0f : f;
}

bool valid_panel_bounds(const SceTouchPanelInfo& p) {
    return int(p.maxAaX) > int(p.minAaX) && int(p.maxAaY) > int(p.minAaY);
}

}  // namespace

void start_devices() {
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    sceTouchGetPanelInfo(SCE_TOUCH_PORT_FRONT, &g_panel);
    g_ready = true;
    RLOG("input", "PS Vita pad as joystick %d '%s'; front touch panel %dx%d as the touch screen (mouse simulated)",
         g_slot, pad_name(),
         int(g_panel.maxAaX) - int(g_panel.minAaX), int(g_panel.maxAaY) - int(g_panel.minAaY));

    SceTouchPanelInfo back_info{};
    const int info_rc = sceTouchGetPanelInfo(SCE_TOUCH_PORT_BACK, &back_info);
    if (info_rc >= 0 && valid_panel_bounds(back_info)) {
        const int back_rc = sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
        if (back_rc >= 0) {
            g_back_panel = back_info;
            g_back_ready = true;
            set_back_touch_supported(true);
            RLOG("input", "PS Vita back touch panel %dx%d (X %d..%d, Y %d..%d) enabled",
                 int(g_back_panel.maxAaX) - int(g_back_panel.minAaX),
                 int(g_back_panel.maxAaY) - int(g_back_panel.minAaY),
                 int(g_back_panel.minAaX), int(g_back_panel.maxAaX),
                 int(g_back_panel.minAaY), int(g_back_panel.maxAaY));
        } else {
            g_back_ready = false;
            set_back_touch_supported(false);
            RLOG("input", "PS Vita back touch panel sampling failed (0x%08x)", unsigned(back_rc));
        }
    } else {
        g_back_ready = false;
        set_back_touch_supported(false);
        RLOG("input", "PS Vita back touch panel unavailable (panel info rc 0x%08x, X %d..%d, Y %d..%d)",
             unsigned(info_rc), int(back_info.minAaX), int(back_info.maxAaX),
             int(back_info.minAaY), int(back_info.maxAaY));
    }
}

void platform_init() {
    choose_pad();
    joystick_connect(g_slot, pad_name());
    mouse_present(true);
    set_touch_supported(true);
    if (script_active()) {
        SceTouchPanelInfo back_info{};
        if (sceTouchGetPanelInfo(SCE_TOUCH_PORT_BACK, &back_info) >= 0 && valid_panel_bounds(back_info))
            set_back_touch_supported(true);
        RLOG("input", "PS Vita pad as joystick %d '%s', driven by the input script (pad/touch off until script end)",
             g_slot, pad_name());
        return;
    }
    start_devices();
}

void platform_script_ended() {
    joystick_connect(g_slot, pad_name());
    if (!g_ready) start_devices();
    else set_back_touch_supported(g_back_ready);
}

void platform_poll(int) {
    if (!g_ready) return;
    if (vita_keyboard::is_open() ||
        (radical_vita_overlay_blocking_input && radical_vita_overlay_blocking_input())) {
        // Keep game controls neutral while the PS Vita system keyboard or overlay menu is open.
        for (int b = 0; b < 12; b++) joystick_button(g_slot, b, false);
        for (int a = 0; a < 8; a++) joystick_axis(g_slot, a, (g_pad == Pad::Ds4 && (a == 3 || a == 4)) ? -1.0f : 0.0f);
        g_rear_l2 = false;
        g_rear_r2 = false;
        g_raw_dpad_y = 0;
        g_raw_buttons = 0;
        update_touch_contacts(g_contacts, nullptr, 0, touch_contact);
        if (g_back_ready) update_touch_contacts(g_back_contacts, nullptr, 0, back_touch_contact);
        return;
    }
    SceCtrlData pad{};
    if (sceCtrlPeekBufferPositive(0, &pad, 1) >= 0) {
        if (!g_rear_armed && (pad.buttons & kRealButtons) != 0) g_rear_armed = true;
        const auto on = [&](unsigned b) { return (pad.buttons & b) != 0; };
        const float dx = float(on(SCE_CTRL_RIGHT)) - float(on(SCE_CTRL_LEFT));
        const float dy = float(on(SCE_CTRL_UP)) - float(on(SCE_CTRL_DOWN));
        g_raw_dpad_y = on(SCE_CTRL_UP) ? 1 : (on(SCE_CTRL_DOWN) ? -1 : 0);
        g_raw_buttons = pad.buttons;
        if (g_pad == Pad::Ds4) {
            static const std::pair<unsigned, int> buttons[] = {
                {SCE_CTRL_SQUARE, 0}, {SCE_CTRL_CROSS, 1}, {SCE_CTRL_CIRCLE, 2}, {SCE_CTRL_TRIANGLE, 3},
                {SCE_CTRL_LTRIGGER, 4}, {SCE_CTRL_RTRIGGER, 5}, {SCE_CTRL_SELECT, 8}, {SCE_CTRL_START, 9},
            };
            for (auto& b : buttons) joystick_button(g_slot, b.second, on(b.first));
            joystick_button(g_slot, 6, g_rear_l2);
            joystick_button(g_slot, 7, g_rear_r2);
            joystick_axis(g_slot, 0, stick(pad.lx));
            joystick_axis(g_slot, 1, stick(pad.ly));
            joystick_axis(g_slot, 2, stick(pad.rx));
            joystick_axis(g_slot, 3, g_rear_l2 ? 1.0f : -1.0f);
            joystick_axis(g_slot, 4, g_rear_r2 ? 1.0f : -1.0f);
            joystick_axis(g_slot, 5, stick(pad.ry));
            joystick_axis(g_slot, 6, dx);
            joystick_axis(g_slot, 7, dy);
        } else if (g_pad == Pad::Xbox) {
            static const std::pair<unsigned, int> buttons[] = {
                {SCE_CTRL_CROSS, 0}, {SCE_CTRL_CIRCLE, 1}, {SCE_CTRL_SQUARE, 2}, {SCE_CTRL_TRIANGLE, 3},
                {SCE_CTRL_LTRIGGER, 4}, {SCE_CTRL_RTRIGGER, 5}, {SCE_CTRL_SELECT, 6}, {SCE_CTRL_START, 7},
            };
            for (auto& b : buttons) joystick_button(g_slot, b.second, on(b.first));
            const float lt = g_rear_l2 ? 1.0f : 0.0f, rt = g_rear_r2 ? 1.0f : 0.0f;
            joystick_axis(g_slot, 0, stick(pad.lx));
            joystick_axis(g_slot, 1, stick(pad.ly));
            joystick_axis(g_slot, 2, lt - rt);
            joystick_axis(g_slot, 3, stick(pad.rx));
            joystick_axis(g_slot, 4, stick(pad.ry));
            joystick_axis(g_slot, 5, dx);
            joystick_axis(g_slot, 6, dy);
            joystick_axis(g_slot, 8, lt);
            joystick_axis(g_slot, 9, rt);
        } else {
            static const std::pair<unsigned, int> buttons[] = {
                {SCE_CTRL_CROSS, 0}, {SCE_CTRL_CIRCLE, 1}, {SCE_CTRL_SQUARE, 2}, {SCE_CTRL_TRIANGLE, 3},
                {SCE_CTRL_LTRIGGER, 4}, {SCE_CTRL_RTRIGGER, 5}, {SCE_CTRL_SELECT, 6}, {SCE_CTRL_START, 7},
                {SCE_CTRL_UP, 8}, {SCE_CTRL_RIGHT, 9}, {SCE_CTRL_DOWN, 10}, {SCE_CTRL_LEFT, 11},
            };
            for (auto& b : buttons) joystick_button(g_slot, b.second, on(b.first));
            joystick_axis(g_slot, 0, stick(pad.lx));
            joystick_axis(g_slot, 1, stick(pad.ly));
            joystick_axis(g_slot, 3, stick(pad.rx));
            joystick_axis(g_slot, 4, stick(pad.ry));
            joystick_axis(g_slot, 5, dx);
            joystick_axis(g_slot, 6, dy);
        }
    }
    if (radical_vita_overlay_blocking_touch && radical_vita_overlay_blocking_touch()) {
        update_touch_contacts(g_contacts, nullptr, 0, touch_contact);
    } else {
        SceTouchData touch{};
        if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) >= 0) {
            float w = float(g_panel.maxAaX - g_panel.minAaX), h = float(g_panel.maxAaY - g_panel.minAaY);
            if (w <= 0 || h <= 0) {
                w = 1920;
                h = 1088;
            }
            Contact now[SCE_TOUCH_MAX_REPORT];
            const unsigned n = std::min<unsigned>(touch.reportNum, SCE_TOUCH_MAX_REPORT);
            for (unsigned i = 0; i < n; i++) {
                const SceTouchReport& r = touch.report[i];
                const float x = (float(r.x) - float(g_panel.minAaX)) / w * 960.0f;
                const float y = 544.0f - (float(r.y) - float(g_panel.minAaY)) / h * 544.0f;
                now[i] = {int(r.id), x, y};
            }
            update_touch_contacts(g_contacts, now, n, touch_contact);
        }
    }
    if (g_back_ready) {
        SceTouchData back{};
        if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &back, 1) >= 0) {
            const float min_x = float(g_back_panel.minAaX), min_y = float(g_back_panel.minAaY);
            const float w = float(g_back_panel.maxAaX) - min_x;
            const float h = float(g_back_panel.maxAaY) - min_y;
            if (w > 0.0f && h > 0.0f) {
                Contact now[SCE_TOUCH_MAX_REPORT];
                const unsigned n = std::min<unsigned>(back.reportNum, SCE_TOUCH_MAX_REPORT);
                bool l2 = false, r2 = false;
                for (unsigned i = 0; i < n; i++) {
                    const SceTouchReport& r = back.report[i];
                    const float x = std::clamp((float(r.x) - min_x) / w, 0.0f, 1.0f);
                    const float y = std::clamp(1.0f - (float(r.y) - min_y) / h, 0.0f, 1.0f);
                    now[i] = {int(r.id), x, y};
                    if (g_rear_triggers && g_rear_armed && y > 0.55f) {
                        if (x < 0.45f) l2 = true;
                        else if (x > 0.55f) r2 = true;
                    }
                }
                g_rear_l2 = l2;
                g_rear_r2 = r2;
                update_touch_contacts(g_back_contacts, now, n, back_touch_contact);
            }
        }
    }
}

bool post_key_message(int, bool) { return false; }
bool post_close_message() { return false; }
void platform_flush_messages() {}

}  // namespace radical::input

extern "C" int radical_vita_raw_dpad_y() {
    return radical::input::g_raw_dpad_y;
}

extern "C" uint32_t radical_vita_raw_buttons() {
    return radical::input::g_raw_buttons;
}

extern "C" void radical_vita_set_rear_triggers(bool enabled) {
    radical::input::g_rear_triggers_overridden = true;
    radical::input::g_rear_triggers = enabled;
    if (!enabled) {
        radical::input::g_rear_l2 = false;
        radical::input::g_rear_r2 = false;
    }
}

extern "C" bool radical_vita_get_rear_triggers() {
    return radical::input::g_rear_triggers;
}
