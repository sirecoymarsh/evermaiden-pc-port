// Link's Awakening features the shared runtime still calls into (randomizer, widescreen, mods, menu UI): EVERMAIDEN has
// none of them, so each is inert here - the defaults the runtime has when a feature is off.
#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cosmetic_colour.h"
#include "game_addresses.h"
#include "nvn/nvn.h"
#include "nvn/recolour.h"
#include "romfs_build.h"
#include "ui/menu.h"

const GameAddrs *g_ga;  // (NULL: no address table; GA() users check it first)
const GameVersion *game_version(void) { return NULL; }
uint64_t game_romfs_bytes(const GameVersion *v) { (void)v; return 0; }
GameRomfsCheck *game_romfs_check_begin(const GameVersion *v) { (void)v; return NULL; }
bool game_romfs_check_file(GameRomfsCheck *c, const char *rel, uint64_t size) { (void)c; (void)rel; (void)size; return true; }
int game_romfs_check_end(GameRomfsCheck *c) { (void)c; return 0; }
bool game_romfs_exefs_copy(const char *game_dir, const char *rel, uint64_t size) { (void)game_dir; (void)rel; (void)size; return false; }
const char *larecomp_version(void) { return "evermaiden-dev"; }

// settings.c reads/writes cosmetic colours; nothing here uses them
void col_format(const CosColour *c, char *out, size_t n) { (void)c; if (n) out[0] = 0; }
void col_parse(CosColour *c, const char *val) { (void)c; (void)val; }

// randomizer
const char *rando_seed_dir(void) { return NULL; }
// (rando_romfs_override: runtime/pc.c - the Korean patch's files)
void romfs_file_read_hook(const char *path) { (void)path; }
void enemy_random_filter(const char *host, uint64_t off, uint8_t *dst, uint64_t n) { (void)host; (void)off; (void)dst; (void)n; }
void flags_ext_save_read(const char *path, uint64_t addr, int64_t off, int64_t size) { (void)path; (void)addr; (void)off; (void)size; }
// (true: nothing extra to keep - the save write stands; false made services/fs.c drop every save as failed)
bool flags_ext_save_written(const char *path, uint64_t addr, int64_t off, int64_t size) { (void)path; (void)addr; (void)off; (void)size; return true; }
void save_editor_file_read(const char *path, uint64_t addr, int64_t off, int64_t size) { (void)path; (void)addr; (void)off; (void)size; }
void save_editor_frame(uint64_t frame) { (void)frame; }

// per-frame game hooks
void chamber_game_tick(Cpu *c, uint64_t frame) { (void)c; (void)frame; }
void digs_game_tick(Cpu *c, uint64_t frame) { (void)c; (void)frame; }
void give_item_tick(Cpu *c, uint64_t frame) { (void)c; (void)frame; }
void pets_game_tick(Cpu *c) { (void)c; }
void pot_bush_game_tick(Cpu *c, uint64_t frame) { (void)c; (void)frame; }
void shell_spots_tick(Cpu *c, uint64_t frame) { (void)c; (void)frame; }
void warp_game_tick(Cpu *c) { (void)c; }
void warp_frame(uint64_t frame) { (void)frame; }
void qol_tick(void) {}
void run_timer_tick(void) {}
void run_timer_ending_movie(void) {}
void run_timer_title(void) {}
int game_in_play(void) { return 1; }
int cheats_link_health(int *max) { if (max) *max = 0; return 0; }
uint64_t game_camera_zone(void) { return 0; }
const char *game_level_name(void) { return ""; }

// input
int32_t g_stick_lx, g_stick_ly;
uint64_t g_stick_freeze_until;
uint64_t g_test_buttons, g_test_buttons_until, g_test_stick_until;
int32_t g_test_lx, g_test_ly;
char g_window_shot_request[256];
void input_note_rstick(int32_t ry) { (void)ry; }
uint64_t pets_menu_input(uint64_t b, int32_t st[4]) { (void)st; return b; }
uint64_t tracker_map_input(uint64_t b, int32_t st[4]) { (void)st; return b; }
bool mirror_input(void) { return false; }

// renderer hooks
bool mirror_draw(bool composite) { (void)composite; return false; }
bool mirror_scene_size(uint32_t sw, uint32_t sh, uint32_t w, uint32_t h) { (void)sw; (void)sh; (void)w; (void)h; return false; }
bool world_on_screen(void) { return true; }
void scene_size_log(bool composite, uint32_t sw, uint32_t sh, uint32_t w, uint32_t h) { (void)composite; (void)sw; (void)sh; (void)w; (void)h; }
bool pets_hide_item_cursor(void) { return false; }
bool pot_glow_active(void) { return false; }
void pot_gold_tint(float tint[8]) { (void)tint; }
bool pot_instance_gold(const float *m) { (void)m; return false; }
bool pot_level_active(void) { return false; }
bool pot_tint(const float *m, float tint[8], uint64_t mesh) { (void)m; (void)tint; (void)mesh; return false; }
void escape_bottle_tint(int kind, const float *ui, uint32_t ui_size, float tint[8]) { (void)kind; (void)ui; (void)ui_size; (void)tint; }
bool hint_sheet_icon_draw(const float *ui, uint32_t ui_size) { (void)ui; (void)ui_size; return false; }
void recolour_add(int cls[2], int c) { (void)cls; (void)c; }
int recolour_class_of(int id) { (void)id; return 0; }
void recolour_tint_draw(const int cls[2], float tint[RECOLOUR_TINT_FLOATS]) { (void)cls; (void)tint; }
void texpatch_apply(int id, uint32_t lv, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row) { (void)id; (void)lv; (void)blocks; (void)w; (void)h; (void)row; }
int texpatch_bottle_kind(int id) { (void)id; return 0; }
uint32_t texpatch_generation(void) { return 0; }
int texpatch_heart_kind(int id) { (void)id; return 0; }
void texpatch_heart_tint(int kind, float tint[8]) { (void)kind; (void)tint; }
NvnTexture *texpatch_hint_icon(void) { return NULL; }
int texpatch_identify(const NvnTexture *t) { (void)t; return -1; }
bool texpatch_is_item_cursor(int id) { (void)id; return false; }
bool widescreen_allowed(void) { return false; }
void widescreen_backdrop_seen(uint64_t hash) { (void)hash; }
float widescreen_effect_stretch(uint64_t fs_hash) { (void)fs_hash; return 1.0f; }
void widescreen_frame_end(uint64_t frame) { (void)frame; }
void widescreen_present_crop(uint64_t frame, double shape, float *crop, double *vx, double *vy, double *vw, double *vh) {
    (void)frame; (void)shape; (void)vx; (void)vy; (void)vw; (void)vh;
    crop[0] = 0, crop[1] = 0, crop[2] = 1, crop[3] = 1;  // the whole game image, the viewport as given
}
void widescreen_scene_ubo(const float *u, uint64_t size) { (void)u; (void)size; }
void widescreen_set_factor(float f) { (void)f; }
bool widescreen_ui_pane_partial(const float *u, uint64_t size) { (void)u; (void)size; return false; }

// in-game menu (Dear ImGui overlay, not built)
// (menu_handle_event, menu_render ... : runtime/ui/pc_ui.cpp)
int menu_keyboard_run(const char *initial, int max_len, char *out, int cap) {
    (void)max_len;
    if (cap > 0) { strncpy(out, initial ? initial : "", (size_t)cap - 1); out[cap - 1] = 0; }
    return 0;
}
