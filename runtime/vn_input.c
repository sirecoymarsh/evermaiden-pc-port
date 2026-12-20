// EVERMAIDEN Switch v0. Screen events are emitted only for the matching build ID.
#include "hle.h"
#include "pc.h"
#include "input_bind.h"
#include "evermaiden_lyrics.h"
#include <errno.h>
#include <stdatomic.h>
#include <sys/stat.h>

#define GAME_BASE 0x7000000000ull
#define BUTTON(slot) (UINT64_C(1) << (slot))
enum ScreenBits {
    STORY = 1, BACKLOG = 2, SYSTEM = 4, SLOTS = 8, CONFIRM = 16,
    MENU_BG = 32, OPTIONS = 64, CHOICE = 128, EXTRA = 256, THUMBNAILS = 512, MANUAL = 1024
};
enum Action { NONE, SAVE, LOAD, QUICK, AUTO };
enum { NORMAL_SLOTS = 60 };
extern uint64_t renderer_present_count(void);
static _Atomic unsigned active_calls, last_frame, previous_frame;
static _Atomic bool story_context;
static _Atomic uint64_t extra_callback;
static _Atomic bool cg_picture;
static _Atomic int cg_step;
static _Atomic int request, backlog_command = -1;
static _Atomic uint64_t pad_pulse;
static bool saving;
static int saved_slot;
static uint64_t save_started, load_started;
static _Atomic bool menu_skip, stop_skip, stop_auto, native_auto, native_skip;
static _Atomic int native_mode, auto_rate=1;
static const volatile uint8_t *const game=(const volatile uint8_t *)(uintptr_t)GAME_BASE;
static uint32_t game_u32(unsigned offset) {
    return *(const volatile uint32_t *)(game+offset);
}
static void observe_story(void) {
    int mode=(int)game_u32(0x815e50);
    bool automatic=game[0x815e81]!=0, skip=game[0x815e82]!=0;
    int old=atomic_exchange(&native_mode,mode);
    atomic_store(&native_auto,automatic);
    atomic_store(&native_skip,skip);
    if (!automatic) atomic_store(&auto_rate,1);
    if (old!=mode && ENV("EVERMAIDEN_SCREEN_TRACE"))
        LOG("[vn-mode] frame=%llu state=%x auto=%d skip=%d wait=%u\n",
            (unsigned long long)renderer_present_count(), mode, automatic, skip, game_u32(0x815ec8));
}
static _Atomic int menu_request, highlighted_row=-1, hover_button=-1, click_button=-1;
static int pending_mode;
static uint64_t mode_started;
enum { AUTO_PIN=72, AUTO_CLOSE, AUTO_SLIDER, SYSTEM_FIRST=523, SYSTEM_ROWS=8 };
enum { SPEED_X=207, SPEED_TRAVEL=252 };
typedef struct { int16_t x, y, open_y, thumb; } AutoLayout;
static _Atomic(AutoLayout) auto_layout;
static _Atomic int speed_position=-1;
static _Atomic bool over_auto_panel, saw_story, left_auto, request_system_menu;
static int mouse_capture=-1, speed_grab;  // SDL thread, -1 when the left button is up.
static bool guest_heap(uint64_t p) { return p>=UINT64_C(0x7100000000) && p<UINT64_C(0x8000000000); }
// (fix4 H-07) A reboot (review-mode switch) keeps no last-boot screen bits, guest pointers or pending actions: an S
// save under way (its toast landed in the next boot and S stayed ignored until then) or a queued system menu (a Y
// press in the next boot's first text). Runs after every guest thread stopped.
RT_ON_RESET(vn_input_reset) {
    atomic_store(&active_calls,0); atomic_store(&last_frame,0); atomic_store(&previous_frame,0);
    atomic_store(&story_context,false); atomic_store(&saw_story,false);
    atomic_store(&extra_callback,0);
    atomic_store(&request,NONE); atomic_store(&backlog_command,-1); atomic_store(&pad_pulse,0);
    atomic_store(&menu_request,0);
    saving=false; save_started=load_started=0;
    atomic_store(&menu_skip,false); atomic_store(&stop_skip,false); atomic_store(&stop_auto,false);
    atomic_store(&left_auto,false); atomic_store(&request_system_menu,false);
}

// CSystemMenu owns the active 16-byte button handles at +f8..+100, as its vtable[4]
// walks them. CSystemMenuButton's focus setter (+5c7ce0) stores bool at +134.
static void observe_system_menu(uint64_t object) {
    int selected=-1;
    const uint64_t *menu=(const uint64_t *)(uintptr_t)object;
    if (menu[0]==GAME_BASE+0x66fe58) {
        uint64_t begin=menu[0xf8/8], end=menu[0x100/8];
        if (guest_heap(begin) && (end==begin+8*16 || end==begin+6*16)) {
            for (int i=0; i<(int)((end-begin)/16); ++i) {
                uint64_t p=*(const uint64_t *)(uintptr_t)(begin+i*16);
                if (!guest_heap(p) || *(const uint64_t *)(uintptr_t)p!=GAME_BASE+0x66ff48) { selected=-1; break; }
                if (*(const uint8_t *)(uintptr_t)(p+0x134)) {
                    if (selected>=0) { selected=-1; break; }
                    selected=i;
                }
            }
        }
    }
    int old=atomic_exchange(&highlighted_row,selected);
    if (old!=selected && ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-input] system row=%d\n",selected);
}
// The original scrollbar stores an offset, viewport size, and content size;
// CBackLogManager[9] moves its sentence objects by each offset change.
static _Atomic int scroll_left, scroll_right, track_top, track_bottom, thumb_top, thumb_height;
static _Atomic int drag_fraction=-1;
static int grab_offset=-1;  // SDL event thread only.
static uint64_t backlog_bar(void) {
    uint64_t bar=*(const volatile uint64_t *)(game+0x814de8);
    return guest_heap(bar) && *(const uint64_t *)(uintptr_t)bar==GAME_BASE+0x66e830 ? bar : 0;
}
static void observe_backlog(void) {
    uint64_t bar=backlog_bar();
    if (!bar) return;
    const float *bounds=(const float *)(uintptr_t)(bar+0x164);
    atomic_store(&scroll_left,(int)bounds[0]);
    atomic_store(&scroll_right,(int)bounds[2]);
    atomic_store(&track_top,(int)bounds[1]);
    atomic_store(&track_bottom,(int)bounds[3]);
    atomic_store(&thumb_top,(int)bounds[5]);
    atomic_store(&thumb_height,(int)(bounds[7]-bounds[5]));
}
static _Atomic unsigned choices;
static _Atomic int choice_cursor=-1, numbered_choice=-1;
#ifdef EVERMAIDEN_QA_INPUT
static _Atomic uint64_t qa_choice_manager;
int qa_choice_ids(int slot,int *cursor) {
    uint64_t object=atomic_load(&qa_choice_manager);
    if (!object || slot<0 || slot>=16 || !(atomic_load(&choices)&(1u<<slot))) return -999;
    const uint64_t *mgr=(const uint64_t *)(uintptr_t)object;
    *cursor=*(const int32_t *)(uintptr_t)(object+0x1e0);
    uint64_t p=mgr[0xd0/8+slot*2];
    return guest_heap(p)?*(const int32_t *)(uintptr_t)(p+0x44):-999;
}
int qa_choice_result(void) {
    uint64_t instance=*(const volatile uint64_t *)(game+0x815df0);
    return guest_heap(instance)?*(const volatile int32_t *)(uintptr_t)(instance+0x768):-999;
}
#endif
static int choice_target=-1;
static uint64_t choice_started, choice_press;
static void observe_choices(uint64_t object) {
    // Original navigation (5b62d4..5b6498) searches 16 handles, tests each
    // option's vtable[26], and stores the native cursor at +1e0.
    const uint64_t *mgr=(const uint64_t *)(uintptr_t)object;
    unsigned mask=0;
    if (mgr[0]==GAME_BASE+0x66ee48) {
        for (int slot=0; slot<16; ++slot) {
            uint64_t ptr=mgr[0xd0/8+slot*2];
            if (!guest_heap(ptr)) continue;
            const uint64_t *item=(const uint64_t *)(uintptr_t)ptr;
            uint64_t kind=item[0], phase=item[0xd0/8];
            // Both native selectable() implementations compare their member
            // function and its adjustment (5b2e50 and 51ffb4).
            if ((kind==GAME_BASE+0x66ed30 && phase==GAME_BASE+0x5b2fa0) ||
                (kind==GAME_BASE+0x66d5d0 && phase==GAME_BASE+0x520104)) {
                if (!item[0xd8/8]) mask|=1u<<slot;
            }
        }
    }
    int cursor=*(const int32_t *)(uintptr_t)(object+0x1e0);
#ifdef EVERMAIDEN_QA_INPUT
    atomic_store(&qa_choice_manager,object);
#endif
    int old=atomic_exchange(&choice_cursor,cursor);
    unsigned before=atomic_exchange(&choices,mask);
    if ((old!=cursor || before!=mask) && ENV("EVERMAIDEN_SCREEN_TRACE"))
        LOG("[vn-choice] frame=%llu mask=%x cursor=%d\n",(unsigned long long)renderer_present_count(),mask,cursor);
}
static int backlog_left, backlog_dir;
static uint64_t backlog_start;
#ifdef EVERMAIDEN_QA_INPUT
static _Atomic uint64_t qa_message;
extern void qa_input_snapshot(uint64_t frame, uint64_t message);
#endif


void vn_screen_event(uint64_t pc, uint64_t object) {
    unsigned bit;
    switch (pc - GAME_BASE) {
    case 0x4d6880: {
        bit=EXTRA;
        // CExtraMode[2] dispatches this member-function pointer at 4d6978.
        uint64_t callback=*(const uint64_t *)(uintptr_t)(object+0x140);
        const uint64_t *extra=(const uint64_t *)(uintptr_t)object;
        uint64_t begin=extra[0x328/8], end=extra[0x330/8], cursor=extra[0x340/8];
        // The sole transition at 4d0bb0 displays this CG variant, installs
        // viewer callback 4d4a3c and writes the native full-picture state.
        bool picture=extra[0]==GAME_BASE+0x66b8f8 && callback==GAME_BASE+0x4d4a3c &&
            game_u32(0x815e50)==0x20000 && guest_heap(begin) && begin<=cursor &&
            cursor<end && (cursor-begin)%8==0 && (end-begin)%8==0;
        bool previous=atomic_exchange(&cg_picture,picture);
        if (previous!=picture && ENV("EVERMAIDEN_SCREEN_TRACE"))
            LOG("[vn-cg] frame=%llu viewer=%d variants=%llu\n",(unsigned long long)renderer_present_count(),
                picture,(unsigned long long)(picture?(end-begin)/8:0));
        uint64_t old=atomic_exchange(&extra_callback,callback);
        if (old!=callback && ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-extra] callback=%llx\n",(unsigned long long)callback);
        break;
    }
    case 0x4b9ad8:
        // Replay thumbnails share this method with CGs, with a separate vtable.
        if (*(const uint64_t *)(uintptr_t)object!=GAME_BASE+0x66ad18) return;
        bit=THUMBNAILS; break;
    case 0x51c820: bit = STORY; atomic_store(&saw_story,true); observe_story(); break;
    case 0x4a4390: bit=BACKLOG; observe_backlog(); break;
    case 0x5c794c: bit = SYSTEM; observe_system_menu(object); break;
    case 0x54609c: bit = SLOTS; break;
    case 0x4bd454: bit = CONFIRM; break;
    case 0x501c60:
        if (*(const uint64_t *)(uintptr_t)object!=GAME_BASE+0x66c2f8) return;
        bit=MANUAL; break;
    case 0x511db4: bit = MENU_BG; break;
    case 0x4c0590: bit = OPTIONS; break;
    case 0x51fc8c: case 0x5b2424: bit=CHOICE; break;
    case 0x5b35b0: bit=CHOICE; observe_choices(object); break;
    default: return;
    }
#ifdef EVERMAIDEN_QA_INPUT
    if (bit==STORY) atomic_store(&qa_message,object);
#endif
    (void)object;
    atomic_fetch_or_explicit(&active_calls,bit,memory_order_relaxed);
}

void vn_frame_drawn(uint64_t frame) {
    unsigned current = atomic_exchange_explicit(&active_calls,0,memory_order_relaxed);
    unsigned old = atomic_exchange_explicit(&last_frame,current,memory_order_relaxed);
    atomic_store_explicit(&previous_frame,old,memory_order_relaxed);
    if (old != current && ENV("EVERMAIDEN_SCREEN_TRACE"))
        LOG("[vn-screen] frame=%llu mask=%x\n",(unsigned long long)frame,current);
}

static unsigned screens(void) {
    // Overlay entry is observed immediately. Keep it blocked through a frame boundary,
    // even if its method runs later than the message updater on that frame.
    return atomic_load(&active_calls) | atomic_load(&last_frame) | atomic_load(&previous_frame);
}
bool vn_hooks_ready(void) { return screens() != 0; }
// The title settings instantiate CMessageWindow to preview text. Only an actual
// reading state establishes a story. Keep it while menus or a scene effect hide the text.
void vn_review_at_title(void) { atomic_store(&story_context,false); }
bool vn_review_has_story(void) { return atomic_load(&story_context) && !(screens()&EXTRA); }
bool vn_story_alone(void) {
    int mode=atomic_load(&native_mode);
    return screens()==STORY && (mode==1 || mode==0x400 || mode==0x800 ||
        (mode==0x100000 && atomic_load(&native_skip)));
}
bool vn_auto_on(void) { return !(screens() & ~STORY) && atomic_load(&native_auto); }
int vn_auto_rate(void) { return vn_auto_on() ? atomic_load(&auto_rate) : 1; }
void vn_auto_cycle(void) {
    if (!vn_auto_on()) return;
    int rate=atomic_load(&auto_rate)%5+1;
    atomic_store(&auto_rate,rate);
    if (ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-input] auto rate=%d\n",rate);
}
void vn_auto_off(void) {
    if (vn_auto_on()) {
        atomic_store(&left_auto,true);
        atomic_store(&stop_auto,true);
    }
}
bool vn_escape_auto(bool menu_binding) {
    if (vn_auto_on() && !atomic_load(&stop_auto)) {
        vn_auto_off();
        return true;
    }
    if (menu_binding && atomic_exchange(&left_auto,false) && !(screens() & ~STORY) &&
        (!vn_story_alone() || atomic_load(&stop_auto))) {
        // A background effect can temporarily suspend CMessageWindow. Remember
        // the second Esc until the original script accepts its normal Y action.
        atomic_store(&request_system_menu,true);
        if (ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-pointer] system menu queued after auto\n");
        return true;
    }
    return false;
}
int32_t vn_auto_wait_limit(int32_t frames) {
    // Original main+4e87d4 compares one line's timer with this threshold.
    // +4e87dc checks the original voice-wait setting and active voice separately.
    return frames>0 && game_u32(0x815e50)==0x400 && game[0x815e81]
        ? frames/atomic_load(&auto_rate) : frames;
}
uint64_t vn_held_skip_buttons(bool held) {
    static bool previous, started;
    static uint64_t stop_after, stop_deadline, stop_until;
    uint64_t frame=renderer_present_count();
    bool story=vn_story_alone(), skipping=atomic_load(&native_skip);
    if (held && !previous && story) {
        started=true;
        stop_deadline=0;
        if (ENV("EVERMAIDEN_SCREEN_TRACE"))
            LOG("[vn-hold] frame=%llu press mode=%x\n",(unsigned long long)frame,atomic_load(&native_mode));
    }
    if ((screens()&(SYSTEM|SLOTS|CHOICE|CONFIRM|OPTIONS|EXTRA|BACKLOG))!=0) started=false;
    if ((!held && previous && started) || atomic_exchange(&stop_skip,false)) {
        // The native input sampler must see a release before receiving a
        // separate toggle. If natural button release stops skip, send nothing.
        stop_after=frame+3;
        stop_deadline=frame+24;
        started=false;
        if (ENV("EVERMAIDEN_SCREEN_TRACE"))
            LOG("[vn-hold] frame=%llu release mode=%x skip=%d\n",(unsigned long long)frame,atomic_load(&native_mode),skipping);
    }
    previous=held;
    if (story && skipping && stop_deadline && frame>=stop_after && frame<=stop_deadline) {
        stop_until=frame+8;
        stop_deadline=0;
    }
    if (frame>stop_deadline) stop_deadline=0;
    return story && ((held && started) || frame<stop_until) ? BUTTON(BIND_R) : 0;
}
bool vn_backlog_up(void) { return (screens() & (BACKLOG | CONFIRM)) == BACKLOG; }
bool vn_menu_up(void) { return (screens() & (SYSTEM | SLOTS | CONFIRM)) == SYSTEM; }
bool vn_manual_up(void) { return (screens()&(MANUAL|CONFIRM))==MANUAL; }
bool vn_options_up(void) { return (screens() & (OPTIONS | CONFIRM)) == OPTIONS; }
static unsigned available_choices(void) {
    unsigned s=screens();
    return (s&(CHOICE|SYSTEM|SLOTS|CONFIRM|OPTIONS|EXTRA))==CHOICE ? atomic_load(&choices) : 0;
}
int vn_choice_count(void) {
    unsigned mask=available_choices();
    int count=0;
    while (mask) { mask&=mask-1; ++count; }
    return count;
}
bool vn_choice_pick(int n) {
    if (n<1 || n>9) return false;
    unsigned mask=available_choices();
    for (int i=0; i<16; ++i) {
        if ((mask&(1u<<i)) && --n==0) { atomic_store(&numbered_choice,i); return true; }
    }
    return false;
}

bool vn_cg_view_up(void) {
    return (screens()&(EXTRA|SLOTS|CONFIRM|OPTIONS))==EXTRA && atomic_load(&cg_picture);
}
void vn_cg_step(int direction) {
    if (vn_cg_view_up() && direction) atomic_store(&cg_step,direction<0?-1:1);
}
void vn_menu_action(int which) {
    if ((which==0 || which==1) && vn_menu_up()) atomic_store(&menu_request,which+1);
}
// Coordinates arrive on the 1280x720 touch plane. These bounds are the native
// 1920x1080 system rows and the controls in System/speedcontrolbar.spm.
bool vn_panel_mouse(int x,int y,int phase) {
    int gx=x*3/2, gy=y*3/2;
    AutoLayout bar=atomic_load(&auto_layout);
    int local_x=gx-bar.x, local_y=gy-bar.y;
    bool over=bar.open_y>0 && local_x>=26 && local_x<520 && gy>=bar.open_y && gy<1080;
    atomic_store(&over_auto_panel,over || (mouse_capture==AUTO_SLIDER && phase!=2));
    if (phase!=0 && mouse_capture>=0) {
        if (mouse_capture==AUTO_SLIDER && bar.open_y>0) {
            int position=local_x-SPEED_X-speed_grab;
            atomic_store(&speed_position,position<0?0:position>SPEED_TRAVEL?SPEED_TRAVEL:position);
        }
        if (phase==2) mouse_capture=-1;
        return true;
    }
    if (phase==2) return false;
    if (vn_menu_up() && atomic_load(&native_mode)==0x40) {
        int row=(gy-41)/130;
        if (gx>=1582 && gx<1897 && gy>=41 && row<SYSTEM_ROWS && (gy-41)%130<88) {
            int id=SYSTEM_FIRST+row;
            if (phase==0) {
                mouse_capture=id;
                atomic_store(&click_button,id);
            } else atomic_store(&hover_button,id);
        } else if (phase==0) mouse_capture=0;
        return true;
    }
    if (!over || phase!=0) return false;
    // The resting strip can reveal an unpinned panel. Only its visible controls act.
    mouse_capture=0;
    if (local_y<0 || local_y>=42) return true;
    if ((local_x>=34 && local_x<82) || (local_x>=85 && local_x<133)) {
        mouse_capture=local_x<82?AUTO_PIN:AUTO_CLOSE;
        atomic_store(&click_button,mouse_capture);
    } else if (local_x>=SPEED_X-12 && local_x<=SPEED_X+SPEED_TRAVEL+12) {
        mouse_capture=AUTO_SLIDER;
        int position=local_x-SPEED_X;
        int distance=position-bar.thumb;
        speed_grab=distance>=-9 && distance<=9 ? distance : 0;
        position-=speed_grab;
        atomic_store(&speed_position,position<0?0:position>SPEED_TRAVEL?SPEED_TRAVEL:position);
    }
    return true;
}

static uint64_t ptr_at(uint64_t p) { return *(const uint64_t *)(uintptr_t)p; }
static int32_t int_at(uint64_t p) { return *(const int32_t *)(uintptr_t)p; }
static uint64_t registered_button(int id) {
    uint64_t begin=ptr_at(GAME_BASE+0x814d50), end=ptr_at(GAME_BASE+0x814d58);
    if (!guest_heap(begin) || end<=begin || (uint64_t)id>=(end-begin)/16) return 0;
    uint64_t item=ptr_at(begin+id*16);
    return guest_heap(item) && int_at(item+0x44)==id ? item : 0;
}
static void call_control(Cpu *c,unsigned offset,uint64_t object,int argument) {
    Cpu before=*c;
    c->x[0]=object;
    c->x[1]=(uint32_t)argument;
    c->x[2]=0;
    guest_call(c,GAME_BASE+offset);
    *c=before;
}
static void panel_tick(Cpu *c) {
    int hover=atomic_exchange(&hover_button,-1);
    int click=atomic_exchange(&click_button,-1);
    int speed=atomic_exchange(&speed_position,-1);
    const uint64_t manager=GAME_BASE+0x791e70;
    int target=click>=SYSTEM_FIRST?click:hover;
    if (target>=SYSTEM_FIRST && target<SYSTEM_FIRST+SYSTEM_ROWS && vn_menu_up() && game_u32(0x815e50)==0x40) {
        uint64_t item=registered_button(target);
        if (item && ptr_at(item)==GAME_BASE+0x66ff48 && *(const uint8_t *)(uintptr_t)(item+0x9c)) {
            // The same retained focus handle and command dispatcher used by the controller.
            call_control(c,0x4af848,manager,target);
            if (click==target) call_control(c,0x4abb8c,manager,target);
            if (ENV("EVERMAIDEN_SCREEN_TRACE"))
                LOG("[vn-pointer] frame=%llu system=%d action=%s\n",(unsigned long long)renderer_present_count(),
                    target-SYSTEM_FIRST,click==target?"click":"hover");
        }
    }

    // The native controller path keeps the bar visible while navigating.
    // A desktop pointer leaving or entering an unpinned bar uses its original
    // slide-out / slide-in methods and their current animation position.
    static bool mouse_on_bar;
    uint64_t bar=ptr_at(GAME_BASE+0x814e38);
    if (!guest_heap(bar) || ptr_at(bar)!=GAME_BASE+0x669f40) bar=0;
    // CMessageWindow isn't updated during every story effect. The native
    // auto flag and CAutoModeBar outlive those gaps in screen callbacks.
    bool automatic=game[0x815e81]!=0;
    atomic_store(&native_auto,automatic);
    if (!automatic) atomic_store(&auto_rate,1);
    bool active=bar && vn_auto_on();
    if (ENV("EVERMAIDEN_SCREEN_TRACE")) {
        static int previous=-1;
        if ((int)active!=previous) {
            previous=active;
            LOG("[vn-pointer] frame=%llu auto panel=%d native=%x\n",
                (unsigned long long)renderer_present_count(),active,game_u32(0x815e50));
        }
    }
    bool hover_panel=active && atomic_load(&over_auto_panel);
    if (active && mouse_on_bar!=hover_panel) {
        uint64_t pin=ptr_at(bar+0x150);
        int target_y=int_at(bar+0x104);
        if (pin && !int_at(pin) && target_y!=int_at(bar+(hover_panel?0x120:0x128)))
            call_control(c,hover_panel?0x4a57f8:0x4a58c8,bar,0);
    }
    mouse_on_bar=hover_panel;
    AutoLayout layout={0};
    if (active) {
        uint64_t slider=registered_button(AUTO_SLIDER);
        if (slider && ptr_at(slider)==GAME_BASE+0x66f320 && ptr_at(slider+0x28)==bar) {
            uint64_t table=ptr_at(GAME_BASE+0x8135c0), value=table?ptr_at(table+AUTO_SLIDER*0x50+0x10):0;
            int limit=int_at(slider+0x148);
            if (value && limit>0 && int_at(slider+0x60)==SPEED_TRAVEL) {
                if (speed>=0) {
                    int setting=(int)(((int64_t)speed*limit+SPEED_TRAVEL/2)/SPEED_TRAVEL);
                    call_control(c,0x5b7610,slider,setting);
                    if (ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-pointer] speed=%d/%d\n",int_at(value),limit);
                }
                layout=(AutoLayout){int_at(bar+0x48),int_at(bar+0x4c),int_at(bar+0x120),
                                    (int)((int64_t)int_at(value)*SPEED_TRAVEL/limit)};
            }
        }
        if (click==AUTO_PIN || click==AUTO_CLOSE) {
            uint64_t item=registered_button(click);
            if (item && ptr_at(item+0x28)==bar) {
                call_control(c,0x4abb8c,manager,click);
                if (click==AUTO_CLOSE) atomic_store(&left_auto,true);
                if (ENV("EVERMAIDEN_SCREEN_TRACE")) {
                    uint64_t pin=ptr_at(bar+0x150);
                    LOG("[vn-pointer] auto button=%d pin=%d auto=%d\n",click,pin?int_at(pin):-1,game[0x815e81]);
                }
            }
        }
    }
    atomic_store(&auto_layout,layout);
    if (!active) atomic_store(&over_auto_panel,false);
}

static bool queue_story_action(enum Action action) {
    if (!vn_story_alone()) {
        // S / L have no other use: say why nothing happened (Q stays a bound game button elsewhere)
        if (action == SAVE) vn_toast("이야기 화면에서만 S 로 저장할 수 있습니다", 2200);
        if (action == LOAD) vn_toast("이야기 화면에서만 L 로 불러올 수 있습니다", 2200);
        return false;
    }
    int empty = NONE;
    atomic_compare_exchange_strong(&request,&empty,action);
    return true;
}
bool vn_key_save(void) { return queue_story_action(SAVE); }
bool vn_key_load(void) { return queue_story_action(LOAD); }
bool vn_key_quick(void) { return queue_story_action(QUICK); }
bool vn_key_auto(void) { return queue_story_action(AUTO); }

static void save_path(int slot,char path[1200]) {
    // (fix4 N-04) the folder the game's next mount will use (fs.c's rule), not the global the last mount left behind:
    // right after a review-entry checkpoint timed out, that still named the checkpoint folder while the save itself
    // went to save/ - S could pick a slot that is taken there and overwrite it without the usual check
    extern const char *em_review_save_dir(void);
    const char *dir=em_review_save_dir();
    if (!dir) dir=getenv("LARECOMP_SAVE_DIR");
    if (!dir) dir="save";
    snprintf(path,1200,"%s/save_0/Save%02d.dat",dir,slot);
}

// Continue after the newest normal slot, wrapping once. A locked normal slot
// is unavailable even when its file was removed externally.
static int next_slot(void) {
    bool empty[NORMAL_SLOTS] = {0};
    time_t latest = 0;
    int newest = -1;
    const volatile uint32_t *locked = (const volatile uint32_t *)(uintptr_t)(GAME_BASE + 0x817c90);
    for (int i = 0; i < NORMAL_SLOTS; ++i) {
        char path[1200];
        struct stat sb;
        save_path(i+1,path);
        if (stat(path,&sb) == 0) {
            // Older builds could leave a zero-byte slot after a failed first Commit. Reuse it only when it
            // is unlocked, old enough not to be in creation, and has no working copy beside it.
            bool reusable = false;
            if (S_ISREG(sb.st_mode) && sb.st_size == 0 && !locked[i] && time(NULL) - sb.st_mtime >= 2) {
                char pending[1220];
                struct stat work;
                int n = snprintf(pending,sizeof pending,"%s.pending",path);
                reusable = n > 0 && n < (int)sizeof pending && stat(pending,&work) != 0 && errno == ENOENT;
            }
            if (reusable) empty[i]=true;
            else if (sb.st_mtime >= latest) { latest=sb.st_mtime; newest=i; }
        } else if (errno == ENOENT && !locked[i]) {
            empty[i]=true;
        }
    }
    for (int step=1; step<=NORMAL_SLOTS; ++step) {
        int i=(newest+step)%NORMAL_SLOTS;
        if (empty[i]) return i+1;
    }
    return 0;
}

static void start_save(Cpu *c, uint64_t frame) {
    if (saving) return;
    int slot=next_slot();
    if (!slot) { vn_toast("사용 가능한 일반 저장 칸이 없습니다",2600); return; }
    // The original normal-save callsite at main+4e21e0 uses its save system,
    // zero-based slot, zero (take the screen thumbnail), and 0xff.
    // The same save-system singleton is referenced at main+558900.
    Cpu before=*c;
    c->x[0]=GAME_BASE+0x780d90;
    c->x[1]=(uint32_t)(slot-1);
    c->x[2]=0;
    c->x[3]=0xff;
    saving=true;
    saved_slot=slot;
    save_started=frame;
    guest_call(c,GAME_BASE+0x4eb640);
    bool accepted=(c->x[0]&1)!=0;
    *c=before;
    LOG("[vn-input] manual slot=%d native_result=%d\n",slot,accepted);
    if (!accepted) { saving=false; vn_toast("지금은 저장할 수 없습니다",2500); }
}

static void finish_save(uint64_t frame) {
    if (!saving || frame<save_started+2) return;
    char path[1200], message[100];
    struct stat sb;
    save_path(saved_slot,path);
    if (stat(path,&sb)==0 && sb.st_size>16) {
        snprintf(message,sizeof message,"%d번 칸에 저장했습니다",saved_slot);
        LOG("[vn-input] manual slot=%d bytes=%lld\n",saved_slot,(long long)sb.st_size);
        saving=false;
        vn_toast(message,2300);
    } else if (frame-save_started>360) {
        saving=false;
        vn_toast("저장 파일을 확인할 수 없습니다",2500);
    }
}

void vn_user_input(bool escape) {
    if (!escape) {
        atomic_store(&left_auto,false);
        atomic_store(&request_system_menu,false);
    }
    // A new click/key may replace a queued number while a native fade ends.
    atomic_store(&numbered_choice,-2);
    if (atomic_exchange(&menu_skip,false)) atomic_store(&stop_skip,true);
}
void vn_blur(void) {
    extern void em_music_drag_cancel(void);
    em_music_drag_cancel();
    vn_user_input(false);
    if (atomic_load(&native_skip)) atomic_store(&stop_skip,true);
    atomic_store(&backlog_command,-1);
    atomic_store(&drag_fraction,-1);
    grab_offset=-1;
    atomic_store(&request,NONE);
    atomic_store(&menu_request,0);
    mouse_capture=-1;
    atomic_store(&hover_button,-1);
    atomic_store(&click_button,-1);
    atomic_store(&speed_position,-1);
    atomic_store(&over_auto_panel,false);
}
void vn_backlog_key(int which) {
    if (which>=0 && which<=5 && vn_backlog_up()) atomic_store(&backlog_command,which);
}

bool vn_backlog_mouse(int x,int y,int phase) {
    // Convert the 1280x720 touch plane to the game's 1920x1080 layout.
    x=x*3/2; y=y*3/2;
    if (phase==2) { bool captured=grab_offset>=0; grab_offset=-1; return captured; }
    if (!vn_backlog_up()) { grab_offset=-1; return false; }
    int top=atomic_load(&track_top), bottom=atomic_load(&track_bottom);
    int thumb=atomic_load(&thumb_height), travel=bottom-top-thumb;
    if (phase==0) {
        if (x<atomic_load(&scroll_left) || x>=atomic_load(&scroll_right) ||
            y<top || y>=bottom || thumb<=0 || travel<=0) return false;
        int thumb_y=atomic_load(&thumb_top);
        grab_offset=y>=thumb_y && y<thumb_y+thumb ? y-thumb_y : thumb/2;
    }
    if (grab_offset<0) return false;
    if (travel>0) {
        int n=y-grab_offset-top;
        atomic_store(&drag_fraction,n<=0 ? 0 : n>=travel ? 10000 : (int)((int64_t)n*10000/travel));
    }
    return true;
}
static void move_backlog(int cmd,int fraction) {
    uint64_t bar=backlog_bar();
    if (!bar) return;
    int32_t *data=(int32_t *)(uintptr_t)(bar+0x188);
    int value=data[0], page=data[1], total=data[2];
    if (value<0 || page<=0 || total<page || value>total-page) return;
    int limit=total-page;
    int64_t target=value;
    if (fraction>=0) target=(int64_t)fraction*limit/10000;
    else if (cmd==0) target-=page;
    else if (cmd==1) target+=page;
    else target=cmd==2 ? 0 : limit;
    data[0]=target<0 ? 0 : target>limit ? limit : (int32_t)target;
    if (ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-backlog] command=%d percent=%d from=%d to=%d max=%d page=%d\n",
        cmd,fraction,value,data[0],limit,page);
}

void vn_game_tick(Cpu *c) {
    uint64_t frame=renderer_present_count();
    static uint64_t last=UINT64_MAX, pulse_until;
    static uint64_t pulse;
    if (frame==last) return;
    last=frame;
    if (vn_story_alone()) atomic_store(&story_context,true);
    extern void em_review_tick(Cpu *);
    em_review_tick(c);
    if (vn_hooks_ready()) { extern void em_voice_tick(void); em_voice_tick(); }
    unsigned shown=screens();
    int place=CAPTION_NONE;
    if (vn_options_up() && game_u32(0x8181c8)==6) place=CAPTION_VOICE_TEST;
    else if ((shown&(EXTRA|OPTIONS|SLOTS|CONFIRM|MANUAL))==EXTRA) {
        uint64_t callback=atomic_load(&extra_callback);
        // All three collection tabs share the music bar, including their tab-switch callbacks.
        if (callback==GAME_BASE+0x4cfe78 || callback==GAME_BASE+0x4cf724 || callback==GAME_BASE+0x4cd8bc)
            place=CAPTION_GALLERY_BAR;
        else if (vn_cg_view_up()) place=CAPTION_GALLERY_PICTURE;
    } else if ((shown&(STORY|EXTRA|SYSTEM|BACKLOG|OPTIONS|SLOTS|CONFIRM|MANUAL))==STORY)
        place=CAPTION_STORY;
    extern void em_caption_tick(Cpu *,int);
    em_caption_tick(c,place);
#ifdef EVERMAIDEN_QA_INPUT
    qa_input_snapshot(frame,atomic_load(&qa_message));
#endif
    finish_save(frame);
    // The guest pointers become available after the first native screen callback.
    if (atomic_load(&saw_story)) panel_tick(c);
    if (atomic_exchange(&stop_auto,false) && vn_auto_on()) {
        call_control(c,0x4abb8c,GAME_BASE+0x791e70,AUTO_CLOSE);
        if (ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-pointer] cancel auto=%d native=%x\n",game[0x815e81],game_u32(0x815e50));
    }
    if (atomic_load(&request_system_menu)) {
        static uint64_t next_menu_press;
        unsigned mode=game_u32(0x815e50);
        if ((shown & ~STORY) || mode==0x20 || mode==0x40)
            atomic_store(&request_system_menu,false);
        else if (mode==1 && vn_story_alone() && !game[0x815e81] && frame>=next_menu_press) {
            pulse=BUTTON(BIND_Y);
            pulse_until=frame+3;
            next_menu_press=frame+12;
        }
    }
    int action=atomic_exchange(&request,NONE);
    if (action && vn_story_alone()) {
        if (action==SAVE) start_save(c,frame);
        if (action==AUTO && !vn_auto_on()) { pulse=BUTTON(BIND_L); pulse_until=frame+3; }
        if (action==QUICK || action==LOAD) {
            pulse=action==QUICK ? BUTTON(BIND_RIGHT) : 0;
            pulse_until=frame+4;
            if (action==LOAD) load_started=frame;
            if (ENV("EVERMAIDEN_SCREEN_TRACE")) LOG("[vn-input] %s request at %llu\n",action==QUICK?"quick":"load",(unsigned long long)frame);
        }
    }
    // Original Switch help04 explicitly assigns Plus + Left to the normal load list.
    // Hold the modifier before the directional edge, then release as the list opens.
    uint64_t load_buttons=0;
    if (load_started) {
        uint64_t elapsed=frame-load_started;
        if (!vn_story_alone() || elapsed>=8) load_started=0;
        else load_buttons=BUTTON(BIND_PLUS) | (elapsed>=2 ? BUTTON(BIND_LEFT) : 0);
    }
    int selected_mode=atomic_exchange(&menu_request,0);
    if (selected_mode && vn_menu_up()) {
        pending_mode=selected_mode;
        mode_started=frame;
        pulse=BUTTON(BIND_B);
        pulse_until=frame+3;
    }
    if (pending_mode && frame>mode_started+4 && vn_story_alone()) {
        pulse=BUTTON(pending_mode==1?BIND_L:BIND_R);
        pulse_until=frame+3;
        if (pending_mode==2) atomic_store(&menu_skip,true);
        pending_mode=0;
    }
    if (pending_mode && frame-mode_started>100) pending_mode=0;
    int cg=atomic_exchange(&cg_step,0);
    if (cg && vn_cg_view_up()) {
        pulse=BUTTON(cg<0?BIND_LEFT:BIND_RIGHT);
        pulse_until=frame+3;
    }
    int numbered=atomic_exchange(&numbered_choice,-1);
    if (numbered==-2) choice_target=-1;
    if (numbered>=0) { choice_target=numbered; choice_started=frame; choice_press=0; }
    if (choice_target>=0) {
        unsigned mask=available_choices();
        if (!(mask&(1u<<choice_target)) || frame-choice_started>160) choice_target=-1;
        // A ZR jump may construct all option buttons during the native load
        // fade (state 0x200). Its manager accepts input only after the fade.
        else if (atomic_load(&native_mode)!=0x200 && frame>=choice_press+9) {
            int cur=atomic_load(&choice_cursor);
            // The cursor may rest on an option that is no longer selectable
            // (the one picked on an earlier visit). The original's direction
            // keys move on from there, so steer from it as well; A only ever
            // goes to the target, which is selectable.
            if (cur>=0 && cur<16) {
                pulse=BUTTON(cur==choice_target?BIND_A:cur<choice_target?BIND_DOWN:BIND_UP);
                pulse_until=frame+3;
                choice_press=frame;
                // The original changes the selectable mask when it accepts A.
                // Keep a press that arrived before its transition was ready.
            }
        }
    }
    int cmd=atomic_exchange(&backlog_command,-1);
    int fraction=atomic_exchange(&drag_fraction,-1);
    if (vn_backlog_up()) {
        if (fraction>=0 || (cmd>=0 && cmd<4)) move_backlog(cmd,fraction);
        else if (cmd==4 || cmd==5) {
            backlog_left=1;
            backlog_dir=cmd==4?BIND_UP:BIND_DOWN;
            backlog_start=frame;
        }
    }
    uint64_t buttons=(frame<pulse_until?pulse:0) | load_buttons;
    if (!vn_backlog_up()) backlog_left=0;
    if (backlog_left>0) {
        if (frame==backlog_start || frame==backlog_start+1) buttons|=BUTTON(backlog_dir);
        if (frame>=backlog_start+2) { --backlog_left; backlog_start=frame+2; }
    }
    atomic_store(&pad_pulse,buttons);
}
uint64_t vn_injected_buttons(void) { return atomic_load(&pad_pulse); }

