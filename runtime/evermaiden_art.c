/* Match the original PNG before replacing its sampled texture. Sprite coordinates, hit
   rectangles, and save thumbnails still use the original dimensions. */
#include "evermaiden_art.h"
#include "hle.h"
#include <SDL3/SDL.h>
#include <pthread.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <strings.h>
#include <string.h>
#include <stdlib.h>

#define POINTS 97
enum Layout { SWAP = 1, FLIP = 2, PREMULT = 4, PAD_TOP = 8 };
typedef struct { int x,y; uint8_t color[4]; } Point;
typedef struct {
    char *name,*source,*replacement;
    int width,height,scale;
    bool seen,probed,valid;
    Point points[POINTS];
} Art;
static Art *assets;
static int count, capacity, directory=-1;
static _Atomic bool registered;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;

static bool is_png(const char *path) {
    size_t n=strlen(path);
    return n>=4 && !strcasecmp(path+n-4,".png");
}
static uint32_t word_be(const uint8_t *s) {
    return ((uint32_t)s[0]<<24)|((uint32_t)s[1]<<16)|((uint32_t)s[2]<<8)|s[3];
}
static bool dimensions(const char *path,int *w,int *h) {
    SDL_IOStream *f=SDL_IOFromFile(path,"rb");
    if (!f) return false;
    uint8_t hdr[24];
    bool ok=SDL_ReadIO(f,hdr,sizeof hdr)==sizeof hdr &&
            !memcmp(hdr,"\x89PNG\r\n\x1a\n",8) && !memcmp(hdr+12,"IHDR",4);
    SDL_CloseIO(f);
    if (!ok) return false;
    uint32_t iw=word_be(hdr+16),ih=word_be(hdr+20);
    if (!iw || !ih || iw>16384 || ih>16384) return false;
    *w=(int)iw; *h=(int)ih; return true;
}
static SDL_Surface *load_rgba(const char *path) {
    SDL_Surface *png=SDL_LoadPNG(path);
    if (!png || png->format==SDL_PIXELFORMAT_RGBA32) return png;
    SDL_Surface *rgba=SDL_ConvertSurface(png,SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(png);
    return rgba;
}
bool em_art_available(void) { return atomic_load_explicit(&registered,memory_order_acquire); }
void em_art_register(const char *rel,const char *source) {
    if (!rel || !source) return;
    if (directory<0) {
        SDL_PathInfo info;
        directory=SDL_GetPathInfo("hd/romfs",&info) && info.type==SDL_PATHTYPE_DIRECTORY;
    }
    if (!directory || !is_png(rel) || strstr(rel,"..")) return;
    char replacement[1024];
    int n=snprintf(replacement,sizeof replacement,"hd/romfs/%s",rel);
    if (n<0 || n>=(int)sizeof replacement) return;
    int w,h,hw,hh;
    if (!dimensions(replacement,&hw,&hh) || !dimensions(source,&w,&h) || hw%w || hh%h) return;
    int scale=hw/w;
    if (scale!=hh/h || scale<2 || scale>4) return;
    pthread_mutex_lock(&lock);
    for (int i=0;i<count;++i) if (!strcasecmp(assets[i].name,rel)) { pthread_mutex_unlock(&lock); return; }
    if (count==capacity) {
        int next=capacity ? capacity*2 : 16;
        Art *items=realloc(assets,(size_t)next*sizeof *items);
        if (!items) { pthread_mutex_unlock(&lock); return; }
        assets=items;capacity=next;
    }
    Art entry={.name=strdup(rel),.source=strdup(source),.replacement=strdup(replacement),
               .width=w,.height=h,.scale=scale};
    if (entry.name && entry.source && entry.replacement) {
        assets[count++]=entry;
        atomic_store_explicit(&registered,true,memory_order_release);
        LOG("[hd-art] registered %s %dx%d -> %dx%d\n",rel,w,h,hw,hh);
    } else { free(entry.name);free(entry.source);free(entry.replacement); }
    pthread_mutex_unlock(&lock);
}
void em_art_seen(const char *path) {
    if (!em_art_available() || !path || !is_png(path)) return;
    size_t plen=strlen(path);
    pthread_mutex_lock(&lock);
    for (int i=0;i<count;++i) {
        size_t n=strlen(assets[i].name);
        if (plen>=n && (plen==n || path[plen-n-1]=='/' || path[plen-n-1]=='\\') &&
            !strcasecmp(path+plen-n,assets[i].name)) assets[i].seen=true;
    }
    pthread_mutex_unlock(&lock);
}
static void probe(Art *a) {
    a->probed=true;
    SDL_Surface *im=load_rgba(a->source);
    if (!im) return;
    uint32_t seed=0x9254d189u;
    for (int i=0;i<POINTS;i++) {
        Point *p=&a->points[i];
        for (int k=0;k<64;k++) {
            seed=seed*1664525u+1013904223u;p->x=(int)((seed>>4)%(unsigned)im->w);
            seed=seed*1664525u+1013904223u;p->y=(int)((seed>>4)%(unsigned)im->h);
            memcpy(p->color,(uint8_t *)im->pixels+(size_t)p->y*im->pitch+p->x*4,4);
            if (p->color[3]>40 || i%8==0) break;
        }
    }
    a->valid=true;
    SDL_DestroySurface(im);
}
static void encode(uint8_t *dst,const uint8_t *src,int flags) {
    unsigned a=src[3];
    for (int i=0;i<3;i++) {
        unsigned v=src[(flags&SWAP) ? 2-i : i];
        dst[i]=(flags&PREMULT) ? (uint8_t)((v*a+127)/255) : (uint8_t)v;
    }
    dst[3]=(uint8_t)a;
}
static int native_y(const Art *a,int h,int y,int flags) {
    return ((flags&PAD_TOP) ? h-a->height : 0) + ((flags&FLIP) ? a->height-1-y : y);
}
static bool equal_pixel(const uint8_t *expected,const uint8_t *actual,int flags) {
    if (expected[3]!=actual[3]) return false;
    if (expected[3]==0) return true;
    uint8_t converted[4]; encode(converted,expected,flags);
    for (int c=0;c<3;c++) if (abs(converted[c]-actual[c])>((flags&PREMULT)?1:0)) return false;
    return true;
}
static bool full_match(const Art *a,const uint8_t *pixels,int height,int pitch,int flags) {
    SDL_Surface *source=load_rgba(a->source);
    if (!source) return false;
    bool ok=source->w==a->width && source->h==a->height;
    for (int y=0;ok && y<source->h;y++) {
        const uint8_t *src=(const uint8_t *)source->pixels+(size_t)y*source->pitch;
        const uint8_t *actual=pixels+(size_t)native_y(a,height,y,flags)*pitch;
        if (!(flags&(SWAP|PREMULT)) && !memcmp(src,actual,(size_t)source->w*4)) continue;
        for (int x=0;x<source->w;x++) {
            if (!equal_pixel(src+4*x,actual+4*x,flags)) { ok=false; break; }
        }
    }
    SDL_DestroySurface(source);
    return ok;
}
static bool fits(int content,int native) {
    if (content==native) return true;
    int aligned=1;
    while (aligned<content) aligned*=2;
    return native==aligned || (native>content && native-content<32);
}
int em_art_match(const uint8_t *pixels,int w,int h,int pitch) {
    if (!em_art_available() || !pixels || pitch<w*4) return 0;
    int found=0;
    pthread_mutex_lock(&lock);
    for (int i=0;i<count;i++) {
        Art *a=&assets[i];
        if ((count>16 && !a->seen) || !fits(a->width,w) || !fits(a->height,h)) continue;
        if (!a->probed) probe(a);
        if (!a->valid) continue;
        for (int flags=0;flags<(a->height==h?8:16);flags++) {
            int n=0;
            for (;n<POINTS;n++) {
                const Point *p=&a->points[n];
                int row=native_y(a,h,p->y,flags);
                if (!equal_pixel(p->color,pixels+(size_t)row*pitch+p->x*4,flags)) break;
            }
            if (n!=POINTS || !full_match(a,pixels,h,pitch,flags)) continue;
            /* Multiple assets with identical native samples cannot identify a unique replacement. */
            if (found) { pthread_mutex_unlock(&lock); return 0; }
            found=((i+1)<<4)|flags;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    return found;
}
SDL_Surface *em_art_surface(int match,int w,int h,int max_side) {
    int idx=(match>>4)-1,flags=match&15;
    pthread_mutex_lock(&lock);
    if (idx<0 || idx>=count) { pthread_mutex_unlock(&lock); return NULL; }
    Art a=assets[idx];
    pthread_mutex_unlock(&lock);
    int factor=a.scale;
    if (w>max_side/factor || h>max_side/factor) return NULL;
    SDL_Surface *source=load_rgba(a.replacement);
    if (!source) return NULL;
    if (source->w!=a.width*factor || source->h!=a.height*factor) { SDL_DestroySurface(source); return NULL; }
    if (flags==0 && w==a.width && h==a.height) return source;
    SDL_Surface *out=SDL_CreateSurface(w*factor,h*factor,SDL_PIXELFORMAT_RGBA32);
    if (out) {
        memset(out->pixels,0,(size_t)out->h*out->pitch);
        for (int y=0;y<source->h;y++) {
            int row=((flags&PAD_TOP)?out->h-source->h:0)+((flags&FLIP)?source->h-1-y:y);
            uint8_t *dst=(uint8_t *)out->pixels+(size_t)row*out->pitch;
            const uint8_t *src=(uint8_t *)source->pixels+(size_t)y*source->pitch;
            if (!(flags&(SWAP|PREMULT))) memcpy(dst,src,(size_t)source->w*4);
            else for (int x=0;x<source->w;x++) encode(dst+4*x,src+4*x,flags);
        }
    }
    SDL_DestroySurface(source);
    return out;
}

/* A regular v0 resource of at least 1000 bytes is buffered by CFile. Decode its
   pixels from that exact buffer, including any RomFS replacement. The caller
   still owns the PNG transform metadata, row storage and final NVN surface. */
bool em_png_read_buffered_rows(Cpu *cpu) {
    const uint64_t file = LD64(cpu->x[21] + 0x160);  // png_set_read_fn's io_ptr
    const unsigned kind = LD8(file + 0x50);
    if (kind != 2 && kind != 3) return false;
    const uint64_t begin = LD64(file + 0x40), end = LD64(file + 0x48);
    const uint64_t bits = cpu->x[24], h = cpu->x[25], w = cpu->x[26];
    if (begin < GUEST_LO || end <= begin || end > GUEST_HI || end-begin != LD64(file+0x18) ||
        (bits != 24 && bits != 32) || !w || !h || w > INT_MAX/4 || h > INT_MAX)
        return false;
    SDL_IOStream *io = SDL_IOFromConstMem((const void *)(uintptr_t)begin, (size_t)(end-begin));
    SDL_Surface *image = io ? SDL_LoadPNG_IO(io, true) : NULL;
    if (!image || image->w != (int)w || image->h != (int)h) {
        SDL_DestroySurface(image);
        return false;
    }
    SDL_PixelFormat format = bits == 32 ? SDL_PIXELFORMAT_RGBA32 : SDL_PIXELFORMAT_RGB24;
    if (image->format != format) {
        SDL_Surface *converted = SDL_ConvertSurface(image, format);
        SDL_DestroySurface(image);
        image = converted;
    }
    if (!image) return false;
    const size_t row_bytes = (size_t)w * (bits / 8);
    const uint64_t *rows = (const uint64_t *)(uintptr_t)cpu->x[23];
    for (unsigned y = 0; y < h; ++y)
        memcpy((void *)(uintptr_t)rows[y], (const uint8_t *)image->pixels + (size_t)y*image->pitch, row_bytes);
    SDL_DestroySurface(image);
    ST64(file + 0x38, end);
    return true;
}
