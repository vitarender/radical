// Native PS Vita SceImeDialog implementation (no-op stubs on non-Vita hosts).
#include "input/vita_keyboard.h"

#include <algorithm>
#include <cstring>

#include "core/log.h"
#include "input/input.h"

#ifdef __vita__
#include <psp2/common_dialog.h>
#include <psp2/ime_dialog.h>

#include "gfx/gxm/gxm.h"
#endif

namespace radical::input::vita_keyboard {

#ifdef __vita__
namespace {

bool g_open = false;
SceWChar16 g_title[64] = {};
SceWChar16 g_initial[SCE_IME_DIALOG_MAX_TEXT_LENGTH + 1] = {};
SceWChar16 g_result[SCE_IME_DIALOG_MAX_TEXT_LENGTH + 1] = {};

void utf8_to_utf16(const std::string& src, SceWChar16* dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return;
    size_t out = 0;
    const unsigned char* s = reinterpret_cast<const unsigned char*>(src.data());
    const size_t n = src.size();
    for (size_t i = 0; i < n && out + 1 < dst_cap;) {
        uint32_t cp = 0;
        unsigned char c = s[i];
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((c & 0x1Fu) << 6) | (s[i + 1] & 0x3Fu);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((c & 0x0Fu) << 12) | ((s[i + 1] & 0x3Fu) << 6) | (s[i + 2] & 0x3Fu);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((c & 0x07u) << 18) | ((s[i + 1] & 0x3Fu) << 12) | ((s[i + 2] & 0x3Fu) << 6) | (s[i + 3] & 0x3Fu);
            i += 4;
        } else {
            i += 1;
            continue;
        }
        if (cp <= 0xFFFFu) {
            dst[out++] = SceWChar16(cp);
        } else if (out + 2 < dst_cap) {
            cp -= 0x10000u;
            dst[out++] = SceWChar16(0xD800u + (cp >> 10));
            dst[out++] = SceWChar16(0xDC00u + (cp & 0x3FFu));
        }
    }
    dst[out] = 0;
}

std::string utf16_to_utf8(const SceWChar16* src) {
    std::string out;
    if (!src) return out;
    for (size_t i = 0; src[i] != 0; i++) {
        uint32_t cp = src[i];
        if (cp >= 0xD800u && cp <= 0xDBFFu && src[i + 1] >= 0xDC00u && src[i + 1] <= 0xDFFFu) {
            cp = 0x10000u + ((cp - 0xD800u) << 10) + (src[i + 1] - 0xDC00u);
            i++;
        }
        if (cp < 0x80u) {
            out.push_back(char(cp));
        } else if (cp < 0x800u) {
            out.push_back(char(0xC0u | (cp >> 6)));
            out.push_back(char(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(char(0xE0u | (cp >> 12)));
            out.push_back(char(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(char(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(char(0xF0u | (cp >> 18)));
            out.push_back(char(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(char(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(char(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

}  // namespace

bool open(const std::string& title_utf8, const std::string& initial_utf8, int max_len) {
    if (g_open) return true;
    std::memset(g_title, 0, sizeof g_title);
    std::memset(g_initial, 0, sizeof g_initial);
    std::memset(g_result, 0, sizeof g_result);
    utf8_to_utf16(title_utf8.empty() ? "Enter Text" : title_utf8, g_title, sizeof(g_title) / sizeof(g_title[0]));
    utf8_to_utf16(initial_utf8, g_initial, sizeof(g_initial) / sizeof(g_initial[0]));

    SceImeDialogParam param;
    sceImeDialogParamInit(&param);
    param.supportedLanguages = 0;
    param.languagesForced = SCE_FALSE;
    param.type = SCE_IME_TYPE_DEFAULT;
    param.option = 0;
    param.dialogMode = SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL;
    param.textBoxMode = SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR;
    param.title = g_title;
    param.maxTextLength = SceUInt32(std::clamp(max_len, 1, int(SCE_IME_DIALOG_MAX_TEXT_LENGTH)));
    param.initialText = g_initial;
    param.inputTextBuffer = g_result;

    gfx::gxm::set_common_dialog_active(true);
    const int rc = sceImeDialogInit(&param);
    if (rc < 0) {
        gfx::gxm::set_common_dialog_active(false);
        RWARN("ime", "sceImeDialogInit failed: 0x%08x", unsigned(rc));
        return false;
    }
    release_all();
    g_open = true;
    RLOG("ime", "opened PS Vita system keyboard (max_len=%d)", int(param.maxTextLength));
    return true;
}

int poll(std::string& out_utf8) {
    out_utf8.clear();
    if (!g_open) return -2;
    const SceCommonDialogStatus st = sceImeDialogGetStatus();
    if (st == SCE_COMMON_DIALOG_STATUS_RUNNING) return 0;

    int ret = -1;
    if (st == SCE_COMMON_DIALOG_STATUS_FINISHED) {
        SceImeDialogResult res{};
        sceImeDialogGetResult(&res);
        if (res.result == SCE_COMMON_DIALOG_RESULT_OK && res.button != SCE_IME_DIALOG_BUTTON_CLOSE) {
            out_utf8 = utf16_to_utf8(g_result);
            ret = 1;
        }
        sceImeDialogTerm();
    } else if (st == SCE_COMMON_DIALOG_STATUS_NONE) {
        ret = -1;
    }
    gfx::gxm::set_common_dialog_active(false);
    g_open = false;
    release_all();
    RLOG("ime", "closed PS Vita system keyboard (rc=%d, len=%zu)", ret, out_utf8.size());
    return ret;
}

bool is_open() { return g_open; }

#else

bool open(const std::string&, const std::string&, int) { return false; }
int poll(std::string& out_utf8) {
    out_utf8.clear();
    return -2;
}
bool is_open() { return false; }

#endif

}  // namespace radical::input::vita_keyboard
