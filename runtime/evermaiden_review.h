#ifndef EVERMAIDEN_REVIEW_H
#define EVERMAIDEN_REVIEW_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int em_review_mode(void);
uint32_t em_review_saved_flag(uint32_t original);
void em_review_set_mode(int mode);
bool em_review_in_session(void);
bool em_review_in_scene(void);
bool em_review_browse(int mode);
void em_review_leave(void);
const char *em_review_save_dir(void);
const char *em_review_slot_read(const char *rel);
void em_review_boot_boundary(void);
int em_review_scene_count(void);
const char *em_review_name(int index);
const char *em_review_script(int index);
const char *em_review_glyphs(void);
bool em_review_launch(int index);
const char *em_review_status(void);
bool em_review_override(const char *romfs_path, char *out, size_t cap);
void em_review_dismiss_prompt(void);
void em_review_draw(float x, float y, float w, float h, float scale);
bool em_review_key(int sdl_scancode);
bool em_review_wheel(float delta);
#ifdef __cplusplus
}
#endif
#endif
