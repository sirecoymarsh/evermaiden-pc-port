/* Apply the desktop layout to the two original v0 layout resources in memory. */
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "pc.h"
#include "rando.h"
#include <stdio.h>
#include "evermaiden_command_labels.h"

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

uint8_t *em_desktop_layout(const char *rel, const char *host, size_t *size) {
    bool buttons=!strcasecmp(rel,"Config/button.datu8");
    if (!strcasecmp(rel,"System/systemmenu_a.png")) return command_sheet(host,size);
    bool side=!strcasecmp(rel,"System/systemmenu.spm");
    if (!buttons && !side && strcasecmp(rel,"System/tabbar.spm")) return NULL;
    size_t bytes=0;
    uint8_t *data=SDL_LoadFile(host,&bytes);
    if (!data) return NULL;
    if (!(buttons ? place_buttons(data,bytes) : side ? command_sprites(data,bytes) : fit_tabs(data,bytes))) {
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
    if (!rando_romfs_override(rel,path,sizeof path))
        snprintf(path,sizeof path,"%s/%s",g_romfs_dir ? g_romfs_dir : "extracted/romfs",rel);
    SDL_Surface *png=SDL_LoadPNG(path);
    if (!png) return NULL;
    SDL_Surface *rgba=SDL_ConvertSurface(png,SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(png);
    return rgba;
}
SDL_Surface *em_load_command_tab(void) {
    SDL_Surface *rgba=em_load_ui_rgba("System/tabbarbutton_0001.png");
    SDL_Surface *packed=SDL_LoadPNG_IO(SDL_IOFromConstMem(command_labels_png,sizeof command_labels_png),true);
    SDL_Surface *mask=packed ? SDL_ConvertSurface(packed,SDL_PIXELFORMAT_RGBA32) : NULL;
    SDL_DestroySurface(packed);
    if (!rgba || !mask || rgba->w!=189 || rgba->h<116) {
        SDL_DestroySurface(rgba); SDL_DestroySurface(mask); return NULL;
    }
    int line=g_pc.korean_patch?4:5;
    for (int y=0;y<116;y++) {
        int ly=y%58;
        uint8_t *row=(uint8_t *)rgba->pixels+y*rgba->pitch;
        if (ly>=14 && ly<43) for (int x=44;x<146;x++) memcpy(row+4*x,row+4*31,4);
        if (ly<8 || ly>=50) continue;
        const uint8_t *m=(const uint8_t *)mask->pixels+(line*42+ly-8)*mask->pitch;
        for (int x=0;x<189;x++) {
            unsigned a=m[(x+34)*4];
            uint8_t *px=row+4*x;
            for (int k=0;k<3;k++) px[k]=(uint8_t)((255*a+px[k]*(255-a)+127)/255);
        }
    }
    SDL_DestroySurface(mask);
    return rgba;
}
