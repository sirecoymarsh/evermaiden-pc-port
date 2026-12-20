// (EVERMAIDEN) PC conveniences: evermaiden-pc.ini, the remembered window, the save backups. See pc.h.
#include <SDL3/SDL.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#endif

#include "hle.h"
#include "pc.h"
#include "evermaiden_review.h"
#include "evermaiden_ui_strings.h"

PcOptions g_pc = {.window_memory = 1, .save_backup = 1, .save_backup_keep = 5, .hold_skip = 1, .voice_duck = 1, .voice_duck_level = -1,
                 .cg_zoom = 1, .voice_sync = 1, .hd_art = 1, .hd_text = 1, .text_scale = 100, .korean_patch = 0, .text_lang = 0, .sysvoice_subs = 0};

#define PC_FILE "evermaiden-pc.ini"
#define BACKUP_DIR "save-backup"

static const struct { const char *key; int *v; } k_ints[] = {
    {"window_memory", &g_pc.window_memory},
    {"save_backup", &g_pc.save_backup},
    {"save_backup_keep", &g_pc.save_backup_keep},
    {"hold_skip", &g_pc.hold_skip},
    {"voice_duck", &g_pc.voice_duck},
    {"voice_duck_level", &g_pc.voice_duck_level},
    {"cg_zoom", &g_pc.cg_zoom},
    {"voice_sync", &g_pc.voice_sync},
    {"hd_art", &g_pc.hd_art},
    {"hd_text", &g_pc.hd_text},
    {"text_scale", &g_pc.text_scale},
    {"korean_patch", &g_pc.korean_patch},
    {"text_lang", &g_pc.text_lang},
    {"sysvoice_subs", &g_pc.sysvoice_subs},
};

/* Config.dat v120 stores this game's localized title. Keep the original
   string, version check and stream position when switching languages. */
static unsigned save_title_id(uint64_t object) {
    static const char ja[]="エヴァーメイデン", ko[]="에버 메이든";
    if (!object) return 0;
    const unsigned char *s=(const unsigned char *)(uintptr_t)object;
    uint64_t len=s[0]>>1;
    const char *data=(const char *)(s+1);
    if (s[0]&1) {
        memcpy(&len,s+8,sizeof len);
        memcpy(&data,s+16,sizeof data);
    }
    if (!data) return 0;
    if (len==sizeof ja-1 && !memcmp(data,ja,sizeof ja-1)) return 1;
    if (len==sizeof ko-1 && !memcmp(data,ko,sizeof ko-1)) return 2;
    return 0;
}
bool em_save_title_alias(uint64_t stored,uint64_t expected) {
    unsigned a=save_title_id(stored),b=save_title_id(expected);
    if (!a || !b || a==b) return false;
    LOG("[save] accepted this edition's alternate display title in Config.dat\n");
    return true;
}

void pc_load(void) {
    static bool loaded;  // (once: the loader asks before the window does)
    if (loaded) return;
    loaded = true;
    {   // (tests) EVERMAIDEN_QA=open | fresh: the QA view from the start, as F1 › 검수 sets it (gallery CGs, flowchart, rooms)
        extern void vn_qa_set_mode(int m);
        const char *qa = getenv("EVERMAIDEN_QA");
        if (qa) vn_qa_set_mode(!strcmp(qa, "open") ? 1 : !strcmp(qa, "fresh") ? 2 : 0);
    }
    FILE *f = fopen(PC_FILE, "r");
    if (!f) return;
    char line[700];
    while (fgets(line, sizeof line, f)) {
        char key[64];
        int at = 0;
        if (line[0] == '#' || sscanf(line, " %63[a-z_] = %n", key, &at) != 1 || !at) continue;
        const char *val = line + at;
        if (!strcmp(key, "window")) {
            int v[6];
            if (sscanf(val, "%d , %d , %d , %d , %d , %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6 && v[2] >= 320 &&
                v[3] >= 180 && v[2] <= 16384 && v[3] <= 16384) {
                g_pc.win_x = v[0], g_pc.win_y = v[1], g_pc.win_w = v[2], g_pc.win_h = v[3];
                g_pc.win_max = v[4] != 0, g_pc.win_fs = v[5] != 0;
            }
            continue;
        }
        if (!strncmp(key, "bind_", 5)) {  // (the key settings: as larecomp.ini's lines, read after it - these win)
            char v[64];
            snprintf(v, sizeof v, "%s", val);
            v[strcspn(v, "\r\n")] = 0;
            for (size_t n = strlen(v); n && v[n - 1] == ' '; n--) v[n - 1] = 0;
            extern bool bind_settings_load(const char *key, const char *val);
            bind_settings_load(key, v);
            continue;
        }
        for (size_t i = 0; i < sizeof k_ints / sizeof *k_ints; i++)
            if (!strcmp(key, k_ints[i].key)) *k_ints[i].v = atoi(val);
    }
    fclose(f);
    g_pc.text_scale = g_pc.text_scale >= 125 ? 125 : 100;
    if (g_pc.voice_duck_level < -1) g_pc.voice_duck_level = -1;
    if (g_pc.voice_duck_level > 100) g_pc.voice_duck_level = 100;
    if (g_pc.save_backup_keep < 1) g_pc.save_backup_keep = 1;
    if (g_pc.save_backup_keep > 50) g_pc.save_backup_keep = 50;
}

static bool replace_file(const char *from, const char *to) {
#ifdef _WIN32
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    return rename(from, to) == 0;
#endif
}

static pthread_mutex_t g_store_lock = PTHREAD_MUTEX_INITIALIZER;  // (the UI thread and the movie thread write it)

static void store_locked(void);
// Localized assets use the same RomFS-relative paths as the original files.
bool romfs_override(const char *path, char *out, size_t cap) {
    extern bool em_review_override(const char *, char *, size_t);
    if (!path || !out || cap == 0 || strstr(path, "..")) return false;
    if (em_review_override(path, out, cap)) return true;
    struct stat sb;
    if (!g_pc.korean_patch) return false;
    snprintf(out, cap, "korean/romfs/%s", path);
    return !stat(out, &sb) && S_ISREG(sb.st_mode);
}
bool pc_korean_patch_active(void) { return false; }
static bool ui_strings_applied;
bool pc_korean_ui_active(void) { return ui_strings_applied; }
const char *pc_module_override(const char *name) { (void)name; return NULL; }
void pc_modules_loaded(void) {
    ui_strings_applied = false;
    pc_load();
    if (!g_pc.korean_patch) return;
    char font[1200];
    if (!romfs_override("System/dfgotp5.ttc", font, sizeof font)) {
        LOG("[ui-ko] Korean UI font pack missing; keeping original main display strings\n");
        return;
    }
    int count = evermaiden_ui_patch();
    ui_strings_applied = count > 0;
    LOG("[ui-ko] main display slots: %d/46%s\n", count, count ? "" : " (source guard mismatch)");
}
const char *pc_ui_string(const char *text) { (void)text; return NULL; }

void pc_store(void) {
    pthread_mutex_lock(&g_store_lock);
    store_locked();
    pthread_mutex_unlock(&g_store_lock);
}

static void store_locked(void) {
    if (em_review_in_session()) return;
    FILE *f = fopen(PC_FILE ".tmp", "w");
    if (!f) { LOG("[pc] can't write %s\n", PC_FILE); return; }
    fprintf(f, "# 에버 메이든 PC 편의 기능 (1 = 켬, 0 = 끔). 게임을 끈 뒤 고치세요.\n");
    fputs("# window_memory는 창 크기와 위치를 기억합니다.\n"
          "# save_backup은 저장이 끝나면 save-backup에 사본을 남깁니다. save_backup_keep은 보관할 개수입니다.\n"
          "# korean_patch를 1로 설정하면 다음 실행에서 korean/romfs에 설치한 한국어 UI를 사용합니다.\n", f);
    for (size_t i = 0; i < sizeof k_ints / sizeof *k_ints; i++) fprintf(f, "%s = %d\n", k_ints[i].key, *k_ints[i].v);
    if (g_pc.win_w)
        fprintf(f, "# 창(게임이 적음): x, y, 너비, 높이, 최대화, 전체 화면\nwindow = %d, %d, %d, %d, %d, %d\n", g_pc.win_x,
                g_pc.win_y, g_pc.win_w, g_pc.win_h, g_pc.win_max, g_pc.win_fs);
    fprintf(f, "# 키 설정(F1 › 키 설정에서 바꾼 것만)\n");
    extern void bind_settings_save(FILE *f);
    bind_settings_save(f);
    bool ok = !ferror(f);
    ok = !fclose(f) && ok;
    if (!ok || !replace_file(PC_FILE ".tmp", PC_FILE)) { LOG("[pc] can't write %s\n", PC_FILE); remove(PC_FILE ".tmp"); }
}

// ------------------------------------------------------------------ the window
// (EVERMAIDEN_PC_WINDOW_TEST=1: a hidden test window remembers too - placed and sized, never shown, maximized or fullscreen)
static bool test_window(void) {
    return (getenv("LARECOMP_WINDOW") || getenv("LARECOMP_HIDDEN")) && !getenv("EVERMAIDEN_PC_WINDOW_TEST");
}

// The window's title bar (the middle of its top edge) has to be on a display that is there now: a place on a
// monitor since unplugged would open it out of reach.
static bool on_a_display(int x, int y, int w) {
    int n = 0;
    SDL_DisplayID *ds = SDL_GetDisplays(&n);
    bool ok = false;
    for (int i = 0; ds && i < n && !ok; i++) {
        SDL_Rect r;
        if (SDL_GetDisplayUsableBounds(ds[i], &r))
            ok = x + w / 2 >= r.x && x + w / 2 < r.x + r.w && y >= r.y && y + 8 < r.y + r.h;
    }
    SDL_free(ds);
    return ok;
}

bool pc_window_size(int *w, int *h) {
    if (!g_pc.window_memory || test_window() || !g_pc.win_w) return false;
    *w = g_pc.win_w, *h = g_pc.win_h;
    return true;
}

void pc_window_restore(SDL_Window *win) {
    if (!g_pc.window_memory || test_window() || !g_pc.win_w) return;
    if (on_a_display(g_pc.win_x, g_pc.win_y, g_pc.win_w)) SDL_SetWindowPosition(win, g_pc.win_x, g_pc.win_y);
    else LOG("[pc] the remembered window place (%d, %d) is on no display now: centred\n", g_pc.win_x, g_pc.win_y);
    if (!getenv("LARECOMP_HIDDEN")) {
        SDL_ShowWindow(win);
        if (g_pc.win_max) SDL_MaximizeWindow(win);
        if (g_pc.win_fs) SDL_SetWindowFullscreen(win, true);
    }
    LOG("[pc] window %dx%d at %d, %d%s%s (remembered)\n", g_pc.win_w, g_pc.win_h, g_pc.win_x, g_pc.win_y,
        g_pc.win_max ? ", maximized" : "", g_pc.win_fs ? ", fullscreen" : "");
}

// The place and size as a plain window (not while maximized, fullscreen or minimized: those keep the one before)
static void note_windowed(SDL_Window *win) {
    if (SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED)) return;
    int x, y, w, h;
    if (SDL_GetWindowPosition(win, &x, &y) && SDL_GetWindowSize(win, &w, &h) && w >= 320 && h >= 180)
        g_pc.win_x = x, g_pc.win_y = y, g_pc.win_w = w, g_pc.win_h = h;
}

void pc_window_event(SDL_Window *win, const SDL_Event *e) {
    if (!g_pc.window_memory || test_window()) return;
    if (e->type == SDL_EVENT_WINDOW_MOVED || e->type == SDL_EVENT_WINDOW_RESIZED || e->type == SDL_EVENT_WINDOW_SHOWN)
        note_windowed(win);
}

void pc_window_closing(SDL_Window *win) {
    if (!g_pc.window_memory || test_window()) return;
    note_windowed(win);
    SDL_WindowFlags f = SDL_GetWindowFlags(win);
    g_pc.win_max = (f & SDL_WINDOW_MAXIMIZED) != 0;
    g_pc.win_fs = (f & SDL_WINDOW_FULLSCREEN) != 0;
    if (g_pc.win_w) pc_store();
}

// ------------------------------------------------------------------ save backups
// A completed save (fs.c's commit) asks for a copy of its save folder; a background thread makes it 3 s after the
// last commit (one save commits several files: one copy), as save-backup\<date_time>\, and drops the generations
// beyond save_backup_keep. .pending working copies are never copied. The copy and fs.c's commit take turns
// (save_copy_lock): Windows can't replace a file another handle has open, whatever sharing mode that handle allows
// (MoveFileEx: ERROR_ACCESS_DENIED), so a commit while the copy read the same file was refused and that save dropped.
// Order: save_copy_lock before bk_lock (commit -> pc_save_committed); the copy never takes bk_lock.
static pthread_mutex_t save_copy_lock = PTHREAD_MUTEX_INITIALIZER;
void pc_save_copy_lock(void) { pthread_mutex_lock(&save_copy_lock); }
void pc_save_copy_unlock(void) { pthread_mutex_unlock(&save_copy_lock); }
static pthread_mutex_t bk_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bk_cond = PTHREAD_COND_INITIALIZER;
static char bk_src[256];  // the save folder ("save/save_0")
static uint64_t bk_due;   // SDL_GetTicks() when to copy (0: nothing asked)

static bool copy_file(const char *from, const char *to) {
#ifdef _WIN32
    HANDLE in = CreateFileA(from, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (in == INVALID_HANDLE_VALUE) return false;
    FILE *out = fopen(to, "wb");
    bool ok = out != NULL;
    char buf[65536];
    DWORD got = 0;
    while (ok) {  // (fix4 H-14: a read error is a failed copy, not the end of the file)
        if (!ReadFile(in, buf, sizeof buf, &got, NULL)) { ok = false; break; }
        if (!got) break;
        ok = fwrite(buf, 1, got, out) == got;
    }
    CloseHandle(in);
#else
    FILE *in = fopen(from, "rb");
    if (!in) return false;
    FILE *out = fopen(to, "wb");
    bool ok = out != NULL;
    char buf[65536];
    size_t got;
    while (ok && (got = fread(buf, 1, sizeof buf, in))) ok = fwrite(buf, 1, got, out) == got;
    fclose(in);
#endif
    if (out) ok = !fclose(out) && ok;
    if (!ok) remove(to);
    return ok;
}

static bool ends_with(const char *s, const char *tail) {
    size_t n = strlen(s), m = strlen(tail);
    return n >= m && !strcmp(s + n - m, tail);
}

// Copy the regular files of folder `src` into `dst` (made); false if any failed.
static bool copy_folder(const char *src, const char *dst, int *count) {
    DIR *d = opendir(src);
    if (!d) return false;
    mkdir(dst, 0755);
    bool ok = true;
    struct dirent *e;
    *count = 0;
    while ((e = readdir(d))) {
        char from[600], to[600];
        struct stat st;
        snprintf(from, sizeof from, "%s/%s", src, e->d_name);
        if (e->d_name[0] == '.' || ends_with(e->d_name, ".pending") || stat(from, &st) || !S_ISREG(st.st_mode)) continue;
        snprintf(to, sizeof to, "%s/%s", dst, e->d_name);
        if (copy_file(from, to)) ++*count;
        else ok = false;
    }
    closedir(d);
    return ok;
}

static void remove_folder(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[600];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        remove(p);
    }
    closedir(d);
    rmdir(dir);
}

// A generation's folder name: 2026-10-31_15-30-12 (only these are ever dropped)
static bool generation_name(const char *s) {
    int y, mo, d, h, mi, se;
    char tail;
    return strlen(s) >= 19 && sscanf(s, "%4d-%2d-%2d_%2d-%2d-%2d%c", &y, &mo, &d, &h, &mi, &se, &tail) >= 6 && y >= 2000;
}
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void prune_generations(void) {
    DIR *d = opendir(BACKUP_DIR);
    if (!d) return;
    char *names[512];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 512)
        if (generation_name(e->d_name)) names[n++] = strdup(e->d_name);
    closedir(d);
    qsort(names, n, sizeof *names, cmp_str);  // (oldest first: the names sort by time)
    for (int i = 0; i < n; i++) {
        if (i < n - g_pc.save_backup_keep) {
            char p[300];
            snprintf(p, sizeof p, BACKUP_DIR "/%s", names[i]);
            remove_folder(p);
            LOG("[pc] save backup %s dropped (keeping %d)\n", names[i], g_pc.save_backup_keep);
        }
        free(names[i]);
    }
}

static void drop_partial_backups(void) {  // (fix4 H-14)
    DIR *d = opendir(BACKUP_DIR);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "partial-", 8)) continue;
        char p[300];
        snprintf(p, sizeof p, BACKUP_DIR "/%s", e->d_name);
        remove_folder(p);
    }
    closedir(d);
}

static void make_backup(const char *src) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char name[64], dst[300];
    strftime(name, sizeof name, "%Y-%m-%d_%H-%M-%S", &tm);
    mkdir(BACKUP_DIR, 0755);
    snprintf(dst, sizeof dst, BACKUP_DIR "/%s", name);
    struct stat st;
    for (int k = 2; !stat(dst, &st) && k < 100; k++) snprintf(dst, sizeof dst, BACKUP_DIR "/%s-%d", name, k);
    int count = 0;
    uint64_t t0 = SDL_GetTicks();
    // (fix4 H-14) Copied under a name that isn't a generation's, renamed only once complete: a copy cut short (a
    // failed file, the process ended meanwhile) never shows as a generation to restore, and doesn't make the oldest
    // complete one go. Left-over partial copies are dropped first.
    drop_partial_backups();
    char part[300];
    snprintf(part, sizeof part, BACKUP_DIR "/partial-%s", name);
    pthread_mutex_lock(&save_copy_lock);
    bool ok = copy_folder(src, part, &count);
    pthread_mutex_unlock(&save_copy_lock);
    if (ok) {  // (a scanner may hold a just-written file for a moment, and Windows can't move a folder then: retry)
        int tries = 0;
        while (rename(part, dst) && ++tries < 5) SDL_Delay(100);
        if (tries == 5) ok = false;
    }
    if (!ok) remove_folder(part);
    LOG("[pc] save backup %s: %d files%s (%llu ms)\n", dst, count, ok ? "" : ", SOME FAILED - not kept",
        (unsigned long long)(SDL_GetTicks() - t0));
    if (ok) prune_generations();
}

static void *backup_thread(void *arg) {
    (void)arg;
    pthread_mutex_lock(&bk_lock);
    for (;;) {
        while (!bk_due) pthread_cond_wait(&bk_cond, &bk_lock);
        uint64_t now = SDL_GetTicks();
        if (now < bk_due) {
            pthread_mutex_unlock(&bk_lock);
            SDL_Delay((Uint32)(bk_due - now < 1000 ? bk_due - now : 1000));
            pthread_mutex_lock(&bk_lock);
            continue;
        }
        char src[256];
        snprintf(src, sizeof src, "%s", bk_src);
        bk_due = 0;
        pthread_mutex_unlock(&bk_lock);
        make_backup(src);
        pthread_mutex_lock(&bk_lock);
    }
    return NULL;
}

void pc_save_committed(const char *path) {
    if (!g_pc.save_backup || strncmp(path, "save/save_", 10)) return;
    const char *slash = strchr(path + 10, '/');
    if (!slash || slash - path >= (int)sizeof bk_src) return;
    static bool started;
    pthread_mutex_lock(&bk_lock);
    snprintf(bk_src, sizeof bk_src, "%.*s", (int)(slash - path), path);
    bk_due = SDL_GetTicks() + 3000;
    if (!started) {
        pthread_t th;
        started = pthread_create(&th, NULL, backup_thread, NULL) == 0;
        if (started) pthread_detach(th);
    }
    pthread_cond_signal(&bk_cond);
    pthread_mutex_unlock(&bk_lock);
}

// ------------------------------------------------------------------ restoring a backup
// The PC settings (F1) ask for a generation: save-backup\restore.txt names it, and the next start - before the game
// mounts its saves - copies the save folder as it is to save-backup\before-restore_<date_time>\, then makes it the
// generation's files exactly (files the generation hasn't are removed). restore.txt goes first, so a failure can't
// repeat at every start.
int pc_backup_list(char (*names)[32], int max) {
    if (em_review_in_session()) return 0;
    DIR *d = opendir(BACKUP_DIR);
    if (!d) return 0;
    char *v[512];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 512)
        if (generation_name(e->d_name) && strlen(e->d_name) < 32) v[n++] = strdup(e->d_name);
    closedir(d);
    qsort(v, n, sizeof *v, cmp_str);
    int k = 0;
    for (int i = n - 1; i >= 0; i--) {  // (newest first)
        if (k < max) snprintf(names[k++], 32, "%s", v[i]);
        free(v[i]);
    }
    return k;
}

void pc_backup_restore_next_start(const char *name) {
    if (em_review_in_session()) return;
    FILE *f = fopen(BACKUP_DIR "/restore.txt", "w");
    if (!f) { LOG("[pc] can't ask for a restore of %s\n", name); return; }
    fprintf(f, "%s\n", name);
    fclose(f);
    LOG("[pc] the save folder becomes backup %s at the next start\n", name);
}

void pc_restore_pending(void) {
    FILE *f = fopen(BACKUP_DIR "/restore.txt", "r");
    if (!f) return;
    char name[64] = "";
    if (!fgets(name, sizeof name, f)) name[0] = 0;
    fclose(f);
    remove(BACKUP_DIR "/restore.txt");
    name[strcspn(name, "\r\n")] = 0;
    char src[300];
    struct stat st;
    snprintf(src, sizeof src, BACKUP_DIR "/%s", name);
    if (!generation_name(name) || stat(src, &st) || !S_ISDIR(st.st_mode)) {
        LOG("[pc] restore: no backup %s\n", name);
        return;
    }
    const char *dst = "save/save_0";
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char stamp[64], keep[300];
    strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", &tm);
    snprintf(keep, sizeof keep, BACKUP_DIR "/before-restore_%s", stamp);
    int count = 0;
    if (stat(dst, &st) == 0 && !copy_folder(dst, keep, &count)) {
        LOG("[pc] restore: could not keep the save folder as it is (%s): nothing restored\n", keep);
        return;
    }
    DIR *d = opendir(dst);  // (the files the generation hasn't go: it becomes exactly that generation)
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            char p[600], q[600];
            snprintf(p, sizeof p, "%s/%s", dst, e->d_name);
            snprintf(q, sizeof q, "%s/%s", src, e->d_name);
            if (e->d_name[0] != '.' && !stat(p, &st) && S_ISREG(st.st_mode) && stat(q, &st)) remove(p);
        }
        closedir(d);
    }
    mkdir("save", 0755);
    bool ok = copy_folder(src, dst, &count);
    LOG("[pc] restore: save folder is backup %s now (%d files%s; the one before: %s)\n", name, count,
        ok ? "" : ", SOME FAILED", keep);
    char msg[160];
    snprintf(msg, sizeof msg, "세이브를 %.10s %.2s:%.2s 백업으로 되돌렸습니다", name, name + 11, name + 14);
    vn_toast(msg, 8000);
}
