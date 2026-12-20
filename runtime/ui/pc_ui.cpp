// PC settings and controls for Ever Maiden, drawn on the game's Vulkan overlay pass.
#include <SDL3/SDL.h>
#include <atomic>
#include <mutex>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "../evermaiden_lyrics.h"

#include "evermaiden_skin.h"
#include "imgui_impl_vulkan.h"

extern "C" {
SDL_Surface *em_load_command_tab(void);
int em_music_progress(void);
#include "../pc.h"
#include "../input_bind.h"
#include "../settings.h"
bool vk_imgui_backend_init(void);
void *vk_overlay_begin(void *window_cmd);
void vk_overlay_end(void *window_cmd, void *cmd);
void input_reset(void);
void input_pad_sync(void);  // (fix4 H-17) runtime/hle/input.c
SDL_Window *ui_window(void);
bool vn_backlog_up(void);  // runtime/vn_adapter.c
bool vn_menu_up(void);
bool vn_lang_row_visible(void);     // runtime/vn_adapter.c: the options' 텍스트1 page settled, three languages there
int vn_lang_current(void);
void vn_lang_row_clicked(int lang);
void vn_lang_row_touched(int row);
bool vn_title_up(void);
int vn_auto_rate(void);
bool vn_cg_view_up(void);
const char *vn_sysvoice_text(void);  // runtime/evermaiden_sysvoice.c
bool vn_options_up(void);  // runtime/vn_adapter.c
bool vn_sysvoice_caption(char *out, size_t cap, float *alpha);
}

static void LOG(const char *fmt, ...) {  // (as runtime/rt.h's rt_log: one write per line)
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n > 0) fwrite(b, 1, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1, stderr);
}

extern "C" void em_extras_draw(float x, float y, float w, float h, float scale);
extern "C" bool em_extras_key(int scancode);
extern "C" bool em_extras_wheel(float delta);
extern "C" void em_extras_leave(void);
extern "C" const char *em_review_glyphs(void);

extern "C" void em_gallery_enter(void);
extern "C" bool em_gallery_draw(float x,float y,float scale);
extern "C" bool em_gallery_key(int scancode);
enum Screen { SCR_NONE, SCR_KEYS, SCR_SETTINGS, SCR_MOVIES };
static Screen g_gallery_return=SCR_NONE;
static std::atomic<bool> title_movie_request{false};
extern "C" void menu_request_movie_gallery(void) { title_movie_request.store(true); }
// SDL dispatch changes page state while the render thread builds the overlay.
static std::atomic<Screen> g_screen{SCR_NONE};
static std::mutex g_page_mutex;
static void open_screen(Screen screen);
static ImGuiContext *g_ctx;
static ImFont *g_font, *g_font_bold, *g_font_title;
static bool g_inited;

// ------------------------------------------------------------------ the notice
static pthread_mutex_t g_toast_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_toast[256];
static uint64_t g_toast_at, g_toast_ms;

extern "C" void vn_toast(const char *utf8, int ms) {
    pthread_mutex_lock(&g_toast_lock);
    snprintf(g_toast, sizeof g_toast, "%s", utf8);
    g_toast_at = SDL_GetTicks(), g_toast_ms = ms > 0 ? (uint64_t)ms : 2500;
    pthread_mutex_unlock(&g_toast_lock);
    LOG("[pc] notice: %s\n", utf8);
}

static bool toast_up(char *out, size_t n, float *alpha) {
    pthread_mutex_lock(&g_toast_lock);
    uint64_t now = SDL_GetTicks(), end = g_toast_at + g_toast_ms;
    bool up = g_toast[0] && now < end;
    if (up) {
        snprintf(out, n, "%s", g_toast);
        *alpha = end - now < 400 ? (float)(end - now) / 400.0f : 1.0f;
    }
    pthread_mutex_unlock(&g_toast_lock);
    return up;
}

// ------------------------------------------------------------------ the look (the game's Options screen)
static const ImU32 C_NAVY = IM_COL32(234, 228, 212, 255), C_TEXT = IM_COL32(242, 239, 229, 255),
                   C_BLUE = IM_COL32(26, 103, 111, 255), C_EDGE = IM_COL32(146, 129, 100, 255),
                   C_ROW = IM_COL32(29, 32, 46, 255), C_PANEL = IM_COL32(12, 20, 31, 245),
                   C_BAR = IM_COL32(25, 31, 42, 255), C_TITLE = IM_COL32(241, 228, 202, 255),
                   C_DIM = IM_COL32(0, 0, 0, 124), C_SOFT = IM_COL32(199, 192, 177, 255),
                   C_HOVER = IM_COL32(38, 66, 74, 255), C_MARK = IM_COL32(143, 219, 216, 255);

static float S;  // pixels per point of the game's 1920x1080 layout

static ImVec2 text_size(ImFont *f, float px, const char *t) { return f->CalcTextSizeA(px, 1e9f, 0, t); }
static void text(ImDrawList *dl, ImFont *f, float px, ImVec2 p, ImU32 col, const char *t) { dl->AddText(f, px, p, col, t); }
static void text_c(ImDrawList *dl, ImFont *f, float px, ImVec2 a, ImVec2 b, ImU32 col, const char *t) {
    ImVec2 ts = text_size(f, px, t);
    dl->AddText(f, px, ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f), col, t);
}

// A button hint as the game draws them: a dark disc with the letter, then the words
static float hint(ImDrawList *dl, float x, float y, const char *key, const char *words) {
    float r = 15 * S, px = 26 * S;
    ImVec2 kt = text_size(g_font_bold, 20 * S, key);
    float w = fmaxf(2 * r, kt.x + 14 * S);
    dl->AddRectFilled(ImVec2(x, y - r), ImVec2(x + w, y + r), IM_COL32(244, 238, 222, 255), r);
    text_c(dl, g_font_bold, 20 * S, ImVec2(x, y - r), ImVec2(x + w, y + r), IM_COL32(71, 48, 31, 255), key);
    x += w + 8 * S;
    text(dl, g_font, px, ImVec2(x, y - px * 0.55f), C_NAVY, words);
    return x + text_size(g_font, px, words).x + 28 * S;
}

static bool hint_clicked(float x, float end, float y) {
    return ImGui::IsMouseClicked(0) &&
           ImGui::IsMouseHoveringRect(ImVec2(x, y - 24 * S), ImVec2(end - 12 * S, y + 24 * S), false);
}

// The panel with its title and tab row; returns the content rectangle
struct Panel { ImVec2 a, b; };
// the tab names' boxes as drawn (11-10, the user: 「위에 탭을 클릭해서 이동하는 것조차 안 먹혀」 - they are clickable now)
static ImVec2 g_tab_a[8], g_tab_b[8];
static int g_ntab_box;
static void draw_tab_plate(ImDrawList *dl, ImVec2 a, ImVec2 b, bool selected, const char *name, float size);
static Panel panel(ImDrawList *dl, ImVec2 disp, const char *title, const char *const *tabs, int ntabs, int tab) {
    float x=(disp.x-1920*S)*.5f, y=(disp.y-1080*S)*.5f;
    ImVec2 origin(x,y),end(x+1920*S,y+1080*S);
    dl->AddRectFilled(ImVec2(0,0),disp,IM_COL32_BLACK);
    if (ImTextureID bg=em_settings_background()) dl->AddImage(bg,origin,end);
    else dl->AddRectFilled(origin,end,C_PANEL);
    g_ntab_box=ntabs;
    for (int i=0;i<ntabs;i++) {
        ImVec2 a(x+(34+272*i)*S,y+32*S),b(a.x+264*S,a.y+61*S);
        g_tab_a[i]=a; g_tab_b[i]=b;
        draw_tab_plate(dl,a,b,i==tab || ImGui::IsMouseHoveringRect(a,b,false),tabs[i],32*S);
    }
    text_c(dl,em_menu_face(),62*S,ImVec2(x,y+95*S),ImVec2(end.x,y+166*S),IM_COL32_WHITE,title);
    ImU32 clear=IM_COL32(187,159,111,0),gold=IM_COL32(213,189,146,255);
    dl->AddRectFilledMultiColor(ImVec2(x+348*S,y+170*S),ImVec2(x+960*S,y+174*S),clear,gold,gold,clear);
    dl->AddRectFilledMultiColor(ImVec2(x+960*S,y+170*S),ImVec2(x+1572*S,y+174*S),gold,clear,clear,gold);
    dl->AddRectFilled(ImVec2(x,y+1015*S),end,IM_COL32(5,7,13,222));
    dl->AddLine(ImVec2(x,y+1015*S),ImVec2(end.x,y+1015*S),C_EDGE,S);
    return Panel{ImVec2(x+72*S,y+216*S),ImVec2(end.x-72*S,y+1003*S)};
}

// a key as the player knows it (SDL's "Return" is Enter on the keyboard)
static const char *key_label(int sc) {
    switch (sc) {
    case SDL_SCANCODE_RETURN: return "Enter";
    case SDL_SCANCODE_ESCAPE: return "Esc";
    case SDL_SCANCODE_UP: return "↑";
    case SDL_SCANCODE_DOWN: return "↓";
    case SDL_SCANCODE_LEFT: return "←";
    case SDL_SCANCODE_RIGHT: return "→";
    default: return SDL_GetScancodeName((SDL_Scancode)sc);
    }
}

static float g_ox, g_oy;  // where the 16:9 picture starts in the window (pixels)
static float g_mx = -1, g_my = -1;
static bool g_click;

// the options' 언어 row (page 텍스트1, the first row) with three choices, drawn over the game's two in its look:
// its choices' area (1920x1080 units, measured on the game's own page), left to right 日本語 English 한국어
static const float k_lang_x0 = 645, k_lang_x1 = 1822, k_lang_y0 = 126, k_lang_y1 = 235;
static const float k_rows_y0 = 126, k_row_pitch = 124.5f;  // (the page's four rows, for a click the game takes)
static int lang_choice_at(float x, float y) {  // window pixels -> 0..2, or -1
    float gx = (x - g_ox) / S, gy = (y - g_oy) / S;
    if (gx < k_lang_x0 || gx > k_lang_x1 || gy < k_lang_y0 || gy > k_lang_y1) return -1;
    int i = (int)((gx - k_lang_x0) / ((k_lang_x1 - k_lang_x0) / 3));
    return i < 0 ? 0 : i > 2 ? 2 : i;
}
static void draw_lang_row(ImDrawList *dl) {
    static const char *const names[3] = {"日本語", "English", "한국어"};
    int cur = vn_lang_current(), sel = cur == 0 ? 0 : cur == 1 ? 1 : 2, hov = lang_choice_at(g_mx, g_my);
    // the game's two under it: covered with the row's own colour (a light blue white)
    dl->AddRectFilled(ImVec2(g_ox + (k_lang_x0 + 3) * S, g_oy + (k_lang_y0 + 3) * S),
                      ImVec2(g_ox + (k_lang_x1 + 6) * S, g_oy + (k_lang_y1 - 3) * S), IM_COL32(243, 247, 255, 255));
    float slot = (k_lang_x1 - k_lang_x0) / 3, cy = (k_lang_y0 + k_lang_y1) * 0.5f, ph = 72, pw = slot - 34, px = 50 * S;
    for (int i = 0; i < 3; i++) {
        float cx = k_lang_x0 + slot * (i + 0.5f);
        ImVec2 a(g_ox + (cx - pw * 0.5f) * S, g_oy + (cy - ph * 0.5f) * S), b(g_ox + (cx + pw * 0.5f) * S, g_oy + (cy + ph * 0.5f) * S);
        if (i == sel) dl->AddRectFilled(a, b, IM_COL32(80, 95, 255, 255), ph * 0.5f * S);  // (the game's chosen pill)
        else if (i == hov) dl->AddRectFilled(a, b, IM_COL32(80, 95, 255, 40), ph * 0.5f * S);
        ImVec2 ts = text_size(g_font_bold, px, names[i]);  // (the game's choices: a medium weight, near black)
        dl->AddText(g_font_bold, px, ImVec2(g_ox + cx * S - ts.x * 0.5f, g_oy + cy * S - ts.y * 0.5f),
                    i == sel ? IM_COL32(255, 255, 255, 255) : IM_COL32(20, 20, 30, 255), names[i]);
    }
}

// The eighth desktop tab uses the native normal and selected plates from the player's RomFS.
static const float k_pc_x0=1221, k_pc_x1=1391, k_pc_y0=54, k_pc_y1=112;
static int tab_rect=-1;
static ImFont *g_plate_font, *g_menu_font;
static bool pc_button_at(float x,float y) {
    return S>0 && x>=g_ox+k_pc_x0*S && x<g_ox+k_pc_x1*S &&
           y>=g_oy+k_pc_y0*S && y<g_oy+k_pc_y1*S;
}
static void prepare_tab(ImFontAtlas *atlas) {
    SDL_Surface *sheet=em_load_command_tab();
    int id=sheet && sheet->w==189 && sheet->h>=116 ? atlas->AddCustomRectRegular(189,116) : -1;
    unsigned char *pixels=nullptr;
    int width=0,height=0;
    atlas->GetTexDataAsRGBA32(&pixels,&width,&height);
    if (id>=0 && pixels) {
        const ImFontAtlasCustomRect *rect=atlas->GetCustomRectByIndex(id);
        if (rect && rect->IsPacked()) {
            for (int y=0;y<116;y++)
                memcpy(pixels+4*((rect->Y+y)*width+rect->X),
                       (const unsigned char *)sheet->pixels+y*sheet->pitch,189*4);
            tab_rect=id;
        }
    }
    SDL_DestroySurface(sheet);
}
ImFont *em_menu_face() { return g_menu_font ? g_menu_font : g_font_bold; }

void em_skin_field(ImDrawList *dl, ImVec2 a, ImVec2 b, bool selected, bool hovered) {
    ImU32 outside=IM_COL32(24,27,43,255),mid=outside;
    if (selected || hovered) {
        outside=selected ? IM_COL32(18,42,51,255) : IM_COL32(28,40,52,255);
        mid=selected ? IM_COL32(31,115,121,255) : IM_COL32(44,76,84,255);
    }
    float cy=(a.y+b.y)*.5f;
    dl->AddRectFilledMultiColor(a,ImVec2(b.x,cy),outside,outside,mid,mid);
    dl->AddRectFilledMultiColor(ImVec2(a.x,cy),b,mid,mid,outside,outside);
    dl->AddRect(a,b,selected?IM_COL32(210,182,129,255):C_EDGE,0,0,fmaxf(1,S));
}

static void draw_tab_plate(ImDrawList *dl, ImVec2 a, ImVec2 b, bool selected, const char *name, float size) {
    ImFontAtlas *atlas=ImGui::GetIO().Fonts;
    if (tab_rect>=0) {
        const ImFontAtlasCustomRect *r=atlas->GetCustomRectByIndex(tab_rect);
        int ty=r->Y+(selected?58:0);
        dl->AddImage(atlas->TexID,a,b,ImVec2((float)r->X/atlas->TexWidth,(float)ty/atlas->TexHeight),
                     ImVec2((float)(r->X+189)/atlas->TexWidth,(float)(ty+58)/atlas->TexHeight));
    } else em_skin_field(dl,a,b,selected,false);
    while (size>14*S && text_size(em_menu_face(),size,name).x>b.x-a.x-24*S) size-=S;
    text_c(dl,em_menu_face(),size,a,b,IM_COL32_WHITE,name);
}

static void draw_pc_button(ImDrawList *dl) {
    ImVec2 a(g_ox+k_pc_x0*S,g_oy+k_pc_y0*S), b(g_ox+k_pc_x1*S,g_oy+k_pc_y1*S);
    draw_tab_plate(dl,a,b,pc_button_at(g_mx,g_my),g_pc.korean_patch?"편의 기능":"便利機能",28*S);
}

static void outlined(ImDrawList *dl, ImFont *f, float px, ImVec2 p, const char *t) {
    for (int dx = -1; dx <= 1; dx++)
        for (int dy = -1; dy <= 1; dy++)
            if (dx || dy) dl->AddText(f, px, ImVec2(p.x + dx * 3 * S, p.y + dy * 3 * S), IM_COL32(30, 60, 160, 255), t);
    dl->AddText(f, px, p, IM_COL32(255, 255, 255, 255), t);
}

// Draw subtitles in the native 1920x1080 picture, with the same bounds at every window size.
static void caption_line(ImDrawList *dl,ImFont *font,const char *line,float cx,float cy,float px,float width,ImU32 color) {
    float size=px*S;
    ImVec2 box=text_size(font,size,line);
    if (box.x>width*S) { size*=width*S/box.x; box=text_size(font,size,line); }
    ImVec2 p(g_ox+cx*S-box.x*.5f,g_oy+cy*S-box.y*.5f);
    float edge=fmaxf(1,2*S);
    for (int dx=-1;dx<=1;dx++) for (int dy=-1;dy<=1;dy++)
        if (dx || dy) dl->AddText(font,size,ImVec2(p.x+dx*edge,p.y+dy*edge),IM_COL32(12,10,20,245),line);
    dl->AddText(font,size,p,color,line);
    dl->AddText(font,size,ImVec2(p.x+.95f*S,p.y),color,line);
    dl->AddText(font,size,ImVec2(p.x,p.y+.65f*S),color,line);
}
static void draw_caption(ImDrawList *dl,const char *line) {
    const char *next=strchr(line,'\n');
    if (next) {
        char first[256];
        snprintf(first,sizeof first,"%.*s",(int)(next-line),line);
        caption_line(dl,g_plate_font,first,1166,690,46,1120,IM_COL32_WHITE);
        caption_line(dl,g_plate_font,next+1,1166,740,46,1120,IM_COL32_WHITE);
    } else caption_line(dl,g_plate_font,line,1166,715,50,1120,IM_COL32_WHITE);
}
// The original 664 x 49 credit bar has a separate clock and seek track.
static constexpr float lyric_size=36.f;
struct LyricAnchor { float seconds,center,speed; };
struct MusicLyrics {
    std::string text;
    float width=0;
    std::vector<LyricAnchor> anchors;
};

static MusicLyrics layout_music_lyrics(ImFont *font) {
    MusicLyrics strip;
    const char *gap="    ";
    const float spacing=text_size(font,lyric_size,gap).x;
    float x=0;
    for (unsigned i=0;i<em_lyric_count;i++) {
        const Lyric& line=em_lyrics[i];
        if (i) { strip.text+=gap; x+=spacing; }
        float width=text_size(font,lyric_size,line.ko).x;
        strip.anchors.push_back({(line.first_ms+line.last_ms)*.0005f,x+width*.5f,0});
        strip.text+=line.ko;
        x+=width;
    }
    strip.width=x;
    // Each phrase crosses the centre when sung. Positive harmonic-mean
    // tangents keep the speed continuous at the joins, including long rests.
    auto& a=strip.anchors;
    float previous=0;
    for (size_t i=0;i+1<a.size();i++) {
        float speed=(a[i+1].center-a[i].center)/(a[i+1].seconds-a[i].seconds);
        a[i].speed=i ? 2.f*previous*speed/(previous+speed) : speed;
        previous=speed;
    }
    if (!a.empty()) a.back().speed=a.size()>1 ? previous : 60.f;
    return strip;
}

static float music_lyric_position(const std::vector<LyricAnchor>& a,float seconds) {
    const LyricAnchor *left=&a.front();
    if (seconds<=left->seconds) return left->center+(seconds-left->seconds)*left->speed;
    for (size_t i=1;i<a.size();i++) {
        const LyricAnchor& right=a[i];
        if (seconds<right.seconds) {
            float span=right.seconds-left->seconds;
            float t=(seconds-left->seconds)/span, u=1.f-t;
            float distance=right.center-left->center;
            // Cubic Hermite interpolation in the coordinates of the one text strip.
            return left->center+t*distance+t*u*(u*(left->speed*span-distance)
                                                  +t*(distance-right.speed*span));
        }
        left=&right;
    }
    return left->center+(seconds-left->seconds)*left->speed;
}

static void draw_music_lyrics(ImDrawList *dl,uint32_t ms,bool picture) {
    static const MusicLyrics strip=layout_music_lyrics(g_plate_font);
    if (strip.anchors.empty()) return;
    float left=g_ox+(picture ? 710.f : 464.f)*S, right=g_ox+(picture ? 1209.f : 963.f)*S;
    float cy=g_oy+(picture ? 67.f : 992.f)*S;
    float x=(left+right)*.5f-music_lyric_position(strip.anchors,ms*.001f)*S;
    float y=cy-lyric_size*.5f*S;
    float whole=floorf(x), shadow=fmaxf(1.f,roundf(S));
    if (picture) {
        if (x>=right || x+strip.width*S<=left) return;
        dl->AddRectFilled(ImVec2(left-10*S,cy-23*S),ImVec2(right+10*S,cy+23*S),IM_COL32(15,13,22,165),5*S);
    }
    dl->PushClipRect(ImVec2(left,cy-17*S),ImVec2(right,cy+19*S),true);
    int first=dl->VtxBuffer.Size;
    const char *text=strip.text.c_str();
    const float px=lyric_size*S;
    ImVec2 pos(whole,y);
    dl->AddText(g_plate_font,px,ImVec2(whole+shadow,y+shadow),IM_COL32(12,10,15,220),text);
    dl->AddText(g_plate_font,px,pos,IM_COL32_WHITE,text);
    dl->AddText(g_plate_font,px,pos,IM_COL32(255,255,255,128),text);
    // ImGui snaps text to pixels. Retain the audio clock's fractional motion.
    for (int i=first;i<dl->VtxBuffer.Size;i++) dl->VtxBuffer[i].pos.x+=x-whole;
    dl->PopClipRect();
}

static void draw_lyrics(ImDrawList *dl,const char *ja,const char *ko) {
    float width=1630*S;
    float measured=fmaxf(text_size(g_plate_font,48*S,ja).x,text_size(g_plate_font,56*S,ko).x);
    float half=fminf(width,measured)*.5f+20*S, cx=g_ox+960*S;
    dl->AddRectFilled(ImVec2(cx-half,g_oy+32*S),ImVec2(cx+half,g_oy+145*S),IM_COL32(15,13,22,138),6*S);
    caption_line(dl,g_plate_font,ja,960,62,48,1630,IM_COL32(247,231,200,255));
    caption_line(dl,g_plate_font,ko,960,115,56,1630,IM_COL32_WHITE);
}
static void draw_music_slider(ImDrawList *dl,int amount) {
    const float left=g_ox+461*S, right=g_ox+1106*S, y=g_oy+1014*S;
    float x=left+(right-left)*(float)(amount<0?0:amount>10000?10000:amount)/10000.f;
    dl->AddLine(ImVec2(left,y),ImVec2(right,y),IM_COL32(129,110,83,200),fmaxf(1,1.7f*S));
    dl->AddLine(ImVec2(left,y),ImVec2(x,y),IM_COL32(221,186,128,255),fmaxf(1,2.2f*S));
    dl->AddCircleFilled(ImVec2(x,y),2.8f*S,IM_COL32(250,222,170,255));
}

// ------------------------------------------------------------------ the key guide (Home)
static char g_keyname[BIND_KEY_COUNT][24];
static const char *key_of(int slot) {
    int sc = g_bind_key[slot];
    const char *n = sc > 0 && sc < SDL_SCANCODE_COUNT ? key_label(sc) : "";
    snprintf(g_keyname[slot], sizeof g_keyname[slot], "%s", n && *n ? n : "-");
    return g_keyname[slot];
}

static void draw_keys(ImDrawList *dl, ImVec2 disp) {
    static const char *const tabs[] = {"키보드 · 마우스"};
    Panel p = panel(dl, disp, "조작 안내", tabs, 1, 0);
    struct Row { const char *keys; const char *what; };
    char a[64], b[64], backlog[64], shortcuts[64];
    snprintf(a, sizeof a, "%s · Space · Z", key_of(BIND_A));
    snprintf(b, sizeof b, "%s · Backspace", key_of(BIND_B));
    snprintf(backlog, sizeof backlog, "%s · PageUp", key_of(BIND_X));
    snprintf(shortcuts, sizeof shortcuts, "%s · Tab", key_of(BIND_PLUS));
    const Row left[] = {
        {a, "문장 넘기기 · 선택 확인"},
        {b, "취소 · 자동 해제 · 메시지 창 표시/숨기기"},
        {backlog, "대화 기록"},
        {key_of(BIND_Y), "시스템 메뉴"},
        {key_of(BIND_L), "자동 진행 (A) · 다시 눌러 1~5배"},
        {key_of(BIND_R), "건너뛰기 · Ctrl/Shift 누르는 동안"},
        {key_of(BIND_ZL), "이전 선택지로"},
        {key_of(BIND_ZR), "다음 선택지로"},
        {shortcuts, "원작 단축 기능, 본문에서는 Tab"},
        {"S · L · Q", "빈 칸에 저장 · 불러오기 · 빠른 저장"},
        {"1~9 · 숫자패드", "표시된 순서로 선택지 고르기"},
    };
    const Row right[] = {
        {key_of(BIND_UP), "항목 위로 · 본문에서 대화 기록"},
        {key_of(BIND_DOWN), "항목 아래로 · 본문에서 문장 넘기기"},
        {key_of(BIND_LEFT), "항목 왼쪽 · 본문에서 빠른 불러오기"},
        {key_of(BIND_RIGHT), "항목 오른쪽 · 본문에서 빠른 저장"},
        {"오른쪽 클릭", "본문에서 메뉴 · 메뉴에서 뒤로"},
        {"왼쪽 클릭", "문장 넘기기 · 메뉴 항목 선택"},
        {"F11 · Alt+Enter", "창 / 전체 화면"},
        {"F1", "편의 기능"},
        {"Home", "조작 안내 · 기록에서는 맨 위"},
        {"휠 · PgUp/PgDn", "대화 기록 한 줄 · 한 화면 이동"},
        {"Home · End", "기록 처음 · 끝 / 스크롤바 끌기"},
    };
    float colw = (p.b.x - p.a.x - 30 * S) * 0.5f, rh = 58 * S, kw = 300 * S;
    for (int c = 0; c < 2; c++) {
        const Row *rows = c ? right : left;
        int n = c ? (int)(sizeof right / sizeof *right) : (int)(sizeof left / sizeof *left);
        float x = p.a.x + c * (colw + 30 * S);
        for (int i = 0; i < n; i++) {
            float y = p.a.y + i * (rh + 8 * S);
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + kw, y + rh), C_ROW, 6 * S);
            dl->AddRect(ImVec2(x, y), ImVec2(x + kw, y + rh), C_EDGE, 6 * S, 0, 2 * S);
            float kpx = 30 * S;
            while (kpx > 18 * S && text_size(em_menu_face(), kpx, rows[i].keys).x > kw - 16 * S) kpx -= 1 * S;
            text_c(dl, em_menu_face(), kpx, ImVec2(x, y), ImVec2(x + kw, y + rh), C_NAVY, rows[i].keys);
            float wpx = 30 * S;
            while (wpx > 18 * S && text_size(em_menu_face(), wpx, rows[i].what).x > colw - kw - 30 * S) wpx -= 1 * S;
            text(dl, em_menu_face(), wpx, ImVec2(x + kw + 20 * S, y + (rh - wpx) * 0.5f - 2 * S), C_TEXT, rows[i].what);
        }
    }
    float by = p.b.y + 14 * S + 28 * S;
    float next = hint(dl, p.a.x, by, "Home", "닫기");
    float end = hint(dl, next, by, "F1", "편의 기능");
    if (hint_clicked(p.a.x, next, by)) open_screen(SCR_NONE);
    else if (hint_clicked(next, end, by)) open_screen(SCR_SETTINGS);
}

// ------------------------------------------------------------------ the PC settings (F1)
struct Opt { const char *label; int *v; const char *const *names; const int *vals; int n; };
static const char *const k_onoff[] = {"켬", "끔"};
static const int k_onoff_v[] = {1, 0};
static const char *const k_keep[] = {"3벌", "5벌", "10벌"};
static const int k_keep_v[] = {3, 5, 10};
static const char *const k_settings_tabs[] = {"편의 설정", "키 설정", "세이브 백업", "감상 · 검수"};
static const int k_tab_count = sizeof k_settings_tabs / sizeof *k_settings_tabs;
static int g_tab, g_row, g_backup_sel;
static char g_gens[64][32];
static int g_ngens;
static bool g_confirm;
static int g_dialog_frame = -1;
static int dialog_frame_now(void) { return ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : 0; }
static bool dialog_click(void) { return ImGui::IsMouseClicked(0) && dialog_frame_now() > g_dialog_frame; }

static void ask_restore(void) {
    g_confirm = true;
    g_row = 1;
    g_dialog_frame = dialog_frame_now();
}
static char g_restored[96];

static Opt g_opts[] = {
    {"창 위치와 크기 기억", &g_pc.window_memory, k_onoff, k_onoff_v, 2},
    {"세이브 자동 백업", &g_pc.save_backup, k_onoff, k_onoff_v, 2},
    {"보관할 백업 수", &g_pc.save_backup_keep, k_keep, k_keep_v, 3},
    {"Ctrl·Shift 누르는 동안 건너뛰기", &g_pc.hold_skip, k_onoff, k_onoff_v, 2},
    {"CG 그림을 휠로 확대", &g_pc.cg_zoom, k_onoff, k_onoff_v, 2},
};
static const int NOPT = sizeof g_opts / sizeof *g_opts;

static int opt_index(const Opt &o) {
    for (int i = 0; i < o.n; i++)
        if (*o.v == o.vals[i]) return i;
    return 0;
}
static void opt_set(Opt &o, int i) {
    i = (i + o.n) % o.n;
    if (*o.v == o.vals[i]) return;
    *o.v = o.vals[i];
    pc_store();
}

// the key settings tab: each action's key (larecomp.ini's bind_* lines, kept in evermaiden-pc.ini), and a reset
struct KeyRow { int slot; const char *label; };
static const KeyRow k_keyrows[] = {
    {BIND_A, "문장 넘기기 · 선택 확인"}, {BIND_B, "취소 · 뒤로"},
    {BIND_X, "대화 기록"}, {BIND_Y, "시스템 메뉴"},
    {BIND_L, "자동 진행"}, {BIND_R, "건너뛰기"}, {BIND_PLUS, "단축 기능 (+ 버튼)"},
    {BIND_UP, "방향 위"}, {BIND_DOWN, "방향 아래"}, {BIND_LEFT, "방향 왼쪽"}, {BIND_RIGHT, "방향 오른쪽"},
    {BIND_ZL, "이전 선택지로"}, {BIND_ZR, "다음 선택지로"},
};
static const int NKEY = sizeof k_keyrows / sizeof *k_keyrows;  // (+1 cell: back to the default keys)
static int g_krow;
static bool g_capture;   // waiting for the key for k_keyrows[g_krow]
static char g_keymsg[160];

static void set_settings_tab(int next) {
    if (g_tab == 3 && next != 3) em_extras_leave();
    g_tab = next;
    g_row = 0;
    g_keymsg[0] = 0;
}

static void settings_open(void) {
    g_tab = 0, g_row = 0, g_confirm = false, g_restored[0] = 0;
    g_ngens = pc_backup_list(g_gens, 64);
    g_backup_sel = 0;
    g_krow = 0, g_capture = false, g_keymsg[0] = 0;
}

// keys with a job of their own here, or held for the game beside the bindings: not bound to an action
static bool key_reserved(SDL_Scancode sc) {
    static const SDL_Scancode r[] = {SDL_SCANCODE_F1, SDL_SCANCODE_F9, SDL_SCANCODE_F11, SDL_SCANCODE_HOME,
                                     SDL_SCANCODE_S, SDL_SCANCODE_L, SDL_SCANCODE_Q, SDL_SCANCODE_SPACE, SDL_SCANCODE_Z,
                                     SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_PAGEUP, SDL_SCANCODE_PAGEDOWN, SDL_SCANCODE_END,
                                     SDL_SCANCODE_TAB, SDL_SCANCODE_LCTRL, SDL_SCANCODE_RCTRL, SDL_SCANCODE_LSHIFT,
                                     SDL_SCANCODE_RSHIFT, SDL_SCANCODE_LALT, SDL_SCANCODE_RALT, SDL_SCANCODE_LGUI,
                                     SDL_SCANCODE_RGUI, SDL_SCANCODE_DELETE, SDL_SCANCODE_KP_ENTER};
    for (SDL_Scancode k : r)
        if (k == sc) return true;
    return false;
}

static void key_capture(SDL_Scancode sc) {  // the key pressed while waiting
    if (sc == SDL_SCANCODE_UNKNOWN) return;  // (fix4 L-03) a key SDL has no code for: still waiting (read as Left stick Down's)
    g_capture = false;
    const KeyRow &kr = k_keyrows[g_krow];
    if (sc == SDL_SCANCODE_ESCAPE && g_bind_key[kr.slot] != SDL_SCANCODE_ESCAPE && kr.slot != BIND_B) {
        g_keymsg[0] = 0;
        return;
    }
    if (sc == SDL_SCANCODE_DELETE) {
        g_bind_key[kr.slot] = 0;
        snprintf(g_keymsg, sizeof g_keymsg, "「%s」의 키를 없앴습니다", kr.label);
        pc_store();
        return;
    }
    if (key_reserved(sc) && sc != bind_default_key(kr.slot)) {  // (fix4 M-03: a row's own default key - Plus's Q - can come back)
        snprintf(g_keymsg, sizeof g_keymsg, "%s 키는 정해진 일이 있어 쓸 수 없습니다", key_label(sc));
        return;
    }
    for (int i = 0; i < BIND_KEY_COUNT; i++)
        if (i != kr.slot && g_bind_key[i] == sc) {
            const char *who = bind_input_name(i);
            for (int k = 0; k < NKEY; k++)
                if (k_keyrows[k].slot == i) who = k_keyrows[k].label;
            snprintf(g_keymsg, sizeof g_keymsg, "%s 키는 이미 「%s」에 쓰고 있습니다", key_label(sc), who);
            return;
        }
    g_bind_key[kr.slot] = (int16_t)sc;
    snprintf(g_keymsg, sizeof g_keymsg, "「%s」 = %s", kr.label, key_label(sc));
    pc_store();
}

static void key_activate(void) {  // Enter / a click on the chosen cell
    if (g_krow == NKEY) {
        bind_reset(BIND_DEV_KEY);
        pc_store();
        snprintf(g_keymsg, sizeof g_keymsg, "기본 키로 되돌렸습니다");
        return;
    }
    g_capture = true;
    snprintf(g_keymsg, sizeof g_keymsg, "「%s」에 쓸 키를 누르세요 — Esc 그만두기, Delete 키 없애기", k_keyrows[g_krow].label);
}

static void draw_keys_tab(ImDrawList *dl, const Panel &p) {
    float colw = (p.b.x - p.a.x - 30 * S) * 0.5f, rh = 76 * S, lw = 420 * S;
    ImGuiIO &io = ImGui::GetIO();
    for (int i = 0; i <= NKEY; i++) {
        int col = i / 7, row = i % 7;
        float x = p.a.x + col * (colw + 30 * S), y = p.a.y + row * (rh + 14 * S);
        ImVec2 a(x, y), b(x + colw, y + rh);
        bool hov = io.MousePos.x >= a.x && io.MousePos.x < b.x && io.MousePos.y >= a.y && io.MousePos.y < b.y;
        if (hov && ImGui::IsMouseClicked(0) && !g_capture) { g_krow = i; key_activate(); }
        bool cur = i == g_krow;
        if (i == NKEY) {
            em_skin_field(dl,a,b,cur,hov);
            text_c(dl, em_menu_face(), 32 * S, a, b, cur ? IM_COL32(255, 255, 255, 255) : C_NAVY, "기본 키로 되돌리기");
            continue;
        }
        dl->AddRectFilled(a, ImVec2(x + lw, y + rh), cur ? C_HOVER : C_ROW, 4 * S);
        dl->AddRect(a, ImVec2(x + lw, y + rh), C_EDGE, 4 * S, 0, 2 * S);
        text_c(dl, em_menu_face(), 30 * S, a, ImVec2(x + lw, y + rh), C_NAVY, k_keyrows[i].label);
        ImVec2 ka(x + lw + 20 * S, y + 10 * S), kb(x + colw - 10 * S, y + rh - 10 * S);
        bool waiting = cur && g_capture;
        em_skin_field(dl,ka,kb,waiting || cur,hov);
        int sc = g_bind_key[k_keyrows[i].slot];
        const char *kn = waiting ? "키를 누르세요" : sc > 0 ? key_label(sc) : "(없음)";
        text_c(dl, em_menu_face(), 30 * S, ka, kb, waiting ? IM_COL32(255, 255, 255, 255) : C_NAVY, kn);
    }
    if (g_keymsg[0]) text(dl, em_menu_face(), 28 * S, ImVec2(p.a.x, p.b.y - 40 * S), C_MARK, g_keymsg);
}

static void keys_tab_key(SDL_Scancode sc) {
    int col = g_krow / 7, row = g_krow % 7;
    if (sc == SDL_SCANCODE_UP) row = (row + 6) % 7;
    else if (sc == SDL_SCANCODE_DOWN) row = (row + 1) % 7;
    else if (sc == SDL_SCANCODE_LEFT || sc == SDL_SCANCODE_RIGHT) col ^= 1;
    else if (sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_SPACE) { key_activate(); return; }
    int k = col * 7 + row;
    if (k > NKEY) k = NKEY;
    g_krow = k;
}

// a row as the Options screen draws it: the label box, then the values with the chosen one in a pill; returns the
// value index under the mouse (-1)
static int option_row(ImDrawList *dl, float x, float y, float w, const Opt &o, bool cursor, float rh_in = 0) {
    float lw=670*S,rh=rh_in>0?rh_in:84*S,px=35*S;
    ImVec2 m=ImGui::GetIO().MousePos;
    if (cursor) dl->AddLine(ImVec2(x,y+rh*.22f),ImVec2(x,y+rh*.78f),C_MARK,4*S);
    while (px>20*S && text_size(em_menu_face(),px,o.label).x>lw-42*S) px-=S;
    text(dl,em_menu_face(),px,ImVec2(x+24*S,y+(rh-px)*.5f),C_TEXT,o.label);
    dl->AddLine(ImVec2(x,y+rh),ImVec2(x+w,y+rh),IM_COL32(149,131,101,123),S);
    float start=x+lw, cw=fminf(270*S,(w-lw)/o.n);
    int sel=opt_index(o),hover=-1;
    for (int i=0;i<o.n;i++) {
        ImVec2 a(start+i*cw,y+12*S),b(start+(i+1)*cw-15*S,y+rh-12*S);
        if (m.x>=a.x && m.x<b.x && m.y>=a.y && m.y<b.y) hover=i;
        em_skin_field(dl,a,b,i==sel,i==hover);
        text_c(dl,em_menu_face(),32*S,a,b,IM_COL32_WHITE,o.names[i]);
    }
    return hover;
}

static void draw_settings(ImDrawList *dl, ImVec2 disp) {
    Panel p = panel(dl, disp, "편의 기능", k_settings_tabs, k_tab_count, g_tab);
    ImGuiIO &io = ImGui::GetIO();
    float w = p.b.x - p.a.x;
    if (ImGui::IsMouseClicked(0) && !g_confirm && !g_capture)  // (a tab's name clicked: that tab)
        for (int i = 0; i < g_ntab_box; i++)
            if (i != g_tab && io.MousePos.x >= g_tab_a[i].x && io.MousePos.x < g_tab_b[i].x &&
                io.MousePos.y >= g_tab_a[i].y && io.MousePos.y < g_tab_b[i].y)
                set_settings_tab(i);
    if (g_tab == 0) {
        const float pitch = 100 * S, rh = 84 * S;
        for (int i = 0; i < NOPT; i++) {
            float y = p.a.y + i * pitch;
            int h = option_row(dl, p.a.x, y, w, g_opts[i], i == g_row, rh);
            if (h >= 0 && ImGui::IsMouseClicked(0)) { g_row = i; opt_set(g_opts[i], h); }
        }
    } else if (g_tab == 1) {
        draw_keys_tab(dl, p);
    } else if (g_tab == 3) {
        em_extras_draw(p.a.x, p.a.y, p.b.x-p.a.x, p.b.y-p.a.y, S);
    } else {
        text(dl, em_menu_face(), 28 * S, ImVec2(p.a.x, p.a.y), C_TEXT,
             g_pc.save_backup ? "저장할 때마다 save-backup 폴더에 한 벌씩 남깁니다 (새것이 위)."
                              : "편의 설정 탭에서 세이브 자동 백업을 켤 수 있습니다.");
        float ly = p.a.y + 56 * S, rh = 64 * S;
        if (!g_ngens) text(dl, em_menu_face(), 30 * S, ImVec2(p.a.x + 20 * S, ly + 10 * S), C_SOFT, "아직 백업이 없습니다.");
        int show = (int)((p.b.y - ly - 120 * S) / (rh + 6 * S));
        int first = g_backup_sel >= show ? g_backup_sel - show + 1 : 0;
        for (int i = first; i < g_ngens && i < first + show; i++) {
            float y = ly + (i - first) * (rh + 6 * S);
            ImVec2 a(p.a.x, y), b(p.a.x + 760 * S, y + rh);
            bool hov = io.MousePos.x >= a.x && io.MousePos.x < b.x && io.MousePos.y >= a.y && io.MousePos.y < b.y;
            if (hov && ImGui::IsMouseClicked(0) && !g_confirm) g_backup_sel = i;
            em_skin_field(dl,a,b,i==g_backup_sel,hov);
            char t[64];  // 2026-10-31_15-30-12 -> 2026-10-31 15:30:12
            snprintf(t, sizeof t, "%.10s  %.2s:%.2s:%.2s", g_gens[i], g_gens[i] + 11, g_gens[i] + 14, g_gens[i] + 17);
            text_c(dl, em_menu_face(), 32 * S, a, b, i == g_backup_sel ? IM_COL32(255, 255, 255, 255) : C_TEXT, t);
        }
        if (g_ngens && !g_confirm && !g_restored[0]) {
            ImVec2 a(p.a.x + 800 * S, ly), b(p.a.x + 1400 * S, ly + rh);
            bool hovered = ImGui::IsMouseHoveringRect(a, b, false);
            dl->AddRectFilled(a, b, hovered ? C_HOVER : C_ROW, 4 * S);
            dl->AddRect(a, b, C_EDGE, 4 * S, 0, 2 * S);
            text_c(dl, em_menu_face(), 28 * S, a, b, C_TEXT, "이 백업으로 되돌리기");
            if (hovered && ImGui::IsMouseClicked(0)) ask_restore();
        }
        if (g_restored[0]) text(dl, g_font_bold, 30 * S, ImVec2(p.a.x + 800 * S, ly + 12 * S), C_MARK, g_restored);
        if (g_confirm) {
            ImVec2 a(disp.x * 0.5f - 600 * S, disp.y * 0.5f - 170 * S), b(disp.x * 0.5f + 600 * S, disp.y * 0.5f + 170 * S);
            dl->AddRectFilled(a, b, C_ROW, 14 * S);
            dl->AddRect(a, b, C_EDGE, 14 * S, 0, 3 * S);
            text_c(dl, em_menu_face(), 34 * S, ImVec2(a.x, a.y + 20 * S), ImVec2(b.x, a.y + 90 * S), C_NAVY,
                   "다음에 게임을 켤 때 이 백업으로 되돌릴까요?");
            text_c(dl, em_menu_face(), 28 * S, ImVec2(a.x, a.y + 90 * S), ImVec2(b.x, a.y + 150 * S), C_TEXT,
                   "지금 세이브도 save-backup 에 따로 남겨 둡니다.");
            const char *yn[2] = {"예", "아니요"};
            for (int i = 0; i < 2; i++) {
                ImVec2 pa(a.x + 230 * S + i * 400 * S, b.y - 120 * S), pb(pa.x + 340 * S, pa.y + 80 * S);
                bool hov = io.MousePos.x >= pa.x && io.MousePos.x < pb.x && io.MousePos.y >= pa.y && io.MousePos.y < pb.y;
                bool sel = (g_row == i);
                em_skin_field(dl,pa,pb,sel,hov);
                text_c(dl, em_menu_face(), 34 * S, pa, pb, sel ? IM_COL32(255, 255, 255, 255) : C_NAVY, yn[i]);
                if (hov && dialog_click()) {
                    if (i == 0) {
                        pc_backup_restore_next_start(g_gens[g_backup_sel]);
                        snprintf(g_restored, sizeof g_restored, "다음에 켤 때 되돌립니다");
                    }
                    g_confirm = false;
                }
            }
        }
    }
    float by = p.b.y + 14 * S + 28 * S, x = p.a.x;
    x = hint(dl, x, by, "F1", "닫기");
    float next = hint(dl, x, by, "Home", "조작 안내");
    if (!g_capture && !g_confirm) {
        if (hint_clicked(p.a.x, x, by)) open_screen(SCR_NONE);
        else if (hint_clicked(x, next, by)) open_screen(SCR_KEYS);
    }
    x = hint(dl, next, by, "Tab · 휠", "탭 바꾸기");
    if (g_tab == 0) hint(dl, x, by, "↑↓←→", "고르기 · 바꾸기");
    else if (g_tab == 1) x = hint(dl, hint(dl, x, by, "↑↓←→", "고르기"), by, "Enter", "키 바꾸기");
}

static void settings_key(SDL_Scancode sc) {
    if (sc == SDL_SCANCODE_TAB || sc == SDL_SCANCODE_E || sc == SDL_SCANCODE_PAGEDOWN) {
        if (!g_confirm) set_settings_tab((g_tab + 1) % k_tab_count);
        return;
    }
    if (sc == SDL_SCANCODE_W || sc == SDL_SCANCODE_PAGEUP) {
        if (!g_confirm) set_settings_tab((g_tab + k_tab_count - 1) % k_tab_count);
        return;
    }
    if (g_tab == 3) return;
    if (g_tab == 1) { keys_tab_key(sc); return; }
    if (g_tab == 0) {
        if (sc == SDL_SCANCODE_UP) g_row = (g_row + NOPT - 1) % NOPT;
        else if (sc == SDL_SCANCODE_DOWN) g_row = (g_row + 1) % NOPT;
        else if (sc == SDL_SCANCODE_LEFT) opt_set(g_opts[g_row], opt_index(g_opts[g_row]) - 1);
        else if (sc == SDL_SCANCODE_RIGHT || sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_SPACE)
            opt_set(g_opts[g_row], opt_index(g_opts[g_row]) + 1);
        return;
    }
    if (g_confirm) {
        if (sc == SDL_SCANCODE_LEFT || sc == SDL_SCANCODE_RIGHT) g_row ^= 1;
        else if (sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_SPACE) {
            if (g_row == 0) {
                pc_backup_restore_next_start(g_gens[g_backup_sel]);
                snprintf(g_restored, sizeof g_restored, "다음에 켤 때 되돌립니다");
            }
            g_confirm = false;
        }
        return;
    }
    if (sc == SDL_SCANCODE_UP && g_backup_sel > 0) g_backup_sel--;
    else if (sc == SDL_SCANCODE_DOWN && g_backup_sel + 1 < g_ngens) g_backup_sel++;
    else if ((sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_SPACE) && g_ngens)
        ask_restore();
}

// ------------------------------------------------------------------ ImGui plumbing
static void init(void) {
    IMGUI_CHECKVERSION();
    g_ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = NULL;
    // just the characters these screens use (build.py collects them from this file and runtime/evermaiden_*.c)
    static const char k_used[] =
#include "pc_glyphs.inc"
        ;
    static ImVector<ImWchar> rv;
    ImFontGlyphRangesBuilder rb;
    rb.AddRanges(io.Fonts->GetGlyphRangesDefault());
    rb.AddText(k_used);
    rb.AddText(em_review_glyphs());
    rb.AddText(vn_sysvoice_text());  // (the system voice subtitles, read from korean/ before this)
    rb.BuildRanges(&rv);
    const ImWchar *ranges = rv.Data;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    const char *reg = "C:/Windows/Fonts/malgun.ttf", *bold = "C:/Windows/Fonts/malgunbd.ttf";
    FILE *f = fopen(reg, "rb");
    if (f) {
        fclose(f);
        // (built for a ~1440-line window; drawn scaled to the window)
        g_font = io.Fonts->AddFontFromFileTTF(reg, 44, &cfg, ranges);
        if ((f = fopen(bold, "rb"))) { fclose(f); g_font_bold = io.Fonts->AddFontFromFileTTF(bold, 44, &cfg, ranges); }
        const char *title_font = "C:/Windows/Fonts/batang.ttc";
        if ((f = fopen(title_font, "rb"))) {
            fclose(f);
            g_font_title = io.Fonts->AddFontFromFileTTF(title_font, 100, &cfg, ranges);
        }
    }
    if (!g_font) g_font = io.Fonts->AddFontDefault();
    if (!g_font_bold) g_font_bold = g_font;
    if (!g_font_title) g_font_title = g_font;
    const char *serif="C:/Windows/Fonts/NotoSerifKR-VF.ttf";
    SDL_PathInfo info;
    g_plate_font=SDL_GetPathInfo(serif,&info) ? io.Fonts->AddFontFromFileTTF(serif,44,&cfg,ranges) : g_font_bold;
    if (!g_plate_font) g_plate_font=g_font_bold;

    // Korean Windows fonts omit several Japanese shinjitai used by the singer.
    // The game's localized UI font covers the recording in both languages.
    ImFontConfig missing = cfg;
    missing.MergeMode = true;
    missing.DstFont = g_plate_font;
    const char *subtitle_fonts[] = {
        "korean/romfs/System/dfgotp5.ttc", "C:/Windows/Fonts/msgothic.ttc",
        "extracted/romfs/System/dfgotp5.ttc"
    };
    for (const char *file : subtitle_fonts) {
        if (SDL_GetPathInfo(file, &info) && io.Fonts->AddFontFromFileTTF(file, 44, &missing, ranges))
            break;
    }
    // Fixed menu labels use the same 700-weight serif as the Korean game art.
    // Scene titles and player-defined key names can also draw from the system font.
    static const unsigned char menu_serif[] = {
#include "evermaiden_menu_serif.inc"
    };
    ImFontConfig menu_cfg=cfg;
    menu_cfg.FontDataOwnedByAtlas=false;
    g_menu_font=io.Fonts->AddFontFromMemoryTTF((void *)menu_serif,sizeof menu_serif,48,&menu_cfg,ranges);
    if (g_menu_font && SDL_GetPathInfo(reg,&info)) {
        ImFontConfig other=cfg;
        other.MergeMode=true;
        other.DstFont=g_menu_font;
        io.Fonts->AddFontFromFileTTF(reg,48,&other,ranges);
    }
    if (g_menu_font) {
        // (fix4 M-02) then the subtitles' Japanese font, for what both lack: the shinjitai of the Japanese UI (korean_patch=0)
        // - the movie room's 戻る / 選択 drew as '?'. A merge takes only glyphs the menu font has no source for yet.
        ImFontConfig japanese=cfg;
        japanese.MergeMode=true;
        japanese.DstFont=g_menu_font;
        for (const char *file : subtitle_fonts)
            if (SDL_GetPathInfo(file,&info) && io.Fonts->AddFontFromFileTTF(file,48,&japanese,ranges)) break;
    }
    prepare_tab(io.Fonts);
    vk_imgui_backend_init();
    g_inited = true;
}

extern "C" bool menu_is_open(void) { return g_screen != SCR_NONE; }
extern "C" bool menu_input_captured(void) { return g_screen != SCR_NONE; }
extern "C" void menu_test_open(void) {}
extern "C" void menu_apply_window_requests(void *sdl_window) {  // (a test's "frame:resize:WxH", runtime/hle/input.c)
    extern uint32_t g_window_resize_request;
    uint32_t r = __atomic_exchange_n(&g_window_resize_request, 0, __ATOMIC_RELAXED);
    if (r) SDL_SetWindowSize((SDL_Window *)sdl_window, (int)(r >> 16), (int)(r & 0xFFFF));
}

static void open_screen(Screen s) {
    if (g_screen == SCR_SETTINGS && g_tab == 3) em_extras_leave();
    if (g_screen == SCR_NONE && s != SCR_NONE) input_reset();  // (keys held for the game are let go)
    if (g_screen==SCR_MOVIES && s!=SCR_MOVIES) em_extras_leave();
    if (s==SCR_SETTINGS && g_screen!=SCR_MOVIES) settings_open();
    g_screen = s;
}

void em_open_gallery() {
    g_gallery_return=g_screen==SCR_SETTINGS ? SCR_SETTINGS : SCR_NONE;
    open_screen(SCR_MOVIES);
    em_gallery_enter();
}

// ------------------------------------------------------------------ CG zoom
// The gallery's CG view (vn_cg_view_up): the wheel zooms in / out at the pointer (x1.25 a notch, up to x4), a drag
// moves the zoomed picture, + / - zoom at the middle and the arrows move it, a double click or any other key puts it
// back (that key goes on to the game). Only the window shows it: exec.c vk_present_draw samples that part of the
// frame (vn_cg_zoom_crop), so the game draws as always. Zoom and the shown part's top left (0 .. 1 - 1/zoom): set
// on the UI thread, read on the render thread.
static pthread_mutex_t g_zoom_lock = PTHREAD_MUTEX_INITIALIZER;
static float g_zoom = 1, g_zu, g_zv;
static bool g_zdrag;
static float g_zdx, g_zdy, g_zdu, g_zdv;  // (the drag's start: the pointer, the top left)

static void zoom_get(float *z, float *u, float *v) {
    pthread_mutex_lock(&g_zoom_lock);
    *z = g_zoom, *u = g_zu, *v = g_zv;
    pthread_mutex_unlock(&g_zoom_lock);
}
static void zoom_set(float z, float u, float v) {
    if (z < 1.01f) z = 1, u = v = 0;
    if (z > 4) z = 4;
    float m = 1 - 1 / z;
    u = u < 0 ? 0 : u > m ? m : u;
    v = v < 0 ? 0 : v > m ? m : v;
    pthread_mutex_lock(&g_zoom_lock);
    bool changed=g_zoom!=z || g_zu!=u || g_zv!=v;
    g_zoom = z, g_zu = u, g_zv = v;
    pthread_mutex_unlock(&g_zoom_lock);
    if (changed && getenv("EVERMAIDEN_SCREEN_TRACE"))
        SDL_Log("[vn-cg] zoom=%.3f u=%.5f v=%.5f",z,u,v);
}
// the game's 16:9 picture in the window (pixels), as input.c maps the pointer to the touch panel
static void picture_rect(float *ox, float *oy, float *pw, float *ph) {
    int w = 1, h = 1;
    SDL_GetWindowSizeInPixels(ui_window(), &w, &h);
    *pw = fminf((float)w, h * 16.0f / 9.0f), *ph = *pw * 9.0f / 16.0f;
    *ox = (w - *pw) * 0.5f, *oy = (h - *ph) * 0.5f;
}
// zoom by f, the picture point under window pixel (px, py) staying there
static void zoom_at(float f, float px, float py) {
    float ox, oy, pw, ph, z, u, v;
    picture_rect(&ox, &oy, &pw, &ph);
    zoom_get(&z, &u, &v);
    float sx = fminf(fmaxf((px - ox) / pw, 0), 1), sy = fminf(fmaxf((py - oy) / ph, 0), 1);
    float nz = fminf(fmaxf(z * f, 1), 4);
    zoom_set(nz, u + sx / z - sx / nz, v + sy / z - sy / nz);
}
static bool cg_zoom_event(const SDL_Event *e) {
    float density = SDL_GetWindowPixelDensity(ui_window());
    if (density <= 0) density = 1;
    float z, u, v, ox, oy, pw, ph;
    zoom_get(&z, &u, &v);
    bool zoomed = z > 1;
    switch (e->type) {
    case SDL_EVENT_MOUSE_WHEEL: {
        float ox,oy,pw,ph;
        picture_rect(&ox,&oy,&pw,&ph);
        float mx=e->wheel.mouse_x*density,my=e->wheel.mouse_y*density;
        if (mx<ox || my<oy || mx>=ox+pw || my>=oy+ph) return false;
        float direction=e->wheel.direction==SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
        if (direction) zoom_at(direction>0 ? 1.25f : 0.8f, mx, my);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button != SDL_BUTTON_LEFT || !zoomed) return false;
        if (e->button.clicks >= 2) { zoom_set(1, 0, 0); g_zdrag = false; return true; }
        g_zdrag = true, g_zdx = e->button.x * density, g_zdy = e->button.y * density, g_zdu = u, g_zdv = v;
        return true;  // (not a touch for the game while zoomed)
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button != SDL_BUTTON_LEFT || !g_zdrag) return false;
        g_zdrag = false;
        return true;
    case SDL_EVENT_MOUSE_MOTION: {
        if (!g_zdrag) return false;
        picture_rect(&ox, &oy, &pw, &ph);
        float mx = e->motion.x * density, my = e->motion.y * density;
        float tu = g_zdu - (mx - g_zdx) / pw / z, tv = g_zdv - (my - g_zdy) / ph / z, nz, nu, nv;
        zoom_set(z, tu, tv);
        zoom_get(&nz, &nu, &nv);
        // (11-10, the user: 「마우스 이동에 따라 자연스럽게」) at an edge the picture stops; the drag's start moves with
        // the pointer there, so turning back moves the picture at once (before, it waited for the pointer to come back
        // as far as it had gone past the edge)
        if (nu != tu) g_zdx = mx, g_zdu = nu;
        if (nv != tv) g_zdy = my, g_zdv = nv;
        return true;
    }
    case SDL_EVENT_KEY_DOWN: {
        SDL_Scancode sc = e->key.scancode;
        if (e->key.mod & (SDL_KMOD_ALT | SDL_KMOD_CTRL)) return false;
        picture_rect(&ox, &oy, &pw, &ph);
        if (sc == SDL_SCANCODE_KP_PLUS || sc == SDL_SCANCODE_EQUALS) { zoom_at(1.25f, ox + pw / 2, oy + ph / 2); return true; }
        if (sc == SDL_SCANCODE_KP_MINUS || sc == SDL_SCANCODE_MINUS) { zoom_at(0.8f, ox + pw / 2, oy + ph / 2); return true; }
        if (!zoomed) return false;
        float step = 0.15f / z;  // (15% of what is shown)
        if (sc == SDL_SCANCODE_LEFT) { zoom_set(z, u - step, v); return true; }
        if (sc == SDL_SCANCODE_RIGHT) { zoom_set(z, u + step, v); return true; }
        if (sc == SDL_SCANCODE_UP) { zoom_set(z, u, v - step); return true; }
        if (sc == SDL_SCANCODE_DOWN) { zoom_set(z, u, v + step); return true; }
        if (!e->key.repeat && sc != SDL_SCANCODE_LSHIFT && sc != SDL_SCANCODE_RSHIFT && sc != SDL_SCANCODE_HOME &&
            sc != SDL_SCANCODE_F1)
            zoom_set(1, 0, 0);
        return false;
    }
    default:
        return false;  // (key ups always go on: a key the game holds is let go)
    }
}
// The render thread, before the present samples the game's frame (crop: its uv origin and size)
extern "C" void vn_cg_zoom_crop(float crop[4]) {
    float z, u, v;
    zoom_get(&z, &u, &v);
    if (z <= 1) return;
    if (!vn_cg_view_up()) { zoom_set(1, 0, 0); return; }  // (the CG view closed)
    crop[0] += u * crop[2], crop[1] += v * crop[3];
    crop[2] /= z, crop[3] /= z;
}

// The UI thread's events, before the game's input (device.c): Home / F1 open the screens; while one is up it takes
// the keyboard and mouse. (Mouse positions go to ImGui in the drawable's pixels.) With the system menu up, a click on
// one of the two extra buttons is theirs.
static bool overlay_key(SDL_Scancode sc) {
    if (g_screen==SCR_MOVIES) {
        if (!em_gallery_key(sc)) open_screen(g_gallery_return);
        return true;
    }
    // (fix4 M-01) Tab and Home go to the page first as well: the scene chart's Home (to the top) and a confirmation's Tab
    // (the other button), as 사용법.md says, were taken for the tab switch / the key guide. Pages that have no use for
    // them say no (em_review_key / em_extras_key), so there they switch the tab / open the key guide as before.
    if (g_screen==SCR_SETTINGS && g_tab==3 && sc!=SDL_SCANCODE_F1 && em_extras_key((int)sc)) return true;
    if (g_screen==SCR_NONE) {
        if (sc==SDL_SCANCODE_HOME && !vn_backlog_up()) { open_screen(SCR_KEYS); return true; }
        if (sc==SDL_SCANCODE_F1) { open_screen(SCR_SETTINGS); return true; }
        return false;
    }
    if (sc==SDL_SCANCODE_ESCAPE || sc==SDL_SCANCODE_BACKSPACE || (sc==SDL_SCANCODE_HOME && g_screen==SCR_KEYS) ||
        (sc==SDL_SCANCODE_F1 && g_screen==SCR_SETTINGS)) {
        if (g_screen==SCR_SETTINGS && g_confirm) g_confirm=false;
        else open_screen(SCR_NONE);
        return true;
    }
    if (sc==SDL_SCANCODE_HOME) { open_screen(SCR_KEYS); return true; }
    if (sc==SDL_SCANCODE_F1) { open_screen(SCR_SETTINGS); return true; }
    if (g_screen==SCR_SETTINGS) settings_key(sc);
    return true;
}

static SDL_Scancode pad_key(const SDL_GamepadButtonEvent &e) {
    bool south=g_settings.menu_confirm==MENU_CONFIRM_CONTROLLER && input_menu_family(e.which)!=0;
    switch (e.button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return south?SDL_SCANCODE_RETURN:SDL_SCANCODE_ESCAPE;
    case SDL_GAMEPAD_BUTTON_EAST: return south?SDL_SCANCODE_ESCAPE:SDL_SCANCODE_RETURN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return SDL_SCANCODE_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return SDL_SCANCODE_RIGHT;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return SDL_SCANCODE_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return SDL_SCANCODE_DOWN;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return SDL_SCANCODE_PAGEUP;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return SDL_SCANCODE_PAGEDOWN;
    default: return SDL_SCANCODE_UNKNOWN;
    }
}

extern "C" bool menu_handle_event(const SDL_Event *e) {
    std::lock_guard<std::mutex> lock(g_page_mutex);
    // Fullscreen belongs to the window even while a PC page is open.
    if (!g_capture && e->type == SDL_EVENT_KEY_DOWN &&
        (e->key.scancode == SDL_SCANCODE_F11 ||
         ((e->key.scancode == SDL_SCANCODE_RETURN || e->key.scancode == SDL_SCANCODE_KP_ENTER) &&
          (e->key.mod & SDL_KMOD_ALT)))) return false;
    if (g_screen == SCR_NONE && g_pc.cg_zoom && vn_cg_view_up() && cg_zoom_event(e)) return true;
    if (g_screen == SCR_NONE && (e->type == SDL_EVENT_MOUSE_MOTION || e->type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                                 e->type == SDL_EVENT_MOUSE_BUTTON_UP)) {
        float density = SDL_GetWindowPixelDensity(ui_window());
        if (density <= 0) density = 1;
        bool motion = e->type == SDL_EVENT_MOUSE_MOTION;
        g_mx = (motion ? e->motion.x : e->button.x) * density, g_my = (motion ? e->motion.y : e->button.y) * density;
        if (!motion && e->button.button == SDL_BUTTON_LEFT && vn_lang_row_visible()) {  // (the 언어 row: its three are ours)
            int c = lang_choice_at(g_mx, g_my);
            if (c >= 0) {
                if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) vn_lang_row_clicked(c == 0 ? 0 : c == 1 ? 1 : 2);
                return true;  // (not a touch for the game)
            }
            float gx = (g_mx - g_ox) / S, gy = (g_my - g_oy) / S;  // (a row the game takes: its cursor goes there)
            if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && gx >= 102 && gx <= k_lang_x1 && gy >= k_rows_y0 && gy < k_rows_y0 + 4 * k_row_pitch)
                vn_lang_row_touched((int)((gy - k_rows_y0) / k_row_pitch));
        }
        if (!motion && e->button.button == SDL_BUTTON_LEFT && vn_options_up() && pc_button_at(g_mx, g_my)) {
            if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) open_screen(SCR_SETTINGS);
            return true;
        }
        return false;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && g_screen == SCR_SETTINGS && g_capture) {
        key_capture(e->key.scancode);  // (any key, Esc and F1 too: the key settings wait for one)
        return true;
    }
    if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat && !(e->key.mod & SDL_KMOD_ALT)) {
        return overlay_key(e->key.scancode);
    }
    if (g_screen == SCR_NONE) return false;
    float density = SDL_GetWindowPixelDensity(ui_window());
    if (density <= 0) density = 1;
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        input_pad_sync();  // (fix4 H-17: the game's controller state follows the pad meanwhile; it gets none until we close)
        if (!g_capture) overlay_key(pad_key(e->gbutton));
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_UP: case SDL_EVENT_GAMEPAD_AXIS_MOTION: input_pad_sync(); return true;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: case SDL_EVENT_TEXT_INPUT:
        return true;
    case SDL_EVENT_MOUSE_WHEEL:  // (11-10, the user: the wheel goes from tab to tab in the PC settings, as Tab does)
        if (g_screen==SCR_MOVIES) {
            float dy=e->wheel.direction==SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
            if (dy) em_gallery_key(dy>0?SDL_SCANCODE_LEFT:SDL_SCANCODE_RIGHT);
            return true;
        }
        if (g_screen == SCR_SETTINGS && !g_confirm && !g_capture) {
            static float acc;  // (a touchpad's small steps add up to a notch)
            float y = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
            if (g_tab == 3 && em_extras_wheel(y)) return true;
            acc = (acc > 0) == (y > 0) ? acc + y : y;
            if (acc >= 1 || acc <= -1) {
                set_settings_tab((g_tab + (acc > 0 ? k_tab_count - 1 : 1)) % k_tab_count);
                acc = 0;
            }
        }
        return true;
    case SDL_EVENT_MOUSE_MOTION:
        g_mx = e->motion.x * density, g_my = e->motion.y * density;
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        g_mx = e->button.x * density, g_my = e->button.y * density;
        if (e->button.button == SDL_BUTTON_LEFT && e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) g_click = true;
        if (e->button.button == SDL_BUTTON_RIGHT && e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            overlay_key(SDL_SCANCODE_ESCAPE);
        }
        return true;
    default:
        return false;
    }
}

static std::atomic<bool> exit_review_page{false};
extern "C" void menu_review_return_game(void) { exit_review_page.store(true); }
extern "C" void menu_render(void *cmd, uint32_t target_w, uint32_t target_h) {
    std::lock_guard<std::mutex> lock(g_page_mutex);
    if (exit_review_page.exchange(false)) open_screen(SCR_NONE);
    if (title_movie_request.exchange(false)) {
        open_screen(SCR_NONE);
        em_open_gallery();
    }
    char toast[256];
    float talpha = 0;
    bool t_up = toast_up(toast, sizeof toast, &talpha);
    bool lang_row = g_screen == SCR_NONE && vn_lang_row_visible();
    bool pc_btn = g_screen == SCR_NONE && vn_options_up();
    int rate = vn_auto_rate();  // (the auto rate beside the game's auto mark, top right)
    float zoom, zu, zv;  // (the CG zoom, top right too: the CG view has no auto mark)
    zoom_get(&zoom, &zu, &zv);
    char cap[512];
    float calpha = 0;
    const char *ja=nullptr,*ko=nullptr;
    uint32_t room_ms=0;
    int music_progress=g_screen==SCR_NONE ? em_music_progress() : -1;
    int lyric_place=g_screen==SCR_NONE ? em_lyric_text(&ja,&ko,&room_ms) : 0;
    bool c_up = g_screen==SCR_NONE && vn_options_up() && vn_sysvoice_caption(cap, sizeof cap, &calpha);
    if (g_screen == SCR_NONE && !t_up && !lang_row && !pc_btn && rate <= 1 && zoom <= 1 && !c_up && !lyric_place && music_progress<0) return;
    if (!g_inited) init();
    ImGui::SetCurrentContext(g_ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)target_w, (float)target_h);
    io.DisplayFramebufferScale = ImVec2(1, 1);
    static uint64_t last;
    uint64_t now = SDL_GetTicks();
    io.DeltaTime = last && now > last ? (now - last) / 1000.0f : 1.0f / 60;
    last = now;
    io.AddMousePosEvent(g_mx, g_my);
    static bool held;
    if (g_click) { io.AddMouseButtonEvent(0, true); held = true; g_click = false; }
    else if (held) { io.AddMouseButtonEvent(0, false); held = false; }
    // the game's layout is 1920x1080 inside the window's 16:9 picture
    float pw = fminf((float)target_w, target_h * 16.0f / 9.0f);
    S = pw / 1920.0f;
    g_ox = (target_w - pw) * 0.5f, g_oy = (target_h - pw * 9.0f / 16.0f) * 0.5f;
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    if (lang_row) draw_lang_row(dl);
    if (pc_btn) draw_pc_button(dl);
    if (rate > 1) {  // (the game's auto mark sits at the top right, x 1860-1905: the rate just left of it)
        char r[8];
        snprintf(r, sizeof r, "×%d", rate);
        ImVec2 ts = text_size(g_font_bold, 40 * S, r);
        outlined(dl, g_font_bold, 40 * S, ImVec2(g_ox + 1846 * S - ts.x, g_oy + 2 * S), r);
    }
    if (zoom > 1) {
        char r[16];
        snprintf(r, sizeof r, "×%.1f", zoom);
        ImVec2 ts = text_size(g_font_bold, 40 * S, r);
        outlined(dl, g_font_bold, 40 * S, ImVec2(g_ox + 1890 * S - ts.x, g_oy + 10 * S), r);
    }
    if (c_up) draw_caption(dl,cap);
    if (lyric_place==CAPTION_GALLERY_BAR || lyric_place==CAPTION_GALLERY_PICTURE)
        draw_music_lyrics(dl,room_ms,lyric_place==CAPTION_GALLERY_PICTURE);
    else if (lyric_place) draw_lyrics(dl,ja,ko);
    if (music_progress>=0) draw_music_slider(dl,music_progress);
    if (g_screen == SCR_KEYS) draw_keys(dl, io.DisplaySize);
    else if (g_screen == SCR_SETTINGS) draw_settings(dl, io.DisplaySize);
    else if (g_screen==SCR_MOVIES && !em_gallery_draw(g_ox,g_oy,S)) open_screen(g_gallery_return);
    if (t_up && g_screen!=SCR_MOVIES) {
        float px = 34 * S;
        ImVec2 ts = text_size(g_font_bold, px, toast);
        float w = ts.x + 80 * S, h = 76 * S, x = (io.DisplaySize.x - w) * 0.5f, y = 40 * S;
        int a = (int)(255 * talpha);
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(255, 255, 255, a * 235 / 255), h * 0.5f);
        dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(126, 172, 232, a), h * 0.5f, 0, 3 * S);
        dl->AddText(g_font_bold, px, ImVec2(x + 40 * S, y + (h - ts.y) * 0.5f), IM_COL32(28, 38, 104, a), toast);
    }
    ImGui::Render();
    void *oc = vk_overlay_begin(cmd);
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)oc);
    vk_overlay_end(cmd, oc);
}
