#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int em_movie_index(const char *path);
unsigned em_movies_seen(void);
void em_movie_watched(int index);
bool em_movie_play(int index);
enum { EM_POSTER_W=320, EM_POSTER_H=180 };
const uint8_t *em_movie_poster(int id);
bool em_movie_playing(void);
void em_movie_stop(void);
bool em_movie_frame(uint8_t **pixels, size_t *capacity, int *width, int *height, uint64_t *sequence);
float em_movie_game_gain(void);
#ifdef __cplusplus
}
#endif
