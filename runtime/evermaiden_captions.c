/* Timing comes from the original v0 audio player. UI rendering reads immutable strings and one atomic state. */
#include "hle.h"
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>

#define BASE UINT64_C(0x7000000000)
#define AT(type,ptr,offset) (*(const type *)(uintptr_t)((ptr)+(offset)))
#include "evermaiden_lyrics.h"

typedef struct { const char *id,*text; } Sample;
// Approved console dialogue, matched by the original voice tag and the exact Opus filename.
static const Sample samples[] = {
    {"v00307","저기…… 어떤 꽃이 좋을까요"},
    {"v10203","……학원에 불필요한 인간은 떠나야겠지요"},
    {"v20108","착한 대답이네. 다음에 피울 꽃도 기대되는걸"},
    {"v30104","읽던 걸 멈추면서까지 도와달라는 거면\n그만한 보답은 받아야겠어"},
    {"v40102","방해해서 미안해. 잠깐만 도와줬으면 해서.\n책을 찾고 있는데……"},
    {"v50116","딱 10초만 기다릴 거야. 하아나, 두울……"},
    {"v70108","나 챙기느라 고생이 많네"},
    {"v60122","……이 정도면 됐니? 나 이제 가 봐야 해"},
    {"v80101","여러분, 좋은 아침입니다"},
    {"v90105","너, 눈 뜨고 꿈꾸는 것 같은 표정이다.\n무리도 아니지만"},
};
static _Atomic uint64_t visible;
static _Atomic uint64_t room_clock;
static _Atomic int room_percent=-1, seek_percent=-1;
static _Atomic int room_row=-1, drag_row=-1;
static _Atomic int queued_row=-1;
static _Atomic int armed_sample, sample;
static int sample_id(const char *id) {
    for (int i=0;i<(int)(sizeof samples/sizeof samples[0]);i++)
        if (!strcmp(samples[i].id,id)) return i+1;
    return 0;
}
static bool heap(uint64_t p) { return p>=UINT64_C(0x7100000000) && p<UINT64_C(0x8000000000); }
static unsigned cue_at(uint32_t ms) {
    unsigned from=0,to=em_lyric_count;
    while (from<to) {
        unsigned mid=from+(to-from)/2;
        if (em_lyrics[mid].last_ms<=ms) from=mid+1;
        else to=mid;
    }
    return from<em_lyric_count && (uint32_t)em_lyrics[from].first_ms<=ms ? from+1 : 0;
}
/* The original pause/resume functions consume a PCM position, shared with the
   decoder's byte seek. Preserve the native loop settings and paused state. */
static void anchor_music_clock(Cpu *cpu,uint64_t player,uint32_t pcm) {
    // The renderer's played-sample counter survives replacement of a streaming
    // voice. Subtract that counter before applying the decoder's logical offset.
    Cpu saved=*cpu;
    cpu->x[0]=AT(uint64_t,BASE,0x77be58);
    cpu->x[1]=AT(uint64_t,player,0x40);
    guest_call(cpu,BASE+0x70b48);
    *(uint32_t *)(uintptr_t)(player+0xe8)=pcm-(uint32_t)cpu->x[0];
    *cpu=saved;
}
static void seek_music(Cpu *cpu,uint64_t player,uint32_t pcm,unsigned state) {
    Cpu saved=*cpu;
    if (state!=1) {
        cpu->x[0]=player;
        guest_call(cpu,BASE+0x71dc8);
    }
    *(uint32_t *)(uintptr_t)(player+0x16c)=pcm;
    if (state!=1) {
        cpu->x[0]=player;
        guest_call(cpu,BASE+0x71e74);
        anchor_music_clock(cpu,player,pcm);
    }
    *cpu=saved;
}
bool em_music_mouse(int x,int y,int phase) {
    int row=atomic_load(&room_row);
    if (phase==0) {
        if (row<0 || x<301 || x>743 || y<647 || y>679) return false;
        atomic_store(&drag_row,row);
    } else if (atomic_load(&drag_row)<0) return false;
    int fraction=(x-307)*10000/(737-307);
    if (fraction<0) fraction=0;
    if (fraction>10000) fraction=10000;
    if (phase==2) {
        int origin=atomic_exchange(&drag_row,-1);
        if (row>=0 && origin==row) {
            atomic_store(&queued_row,row);
            atomic_store(&seek_percent,fraction);
        }
        atomic_store(&room_percent,-1);
    } else atomic_store(&room_percent,fraction);
    return true;
}
void em_music_drag_cancel(void) {
    atomic_store(&drag_row,-1);
    atomic_store(&room_percent,-1);
}
int em_music_progress(void) {
    if (atomic_load(&room_row)<0) return -1;
    uint64_t clock=atomic_load(&room_clock);
    uint32_t duration=(uint32_t)(clock>>32);
    return duration ? (int)((uint64_t)(uint32_t)clock*10000/duration) : -1;
}
int em_music_title(uint64_t bar) {
    uint64_t clock=atomic_load(&room_clock);
    int row=atomic_load(&room_row);
    if (!clock || row<0) return 0;
    *(uint32_t *)(uintptr_t)(bar+0x174)=(uint32_t)clock;
    return row==8;  // The vocal track owns the credit cell between phrases, too.
}
static uint64_t current_lyric(Cpu *cpu,int place) {
    static uint64_t previous_player;
    static int previous_row=-1;
    static unsigned previous_state;
    static uint32_t parked;
    static bool adjusted;
    int row=-1;
    uint64_t player=0;
    if (place==CAPTION_STORY || place==CAPTION_GALLERY_BAR || place==CAPTION_GALLERY_PICTURE) {
        uint64_t bgm=AT(uint64_t,BASE,0x814c38);
        if (heap(bgm)) { row=AT(int32_t,bgm,0x44); player=AT(uint64_t,bgm,0xd0); }
    }
    if (!heap(player) || AT(uint64_t,player,0)!=BASE+0x668e60 || !AT(uint64_t,player,0x140)
        || AT(uint8_t,player,0x158)==2 || (place!=CAPTION_GALLERY_BAR && row!=8)) {
        previous_player=0; adjusted=false;
        atomic_store(&room_row,-1); atomic_store(&room_clock,0);
        atomic_store(&seek_percent,-1); em_music_drag_cancel();
        return 0;
    }
    uint32_t hz=AT(uint32_t,player,0xd4), frame_bytes=AT(uint32_t,player,0xd8);
    if (!hz || !frame_bytes) return 0;
    uint32_t count=AT(uint32_t,player,0x160)/frame_bytes;
    if (!count) return 0;
    uint32_t duration=(uint32_t)((uint64_t)count*1000/hz);
    unsigned state=AT(uint8_t,player,0x158);
    if (player!=previous_player || row!=previous_row) {
        previous_player=player; previous_row=row; previous_state=state; adjusted=false;
    }
    if (adjusted && previous_state==1 && state!=1) anchor_music_clock(cpu,player,parked);
    int target=atomic_exchange(&seek_percent,-1);
    if (place==CAPTION_GALLERY_BAR && target>=0 && atomic_load(&queued_row)==row) {
        uint32_t pcm=(uint32_t)((uint64_t)(count-1)*(unsigned)target/10000);
        seek_music(cpu,player,pcm,state);
        adjusted=true;
        if (ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-seek] row=%d target=%u paused=%u\n",row,(unsigned)((uint64_t)pcm*1000/hz),state==1);
    }
    uint32_t ms;
    previous_state=state;
    if (state==1) { parked=AT(uint32_t,player,0x16c); ms=(uint32_t)((uint64_t)parked*1000/hz); }
    else {
        Cpu saved=*cpu;
        cpu->x[0]=player;
        guest_call(cpu,BASE+0x7200c);
        ms=(uint32_t)cpu->x[0];
        *cpu=saved;
    }
    if (place==CAPTION_GALLERY_BAR) {
        if (atomic_exchange(&room_row,row)!=row) em_music_drag_cancel();
        int drag=atomic_load(&room_percent);
        if (drag>=0) ms=(uint32_t)((uint64_t)duration*(unsigned)drag/10000);
        atomic_store(&room_clock,((uint64_t)duration<<32)|ms);
    } else { atomic_store(&room_row,-1); atomic_store(&room_clock,0); }
    if (row!=8) return 0;
    unsigned cue=cue_at(ms);
    return (cue || place==CAPTION_GALLERY_BAR || place==CAPTION_GALLERY_PICTURE) ? ((uint64_t)((unsigned)place<<16|cue)<<32)|ms : 0;
}
void em_caption_tick(Cpu *cpu, int place) {
    uint64_t value=current_lyric(cpu,place);
    uint64_t before=atomic_exchange(&visible,value);
    if ((before>>32)!=(value>>32) && ENV("EVERMAIDEN_SCREEN_TRACE"))
        LOG("[vn-lyric] place=%u cue=%u\n",(unsigned)(value>>48),(unsigned)(value>>32)&65535);
    int id=0;
    if (place==CAPTION_VOICE_TEST) {
        uint64_t menu=AT(uint64_t,BASE,0x814eb8);
        if (heap(menu) && AT(uint64_t,menu,0x1b0)) {
            int type=AT(int32_t,menu,0x1e4), who=AT(int32_t,menu,0x1e8);
            if (type==6 && who==AT(int32_t,BASE,0x8181d0)) id=atomic_load(&armed_sample);
        }
    }
    int old=atomic_exchange(&sample,id);
    if (id!=old && ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-sample] visible=%d\n",id);
}
static pthread_mutex_t movie_mutex=PTHREAD_MUTEX_INITIALIZER;
static const void *movie_owner;
static _Atomic unsigned movie_cue;
void em_caption_movie_frame(const void *owner,int64_t ms) {
    unsigned cue=ms>=0 && ms<124000 ? cue_at((uint32_t)ms) : 0;
    pthread_mutex_lock(&movie_mutex);
    movie_owner=owner;
    unsigned before=atomic_exchange(&movie_cue,0x10000|cue);
    pthread_mutex_unlock(&movie_mutex);
    if (before!=(0x10000|cue) && ENV("EVERMAIDEN_SCREEN_TRACE"))
        LOG("[vn-movie-lyric] cue=%u music_ms=%lld\n",cue,(long long)ms);
}
void em_caption_movie_stop(const void *owner) {
    pthread_mutex_lock(&movie_mutex);
    if (movie_owner==owner) { movie_owner=NULL; atomic_store(&movie_cue,0); }
    pthread_mutex_unlock(&movie_mutex);
}
// (fix4 H-07) A reboot during the original OP / ED (review-mode switch) frees the decoder without its Stop, so the
// movie's lyric cue stayed and covered every later lyric (or hid them) until another lyric movie stopped.
RT_ON_RESET(captions_reset) {
    pthread_mutex_lock(&movie_mutex);
    movie_owner=NULL;
    atomic_store(&movie_cue,0);
    pthread_mutex_unlock(&movie_mutex);
    atomic_store(&visible,0);
}
int em_lyric_text(const char **ja,const char **ko,uint32_t *room_ms) {
    uint64_t snapshot=atomic_load(&visible);
    unsigned movie=atomic_load(&movie_cue);
    unsigned value=movie ? movie : (unsigned)(snapshot>>32);
    unsigned place=value>>16;
    if (place==CAPTION_GALLERY_BAR || place==CAPTION_GALLERY_PICTURE) {
        *room_ms=(uint32_t)snapshot;
        return (int)place;
    }
    unsigned i=value&65535;
    if (!i || i>em_lyric_count) return 0;
    const Lyric *l=&em_lyrics[i-1];
    *ja=l->ja; *ko=l->ko;
    return value>>16;
}
// The configuration menu plays its own voice player. X23 holds the exact chosen filename,
 // even with shuffled samples. This instruction runs after the original stop/selection.
void em_volume_sample_start(Cpu *c) {
    int id=0;
    if ((uint32_t)c->x[20]==6) {
        const uint8_t *str=(const uint8_t *)(uintptr_t)c->x[23];
        size_t len=(str[0]&1) ? AT(uint64_t,c->x[23],8) : str[0]>>1;
        const char *key=(str[0]&1) ? (const char *)(uintptr_t)AT(uint64_t,c->x[23],16) : (const char *)str+1;
        if (len==6 && key) {
            char lower[7];
            memcpy(lower,key,6); lower[0]=(char)(lower[0]|32); lower[6]=0;
            id=sample_id(lower);
        }
    }
    atomic_store(&armed_sample,id);
    if (ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-sample] native type=%u id=%d\n",(unsigned)c->x[20],id);
}
bool vn_sysvoice_caption(char *out,size_t cap,float *alpha) {
    int n=atomic_load(&sample);
    if (!n) return false;
    snprintf(out,cap,"%s",samples[n-1].text);
    *alpha=1;
    return true;
}
