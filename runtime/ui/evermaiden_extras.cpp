#include "../evermaiden_movie.h"
#include "../evermaiden_review.h"
extern "C" {
#include "../pc.h"
struct SDL_Surface;
SDL_Surface *em_load_ui_rgba(const char *rel);
}
#include "evermaiden_skin.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>

extern "C" uint64_t vk_imgui_texture_dynamic(int, int, uint64_t *);
extern "C" void vk_imgui_texture_update(uint64_t, const void *, int, int);

namespace {
enum Section { Movies, Picture, Review };
Section section = Movies;
bool in_page, video;
int selected;
const char *const sections[] = {"영상 감상", "화면·음성", "검수"};
const char *const settings[] = {"고해상도 글자", "본문 글자 크기", "고해상도 그림 사용", "음성 재생 중 배경음 줄이기", "음성에 맞춰 글자 표시"};
constexpr ImU32 ink = IM_COL32(242, 231, 207, 255), muted = IM_COL32(191, 188, 177, 255);
constexpr ImU32 navy = IM_COL32(25, 32, 46, 255), hover = IM_COL32(40, 63, 74, 255);
constexpr ImU32 teal = IM_COL32(44, 99, 107, 255), edge = IM_COL32(120, 115, 96, 255);
struct Texture { int w, h; uint64_t id, image; };
std::array<Texture, 5> textures{};
Texture *current;
uint8_t *pixels;
size_t capacity;
uint64_t sequence;

void draw_text(ImDrawList *d, float x, float y, float font, ImU32 color, const char *s) {
    d->AddText(em_menu_face(), font, ImVec2(x,y), color, s);
}
bool button(ImDrawList *d, float x, float y, float w, float h, float font,
            const char *s, bool focus, bool active = true, const char *value = nullptr) {
    ImVec2 a(x,y), b(x+w,y+h);
    bool over = ImGui::IsMouseHoveringRect(a,b,false);
    em_skin_field(d,a,b,focus,over && active);
    draw_text(d,x+h*.35f,y+(h-font)*.48f,font,active ? ink : muted,s);
    if (value) {
        float tw = em_menu_face()->CalcTextSizeA(font,1e6f,0,value).x;
        draw_text(d,b.x-h*.35f-tw,y+(h-font)*.48f,font,active ? ink : muted,value);
    }
    return over && active && ImGui::IsMouseClicked(0);
}
void switch_section(Section s) {
    if (section==Review) em_review_dismiss_prompt();
    if (video) em_movie_stop();
    section=s; selected=0; in_page=false; video=false; current=nullptr;
}
unsigned visible_films() {
    int mode=em_review_mode();
    return mode == 1 ? 31u : mode == 2 ? 0u : em_movies_seen();
}
bool choose_film(int row) {
    if (!(visible_films() & (1u<<row)) || !em_movie_play(row)) return false;
    current=nullptr; video=true;
    return true;
}
const char *setting_value(int n) {
    if (n==1) return g_pc.text_scale==125 ? "125%" : "100%";
    int value = n==0 ? g_pc.hd_text : n==2 ? g_pc.hd_art : n==3 ? g_pc.voice_duck : g_pc.voice_sync;
    return value ? "켬" : "끔";
}
void change_value(int n) {
    if (n==1) g_pc.text_scale = g_pc.text_scale==125 ? 100 : 125;
    else {
        int *value = n==0 ? &g_pc.hd_text : n==2 ? &g_pc.hd_art : n==3 ? &g_pc.voice_duck : &g_pc.voice_sync;
        *value=!*value;
    }
    pc_store();
}

struct Still { uint64_t texture=0; bool tried=false; };
Still hall, gallery_paper;
std::array<uint64_t,5> posters{};
int gallery_cell=0;
constexpr int movie_order[]={1,2,3,4,0};
const char *const movie_names[]={"제작사 로고","오프닝","엔딩 1","엔딩 2","엔딩 3"};
const char *const jp_names[]={"ブランドロゴ","オープニング","エンディング 1","エンディング 2","エンディング 3"};

uint64_t upload_rgba(const void *p,int w,int h) {
    uint64_t image=0, id=vk_imgui_texture_dynamic(w,h,&image);
    if (id) vk_imgui_texture_update(image,p,w,h);
    return id;
}
ImTextureID artwork(Still &saved,const char *name) {
    if (!saved.tried) {
        saved.tried=true;
        SDL_Surface *s=em_load_ui_rgba(name);
        if (s && s->pitch==s->w*4) saved.texture=upload_rgba(s->pixels,s->w,s->h);
        SDL_DestroySurface(s);
    }
    return (ImTextureID)saved.texture;
}
void centered(ImDrawList *d,ImVec2 a,ImVec2 b,float size,ImU32 color,const char *label) {
    ImFont *font=em_menu_face();
    ImVec2 extent=font->CalcTextSizeA(size,1e6f,0,label);
    d->AddText(font,size,ImVec2((a.x+b.x-extent.x)*.5f,(a.y+b.y-extent.y)*.5f),color,label);
}
void draw_movie(ImDrawList *d,float x,float y,float w,float h) {
    d->AddRectFilled(ImVec2(x,y),ImVec2(x+w,y+h),IM_COL32_BLACK);
    if (!em_movie_playing()) { video=false; current=nullptr; return; }
    int fw=0,fh=0;
    if (em_movie_frame(&pixels,&capacity,&fw,&fh,&sequence)) {
        current=nullptr;
        for (auto &t:textures) if (t.id && t.w==fw && t.h==fh) { current=&t; break; }
        if (!current) for (auto &t:textures) if (!t.id) {
            t.id=vk_imgui_texture_dynamic(fw,fh,&t.image);
            if (t.id) { t.w=fw; t.h=fh; current=&t; }
            break;
        }
        if (current) vk_imgui_texture_update(current->image,pixels,fw,fh);
    }
    if (current) {
        float fit=std::min(w/current->w,h/current->h),rw=fit*current->w,rh=fit*current->h;
        ImVec2 a(x+(w-rw)*.5f,y+(h-rh)*.5f);
        d->AddImage((ImTextureID)current->id,a,ImVec2(a.x+rw,a.y+rh));
    }
    if (ImGui::IsMouseClicked(0)) em_movie_stop();
}
}
ImTextureID em_settings_background() { return artwork(hall,"System/configbackground.png"); }

extern "C" void em_gallery_enter(void) {
    current=nullptr; video=false;
    unsigned flags=visible_films();
    gallery_cell=0;
    while (gallery_cell<4 && !(flags & (1u<<movie_order[gallery_cell]))) ++gallery_cell;
    if (!flags) gallery_cell=0;
}
extern "C" bool em_gallery_key(int sc) {
    const bool back=sc==SDL_SCANCODE_ESCAPE || sc==SDL_SCANCODE_BACKSPACE;
    const bool accept=sc==SDL_SCANCODE_RETURN || sc==SDL_SCANCODE_KP_ENTER || sc==SDL_SCANCODE_SPACE || sc==SDL_SCANCODE_Z;
    if (video) { if (back || accept) em_movie_stop(); return true; }
    if (back) return false;
    int col=gallery_cell%3;
    if (sc==SDL_SCANCODE_LEFT) gallery_cell=(gallery_cell+4)%5;
    if (sc==SDL_SCANCODE_RIGHT) gallery_cell=(gallery_cell+1)%5;
    if (sc==SDL_SCANCODE_UP || sc==SDL_SCANCODE_DOWN) gallery_cell=gallery_cell<3 ? 3+std::min(col,1) : col;
    if (accept) choose_film(movie_order[gallery_cell]);
    return true;
}
extern "C" bool em_gallery_draw(float x,float y,float s) {
    ImDrawList *d=ImGui::GetForegroundDrawList();
    ImVec2 a(x,y),b(x+1920*s,y+1080*s);
    if (video) { draw_movie(d,x,y,1920*s,1080*s); return true; }
    const bool ko=g_pc.korean_patch!=0;
    ImTextureID paper=artwork(gallery_paper,"Visual/cg9004.png");
    if (paper) d->AddImage(paper,a,b);
    else {
        d->AddRectFilled(a,b,IM_COL32(15,15,25,255));
        draw_text(d,x+54*s,y+36*s,52*s,ink,ko?"영상 감상":"ムービー鑑賞");
    }
    unsigned mask=visible_films();
    const ImVec2 mouse=ImGui::GetIO().MouseDelta;
    for (int i=0;i<5;i++) {
        int id=movie_order[i]; bool unlocked=(mask & (1u<<id))!=0;
        float pos[]={56,525,993};
        float cx=x+s*pos[i%3],cy=y+s*(i<3?175:501);
        ImVec2 from(cx,cy),to(cx+403*s,cy+229*s);
        bool over=ImGui::IsMouseHoveringRect(from,to,false);
        bool click=over && ImGui::IsMouseClicked(0);
        if (over && (mouse.x || mouse.y || click)) gallery_cell=i;
        if (paper && i>=3)
            d->AddImage(paper,from,to,ImVec2(56.f/1920,175.f/1080),ImVec2(459.f/1920,404.f/1080));
        if (!paper) {
            em_skin_field(d,from,to,false,false);
            if (!unlocked) centered(d,from,to,36*s,muted,ko?"미감상":"未鑑賞");
        }
        if (unlocked) {
            if (!posters[id]) {
                const uint8_t *p=em_movie_poster(id);
                if (p) posters[id]=upload_rgba(p,EM_POSTER_W,EM_POSTER_H);
            }
            ImVec2 inner(cx+3*s,cy+3*s),end(to.x-3*s,to.y-3*s);
            d->AddRectFilled(inner,end,IM_COL32(23,23,36,255));
            if (posters[id]) d->AddImage((ImTextureID)posters[id],inner,end);
            else centered(d,inner,end,32*s,ink,ko?movie_names[id]:jp_names[id]);
            centered(d,ImVec2(cx,to.y+4*s),ImVec2(to.x,to.y+57*s),36*s,ink,ko?movie_names[id]:jp_names[id]);
        }
        if (gallery_cell==i) {
            d->AddRect(ImVec2(from.x-3*s,from.y-3*s),ImVec2(to.x+3*s,to.y+3*s),IM_COL32(236,206,147,255),0,0,std::max(1.f,3*s));
        }
        if (click && unlocked) choose_film(id);
    }
    ImVec2 back0(x+1550*s,y+946*s),back1(x+1830*s,y+1017*s);
    bool hover_back=ImGui::IsMouseHoveringRect(back0,back1,false);
    em_skin_field(d,back0,back1,false,hover_back);
    centered(d,back0,back1,32*s,ink,ko?"돌아가기":"戻る");
    centered(d,ImVec2(x,y+961*s),ImVec2(x+1920*s,y+1026*s),28*s,ink,
             ko?"방향키  선택     Enter  재생     Esc  뒤로":"方向キー  選択     Enter  再生     Esc  戻る");
    return !(hover_back && ImGui::IsMouseClicked(0));
}

extern "C" void em_extras_leave(void) {
    em_review_dismiss_prompt();
    if (video) em_movie_stop();
    video=false; current=nullptr; in_page=false;
}
extern "C" void em_extras_draw(float x,float y,float w,float h,float scale) {
    if (w<=0 || h<=0 || scale<=0) return;
    auto *d=ImGui::GetForegroundDrawList();
    d->PushClipRect(ImVec2(x,y),ImVec2(x+w,y+h),true);
    float gap=std::max(2.f,8.f*scale), th=std::min(56.f*scale,h*.13f), tw=(w-2*gap)/3;
    for (int i=0;i<3;i++) {
        if (button(d,x+i*(tw+gap),y,tw,th,.48f*th,sections[i],section==i)) switch_section((Section)i);
    }
    y+=th+gap; h-=th+gap;
    if (section==Review) {
        if (ImGui::IsMouseHoveringRect(ImVec2(x,y),ImVec2(x+w,y+h),false) && ImGui::IsMouseClicked(0))
            in_page=true;
        em_review_draw(x,y,w,h,scale);
    }
    else if (section==Movies) {
        float rh=72*scale;
        if (button(d,x,y,std::min(w,650.f*scale),rh,32*scale,"영상 감상 열기",in_page)) em_open_gallery();
        draw_text(d,x,y+rh+20*scale,27*scale,muted,"본편에서 감상한 영상을 다시 볼 수 있습니다.");
    } else {
        float pitch=std::min(78.f*scale,h/6.f), fh=pitch*.39f;
        for (int i=0;i<5;i++) {
            if (button(d,x,y+i*pitch,w,pitch-gap,fh,settings[i],in_page && i==selected,true,setting_value(i))) {
                selected=i; in_page=true; change_value(i);
            }
        }
        draw_text(d,x,y+5*pitch+gap*.5f,fh*.80f,muted,"고해상도 그림은 설치한 교체 그림에 적용됩니다.");
    }
    d->PopClipRect();
}
extern "C" bool em_extras_key(int sc) {
    bool accept=sc==SDL_SCANCODE_RETURN || sc==SDL_SCANCODE_KP_ENTER || sc==SDL_SCANCODE_SPACE;
    if (in_page && section==Review && em_review_key(sc)) return true;
    if (sc==SDL_SCANCODE_ESCAPE || sc==SDL_SCANCODE_BACKSPACE) {
        if (!in_page) return false;
        in_page=false; return true;
    }
    if (!in_page && (sc==SDL_SCANCODE_LEFT || sc==SDL_SCANCODE_RIGHT)) {
        switch_section((Section)((section+(sc==SDL_SCANCODE_LEFT?2:1))%3)); return true;
    }
    if (section==Movies && accept) { em_open_gallery(); return true; }
    if (!in_page && (sc==SDL_SCANCODE_DOWN || accept)) { in_page=true; selected=0; return true; }
    if (in_page && section==Movies && sc==SDL_SCANCODE_UP) { in_page=false; return true; }
    if (in_page && section==Picture) {
        if (sc==SDL_SCANCODE_UP && selected==0) { in_page=false; return true; }
        if (sc==SDL_SCANCODE_UP || sc==SDL_SCANCODE_DOWN) {
            selected=std::clamp(selected+(sc==SDL_SCANCODE_UP?-1:1),0,4); return true;
        }
        if (accept || (section==Picture && (sc==SDL_SCANCODE_LEFT || sc==SDL_SCANCODE_RIGHT))) {
            change_value(selected);
            return true;
        }
    }
    return false;
}
extern "C" bool em_extras_wheel(float delta) {
    if (video) return true;
    if (section==Review) return em_review_wheel(delta);
    if (section==Movies) return false;
    if (delta==0) return false;
    in_page=true; selected=std::clamp(selected+(delta>0?-1:1),0,4); return true;
}
extern "C" void em_extras_gpu_reset(void) {
    em_extras_leave();
    textures={}; posters={}; hall={}; gallery_paper={}; current=nullptr; sequence=0;
    std::free(pixels); pixels=nullptr; capacity=0;
}
