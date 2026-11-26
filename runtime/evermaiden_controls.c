/* Apply the desktop layout to the two original v0 layout resources in memory. */
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "pc.h"
#include <stdio.h>
#include "evermaiden_command_labels.h"
#include "evermaiden_movie_label.h"

static uint32_t word(const uint8_t *p) { uint32_t n; memcpy(&n,p,4); return n; }
static void put(uint8_t *p, uint32_t n) { memcpy(p,&n,4); }

static bool place_buttons(uint8_t *b, size_t n) {
    const uint32_t types[]={7,2,2,2,2,2,2,1};
    if (n<sizeof types || memcmp(b,types,sizeof types)) return false;
    size_t pos=sizeof types;
    unsigned row=0;
    for (; pos<n; ++row) {
        if (n-pos<28) return false;
        uint8_t *v=b+pos;
        unsigned len=word(v+24);
        if (!len || len>n-pos-28 || v[27+len]) return false;
        if (row>=107 && row<=113) {
            unsigned i=row-107;
            if (word(v)!=24+190*i || word(v+4)!=54 || word(v+12)!=34+2*i) return false;
            put(v,24+171*i);
        } else if (row>=523 && row<=530) {
            unsigned i=row-523;
            if (word(v)!=1582 || word(v+4)!=100+130*i) return false;
            put(v+4,41+130*i);
            if (i>=6) put(v+12,i+1);
        }
        pos+=28+len;
    }
    return row>530;
}

static bool fit_tabs(uint8_t *b, size_t n) {
    if (n<17 || memcmp(b,"SPM VER-2.02",13)) return false;
    unsigned count=word(b+13);
    if (count<48 || count>512) return false;
    size_t pos=17;
    for (unsigned i=0; i<count; ++i) {
        if (n-pos<45) return false;
        uint8_t *sprite=b+pos, *part=sprite+45;
        unsigned parts=word(sprite);
        if (parts>(n-pos-45)/57) return false;
        if (i>=34 && i<=47) {
            if (parts!=1 || word(sprite+4)!=189 || word(sprite+8)!=58 || word(part+12)!=189) return false;
            put(sprite+4,170); put(sprite+20,170);
            put(part+12,170); put(part+20,170);
        }
        pos+=45+57*parts;
    }
    return true;
}

// The two unused extension sprites and their named animations already exist in the original.
static bool command_sprites(uint8_t *b, size_t n) {
    if (n<17 || memcmp(b,"SPM VER-2.02",13) || word(b+13)!=9) return false;
    size_t pos=17;
    for (unsigned i=0;i<9;i++) {
        if (n-pos<45) return false;
        uint8_t *sprite=b+pos,*part=sprite+45;
        unsigned count=word(sprite);
        if (count>(n-pos-45)/57) return false;
        if (i>=7) {
            if (count!=1 || word(sprite+4)!=336 || word(part)!=0) return false;
            unsigned y=735+(i-7)*105;
            put(sprite+4,315); put(sprite+8,88); put(sprite+20,315); put(sprite+24,88);
            const uint32_t coords[]={1,0,0,315,88,315,88,0,y,315,y+88};
            memcpy(part,coords,sizeof coords);
        }
        pos+=45+57*count;
    }
    return true;
}
static uint8_t *command_sheet(const char *host, size_t *size) {
    SDL_Surface *orig=SDL_LoadPNG(host);
    if (!orig) return NULL;
    SDL_Surface *sheet=SDL_ConvertSurface(orig,SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(orig);
    SDL_Surface *packed=SDL_LoadPNG_IO(SDL_IOFromConstMem(command_labels_png,sizeof command_labels_png),true);
    SDL_Surface *mask=packed ? SDL_ConvertSurface(packed,SDL_PIXELFORMAT_RGBA32) : NULL;
    SDL_DestroySurface(packed);
    uint8_t *out=NULL;
    if (sheet && mask && sheet->w==1034 && sheet->h==1080 && mask->w==256 && mask->h==252) {
        for (int i=0;i<2;i++) {
            int top=735+i*105;
            for (int y=0;y<88;y++) {
                uint8_t *to=(uint8_t *)sheet->pixels+(top+y)*sheet->pitch;
                const uint8_t *from=(const uint8_t *)sheet->pixels+(34+y)*sheet->pitch+6*4;
                memcpy(to,from,315*4);
                if (y<22 || y>=64) continue;
                int my=((g_pc.korean_patch ? 0 : 2)+i)*42+y-22;
                const uint8_t *m=(const uint8_t *)mask->pixels+my*mask->pitch;
                for (int x=0;x<256;x++) {
                    uint8_t *px=to+(x+29)*4;
                    unsigned a=m[x*4];
                    for (int k=0;k<3;k++) px[k]=(uint8_t)((255*a+px[k]*(255-a)+127)/255);
                    px[3]=(uint8_t)(a+(px[3]*(255-a)+127)/255);
                }
            }
        }
        SDL_IOStream *stream=SDL_IOFromDynamicMem();
        if (stream && SDL_SavePNG_IO(sheet,stream,false)) {
            Sint64 n=SDL_GetIOSize(stream);
            if (n>0 && (out=malloc((size_t)n))) {
                SDL_SeekIO(stream,0,SDL_IO_SEEK_SET);
                if (SDL_ReadIO(stream,out,(size_t)n)==(size_t)n) *size=(size_t)n;
                else { free(out); out=NULL; }
            }
        }
        if (stream) SDL_CloseIO(stream);
    }
    SDL_DestroySurface(mask); SDL_DestroySurface(sheet);
    return out;
}


/* The v0 title constructs its own clickable sprites. Make room for the movie
   button between EX and Back in both the initial and reconstructed menus. */
static bool movie_title_script(uint8_t *b, size_t n) {
    if (n<25 || word(b+17)!=416) return false;
    size_t start=25+416*8;
    if (n<start+3946*8 || word(b+start-4)!=3946) return false;
    uint8_t *op=b+start;
    const struct {unsigned at, old, next;} values[]={
        {438,11,12},{563,11,12},{568,11,12},{592,11,12},{770,11,12},
        {1413,11,12},{1662,11,12},{2252,11,12},{2612,11,12},{2798,11,12},
        {3262,11,12},{3387,11,12},{3392,11,12},{3416,11,12},{3594,11,12},
        {429,12,13},{520,12,13},{1374,12,13},{1623,12,13},{2573,12,13},
        {2759,12,13},{3253,12,13},{3344,12,13},{3868,12,13},{3914,12,13},
        {761,16,17},{860,16,17},{1459,16,17},{1730,16,17},{1809,16,17},
        {1890,16,17},{2639,16,17},{2825,16,17},{3585,16,17},{3684,16,17},
        {893,21,23},{953,21,23},{1488,21,23},{1751,21,23},{1830,21,23},
        {2668,21,23},{2854,21,23},{3717,21,23},{3777,21,23},
        {897,20,22},{3721,20,22}
    };
    for (size_t i=0;i<sizeof values/sizeof *values;i++)
        if (word(op+8*values[i].at)!=0 || word(op+8*values[i].at+4)!=values[i].old) return false;
    if (word(op+1992*8)!=44 || word(op+1993*8)!=0 || word(op+1993*8+4)!=5 ||
        word(op+2012*8)!=7 || word(op+2012*8+4)!=0x90057) return false;
    for (size_t i=0;i<sizeof values/sizeof *values;i++) put(op+8*values[i].at+4,values[i].next);
    /* Pass the selected ID in both arguments. em_title_bank handles the movie
       and sends the other choices to the original dispatch bank with their ID. */
    put(op+1992*8,0); put(op+1992*8+4,112);
    put(op+1993*8,8); put(op+1993*8+4,0);
    return true;
}

static uint8_t *movie_title_sprites(const char *host, size_t *size) {
    size_t n=0;
    uint8_t *src=SDL_LoadFile(host,&n), *out=NULL;
    if (!src || n<17 || memcmp(src,"SPM VER-2.02",13) || word(src+13)!=23) goto done;
    size_t at=17, plate[2]={0};
    for (unsigned i=0;i<23;i++) {
        if (at+45>n) goto done;
        unsigned count=word(src+at);
        if (count>(n-at-45)/57) goto done;
        if (i==3 || i==16) {
            if (count!=1 || word(src+at+45)!=(i==3?3u:12u)) goto done;
            plate[i==16]=at;
        }
        at+=45+57*count;
    }
    size_t tables=at;
    if (at+4>n || word(src+at)!=19) goto done;
    at+=4;
    for (int i=0;i<19;i++) {
        uint8_t *end=memchr(src+at,0,n-at);
        if (!end) goto done;
        at=(size_t)(end-src)+1;
    }
    if (n-at!=8+19*21 || word(src+at)!=1 || word(src+at+4)!=19) goto done;
    size_t frames=at+8;
    for (int i=0;i<19;i++)
        if (word(src+frames+i*21+17)!=(unsigned)(i<9?i:i+4)) goto done;
    out=malloc(n+2*102+2*21);
    if (!out) goto done;
    memcpy(out,src,tables); put(out+13,25);
    size_t pos=tables;
    for (int k=0;k<2;k++) {
        memcpy(out+pos,src+plate[k],102);
        put(out+pos+45+32,84); put(out+pos+45+40,168);
        pos+=102;
    }
    memcpy(out+pos,src+tables,frames-tables); pos+=frames-tables;
    put(out+pos-4,21);
    for (int i=0;i<19;i++) {
        const uint8_t *old=src+frames+i*21;
        if (i==8 || i==17) {
            memcpy(out+pos,old,21); put(out+pos+17,i==8?23:24); pos+=21;
        }
        memcpy(out+pos,old,21); pos+=21;
    }
    *size=pos;
done:
    SDL_free(src); return out;
}

static uint8_t *movie_title_sheet(const char *host, size_t *size) {
    SDL_Surface *base=SDL_LoadPNG(host), *mask=NULL, *sheet=NULL;
    uint8_t *out=NULL;
    if (!base || base->w!=284 || base->h!=84) goto done;
    sheet=SDL_CreateSurface(284,168,SDL_PIXELFORMAT_RGBA32);
    if (!sheet) goto done;
    SDL_SetSurfaceBlendMode(base,SDL_BLENDMODE_NONE);
    SDL_Rect second={0,84,284,84};
    if (!SDL_BlitSurface(base,NULL,sheet,NULL) || !SDL_BlitSurface(base,NULL,sheet,&second)) goto done;
    SDL_Surface *packed=SDL_LoadPNG_IO(SDL_IOFromConstMem(movie_label_png,sizeof movie_label_png),true);
    mask=packed?SDL_ConvertSurface(packed,SDL_PIXELFORMAT_RGBA32):NULL;
    SDL_DestroySurface(packed);
    if (!mask || mask->w!=226 || mask->h!=112) goto done;
    // Both native labels fit between these two text-free columns. Always
    // sample the untouched top plate, even where the wider new label overlaps it.
    const int left=92, right=192;
    for (int y=0;y<56;y++) {
        int sy=14+y;
        const uint8_t *original=(const uint8_t *)sheet->pixels+sy*sheet->pitch;
        uint8_t *row=(uint8_t *)sheet->pixels+(84+sy)*sheet->pitch;
        const uint8_t *m=(const uint8_t *)mask->pixels+(y+(g_pc.korean_patch?0:56))*mask->pitch;
        for (int x=0;x<226;x++) {
            int lx=x+29;
            uint8_t *px=row+lx*4;
            unsigned a=m[x*4];
            for (int c=0;c<3;c++) {
                int bg=original[lx*4+c];
                if (sy>=17 && sy<=64 && lx>left && lx<right)
                    bg=(original[left*4+c]*(right-lx)+original[right*4+c]*(lx-left)
                        +(right-left)/2)/(right-left);
                px[c]=(255*a+bg*(255-a)+127)/255;
            }
        }
    }
    SDL_IOStream *io=SDL_IOFromDynamicMem();
    if (io && SDL_SavePNG_IO(sheet,io,false)) {
        Sint64 length=SDL_GetIOSize(io);
        if (length>0 && (out=malloc((size_t)length))) {
            SDL_SeekIO(io,0,SDL_IO_SEEK_SET);
            if (SDL_ReadIO(io,out,(size_t)length)==(size_t)length) *size=(size_t)length;
            else { free(out); out=NULL; }
        }
    }
    if (io) SDL_CloseIO(io);
done:
    SDL_DestroySurface(sheet); SDL_DestroySurface(mask); SDL_DestroySurface(base);
    return out;
}

uint8_t *em_desktop_layout(const char *rel, const char *host, size_t *size) {
    if (!strcasecmp(rel,"System/title_menu.spm")) return movie_title_sprites(host,size);
    if (!strcasecmp(rel,"System/title_btn0004.png") || !strcasecmp(rel,"System/title_btn0104.png"))
        return movie_title_sheet(host,size);
    bool title=!strcasecmp(rel,"Script/title.binu8");
    bool buttons=!strcasecmp(rel,"Config/button.datu8");
    if (!strcasecmp(rel,"System/systemmenu_a.png")) return command_sheet(host,size);
    bool side=!strcasecmp(rel,"System/systemmenu.spm");
    if (!title && !buttons && !side && strcasecmp(rel,"System/tabbar.spm")) return NULL;
    size_t bytes=0;
    uint8_t *data=SDL_LoadFile(host,&bytes);
    if (!data) return NULL;
    if (!(title ? movie_title_script(data,bytes) : buttons ? place_buttons(data,bytes) : side ? command_sprites(data,bytes) : fit_tabs(data,bytes))) {
        SDL_free(data); return NULL;
    }
    // RomFS owns its overlay blobs and releases them with free().
    uint8_t *result=malloc(bytes);
    if (result) { memcpy(result,data,bytes); *size=bytes; }
    SDL_free(data);
    return result;
}

SDL_Surface *em_load_ui_rgba(const char *rel) {
    extern const char *g_romfs_dir;
    char path[1200];
    if (!romfs_override(rel,path,sizeof path))
        snprintf(path,sizeof path,"%s/%s",g_romfs_dir ? g_romfs_dir : "extracted/romfs",rel);
    SDL_Surface *png=SDL_LoadPNG(path);
    if (!png) return NULL;
    SDL_Surface *rgba=SDL_ConvertSurface(png,SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(png);
    return rgba;
}
SDL_Surface *em_load_command_tab(void) {
    SDL_Surface *rgba=em_load_ui_rgba("System/tabbarbutton_0001.png");
    if (!rgba || rgba->w!=189 || rgba->h<116) { SDL_DestroySurface(rgba); return NULL; }
    for (int y=0;y<116;y++) {
        if (y%58<14 || y%58>=43) continue;
        uint8_t *row=(uint8_t *)rgba->pixels+y*rgba->pitch;
        for (int x=44;x<146;x++) memcpy(row+4*x,row+4*31,4);
    }
    return rgba;
}
