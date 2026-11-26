/* Unicode GDI display for the four text operations used by Ever Maiden's 32-bit PC engine. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct {
    DWORD scalar;
    WORD fallback_glyph;
    WORD reserved;
} TextCell;

static HMODULE module;
static INIT_ONCE init_once = INIT_ONCE_STATIC_INIT;
static const TextCell *cells;
static HANDLE private_font;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) module = instance;
    return TRUE;
}

static void *resource(WORD id, DWORD *bytes) {
    HRSRC entry = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
    if (!entry) return NULL;
    *bytes = SizeofResource(module, entry);
    return LockResource(LoadResource(module, entry));
}

static BOOL CALLBACK load_resources(PINIT_ONCE once, PVOID arg, PVOID *context) {
    DWORD size = 0, count = 0;
    const TextCell *map = (const TextCell *)resource(102,&size);
    (void)once; (void)arg; (void)context;
    if (!map || size != 65536 * sizeof(TextCell)) return FALSE;
    void *font = resource(101,&size);
    if (font && size) private_font = AddFontMemResourceEx(font,size,NULL,&count);
    if (!private_font || !count) return FALSE;
    cells = map;
    return TRUE;
}

static BOOL ready(void) {
    return InitOnceExecuteOnce(&init_once,load_resources,NULL,NULL);
}

static BOOL missing(HDC dc, const WCHAR *text, int length) {
    /* The old fan patch assigns Hangul outlines to Japanese Han codepoints. A save
       can still select that font after the game starts using real Unicode. */
    WCHAR family[LF_FACESIZE];
    if (GetTextFaceW(dc,LF_FACESIZE,family) &&
        (lstrcmpiW(family,L"GyeonggiTSE")==0 || lstrcmpiW(family,L"GyeonggiTSE Medium")==0))
        return TRUE;
    WORD indices[32];
    while (length > 0) {
        int n = length < 32 ? length : 32;
        if (GetGlyphIndicesW(dc,text,n,indices,GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR)
            return TRUE;
        for (int i=0; i<n; ++i) {
            if (indices[i] == 0xffff || (text[i] >= 0xd800 && text[i] <= 0xdbff)) return TRUE;
        }
        length -= n;
        text += n;
    }
    return FALSE;
}

typedef struct { HFONT font; HGDIOBJ old; } FontChoice;

static FontChoice fallback(HDC dc) {
    FontChoice choice = {0};
    LOGFONTW shape;
    if (GetObjectW(GetCurrentObject(dc,OBJ_FONT),sizeof(shape),&shape) != sizeof(shape)) return choice;
    shape.lfCharSet = DEFAULT_CHARSET;
    lstrcpynW(shape.lfFaceName,L"Evermaiden UI Sans",LF_FACESIZE);
    choice.font = CreateFontIndirectW(&shape);
    if (choice.font) {
        choice.old = SelectObject(dc,choice.font);
        if (!choice.old || choice.old == HGDI_ERROR) {
            DeleteObject(choice.font);
            choice.font = NULL;
        }
    }
    return choice;
}

static void restore_font(HDC dc,FontChoice choice) {
    if (choice.font) {
        SelectObject(dc,choice.old);
        DeleteObject(choice.font);
    }
}

DWORD WINAPI EverGlyph(HDC dc,UINT token,UINT format,LPGLYPHMETRICS metrics,
                       DWORD size,LPVOID buffer,const MAT2 *matrix) {
    if (format & GGO_GLYPH_INDEX) return GetGlyphOutlineW(dc,token,format,metrics,size,buffer,matrix);
    if (token > 65535 || !ready()) return GetGlyphOutlineA(dc,token,format,metrics,size,buffer,matrix);
    const TextCell *cell = cells+token;
    if (!cell->scalar && token) return GetGlyphOutlineA(dc,token,format,metrics,size,buffer,matrix);
    WCHAR character = (WCHAR)cell->scalar;
    FontChoice choice = {0};
    UINT glyph = character;
    if (cell->scalar > 65535 || missing(dc,&character,1)) {
        choice = fallback(dc);
        if (choice.font && cell->fallback_glyph) {
            glyph = cell->fallback_glyph;
            format |= GGO_GLYPH_INDEX;
        }
    }
    DWORD result = GetGlyphOutlineW(dc,glyph,format,metrics,size,buffer,matrix);
    restore_font(dc,choice);
    return result;
}

typedef struct {
    WCHAR local[128];
    WCHAR *text;
    int length;
    FontChoice choice;
} WideRun;

static BOOL begin_run(HDC dc,const char *bytes,int length,WideRun *run) {
    if (!bytes || !ready()) return FALSE;
    if (length < 0) length = lstrlenA(bytes);
    if (length > 0x10000000) return FALSE;
    run->text = length+5 <= 128 ? run->local :
                (WCHAR *)HeapAlloc(GetProcessHeap(),0,(SIZE_T)(length+5)*sizeof(WCHAR));
    if (!run->text) return FALSE;
    run->length = 0;
    run->choice.font = NULL;
    run->choice.old = NULL;
    for (int i=0; i<length; ++i) {
        UINT token = (BYTE)bytes[i];
        if (token >= 0x80 && i+1 < length) token = (token << 8) | (BYTE)bytes[++i];
        DWORD value = cells[token].scalar;
        if (!value && token) value = 0xfffd;
        if (value > 65535) {
            value -= 0x10000;
            run->text[run->length++] = (WCHAR)(0xd800 + (value>>10));
            value = 0xdc00 + (value&1023);
        }
        run->text[run->length++] = (WCHAR)value;
    }
    run->text[run->length] = 0;
    if (missing(dc,run->text,run->length)) run->choice = fallback(dc);
    return TRUE;
}

static void end_run(HDC dc,WideRun *run) {
    restore_font(dc,run->choice);
    if (run->text != run->local) HeapFree(GetProcessHeap(),0,run->text);
}

BOOL WINAPI EverTextOut(HDC dc,int x,int y,LPCSTR text,int length) {
    WideRun run;
    if (!begin_run(dc,text,length,&run)) return TextOutA(dc,x,y,text,length);
    BOOL ok = TextOutW(dc,x,y,run.text,run.length);
    end_run(dc,&run);
    return ok;
}

BOOL WINAPI EverExtent(HDC dc,LPCSTR text,int length,LPSIZE size) {
    WideRun run;
    if (!begin_run(dc,text,length,&run)) return GetTextExtentPoint32A(dc,text,length,size);
    BOOL ok = GetTextExtentPoint32W(dc,run.text,run.length,size);
    end_run(dc,&run);
    return ok;
}

int WINAPI EverDraw(HDC dc,LPCSTR text,int length,LPRECT rect,UINT flags) {
    WideRun run;
    /* The game's text-only callers do not request a rewritten, ellipsized input buffer. */
    if ((flags & DT_MODIFYSTRING) || !begin_run(dc,text,length,&run))
        return DrawTextA(dc,text,length,rect,flags);
    int result = DrawTextW(dc,run.text,run.length,rect,flags);
    end_run(dc,&run);
    return result;
}
