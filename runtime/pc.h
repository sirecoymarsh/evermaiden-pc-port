// (EVERMAIDEN) PC conveniences, the user's standard set (~/.claude/skills/vn-qol; the picks: 편의기능_선택.md): their
// switches and remembered state in evermaiden-pc.ini in the data root, one "key = value" line each (0 = off), written
// through a temporary file. A missing file or line keeps the default. Test runs (LARECOMP_WINDOW / LARECOMP_HIDDEN)
// never restore or record the window.
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int window_memory;           // the window opens where and as it was closed (place, size, maximized, fullscreen)
    int win_x, win_y, win_w, win_h, win_max, win_fs;  // (win_w 0: nothing remembered yet)
    int save_backup;             // the save folder is copied after each completed save
    int save_backup_keep;        // generations kept in save-backup\ (the oldest go)
    int hold_skip;               // Ctrl / Shift held alone fast-forward (runtime/hle/input.c)
    int voice_duck;              // use the original BGM envelope while a voice line plays
    int voice_duck_level;        // -1 preserves the native quiet level, otherwise % of the normal BGM level
    int cg_zoom;                 // the wheel zooms the gallery's CG view (runtime/ui/pc_ui.cpp)
    int voice_sync;              // a voiced line's text types out over its voice's length (runtime/vn_adapter.c)
    int hd_art;                  // use matching optional higher-resolution artwork
    int hd_text;                 // render font glyphs for the target display
    int text_scale;              // dialogue size, 100 or 125 percent
    int korean_patch;            // load the Korean UI assets and display strings at the next start
    int text_lang;               // saved language preference; the scenario adapter handles availability

    int sysvoice_subs;           // Korean subtitles for the system voices (runtime/evermaiden_sysvoice.c), with the patch
} PcOptions;
extern PcOptions g_pc;

void pc_load(void);   // evermaiden-pc.ini (the data root is the working directory by then)
void pc_store(void);

typedef struct SDL_Window SDL_Window;
typedef union SDL_Event SDL_Event;
bool pc_window_size(int *w, int *h);                     // the remembered size, for the new window
void pc_window_restore(SDL_Window *win);                 // its place, maximized / fullscreen (the window is hidden)
void pc_window_event(SDL_Window *win, const SDL_Event *e);
void pc_window_closing(SDL_Window *win);                 // the window is closing: remember it

void pc_save_committed(const char *path);  // runtime/services/fs.c: a save file was committed (path: save/save_0/...)
// A RomFS file the port replaces (path relative to the RomFS: the Korean layer korean/romfs/, the review mode's
// title): its host path in out. false: the game's own file.
bool romfs_override(const char *path, char *out, size_t cap);
const char *pc_module_override(const char *name);  // runtime/loader.c: the Korean patch's main, or NULL
const char *pc_ui_string(const char *en);  // runtime/vn_adapter.c: the Korean for an English UI string, or NULL
int pc_backup_list(char (*names)[32], int max);      // the backup generations, newest first
void pc_backup_restore_next_start(const char *name); // that generation replaces the save folder at the next start
void pc_restore_pending(void);  // runtime/main.c, before the game runs: a restore asked for last time
void vn_toast(const char *utf8, int ms);  // runtime/ui/pc_ui.cpp: a short notice at the top of the window
