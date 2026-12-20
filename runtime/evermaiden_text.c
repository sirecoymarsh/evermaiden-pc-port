// v0 CText owns the guest's logical layout and the writable CSurfaceNX that contains its glyphs.
#include "evermaiden_text.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pc.h"
#include "hle.h"  // (fix4 H-05: RT_ON_RESET)

#ifndef MAIN_BASE
#define MAIN_BASE UINT64_C(0x7000000000)
#endif

extern void renderer_get_scale(float *sx, float *sy);
extern void em_voice_text_gone(uint64_t object);

typedef struct TextView {
    uint64_t object;
    bool enlarged, fit_dialogue, dense, canvas_ready;
    struct TextView *next;
} TextView;

static atomic_flag views_lock = ATOMIC_FLAG_INIT;
static TextView *views;

static void lock_views(void) {
    while (atomic_flag_test_and_set_explicit(&views_lock, memory_order_acquire)) {}
}

static void unlock_views(void) {
    atomic_flag_clear_explicit(&views_lock, memory_order_release);
}

// (fix4 H-05) A reboot (review-mode switch) wipes guest memory without running the CText destructors, so the views
// of the last boot would stay listed under addresses the next boot reuses. Runs after every guest thread stopped.
RT_ON_RESET(text_views_reset) {
    lock_views();
    TextView *v = views;
    views = NULL;
    unlock_views();
    while (v) {
        TextView *n = v->next;
        free(v);
        v = n;
    }
}

static TextView *find_view(uint64_t object) {
    for (TextView *it = views; it; it = it->next)
        if (it->object == object)
            return it;
    return NULL;
}

static bool body_caller(uint64_t lr) {
    switch (lr - MAIN_BASE) {
    case 0x4e9be8:
    case 0x4e9d60:
    case 0x4e9ef8:
    case 0x4ea9a0:
        return true;
    default:
        return false;
    }
}

static int32_t enlarge(int32_t value) {
    int64_t scaled = (int64_t)value * 5;
    return (int32_t)((scaled + (scaled < 0 ? -2 : 2)) / 4);
}

static bool is_dense_glyph(uint64_t glyph) {
    uint64_t owner = LD64(glyph + 0xe0);
    lock_views();
    const TextView *entry = find_view(owner);
    bool yes = entry && entry->dense && entry->canvas_ready;
    unlock_views();
    return yes;
}

static bool uses_gaiji(uint64_t object) {
    // A gaiji directive selects a stored bitmap whose dimensions are part of its filename.
    // Preserve the complete original surface for text containing these custom symbols.
    uint64_t str = object + 0x100;
    uint8_t tag = LD8(str);
    const char *bytes = (const char *)(uintptr_t)((tag & 1) ? LD64(str + 16) : str + 1);
    size_t length = (tag & 1) ? (size_t)LD64(str + 8) : tag >> 1;
    for (size_t i = 1; i < length; ++i)
        if (bytes[i - 1] == '@' && (bytes[i] == 'g' || bytes[i] == 'G'))
            return true;
    return false;
}

void evermaiden_text_layout(Cpu *c) {
    // The constructor saved its caller at [x29+8] before reusing x30.
    uint64_t object = c->x[19];
    uint64_t caller = LD64(c->x[29] + 8);
    bool body = body_caller(caller);
    bool history = caller == MAIN_BASE + 0x514724;
    if (!body && !history && caller != MAIN_BASE + 0x4eab38)
        return;
    bool enlarged = (body || history) && g_pc.text_scale == 125;
    bool dense = false;
    if (g_pc.hd_text) {
        float sx, sy;
        renderer_get_scale(&sx, &sy);
        dense = sy > 1.0f && !uses_gaiji(object);
    }
    int32_t width = (int32_t)LD32(object + 0x210);
    int32_t height = (int32_t)LD32(object + 0x214);
    if (enlarged || dense) {
        TextView *view = malloc(sizeof(*view));
        if (!view)
            return;
        *view = (TextView){.object=object, .enlarged=enlarged, .fit_dialogue=body && enlarged, .dense=dense};
        lock_views();
        view->next = views;
        views = view;
        unlock_views();
    }
    if (enlarged) {
        ST32(object + 0x210, enlarge(width));
        ST32(object + 0x214, enlarge(height));
        ST32(object + 0x1b8, enlarge((int32_t)LD32(object + 0x1b8)));
        ST32(object + 0x1bc, enlarge((int32_t)LD32(object + 0x1bc)));
    }
    if (getenv("EVERMAIDEN_TEXT_TRACE")) {
        static atomic_uint emitted;
        if (atomic_fetch_add_explicit(&emitted, 1, memory_order_relaxed) < 20)
            fprintf(stderr, "[text-layout] caller=+%llx size=%dx%d -> %dx%d wrap=%d role=%x density=%d\n",
                    (unsigned long long)(caller - MAIN_BASE), width, height,
                    (int32_t)LD32(object + 0x210), (int32_t)LD32(object + 0x214),
                    (int32_t)LD32(object + 0x1c8), LD32(object + 0x1a4), dense ? 2 : 1);
    }
}

void evermaiden_text_destroy(Cpu *c) {
    em_voice_text_gone(c->x[0]);
    lock_views();
    for (TextView **link = &views; *link; link = &(*link)->next) {
        if ((*link)->object == c->x[0]) {
            TextView *entry = *link;
            *link = entry->next;
            unlock_views();
            free(entry);
            return;
        }
    }
    unlock_views();
}

void evermaiden_text_ruby(Cpu *c, unsigned first_register, unsigned count) {
    lock_views();
    const TextView *entry = find_view(c->x[19]);
    bool enabled = entry && entry->enlarged;
    unlock_views();
    if (enabled)
        for (unsigned i = first_register; i < first_register + count; ++i)
            c->x[i] = (uint32_t)enlarge((int32_t)c->x[i]);
}

typedef struct {
    int top, bottom, shift;
    bool present;
} TextRow;

static void fit_body_top(Cpu *c) {
    uint64_t object = c->x[19];
    int origin = (int32_t)LD32(object + 0x4c);
    int top = origin;
    uint64_t first = LD64(object + 0xe0), end = LD64(object + 0xe8);
    for (uint64_t at = first; at < end; at += 8) {
        uint64_t glyph = LD64(at);
        if (LD32(glyph + 0x130) == 0) {
            int y = (int32_t)LD32(glyph + 0x4c);
            if (y < top) top = y;
        }
    }
    if (top < origin && !LD64(object + 8)) {
        // The 125% ruby can start above the original CText source surface. Its CChar already
        // has the correct screen coordinate. Grow the fresh canvas upward, keeping the bottom
        // and all glyph origins fixed. An existing surface may contain previously painted text.
        ST32(object + 0x4c, top);
        c->x[2] = (uint32_t)((int32_t)c->x[2] + origin - top);
        if (getenv("EVERMAIDEN_TEXT_TRACE"))
            fprintf(stderr, "[text-top] origin=%d first-top=%d added=%d\n", origin, top, origin-top);
    }
}

static void fit_body_height(Cpu *c) {
    uint64_t obj = c->x[19];
    int y = (int32_t)LD32(obj + 0x4c), height = (int32_t)c->x[2];
    // Include the original transparent margin in the proof that the last glyph fits.
    const int safe_bottom = 1072;
    int excess = y + height - safe_bottom;
    if (excess <= 0 || y <= 0)
        return;
    uint64_t first = LD64(obj + 0xe0), end = LD64(obj + 0xe8);
    if (end <= first)
        return;
    unsigned last = 0;
    for (uint64_t at=first; at<end; at+=8) {
        unsigned row = LD32(LD64(at) + 0x130);
        if (row > last) last = row;
    }
    // A row may be empty due to an explicit line break.
    if (last >= 1080) return;
    TextRow *rows = calloc((size_t)last + 1, sizeof(*rows));
    if (!rows) return;
    unsigned last_painted = 0;
    for (uint64_t at=first; at<end; at+=8) {
        uint64_t glyph=LD64(at);
        unsigned line=LD32(glyph + 0x130);
        TextRow *row = &rows[line];
        int top=(int32_t)LD32(glyph + 0x4c);
        int bottom=top+(int32_t)LD32(glyph + 0x64);
        if (!row->present || row->top > top) row->top=top;
        if (!row->present || row->bottom < bottom) row->bottom=bottom;
        row->present=true;
        if (LD8(glyph + 0x13d) && line > last_painted) last_painted=line;
    }
    int compressed=0;
    for (unsigned i=1;i<=last;++i) {
        // Keep four logical pixels below the lower glyph, including the native ruby on the next row.
        int slack=rows[i].top-rows[i-1].bottom-4;
        if (i>last_painted && rows[i].present && rows[i-1].present && slack>0 && excess>0) {
            int remaining=(int)(last-i+1);
            int take=(excess+remaining-1)/remaining;
            if (take>slack) take=slack;
            compressed+=take;
            excess-=take;
        }
        rows[i].shift=compressed;
    }
    // A whole-object move preserves all coordinates already painted on an earlier surface.
    int move=excess<y ? excess : y;
    if (compressed || move) {
        ST32(obj + 0x4c, y-move);
        ST32(obj + 0x1d0, (int32_t)LD32(obj + 0x1d0)-move-compressed);
        ST32(obj + 0x1d4, (int32_t)LD32(obj + 0x1d4)-move-compressed);
        for (uint64_t at=first;at<end;at+=8) {
            uint64_t glyph=LD64(at);
            ST32(glyph+0x4c,(int32_t)LD32(glyph+0x4c)-move-rows[LD32(glyph+0x130)].shift);
        }
        c->x[2]=(uint32_t)(height-compressed);
        if (getenv("EVERMAIDEN_TEXT_TRACE"))
            fprintf(stderr,"[text-fit] rows=%u line-gaps=-%d anchor=-%d bottom=%d\n",
                    last+1,compressed,move,y-move+height-compressed);
    }
    free(rows);
}

void evermaiden_text_canvas(Cpu *c) {
    uint64_t object = c->x[19];
    lock_views();
    TextView *entry = find_view(object);
    if (entry && entry->dense && !entry->canvas_ready) {
        // Author-provided external characters can also originate in a decorated label.
        // Check the original CChar class before committing the first surface to this density.
        uint64_t it = LD64(object + 0xe0), end = LD64(object + 0xe8);
        for (; it < end; it += 8)
            if (LD8(LD64(it) + 0x13c)) {
                entry->dense = false;
                break;
            }
        entry->canvas_ready = true;
    }
    bool dense = entry && entry->dense;
    bool fit_dialogue = entry && entry->fit_dialogue;
    unlock_views();
    if (fit_dialogue) {
        fit_body_top(c);
        fit_body_height(c);
    }
    if (dense) {
        c->x[1] = (uint32_t)c->x[1] * 2u;
        c->x[2] = (uint32_t)c->x[2] * 2u;
        if (getenv("EVERMAIDEN_TEXT_TRACE")) {
            static atomic_uint emitted;
            if (atomic_fetch_add_explicit(&emitted, 1, memory_order_relaxed) < 12)
                fprintf(stderr, "[text-canvas] native=%ux%u\n",(unsigned)c->x[1],(unsigned)c->x[2]);
        }
    }
}

void evermaiden_text_vector(Cpu *c) {
    if (!is_dense_glyph(c->x[19]))
        return;
    // SIMD arguments are floats in the low 32 bits. The game reads them before calling
    // nn::fontll::ScalableFontEngine::SetScale and acquiring the outline-derived glyph mask.
    for (unsigned i = 0; i != 2; ++i) {
        float pixels;
        memcpy(&pixels, &c->v[i], sizeof(pixels));
        pixels *= 2.0f;
        memcpy(&c->v[i], &pixels, sizeof(pixels));
    }
    if (getenv("EVERMAIDEN_TEXT_TRACE")) {
        static atomic_uint emitted;
        if (atomic_fetch_add_explicit(&emitted, 1, memory_order_relaxed) < 24) {
            float w, h;
            memcpy(&w, &c->v[0], sizeof(w));
            memcpy(&h, &c->v[1], sizeof(h));
            fprintf(stderr, "[text-vector] request=%.0fx%.0f\n",(double)w,(double)h);
        }
    }
}

void evermaiden_text_pixel(Cpu *c, unsigned reg) {
    // After the original subtraction of the parent origin and addition of the glyph's offset.
    if (is_dense_glyph(c->x[19]))
        c->x[reg] = (uint32_t)c->x[reg] * 2u;
}

void evermaiden_text_extent(Cpu *c) {
    // Keep an enclosing logical rectangle for odd-sized physical glyph masks.
    if (is_dense_glyph(c->x[19])) {
        uint32_t pixels = (uint32_t)c->x[8];
        c->x[8] = pixels / 2u + (pixels & 1u);
    }
}

void evermaiden_text_sample(Cpu *c) {
    // Both callers give CSurfaceNX a temporary source rectangle on their own stack.
    // Its blit already derived x2 (logical destination) before dispatching with x3 (source).
    uint64_t caller = LD64(c->x[29] + 8) - MAIN_BASE;
    if (caller != 0x5c5840 && caller != 0x4bbe00)
        return;
    lock_views();
    bool dense = false;
    for (const TextView *it = views; it; it = it->next) {
        if (it->dense && it->canvas_ready && LD64(it->object + 8) == c->x[0]) {
            dense = true;
            break;
        }
    }
    unlock_views();
    if (dense) {
        for (unsigned i = 0; i < 4; ++i) {
            uintptr_t slot = c->x[3] + i * sizeof(float);
            float pixel;
            memcpy(&pixel, (void *)slot, sizeof(pixel));
            pixel *= 2.0f;
            memcpy((void *)slot, &pixel, sizeof(pixel));
        }
    }
}

