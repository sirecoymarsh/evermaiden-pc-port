/* EVERMAIDEN v0. Use the game's own voice owner, BGM envelope, and character reveal delays. */
#include "hle.h"
#include "pc.h"
#include <SDL3/SDL.h>
#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

extern uint64_t renderer_present_count(void);
extern const char *g_romfs_dir;
#define BASE UINT64_C(0x7000000000)
#define GUEST(type,ptr,offset) (*(type *)(uintptr_t)((ptr)+(offset)))

typedef struct { char id[32]; int samples; } Clip;
static Clip cached[128];
static unsigned next_cache;
static uint64_t voice_object, new_voice_frame, pending_text, pending_frame;
static int voice_samples;
static bool used_voice;
static _Atomic bool native_playing;
static int previous_pc=-1, previous_native=-1;
static bool trace(void) {
    static int value=-1;
    if (value<0) value=getenv("EVERMAIDEN_VOICE_TRACE")!=NULL;
    return value!=0;
}
static uint32_t le32(const uint8_t *p) {
    return p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static int ogg_samples(const char *id) {
    for (int i=0;i<128;i++) if (!strcmp(cached[i].id,id)) return cached[i].samples;
    char rel[72], path[1200];
    snprintf(rel,sizeof rel,"Voice/%s.opus",id);
    if (!romfs_override(rel,path,sizeof path))
        snprintf(path,sizeof path,"%s/%s",g_romfs_dir ? g_romfs_dir : "extracted/romfs",rel);
    SDL_IOStream *f=SDL_IOFromFile(path,"rb");
    if (!f) return 0;
    uint8_t head[512],tail[65536];
    size_t n=SDL_ReadIO(f,head,sizeof head);
    int samples=0;
    if (n>=48 && !memcmp(head,"OggS",4) && head[4]==0) {
        size_t packet=27u+head[26];
        if (packet+19<=n && !memcmp(head+packet,"OpusHead",8)) {
            int pre=head[packet+10]|(head[packet+11]<<8);
            Sint64 size=SDL_GetIOSize(f);
            if (size>0 && SDL_SeekIO(f,size>(Sint64)sizeof tail ? size-sizeof tail : 0,SDL_IO_SEEK_SET)>=0) {
                n=SDL_ReadIO(f,tail,sizeof tail);
                for (size_t j=0;j+27<=n;j++) {
                    const uint8_t *page=tail+j;
                    if (memcmp(page,"OggS",4) || page[4] || !(page[5]&4) || le32(page+14)!=le32(head+14)) continue;
                    size_t end=j+27+page[26];
                    if (end>n) continue;
                    for (unsigned k=0;k<page[26];k++) end+=page[27+k];
                    if (end>n || le32(page+10)!=0) continue;
                    uint32_t last=le32(page+6);
                    if (last>(uint32_t)pre && last<=48000*600u) samples=(int)last-pre;
                }
            }
        }
    }
    SDL_CloseIO(f);
    Clip *entry=&cached[next_cache++%128];
    snprintf(entry->id,sizeof entry->id,"%s",id);entry->samples=samples;
    return samples;
}
static bool voice_id(uint64_t addr,char out[32]) {
    if (!addr) return false;
    const uint8_t *s=(const uint8_t *)(uintptr_t)addr;
    size_t n; const char *p;
    if (*s & 1) { n=GUEST(uint64_t,addr,8);p=GUEST(const char *,addr,16); }
    else { n=s[0]>>1;p=(const char *)s+1; }
    if (!p || n==0 || n>=240) return false;
    size_t a=0,b=n;
    for (size_t i=0;i<n;i++) if (p[i]=='/' || p[i]=='\\') a=i+1;
    if (b>=a+5 && !strncasecmp(p+b-5,".opus",5)) b-=5;
    if (b<=a+1 || b-a>=32 || (p[a]!='V' && p[a]!='v')) return false;
    for (size_t i=a;i<b;i++) {
        unsigned char c=(unsigned char)p[i];
        if (!(c>='0' && c<='9') && !(c>='a' && c<='z') && !(c>='A' && c<='Z') && c!='_') return false;
        out[i-a]=(char)tolower(c);
    }
    out[b-a]=0; return true;
}
static bool story_caller(uint64_t lr) {
    return lr==BASE+0x4e9be8 || lr==BASE+0x4e9d60 || lr==BASE+0x4e9ef8 || lr==BASE+0x4ea9a0;
}
static bool apply_to_text(uint64_t text) {
    if (!g_pc.voice_sync || !voice_samples || used_voice || !text) return false;
    uint64_t first=GUEST(uint64_t,text,0xe0), end=GUEST(uint64_t,text,0xe8);
    if (!first || end<=first || end-first>8*2048 || (end-first)%8) return false;
    uint64_t *glyphs=(uint64_t *)(uintptr_t)first;
    int count=(int)((end-first)/8), longest=0, fade=0, timed=0;
    for (int i=0;i<count;i++) {
        uint64_t g=glyphs[i];
        if (!g || GUEST(uint64_t,g,0xd0)!=BASE+0x4baa54) continue;
        int delay=GUEST(int32_t,g,0x138);
        if (delay>=longest) { longest=delay;fade=GUEST(int32_t,g,0x134); }
        timed++;
    }
    if (longest<=0 || longest>120000 || fade<0 || fade>900) return false;
    int duration=(voice_samples+400)/800; // 48 kHz, native UI at 60 updates per second
    int target=8*(duration>fade ? duration-fade : 0);
    for (int i=0;i<count;i++) {
        uint64_t g=glyphs[i];
        if (!g || GUEST(uint64_t,g,0xd0)!=BASE+0x4baa54) continue;
        int32_t delay=GUEST(int32_t,g,0x138);
        if (delay>0) GUEST(int32_t,g,0x138)=(int32_t)(((int64_t)delay*target+longest/2)/longest);
    }
    used_voice=true;
    if (trace()) LOG("[voice-comfort] paced chars=%d native_delay=%d target_delay=%d fade=%d audio_samples=%d\n",
                     timed,longest,target,fade,voice_samples);
    return true;
}
void em_voice_start(uint64_t object,uint64_t guest_string) {
    char key[32];
    new_voice_frame=renderer_present_count();voice_object=object;used_voice=false;
    voice_samples=voice_id(guest_string,key) ? ogg_samples(key) : 0;
    if (trace()) LOG("[voice-comfort] source frame=%llu samples=%d\n",(unsigned long long)new_voice_frame,voice_samples);
    /* The game's command may create its text immediately before its voice, in the same update. */
    if (pending_text && new_voice_frame==pending_frame) {
        apply_to_text(pending_text); pending_text=0;
    }
}
void em_voice_text_ready(uint64_t text,uint64_t caller) {
    if (!story_caller(caller)) return;
    uint64_t now=renderer_present_count();
    pending_text=text;pending_frame=now;
    if (voice_object && !used_voice && now>=new_voice_frame && now-new_voice_frame<=8 &&
        (GUEST(uint64_t,BASE,0x814c68)==voice_object || now==new_voice_frame)) {
        if (apply_to_text(text)) pending_text=0;
    }
}
void em_voice_text_gone(uint64_t text) {
    if (text==pending_text) pending_text=0;
}
bool vn_voice_playing(void) { return atomic_load(&native_playing); }
/* CBgm interpolates between the two integer gain endpoints with its own timer.
   Preserve scene-authored gain and fades even when a different quiet level is selected. */
uint32_t em_voice_duck_target(uint32_t normal,uint32_t quiet) {
    const int level=g_pc.voice_duck_level;
    uint32_t target=quiet;
    if (level>=0 && level<=100 && normal<=10000)
        target=(uint32_t)(((uint64_t)normal*(unsigned)level+50)/100);
    if (trace()) {
        static int last_level=-2;
        static uint32_t last_normal=UINT32_MAX,last_quiet=UINT32_MAX;
        if (level!=last_level || normal!=last_normal || quiet!=last_quiet) {
            LOG("[voice-comfort] BGM endpoints normal=%u original_quiet=%u target=%u setting=%d\n",normal,quiet,target,level);
            last_level=level;last_normal=normal;last_quiet=quiet;
        }
    }
    return target;
}
// (fix4 H-07) A reboot starts the voice comfort state over as a cold start does: the PC setting wins the first tick
// (previous_* -1) instead of the last boot's Config value overwriting it, and no last-boot object stays pending.
RT_ON_RESET(voice_reset) {
    voice_object=new_voice_frame=pending_text=pending_frame=0;
    voice_samples=0;
    used_voice=false;
    atomic_store(&native_playing,false);
    previous_pc=previous_native=-1;
}
void em_voice_tick(void) {
    uint64_t now=renderer_present_count();
    if (pending_text && pending_frame!=now) pending_text=0;
    bool play=GUEST(uint64_t,BASE,0x814c68)!=0;
    bool old=atomic_exchange(&native_playing,play);
    int native=GUEST(int32_t,BASE,0x818d78);
    int pc=!!g_pc.voice_duck;
    if (native==0 || native==1) {
        if (pc!=previous_pc) { GUEST(int32_t,BASE,0x818d78)=pc; native=pc; }
        else if (native!=previous_native) {
            g_pc.voice_duck=native;
            pc=native;
            pc_store();
        }
        previous_pc=pc;previous_native=native;
    }
    if (trace() && old!=play) LOG("[voice-comfort] native_voice=%d bgm_envelope=%d frame=%llu\n",play,native,(unsigned long long)now);
}
