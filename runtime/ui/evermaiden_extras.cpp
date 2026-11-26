#include "../evermaiden_movie.h"
#include "../evermaiden_review.h"
extern "C" {
#include "../pc.h"
}
#include "imgui.h"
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
const char *const films[] = {"제작사 로고", "오프닝", "영상 03", "영상 04", "영상 05"};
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
    d->AddText(ImGui::GetFont(), font, ImVec2(x,y), color, s);
}
bool button(ImDrawList *d, float x, float y, float w, float h, float font,
            const char *s, bool focus, bool active = true, const char *value = nullptr) {
    ImVec2 a(x,y), b(x+w,y+h);
    bool over = ImGui::IsMouseHoveringRect(a,b,false);
    d->AddRectFilled(a,b,focus ? teal : over && active ? hover : navy, h*.08f);
    d->AddRect(a,b,edge,h*.08f);
    draw_text(d,x+h*.35f,y+(h-font)*.48f,font,active ? ink : muted,s);
    if (value) {
        float tw = ImGui::GetFont()->CalcTextSizeA(font,1e6f,0,value).x;
        draw_text(d,b.x-h*.35f-tw,y+(h-font)*.48f,font,active ? ink : muted,value);
    }
    return over && active && ImGui::IsMouseClicked(0);
}
void switch_section(Section s) {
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
void draw_movie(ImDrawList *d, float x, float y, float w, float h, float scale) {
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
    float bh=std::min(47.f*scale,h*.13f), vh=std::max(1.f,h-bh-5.f*scale);
    d->AddRectFilled(ImVec2(x,y),ImVec2(x+w,y+vh),IM_COL32(0,0,0,255));
    if (current) {
        float fit=std::min(w/current->w,vh/current->h);
        float rw=fit*current->w,rh=fit*current->h,cx=x+w*.5f,cy=y+vh*.5f;
        d->AddImage((ImTextureID)current->id,ImVec2(cx-rw*.5f,cy-rh*.5f),ImVec2(cx+rw*.5f,cy+rh*.5f));
    }
    bool stop=button(d,x,y+h-bh,std::min(w,260.f*scale),bh,bh*.50f,"재생 멈추기",true);
    if (stop || (ImGui::IsMouseHoveringRect(ImVec2(x,y),ImVec2(x+w,y+vh),false) && ImGui::IsMouseClicked(0)))
        em_movie_stop();
}
}
extern "C" void em_extras_leave(void) {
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
    else if (section==Movies && video) draw_movie(d,x,y,w,h,scale);
    else {
        unsigned mask=section==Movies ? visible_films() : 0;
        float pitch=std::min(78.f*scale,h/6.f), fh=pitch*.39f;
        for (int i=0;i<5;i++) {
            bool enabled=section==Picture || (mask & (1u<<i));
            const char *s=section==Picture ? settings[i] : enabled ? films[i] : "미감상 영상";
            const char *value=section==Picture ? setting_value(i) : enabled ? "재생" : nullptr;
            if (button(d,x,y+i*pitch,w,pitch-gap,fh,s,in_page && i==selected,enabled,value)) {
                selected=i; in_page=true;
                if (section==Movies) choose_film(i);
                else change_value(i);
            }
        }
        const char *tip=section==Movies ? "게임에서 본 영상이 순서대로 열립니다." : "고해상도 그림은 설치한 교체 그림에 적용됩니다.";
        draw_text(d,x,y+5*pitch+gap*.5f,fh*.80f,muted,tip);
    }
    d->PopClipRect();
}
extern "C" bool em_extras_key(int sc) {
    bool accept=sc==SDL_SCANCODE_RETURN || sc==SDL_SCANCODE_KP_ENTER || sc==SDL_SCANCODE_SPACE;
    if (video) {
        if (sc==SDL_SCANCODE_ESCAPE || sc==SDL_SCANCODE_BACKSPACE || accept) em_movie_stop();
        return true;
    }
    if (in_page && section==Review && em_review_key(sc)) return true;
    if (sc==SDL_SCANCODE_ESCAPE || sc==SDL_SCANCODE_BACKSPACE) {
        if (!in_page) return false;
        in_page=false; return true;
    }
    if (!in_page && (sc==SDL_SCANCODE_LEFT || sc==SDL_SCANCODE_RIGHT)) {
        switch_section((Section)((section+(sc==SDL_SCANCODE_LEFT?2:1))%3)); return true;
    }
    if (!in_page && (sc==SDL_SCANCODE_DOWN || accept)) { in_page=true; selected=0; return true; }
    if (in_page && section!=Review) {
        if (sc==SDL_SCANCODE_UP && selected==0) { in_page=false; return true; }
        if (sc==SDL_SCANCODE_UP || sc==SDL_SCANCODE_DOWN) {
            selected=std::clamp(selected+(sc==SDL_SCANCODE_UP?-1:1),0,4); return true;
        }
        if (accept || (section==Picture && (sc==SDL_SCANCODE_LEFT || sc==SDL_SCANCODE_RIGHT))) {
            if (section==Movies) choose_film(selected); else change_value(selected);
            return true;
        }
    }
    return false;
}
extern "C" bool em_extras_wheel(float delta) {
    if (video) return true;
    if (section==Review) return em_review_wheel(delta);
    if (delta==0) return false;
    in_page=true; selected=std::clamp(selected+(delta>0?-1:1),0,4); return true;
}
extern "C" void em_extras_gpu_reset(void) {
    em_extras_leave();
    textures={}; current=nullptr; sequence=0;
    std::free(pixels); pixels=nullptr; capacity=0;
}
