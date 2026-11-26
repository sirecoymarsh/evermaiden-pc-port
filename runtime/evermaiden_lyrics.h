#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
enum CaptionPlace {
    CAPTION_NONE, CAPTION_STORY, CAPTION_GALLERY_BAR, CAPTION_VOICE_TEST, CAPTION_GALLERY_PICTURE
};
typedef struct { int first_ms,last_ms; const char *ja,*ko; } Lyric;
extern const Lyric em_lyrics[];
extern const unsigned em_lyric_count;
int em_lyric_text(const char **ja,const char **ko,uint32_t *room_ms);
#ifdef __cplusplus
}
#endif
