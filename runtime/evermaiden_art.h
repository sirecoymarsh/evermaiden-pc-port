#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <SDL3/SDL_surface.h>
void em_art_register(const char *rom_path, const char *source_path);
void em_art_seen(const char *path);
int em_art_match(const uint8_t *rgba, int w, int h, int pitch);
SDL_Surface *em_art_surface(int match, int native_w, int native_h, int max_side);
bool em_art_available(void);
