/* F1 review page. The parent owns the enclosing tabs and the ImGui frame. */
#include "../evermaiden_review.h"
#include <SDL3/SDL.h>
#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
enum Page { HOME, WARN_OPEN, WARN_CHART, CHART };
Page page=HOME;
int choice=0, selected=0, top=0, visible=7;
bool cancel_selected=true, remember=false, skip_warning=false;
const ImU32 white=IM_COL32(242,242,245,255), muted=IM_COL32(174,181,196,255);
void constrain() {
    int count=em_review_scene_count();
    selected=std::clamp(selected,0,std::max(0,count-1));
    top=std::clamp(top,0,std::max(0,count-visible));
    if (selected<top) top=selected;
    if (selected>=top+visible) top=selected-visible+1;
}
void jump_group(int group) {
    for (int i=0;i<em_review_scene_count();i++) {
        const char *id=em_review_script(i);
        if (id && id[0] && id[3]=='0'+group) { selected=top=i; constrain(); return; }
    }
}
void choose() {
    if (choice==0) { if (skip_warning) em_review_browse(1); else { page=WARN_OPEN; cancel_selected=true; remember=false; } }
    if (choice==1) em_review_browse(2);
    if (choice==2) em_review_browse(0);
    if (choice==3) { page=skip_warning?CHART:WARN_CHART; cancel_selected=true; remember=false; }
}
void confirm() {
    if (cancel_selected) { page=HOME; return; }
    if (remember) skip_warning=true;
    if (page==WARN_OPEN) { em_review_browse(1); page=HOME; }
    else { page=CHART; constrain(); }
}
void label(ImDrawList *d,float x,float y,float size,ImU32 color,const char *s) {
    d->AddText(ImGui::GetFont(),size,ImVec2(x,y),color,s);
}
bool row(ImDrawList *d,float x,float y,float w,float h,float f,const char *text,bool focus) {
    ImVec2 a(x,y),b(x+w,y+h);
    bool hov=ImGui::IsMouseHoveringRect(a,b,false);
    if (focus || hov) d->AddRectFilled(a,b,focus?IM_COL32(56,73,98,245):IM_COL32(48,53,64,235),h*.11f);
    label(d,x+f*.6f,y+(h-f)*.45f,f,white,text);
    return hov && ImGui::IsMouseClicked(0);
}
}
extern "C" void em_review_draw(float x,float y,float w,float h,float scale) {
    if (w<60 || h<60 || scale<=0) return;
    ImDrawList *d=ImGui::GetForegroundDrawList();
    float f=std::clamp(33.f*scale,12.f,52.f), pitch=std::max(1.42f*f,1.f);
    d->PushClipRect(ImVec2(x,y),ImVec2(x+w,y+h),true);
    if (page==HOME) {
        int m=em_review_mode();
        label(d,x,y,f,white,m==1?"현재 표시 · 전체 개방":m==2?"현재 표시 · 처음 상태":"현재 표시 · 내 기록");
        const char *items[]={"전체 콘텐츠 개방","처음 상태로 보기","내 기록으로 돌아가기","전체 장면 차트 열기"};
        int count=4;
        for (int i=0;i<count;i++) if (row(d,x,y+pitch*(i+1),w,pitch-2,f,items[i],i==choice)) { choice=i;choose();break; }
        const char *status=em_review_status();
        label(d,x,y+pitch*5.3f,f*.78f,muted,*status?status:"검수 기록은 별도 폴더에 저장됩니다.");
    } else if (page==WARN_OPEN || page==WARN_CHART) {
        label(d,x,y,f,white,"스포일러 주의");
        label(d,x,y+pitch*1.25f,f*.88f,white,"아직 보지 않은 장면과 제목이 표시됩니다.");
        label(d,x,y+pitch*2.2f,f*.78f,muted,"개인 플레이 기록은 내 기록으로 돌아가서 볼 수 있습니다.");
        if (row(d,x,y+pitch*3.05f,w,pitch,f*.80f,remember?"[✓] 이번 실행에서 다시 묻지 않기 (S)":"[ ] 이번 실행에서 다시 묻지 않기 (S)",false)) remember=!remember;
        if (row(d,x,y+pitch*4.3f,w*.46f,pitch,f,"취소",cancel_selected)) { cancel_selected=true;confirm(); }
        else if (row(d,x+w*.49f,y+pitch*4.3f,w*.48f,pitch,f,"계속",!cancel_selected)) { cancel_selected=false;confirm(); }
    } else {
        int total=em_review_scene_count();
        visible=std::max(1,(int)std::floor((h-pitch*3.8f)/pitch));
        constrain();
        char caption[120];
        std::snprintf(caption,sizeof caption,"전체 장면 %d개   ·   %d–%d",total,total?top+1:0,std::min(top+visible,total));
        label(d,x,y,f*.88f,white,caption);
        float sw=std::min(110.f*scale,w*.13f);
        if (row(d,x+w-3*sw,y,sw,pitch-2,f*.76f,"이전",false)) { selected-=visible;constrain(); }
        if (row(d,x+w-2*sw,y,sw,pitch-2,f*.76f,"다음",false)) { selected+=visible;constrain(); }
        if (row(d,x+w-sw,y,sw,pitch-2,f*.76f,"닫기",false)) page=HOME;
        const char *groups[]={"1000번대","2000번대","3000번대","4000번대","5000번대"};
        for (int g=0;g<5;g++) if (row(d,x+g*w/5,y+pitch,w/5-2,pitch-3,f*.76f,groups[g],false)) jump_group(g+1);
        for (int i=0;page==CHART && i<visible && top+i<total;i++) {
            int n=top+i; char text[540];
            std::snprintf(text,sizeof text,"%03d   %.7s    %s",n+1,em_review_script(n),em_review_name(n));
            if (row(d,x,y+pitch*(i+2),w,pitch-2,f*.90f,text,n==selected)) { selected=n;em_review_launch(n); }
        }
        const char *status=em_review_status();
        label(d,x,y+h-pitch*.88f,f*.72f,muted,*status?status:"Enter 또는 장면 클릭으로 재생 · Esc로 돌아가기");
    }
    d->PopClipRect();
}
extern "C" bool em_review_key(int sc) {
    bool enter=sc==SDL_SCANCODE_RETURN || sc==SDL_SCANCODE_KP_ENTER || sc==SDL_SCANCODE_SPACE;
    if (page==WARN_OPEN || page==WARN_CHART) {
        if (sc==SDL_SCANCODE_ESCAPE) page=HOME;
        else if (sc==SDL_SCANCODE_LEFT || sc==SDL_SCANCODE_RIGHT || sc==SDL_SCANCODE_TAB) cancel_selected=!cancel_selected;
        else if (sc==SDL_SCANCODE_S) remember=!remember;
        else if (enter) confirm();
        else return false;
        return true;
    }
    if (page==HOME) {
        int count=4;
        if (sc==SDL_SCANCODE_DOWN) choice=(choice+1)%count;
        else if (sc==SDL_SCANCODE_UP) choice=(choice+count-1)%count;
        else if (enter) choose();
        else return false;
        return true;
    }
    if (sc==SDL_SCANCODE_ESCAPE) page=HOME;
    else if (sc==SDL_SCANCODE_UP) selected--;
    else if (sc==SDL_SCANCODE_DOWN) selected++;
    else if (sc==SDL_SCANCODE_PAGEUP) selected-=visible;
    else if (sc==SDL_SCANCODE_PAGEDOWN) selected+=visible;
    else if (sc==SDL_SCANCODE_HOME) selected=0;
    else if (sc==SDL_SCANCODE_END) selected=em_review_scene_count()-1;
    else if (sc>=SDL_SCANCODE_1 && sc<=SDL_SCANCODE_5) jump_group(sc-SDL_SCANCODE_1+1);
    else if (enter) em_review_launch(selected);
    else return false;
    constrain();
    return true;
}
extern "C" bool em_review_wheel(float y) {
    if (page!=CHART || y==0) return false;
    selected+=y>0?-3:3;
    constrain();
    return true;
}

