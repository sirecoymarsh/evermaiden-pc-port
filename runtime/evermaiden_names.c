// Original story keys stay in the script, save data and character tables.
#include "evermaiden_names.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pc.h"

typedef union {
    struct { unsigned char size_x2; char data[23]; } small;
    struct { uint64_t capacity, size; const char *data; } large;
} GuestString;

_Static_assert(sizeof(GuestString) == 24, "v0 guest libc++ string layout");

typedef struct {
    const char *source;
    size_t source_length;
    GuestString text;
} SpeakerName;

#define SHORT_NAME(jp, ko) {jp, sizeof(jp)-1, {.small = {2*(sizeof(ko)-1),ko}}}
#define LONG_NAME(jp, ko) {jp, sizeof(jp)-1, {.large = {((sizeof(ko)+15u)&~15u)|1u,sizeof(ko)-1,ko}}}

// The translated labels follow the fixed project name table. Exact keys preserve aliases and hidden names.
static const SpeakerName names[] = {
    SHORT_NAME("アルエット", "알루에트"),
    SHORT_NAME("キャナリー", "캐너리"),
    SHORT_NAME("ルク", "루크"),
    SHORT_NAME("パヴォーネ", "파보네"),
    SHORT_NAME("アヴェルラ", "아벨라"),
    SHORT_NAME("マコー", "마코"),
    SHORT_NAME("ロビン", "로빈"),
    SHORT_NAME("オルロ", "올로"),
    SHORT_NAME("アドラー", "아들러"),
    SHORT_NAME("私", "나"),
    SHORT_NAME("あの子", "그 아이"),
    SHORT_NAME("ふたり", "둘"),
    LONG_NAME("黒ダリアの乙女", "검은 달리아의 소녀"),
    SHORT_NAME("少女", "소녀"),
    SHORT_NAME("レン", "렌"),
    LONG_NAME("クレマチスの乙女", "클레마티스의 소녀"),
    SHORT_NAME("一般生徒Ｃ", "일반 학생C"),
    SHORT_NAME("ロネット", "로네트"),
    LONG_NAME("クレマチスの怪物", "클레마티스의 괴물"),
    SHORT_NAME("ひまわりの乙女", "해바라기의 소녀"),
    SHORT_NAME("一般生徒Ａ", "일반 학생A"),
    SHORT_NAME("一般生徒Ｂ", "일반 학생B"),
    SHORT_NAME("本を探す少女", "책을 찾는 소녀"),
    SHORT_NAME("生徒たち", "학생들"),
    SHORT_NAME("全員", "전원"),
    SHORT_NAME("少女の声Ａ", "소녀의 목소리A"),
    SHORT_NAME("少女の声Ｂ", "소녀의 목소리B"),
    SHORT_NAME("キャナリ", "캐너리"),
    LONG_NAME("小柄な少女", "몸집이 작은 소녀"),
    SHORT_NAME("見知らぬ少女", "낯선 소녀"),
    LONG_NAME("パヴォーネ、マコー、キャナリー、ロビン", "파보네·마코·캐너리·로빈"),
};

static bool story_names_enabled(void) {
    static atomic_int installed;
    if (!g_pc.korean_patch)
        return false;
    int known = atomic_load_explicit(&installed, memory_order_relaxed);
    if (known)
        return known > 0;
    char path[512];
    bool found = romfs_override("Script/scr1010.binu8", path, sizeof(path));
    atomic_store_explicit(&installed, found ? 1 : -1, memory_order_relaxed);
    return found;
}

static const GuestString *display_name(const GuestString *name, size_t *index) {
    if (!name)
        return NULL;
    bool is_long = (name->small.size_x2 & 1) != 0;
    size_t length = is_long ? name->large.size : name->small.size_x2 >> 1;
    if (!length || length > 255 || (!is_long && length > 22))
        return NULL;
    const char *data = is_long ? name->large.data : name->small.data;
    if (!data)
        return NULL;
    for (size_t i=0; i<sizeof(names)/sizeof(names[0]); ++i) {
        if (names[i].source_length == length && !memcmp(data, names[i].source, length)) {
            *index = i;
            return &names[i].text;
        }
    }
    return NULL;
}

void evermaiden_localize_speaker(Cpu *c) {
    if (!story_names_enabled())
        return;
    size_t index;
    // main+0x4e98d4 builds display objects after character discovery/save logic consumed the original.
    const GuestString *replacement = display_name((const GuestString *)(uintptr_t)c->x[3], &index);
    if (!replacement)
        return;
    c->x[3] = (uintptr_t)replacement;
    if (getenv("EVERMAIDEN_NAME_TRACE")) {
        static atomic_uint_fast32_t seen;
        uint_fast32_t bit = (uint_fast32_t)1u << index;
        if (!(atomic_fetch_or_explicit(&seen, bit, memory_order_relaxed) & bit))
            fprintf(stderr, "[name-display] story id=%zu lr=%llx\n", index,(unsigned long long)c->x[30]);
    }
}

void evermaiden_localize_backlog(Cpu *c) {
    // Only CBackLog's copy into a new CText. The stored row contains its original name and body.
    if (LD64(c->x[29] + 8) != UINT64_C(0x7000514724) || !story_names_enabled())
        return;
    const GuestString *source = (const GuestString *)(uintptr_t)c->x[1];
    if (!source) return;
    bool long_form = (source->small.size_x2 & 1) != 0;
    size_t length = long_form ? source->large.size : source->small.size_x2 >> 1;
    const char *bytes = long_form ? source->large.data : source->small.data;
    static const char opening[] = "【", closing[] = "】@n";
    size_t before = sizeof(opening) - 1, after = sizeof(closing) - 1;
    if (!bytes || length < before + after || (!long_form && length > 22) ||
        length > SIZE_MAX - 128 || memcmp(bytes, opening, before))
        return;
    for (size_t i=0; i<sizeof(names)/sizeof(names[0]); ++i) {
        const SpeakerName *name = &names[i];
        size_t n = name->source_length;
        if (length < before+n+after || memcmp(bytes+before, name->source, n) ||
            memcmp(bytes+before+n, closing, after))
            continue;
        long_form = (name->text.small.size_x2 & 1) != 0;
        const char *ko = long_form ? name->text.large.data : name->text.small.data;
        size_t k = long_form ? name->text.large.size : name->text.small.size_x2 >> 1;
        size_t total = length-n+k;
        // Each guest thread copies the borrowed view immediately using its libc++ assignment.
        // The fixed buffer covers the shipped rows; longer joined/legacy rows grow separately.
        static _Thread_local struct {
            GuestString view;
            char small[512];
            char *large;
            size_t capacity;
        } scratch;
        char *out = scratch.small;
        size_t cap = sizeof(scratch.small);
        if (total + 1 > cap) {
            if (total + 1 > scratch.capacity) {
                size_t wanted = (total + 16) & ~(size_t)15;
                char *grown = realloc(scratch.large, wanted);
                if (!grown) return;
                scratch.large = grown;
                scratch.capacity = wanted;
            }
            out = scratch.large;
            cap = scratch.capacity;
        }
        memcpy(out, opening, before);
        memcpy(out+before, ko, k);
        memcpy(out+before+k, bytes+before+n, length-before-n);
        out[total] = 0;
        scratch.view.large.capacity = cap | 1;
        scratch.view.large.size = total;
        scratch.view.large.data = out;
        c->x[1] = (uintptr_t)&scratch.view;
        if (getenv("EVERMAIDEN_NAME_TRACE")) {
            static atomic_uint_fast32_t seen;
            uint_fast32_t bit = (uint_fast32_t)1u << i;
            if (!(atomic_fetch_or_explicit(&seen, bit, memory_order_relaxed) & bit))
                fprintf(stderr, "[name-display] history id=%zu\n", i);
        }
        return;
    }
}

