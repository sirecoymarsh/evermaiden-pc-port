// Software keyboard (a name entry, ...). On the Switch nn::swkbd::ShowKeyboard launches the keyboard
// library applet; our am service has no applets, so the game crashed. ShowKeyboard is replaced here: the overlay
// (runtime/ui/menu.mm menu_keyboard_run) asks for the text - typed directly with a keyboard, an on-screen keyboard
// with a controller - while this (game) thread keeps re-presenting the last frame.
#include <stdio.h>
#include <string.h>

#include "../hle.h"

// No text entry screen in the port yet: the game keeps the name it offered (its default).
static int menu_keyboard_run(const char *initial, int max_len, char *out, int cap) {
    (void)max_len;
    if (cap > 0) { strncpy(out, initial ? initial : "", (size_t)cap - 1); out[cap - 1] = 0; }
    return 0;
}

// nn::swkbd::ShowKeyboard(nn::swkbd::String *out, const nn::swkbd::ShowKeyboardArg &arg) -> nn::Result
// String = {void *ptr; size_t bufSize}
// ShowKeyboardArg (probed 2026-10-08 in another game's name entry): +0x3ac text max length, +0x3b0 min length, +0x3c0 / +0x3c4
// initial text offset / length (UTF-16) in the work buffer at +0x4d0. The game reads the answer as UTF-8.
HLE_FUNC("_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE", swkbd_show) {
    uint64_t out = c->x[0], arg = c->x[1];
    uint64_t ptr = LD64(out), size = LD64(out + 8);
    int max_len = (int)*(const int32_t *)(uintptr_t)(arg + 0x3ac);
    uint32_t off = *(const uint32_t *)(uintptr_t)(arg + 0x3c0), n = *(const uint32_t *)(uintptr_t)(arg + 0x3c4);
    uint64_t wb = LD64(arg + 0x4d0);
    // (fix4 M-14) The initial text as UTF-8 (the game reads the answer as UTF-8): a Japanese or Korean default name
    // came back as '?'s, cancelled or not.
    char initial[300] = "";
    size_t k = 0;
    for (uint32_t i = 0; wb && i < n; i++) {
        uint32_t ch = *(const uint16_t *)(uintptr_t)(wb + off + 2 * i);
        if (ch >= 0xD800 && ch < 0xDC00 && i + 1 < n) {
            uint32_t lo = *(const uint16_t *)(uintptr_t)(wb + off + 2 * (i + 1));
            if (lo >= 0xDC00 && lo < 0xE000) ch = 0x10000 + ((ch - 0xD800) << 10) + (lo - 0xDC00), i++;
        }
        if (ch >= 0xD800 && ch < 0xE000) ch = 0xFFFD;
        size_t m = ch < 0x80 ? 1 : ch < 0x800 ? 2 : ch < 0x10000 ? 3 : 4;
        if (k + m >= sizeof initial) break;
        if (m == 1) initial[k++] = (char)ch;
        else {
            initial[k++] = (char)(m == 2 ? 0xC0 | ch >> 6 : m == 3 ? 0xE0 | ch >> 12 : 0xF0 | ch >> 18);
            for (size_t j = m - 1; j > 0; j--) initial[k++] = (char)(0x80 | (ch >> (6 * (j - 1)) & 0x3F));
        }
        initial[k] = 0;
    }
    char text[300];
    int ok = menu_keyboard_run(initial, max_len, text, sizeof text);
    if (!ok) snprintf(text, sizeof text, "%s", initial);  // cancelled: keep what was there
    LOG("[swkbd] name entry (max %d, initial \"%s\"): %s \"%s\"\n", max_len, initial, ok ? "entered" : "cancelled", text);
    if (ptr && size) {
        memset((void *)(uintptr_t)ptr, 0, size);
        size_t len = strlen(text);
        while (len && (len >= size || ((unsigned char)text[len] & 0xC0) == 0x80)) len--;  // (whole characters only)
        memcpy((void *)(uintptr_t)ptr, text, len);
    }
    c->x[0] = 0;
}
