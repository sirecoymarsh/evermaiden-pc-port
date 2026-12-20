/* Japanese v0's event table and native ReplayMode scene transition, in a separate save profile. */
#include "evermaiden_review.h"
#include "paths.h"
#include "pc.h"
#include "hle.h"
#include "rt.h"
#include "settings.h"
#include <SDL3/SDL.h>
#include <ctype.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define COUNT 180
#define PATHCAP 1536
extern const char *g_romfs_dir;
static _Atomic int mode;
static char titles[COUNT][416], scripts[COUNT][12], glyphs[COUNT * 416];
static bool listed;
static char message[256];
/* Profile changes are published between guest boots, after outstanding I/O and
   guest threads are stopped. The SDL window, Vulkan device and cwd stay live. */
static char private_root[240], private_save[276], checkpoint_root[276], checkpoint_file[322], scene_title[350], next_title[350];
static _Atomic bool in_review, capturing, restoring;
static _Atomic int scene=-1, transition;
static int next_scene=-1,next_view;
static uint64_t capture_frame,restore_deadline;
static bool has_checkpoint;
static PcOptions personal_pc;
static __typeof__(g_settings) personal_settings;
static uint32_t (*resume_commands)[2];
static uint32_t saved_commands[3][2];
static const uint32_t load_commands[3][2]={{0,0},{5,0},{7,0x10020}};  // the original VM's Load(0)
extern bool vn_review_has_story(void);
extern void vn_review_at_title(void);
extern void menu_review_return_game(void);
extern uint64_t renderer_present_count(void);

int em_review_mode(void) { return atomic_load(&mode); }
uint32_t em_review_saved_flag(uint32_t original) {
    switch (em_review_mode()) {
    case 1: return 1;
    case 2: return 0;
    default: return original;
    }
}

int em_review_ex_value(unsigned index) {
    int m=em_review_mode();
    if (getenv("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-ex] flag=%u mode=%d\n",index,m);
    return m==1 ? 1 : m==2 ? 0 : -1;
}

// Title bank 0 constructs the screen, then chooses bank 1 (movies) or bank 2 (interactive title).
// The shared VM executes many other scripts with the same bank numbers.
uint32_t em_title_bank(uint64_t vm, uint32_t bank) {
    static _Atomic bool visited;
    const uint8_t *script=(const uint8_t *)(uintptr_t)vm;
    int pc=*(const int32_t *)(script+0x790);
    if (pc==2012 && *(const int32_t *)(script+0x788)==3946 && bank>=7 && bank<=12) {
        const uint32_t (*cmd)[2]=*(const uint32_t (**)[2])(script+0x118);
        if (cmd && cmd[1992][0]==0 && cmd[1992][1]==112 && cmd[1993][0]==8 &&
            cmd[2012][0]==7 && cmd[2012][1]==0x90057) {
            if (getenv("EVERMAIDEN_SCREEN_TRACE")) LOG("[title extras] select=%u\n",bank);
            if (bank==11) {
                extern void menu_request_movie_gallery(void);
                menu_request_movie_gallery();
                return 4;
            }
            return 5;
        }
    }
    if (bank!=1 || *(const int32_t *)(script+0x790)!=998 ||
        *(const int32_t *)(script+0x788)!=3946 || *(const uint64_t *)(script+0x158)) return bank;
    const uint32_t (*op)[2]=*(const uint32_t (**)[2])(script+0x118);
    if (!op || op[0][0]!=27 || op[0][1]!=0 || op[998][0]!=7 || op[998][1]!=0x90057 ||
        op[1001][0]!=27 || op[1001][1]!=1 || op[1205][0]!=27 || op[1205][1]!=2) return bank;
    vn_review_at_title();
    if (atomic_load(&restoring) && !resume_commands && op[1207][0]==44 && op[1208][0]==7 &&
        op[1208][1]==72 && op[1209][0]==29 && op[1210][0]==29 && op[1211][0]==44) {
        /* Bank 2 has initialized the native title. Use the original VM's Load(0)
           instruction. Only this guest's editable command array is changed. */
        resume_commands=(uint32_t (*)[2])(uintptr_t)&op[1209];
        memcpy(saved_commands,resume_commands,sizeof saved_commands);
        memcpy(resume_commands,load_commands,sizeof load_commands);
    }
    uint32_t next=atomic_exchange(&visited,true) ? 2 : 1;
    if (getenv("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-title] bank=%u\n",next);
    return next;
}

void em_review_set_mode(int value) { if (value >= 0 && value <= 2) atomic_store(&mode,value); }
const char *em_review_status(void) { return message; }

static bool pathcat(char *out,size_t cap,const char *a,const char *b) {
    int n=snprintf(out,cap,"%s/%s",a,b);
    return n>0 && (size_t)n<cap;
}
static bool isfile(const char *name) {
    SDL_PathInfo st;
    return SDL_GetPathInfo(name,&st) && st.type==SDL_PATHTYPE_FILE;
}
static bool regular_asset(const char *rel,char *out,size_t cap) {
    char base[PATHCAP];
    if (g_pc.korean_patch && pathcat(base,sizeof base,rt_data_root(),"korean/romfs")
        && pathcat(out,cap,base,rel) && isfile(out)) return true;
    return pathcat(out,cap,g_romfs_dir && *g_romfs_dir ? g_romfs_dir : "extracted/romfs",rel) && isfile(out);
}
bool em_review_override(const char *rel,char *out,size_t cap) {
    if (atomic_load(&scene)<0 || !rel) return false;
    while (*rel=='/') rel++;
    return !SDL_strcasecmp(rel,"Script/title.binu8") && SDL_strlcpy(out,scene_title,cap)<cap;
}
typedef struct { const uint8_t *b; size_t n, at; } Reader;
static bool word(Reader *r,uint32_t *v) {
    if (r->at>r->n || r->n-r->at<4) return false;
    const uint8_t *p=r->b+r->at;
    *v=(uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
    r->at+=4;
    return true;
}
static bool cell(Reader *r,uint32_t type,const char **str,size_t *len) {
    size_t n=0;
    *str=NULL; *len=0;
    if (type==1 || type==6) {
        uint32_t z;
        if (!word(r,&z) || z==0 || z>r->n-r->at) return false;
        const uint8_t *p=r->b+r->at;
        if (p[z-1] || memchr(p,0,z-1)) return false;
        *str=(const char*)p; *len=z-1; n=z;
    } else if (type==2) n=4;
    else if (type==3) n=1;
    else if (type==5) n=2;
    else return false;
    if (n>r->n-r->at) return false;
    r->at+=n;
    return true;
}
static bool scene_id(const char *s,size_t n) {
    return n==11 && !memcmp(s,"scr",3) && SDL_isdigit(s[3]) && SDL_isdigit(s[4]) && SDL_isdigit(s[5])
        && SDL_isdigit(s[6]) && !memcmp(s+7,".bin",4);
}
static bool read_chart(void) {
    if (listed) return true;
    char path[PATHCAP];
    if (!regular_asset("Config/event.datu8",path,sizeof path)) return false;
    size_t size;
    uint8_t *data=SDL_LoadFile(path,&size);
    if (!data) return false;
    Reader r={data,size,0};
    uint32_t cols=0,types[15]={0};
    bool ok=word(&r,&cols) && cols==15;
    for (uint32_t k=0;ok && k<cols;k++) ok=word(&r,types+k);
    size_t glyphlen=0;
    for (int i=0;i<COUNT && ok;i++) {
        for (uint32_t k=0;k<cols && ok;k++) {
            const char *s; size_t n;
            ok=cell(&r,types[k],&s,&n);
            if (ok && k==1) {
                ok=s && n && n<sizeof titles[0] && glyphlen+n+1<sizeof glyphs;
                if (ok) { memcpy(titles[i],s,n+1); memcpy(glyphs+glyphlen,s,n); glyphlen+=n; }
            } else if (ok && k==4) {
                ok=s && scene_id(s,n);
                for (int prev=0;ok && prev<i;prev++) ok=strcmp(scripts[prev],s)!=0;
                if (ok) memcpy(scripts[i],s,n+1);
            }
        }
    }
    listed=ok && r.at==r.n;
    if (!listed) glyphlen=0;
    glyphs[glyphlen]=0;
    SDL_free(data);
    return listed;
}
int em_review_scene_count(void) { return read_chart()?COUNT:0; }
const char *em_review_name(int i) { return i>=0 && i<em_review_scene_count()?titles[i]:""; }
const char *em_review_script(int i) { return i>=0 && i<em_review_scene_count()?scripts[i]:""; }
const char *em_review_glyphs(void) { read_chart(); return glyphs; }

static bool review_replay(uint8_t *data,size_t size,const char *dest,const char *selected) {
    if (size<25 || memcmp(data,"VER-1.00\0",9)) return false;
    Reader r={data,size,21}; uint32_t commands,nstrings;
    if (!word(&r,&commands) || commands>(size-r.at)/8) return false;
    r.at+=commands*8;
    if (!word(&r,&nstrings)) return false;
    int count=0;
    for (uint32_t k=0;k<nstrings;k++) {
        const char *s; size_t len;
        if (!cell(&r,1,&s,&len)) return false;
        if (scene_id(s,len)) { memcpy(data+(s-(const char*)data)+3,selected+3,4); count++; }
    }
    /* All 174 cases retain their original ten arguments, VM commands and return-to-title path. */
    return count==174 && SDL_SaveFile(dest,data,size);
}
static bool prepare_assets(const char *root,int index) {
    char dir[PATHCAP],sub[PATHCAP],src[PATHCAP],dst[PATHCAP];
    if (!pathcat(dir,sizeof dir,root,"review") || !SDL_CreateDirectory(dir)
        || !pathcat(sub,sizeof sub,dir,"Script") || !SDL_CreateDirectory(sub)
        || !regular_asset("Script/replaymode.binu8",src,sizeof src)
        || !pathcat(dst,sizeof dst,sub,"title.binu8")) return false;
    size_t size=0;
    uint8_t *data=SDL_LoadFile(src,&size);
    if (!data) return false;
    /* The engine requests Title once it has initialized. The isolated session uses its native replay start here. */
    bool ok=review_replay(data,size,dst,scripts[index]);
    SDL_free(data);
    return ok;
}
bool em_review_in_session(void) { return atomic_load(&in_review); }
bool em_review_in_scene(void) { return atomic_load(&scene)>=0; }
static bool error(const char *text) { SDL_strlcpy(message,text,sizeof message); return false; }

const char *em_review_save_dir(void) {
    if (atomic_load(&capturing)) return checkpoint_root;
    return em_review_in_session() ? private_save : NULL;
}
bool em_review_restore_slot(void) {
    if (!atomic_load(&restoring)) return false;
    // The VM has consumed Load(0). Restore its instructions before native Load
    // replaces the script, while this instruction array is still owned by it.
    if (resume_commands) { memcpy(resume_commands,saved_commands,sizeof saved_commands); resume_commands=NULL; }
    return true;
}
const char *em_review_slot_read(const char *rel) {
    if (!atomic_load(&restoring) || !rel) return NULL;
    while (*rel=='/') rel++;
    return !SDL_strcasecmp(rel,"Save01.dat") ? checkpoint_file : NULL;
}
void em_review_restored(unsigned success) {
    if (!atomic_exchange(&restoring,false)) return;
    resume_commands=NULL;
    if (!success) error("본문을 다시 읽지 못했습니다. 검수 전 임시 저장은 보관했습니다.");
    if (getenv("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-review] restored=%u\n",success);
}
static bool new_profile(void) {
    char suffix[96];
#ifdef _WIN32
    unsigned pid=(unsigned)GetCurrentProcessId();
#else
    unsigned pid=(unsigned)SDL_GetTicks();
#endif
    snprintf(suffix,sizeof suffix,"%lld-%u-%llu",(long long)time(NULL),pid,(unsigned long long)SDL_GetTicksNS());
    return SDL_CreateDirectory("review-sessions") && pathcat(private_root,sizeof private_root,"review-sessions",suffix)
        && SDL_CreateDirectory(private_root) && pathcat(private_save,sizeof private_save,private_root,"save")
        && SDL_CreateDirectory(private_save) && pathcat(checkpoint_root,sizeof checkpoint_root,private_root,"before")
        && SDL_CreateDirectory(checkpoint_root) && pathcat(checkpoint_file,sizeof checkpoint_file,checkpoint_root,"save_0/Save01.dat");
}
static bool switch_view(int view,int index) {
    if (atomic_load(&transition) || atomic_load(&restoring)) return false;
    if (view==em_review_mode() && index==atomic_load(&scene) && (view==0 || em_review_in_session())) return true;
    if (!em_review_in_session() && view && !new_profile()) return error("검수용 저장 폴더를 만들 수 없습니다.");
    if (index>=0) {
        char folder[320],name[30];
        snprintf(name,sizeof name,"scene-%03d",index+1);
        if (!pathcat(folder,sizeof folder,private_root,name) || !SDL_CreateDirectory(folder)
            || !prepare_assets(folder,index) || !pathcat(next_title,sizeof next_title,folder,"review/Script/title.binu8"))
            return error("원작의 회상 진입 자료를 확인할 수 없습니다.");
    }
    next_view=view; next_scene=index; capture_frame=0; message[0]=0;
    atomic_store(&transition,1);
    return true;
}
bool em_review_launch(int index) {
    if (index<0 || index>=em_review_scene_count()) return error("장면 목록을 읽을 수 없습니다.");
    return switch_view(em_review_mode()==2?2:1,index);
}
bool em_review_browse(int view) { return view>=0 && view<=2 && switch_view(view,-1); }
void em_review_leave(void) { em_review_browse(0); }

void em_review_tick(Cpu *cpu) {
    if (atomic_load(&restoring) && renderer_present_count()>restore_deadline) {
        // (fix4 M-07) A timeout between the title's Load(0) patch (em_title_bank) and its run left the patch in the
        // title script, to run later with `restoring` off: the personal Save01 was loaded. The title's own commands go
        // back first - only while that array still holds the patch (the same script). Game thread, as em_title_bank
        // and em_review_restore_slot.
        if (resume_commands && !memcmp(resume_commands,load_commands,sizeof load_commands))
            memcpy(resume_commands,saved_commands,sizeof saved_commands);
        em_review_restored(0);
    }
    int stage=atomic_load(&transition);
    if (stage!=1 && stage!=2) return;
    if (stage==1 && next_view && !em_review_in_session() && vn_review_has_story()) {
        /* Save into the isolated checkpoint mount. It never occupies a personal slot. */
        atomic_store(&capturing,true);
        atomic_store(&transition,2);
        capture_frame=renderer_present_count();
        Cpu original=*cpu;
        cpu->x[0]=UINT64_C(0x7000780d90); cpu->x[1]=0; cpu->x[2]=0; cpu->x[3]=255;
        guest_call(cpu,UINT64_C(0x70004eb640));
        bool accepted=(cpu->x[0]&1)!=0;
        *cpu=original;
        if (!accepted) {
            atomic_store(&capturing,false); atomic_store(&transition,0);
            error("현재 본문을 임시 저장할 수 없습니다.");
        }
        return;
    }
    if (stage==2) {
        SDL_PathInfo st;
        if (!SDL_GetPathInfo(checkpoint_file,&st) || st.size<256) {
            if (renderer_present_count()-capture_frame>450) {
                atomic_store(&capturing,false); atomic_store(&transition,0);
                error("검수 전 본문 저장을 확인할 수 없습니다.");
            }
            return;
        }
        has_checkpoint=true;
    }
    atomic_store(&transition,3);
    menu_review_return_game();
    rt_request_reboot(RT_REBOOT_GAME);
}
void em_review_boot_boundary(void) {
    if (atomic_load(&transition)!=3) return;
    bool was=em_review_in_session();
    if (next_view && !was) { personal_pc=g_pc; personal_settings=g_settings; }
    if (!next_view && was) { g_pc=personal_pc; g_settings=personal_settings; }
    atomic_store(&capturing,false);
    atomic_store(&in_review,next_view!=0);
    if (next_scene>=0) SDL_strlcpy(scene_title,next_title,sizeof scene_title);
    atomic_store(&scene,next_scene);
    em_review_set_mode(next_view);
    if (!next_view) { restore_deadline=renderer_present_count()+1200; atomic_store(&restoring,has_checkpoint); has_checkpoint=false; }
    atomic_store(&transition,0);
    if (getenv("EVERMAIDEN_SCREEN_TRACE"))
        LOG("[vn-review] same-window mode=%d scene=%d resume=%d\n",next_view,next_scene,atomic_load(&restoring));
}
