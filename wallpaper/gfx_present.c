#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <emmintrin.h>
#include <stdio.h>
#include <math.h>
#include "gfx_present.h"

struct GfxSurface {
    int w, h;
    HDC memdc;
    HBITMAP hbm;
    HGDIOBJ old_bm;
    uint32_t *bits;
};

GfxSurface* gfx_surface_create(int w, int h) {
    if (w <= 0 || h <= 0) return NULL;
    GfxSurface *s = (GfxSurface*)calloc(1, sizeof(GfxSurface));
    if (!s) return NULL;
    s->w = w;
    s->h = h;

    HDC screen = GetDC(NULL);
    s->memdc = CreateCompatibleDC(screen);

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; /* top-down 32-bit BGRA */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    s->hbm = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, screen);

    if (!s->memdc || !s->hbm || !bits) {
        gfx_surface_destroy(s);
        return NULL;
    }
    s->old_bm = SelectObject(s->memdc, s->hbm);
    s->bits = (uint32_t*)bits;
    memset(s->bits, 0, (size_t)w * (size_t)h * 4);
    return s;
}

void gfx_surface_destroy(GfxSurface* s) {
    if (!s) return;
    if (s->memdc && s->old_bm) SelectObject(s->memdc, s->old_bm);
    if (s->hbm) DeleteObject(s->hbm);
    if (s->memdc) DeleteDC(s->memdc);
    free(s);
}

uint32_t* gfx_surface_pixels(GfxSurface* s) { return s ? s->bits : NULL; }
int gfx_surface_width(GfxSurface* s)  { return s ? s->w : 0; }
int gfx_surface_height(GfxSurface* s) { return s ? s->h : 0; }

void gfx_surface_present_full(GfxSurface* s, void* hwnd_ptr) {
    if (!s || !hwnd_ptr) return;
    HWND hwnd = (HWND)hwnd_ptr;
    RECT rc;
    if (!GetClientRect(hwnd, &rc)) return;
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return;

    HDC dc = GetDC(hwnd);
    if (!dc) return;
    if (cw == s->w && ch == s->h) {
        BitBlt(dc, 0, 0, s->w, s->h, s->memdc, 0, 0, SRCCOPY);
    } else {
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchBlt(dc, 0, 0, cw, ch, s->memdc, 0, 0, s->w, s->h, SRCCOPY);
    }
    ReleaseDC(hwnd, dc);
}

static void present_tiles_impl(GfxSurface* s, void* hwnd_ptr, const int* smin, const int* smax,
                               int tiles_x, int tiles_y, int tile_sz, int full) {
    if (!s || !hwnd_ptr) return;
    HWND hwnd = (HWND)hwnd_ptr;
    RECT rc;
    if (!GetClientRect(hwnd, &rc)) return;
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return;

    int w = s->w, h = s->h;
    HDC dc = GetDC(hwnd);
    if (!dc) return;

    if (cw != w || ch != h) {
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchBlt(dc, 0, 0, cw, ch, s->memdc, 0, 0, w, h, SRCCOPY);
        ReleaseDC(hwnd, dc);
        return;
    }

    if (full || !smin || !smax) {
        BitBlt(dc, 0, 0, w, h, s->memdc, 0, 0, SRCCOPY);
        ReleaseDC(hwnd, dc);
        return;
    }

    /* Compute total dirty pixel area; coalesce vertically adjacent similar spans */
    int64_t dirty_area = 0;
    int dirty_rows = 0;
    for (int ty = 0; ty < tiles_y; ty++) {
        if (smin[ty] <= smax[ty]) {
            int sw = (smax[ty] - smin[ty] + 1) * tile_sz;
            if (sw > w) sw = w;
            dirty_area += (int64_t)sw * tile_sz;
            dirty_rows++;
        }
    }

    if (dirty_rows == 0) {
        ReleaseDC(hwnd, dc);
        return;
    }

    int64_t total_area = (int64_t)w * (int64_t)h;
    if (dirty_area * 100 > total_area * 35) {
        BitBlt(dc, 0, 0, w, h, s->memdc, 0, 0, SRCCOPY);
        ReleaseDC(hwnd, dc);
        return;
    }

    /* Coalesce adjacent tile rows when their combined bounding box wastes < 25% */
    int ty = 0;
    while (ty < tiles_y) {
        if (smin[ty] > smax[ty]) { ty++; continue; }
        int bx0 = smin[ty] * tile_sz;
        int bx1 = (smax[ty] + 1) * tile_sz;
        if (bx1 > w) bx1 = w;
        int by0 = ty * tile_sz;
        int by1 = by0 + tile_sz;
        if (by1 > h) by1 = h;

        int ty_end = ty + 1;
        while (ty_end < tiles_y && smin[ty_end] <= smax[ty_end]) {
            int nx0 = smin[ty_end] * tile_sz;
            int nx1 = (smax[ty_end] + 1) * tile_sz;
            if (nx1 > w) nx1 = w;
            int mx0 = nx0 < bx0 ? nx0 : bx0;
            int mx1 = nx1 > bx1 ? nx1 : bx1;
            int cur_w = bx1 - bx0;
            int new_w = mx1 - mx0;
            /* Merge if bounding width doesn't grow excessively */
            if (new_w <= cur_w + 128 && new_w <= (nx1 - nx0) + 128) {
                bx0 = mx0;
                bx1 = mx1;
                by1 = (ty_end + 1) * tile_sz;
                if (by1 > h) by1 = h;
                ty_end++;
            } else {
                break;
            }
        }
        BitBlt(dc, bx0, by0, bx1 - bx0, by1 - by0, s->memdc, bx0, by0, SRCCOPY);
        ty = ty_end;
    }
    ReleaseDC(hwnd, dc);
}

void gfx_surface_present_tiles(GfxSurface* s, void* hwnd_ptr, const int* smin, const int* smax,
                               int tiles_x, int tiles_y, int tile_sz, int full) {
    present_tiles_impl(s, hwnd_ptr, smin, smax, tiles_x, tiles_y, tile_sz, full);
}

/* --- loop-seam dissolve diagnostics (temporary) --- */
static int s_fade_mixes = 0;
static int s_fade_snaps = 0;
static int s_dbg_calls = 0;
static int s_dbg_a = -1;
static int s_dbg_b = -1;
static int s_dbg_maxa = -1;
static int s_dbg_maxb = -1;
static int s_dbg_near = 0;
static int s_dbg_preva = -1;
static char s_dbg_buf[16 * 1024];
static int s_dbg_len = 0;

static void dbg_line(const char* fmt, int x, int y) {
    int room = (int)sizeof(s_dbg_buf) - s_dbg_len - 1;
    if (room < 96) s_dbg_len = 0;
    room = (int)sizeof(s_dbg_buf) - s_dbg_len - 1;
    int w = snprintf(s_dbg_buf + s_dbg_len, (size_t)room, fmt, x, y);
    if (w > 0) s_dbg_len += w;
}

static void dbg_flush(void) {
    FILE* f = fopen("fade_check.log", "a");
    if (!f) return;
    if (s_dbg_len > 0) { fwrite(s_dbg_buf, 1, (size_t)s_dbg_len, f); s_dbg_len = 0; }
    fprintf(f, "SUM calls=%d maxa=%d maxb=%d near=%d mixes=%d snaps=%d\n",
            s_dbg_calls, s_dbg_maxa, s_dbg_maxb, s_dbg_near, s_fade_mixes, s_fade_snaps);
    fflush(f);
    fclose(f);
}

/* called once per presented frame with the player's record indices */
void gfx_dbg_idx(int a, int b) {
    s_dbg_calls++;
    s_dbg_a = a; s_dbg_b = b;
    if (a > s_dbg_maxa) s_dbg_maxa = a;
    if (b > s_dbg_maxb) s_dbg_maxb = b;
    if (a >= b - 3) {
        s_dbg_near++;
        if (s_dbg_near <= 40) {
            char line[160];
            int w = snprintf(line, sizeof line, "NEAR a=%d b=%d mixes=%d snaps=%d\n",
                             a, b, s_fade_mixes, s_fade_snaps);
            FILE* f = fopen("fade_check.log", "a");
            if (f && w > 0) { fwrite(line, 1, (size_t)w, f); fflush(f); fclose(f); }
        }
    }
    if (a < s_dbg_preva && s_dbg_preva > 0) {
        char line[160];
        int w = snprintf(line, sizeof line, "WRAP %d -> %d mixes=%d snaps=%d\n",
                         s_dbg_preva, a, s_fade_mixes, s_fade_snaps);
        FILE* f = fopen("fade_check.log", "a");
        if (f && w > 0) { fwrite(line, 1, (size_t)w, f); fflush(f); fclose(f); }
    }
    s_dbg_preva = a;
    if (s_dbg_calls <= 4) dbg_line("IDX a=%d b=%d\n", a, b);
    if ((s_dbg_calls % 300) == 0) dbg_flush();
}

/* Loop-seam dissolve: the cache's last record is a hard cut from the last
   displayed frame back to frame 0. Blending that frame with the remembered
   last one over a few frames hides the cut without touching the video. */
void gfx_copy_px(uint32_t* dst, const uint32_t* src, int n) {
    if (!dst || !src || n <= 0) return;
    s_fade_snaps++;
    memcpy(dst, src, (size_t)n * 4);
}

void gfx_mix_px(uint32_t* dst, const uint32_t* cur, const uint32_t* snap, int n, int num, int den) {
    if (!dst || !cur || !snap || n <= 0 || den <= 0) return;
    s_fade_mixes++;
    int a = num * 256 / den;
    if (a < 0) a = 0;
    if (a > 256) a = 256;
    int b = 256 - a;
    __m128i z  = _mm_setzero_si128();
    __m128i va = _mm_set1_epi16((short)a);
    __m128i vb = _mm_set1_epi16((short)b);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i c = _mm_loadu_si128((const __m128i*)(cur + i));
        __m128i s = _mm_loadu_si128((const __m128i*)(snap + i));
        __m128i cl = _mm_unpacklo_epi8(c, z), ch = _mm_unpackhi_epi8(c, z);
        __m128i sl = _mm_unpacklo_epi8(s, z), sh = _mm_unpackhi_epi8(s, z);
        __m128i rl = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(cl, va), _mm_mullo_epi16(sl, vb)), 8);
        __m128i rh = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(ch, va), _mm_mullo_epi16(sh, vb)), 8);
        _mm_storeu_si128((__m128i*)(dst + i), _mm_packus_epi16(rl, rh));
    }
    for (; i < n; i++) {
        uint32_t c = cur[i], s = snap[i];
        uint32_t rb = ((((c & 0x00FF00FFu) * a) + ((s & 0x00FF00FFu) * b)) >> 8) & 0x00FF00FFu;
        uint32_t g  = (((((c >> 8) & 0xFF) * a) + (((s >> 8) & 0xFF) * b)) >> 8) & 0xFF;
        dst[i] = rb | (g << 8);
    }
}

static LARGE_INTEGER s_qpc_freq;
static volatile LONG s_qpc_init = 0;

int64_t gfx_qpc_us(void) {
    if (InterlockedCompareExchange(&s_qpc_init, 1, 0) == 0) {
        QueryPerformanceFrequency(&s_qpc_freq);
        MemoryBarrier();
        s_qpc_init = 2;
    } else {
        while (s_qpc_init != 2) Sleep(0);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (int64_t)((now.QuadPart * 1000000LL) / s_qpc_freq.QuadPart);
}

/* ----------------------------------------------------------------------------
 * High-quality multi-threaded procedural aurora scene (zero banding, AA moon)
 * -------------------------------------------------------------------------- */
#define AURORA_WORKERS 7 /* 8 threads total */

static const int bayer4x4[4][4] = {
    {  0,  8,  2, 10 },
    { 12,  4, 14,  6 },
    {  3, 11,  1,  9 },
    { 15,  7, 13,  5 }
};

static inline uint32_t clamp_rgb(int r, int g, int b) {
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

typedef struct {
    float x, y, br, phase;
    uint8_t cr, cg, cb;
} Star;

struct GfxAurora {
    int w, h;
    uint32_t *bg;     /* precomputed dithered sky + vignette */
    uint8_t  *vig;    /* vignette factor 0..255 */
    float    *sin_tab;
    Star     *stars;
    int       star_count;

    /* Per-frame column parameters for aurora */
    float *col_y0, *col_y1, *col_t2, *col_t72, *col_rays;
    float *col_rk, *col_gk, *col_bk;

    HANDLE threads[AURORA_WORKERS];
    HANDLE ev_start[AURORA_WORKERS];
    HANDLE ev_done[AURORA_WORKERS];
    volatile LONG quit;
    uint32_t *job_fb;
    int y0[AURORA_WORKERS + 1];
    int y1[AURORA_WORKERS + 1];
};

static inline float a_fast_sin(const float *tab, float t) {
    int idx = ((int)(t * 325.94932345f)) & 2047;
    return tab[idx];
}

static void aurora_strip(GfxAurora *a, int ys, int ye) {
    int w = a->w;
    uint32_t *fb = a->job_fb;
    const uint32_t *bg = a->bg;
    const uint8_t *vig = a->vig;

    for (int y = ys; y < ye; y++) {
        uint32_t *row = fb + (size_t)y * w;
        const uint32_t *bgrow = bg + (size_t)y * w;
        const uint8_t *vigrow = vig + (size_t)y * w;
        float yy = (float)y;
        const int *brow = bayer4x4[y & 3];

        for (int x = 0; x < w; x++) {
            uint32_t base = bgrow[x];
            int r = (int)((base >> 16) & 255);
            int g = (int)((base >> 8) & 255);
            int b = (int)(base & 255);

            float dy0 = yy - a->col_y0[x];
            float dy1 = yy - a->col_y1[x];
            float t2 = a->col_t2[x];
            float t72 = a->col_t72[x];
            float d1 = t2 + 7.0f * dy0 * dy0;
            float d2 = t72 + 11.0f * dy1 * dy1;
            float v = (a->col_rays[x] * t2 * d2 + 0.55f * t72 * d1) / (d1 * d2);

            if (v > 0.008f) {
                float dith = ((float)brow[x & 3] - 7.5f) * (1.0f / 16.0f);
                r += (int)(v * a->col_rk[x] + dith);
                g += (int)(v * a->col_gk[x] + dith);
                b += (int)(v * a->col_bk[x] + dith);
            }

            int f = (int)vigrow[x] + 1;
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (b > 255) b = 255;
            r = (r * f) >> 8;
            g = (g * f) >> 8;
            b = (b * f) >> 8;
            row[x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
}

typedef struct { GfxAurora *a; int idx; } AuroraArg;

static DWORD WINAPI aurora_worker_proc(LPVOID param) {
    AuroraArg *aa = (AuroraArg*)param;
    GfxAurora *a = aa->a;
    int idx = aa->idx;
    free(aa);
    for (;;) {
        WaitForSingleObject(a->ev_start[idx], INFINITE);
        if (a->quit) break;
        aurora_strip(a, a->y0[idx], a->y1[idx]);
        SetEvent(a->ev_done[idx]);
    }
    return 0;
}

GfxAurora* gfx_aurora_create(int w, int h) {
    if (w <= 0 || h <= 0) return NULL;
    GfxAurora *a = (GfxAurora*)calloc(1, sizeof(GfxAurora));
    if (!a) return NULL;
    a->w = w; a->h = h;
    a->bg = (uint32_t*)malloc((size_t)w * h * 4);
    a->vig = (uint8_t*)malloc((size_t)w * h);
    a->sin_tab = (float*)malloc(2048 * sizeof(float));
    a->col_y0 = (float*)malloc((size_t)w * sizeof(float));
    a->col_y1 = (float*)malloc((size_t)w * sizeof(float));
    a->col_t2 = (float*)malloc((size_t)w * sizeof(float));
    a->col_t72 = (float*)malloc((size_t)w * sizeof(float));
    a->col_rays = (float*)malloc((size_t)w * sizeof(float));
    a->col_rk = (float*)malloc((size_t)w * sizeof(float));
    a->col_gk = (float*)malloc((size_t)w * sizeof(float));
    a->col_bk = (float*)malloc((size_t)w * sizeof(float));

    a->star_count = (w >= 1280) ? 320 : 190;
    a->stars = (Star*)malloc((size_t)a->star_count * sizeof(Star));

    for (int i = 0; i < 2048; i++) {
        a->sin_tab[i] = sinf((float)i * 0.0030679615757712823f);
    }

    /* Precompute dithered sky gradient + vignette */
    float half_w = w * 0.5f, half_h = h * 0.5f;
    for (int y = 0; y < h; y++) {
        float horizon = 1.0f - (float)y / (float)h;
        float rf = 3.0f + 7.0f * horizon * horizon;
        float gf = 5.0f + 16.0f * horizon;
        float bf = 12.0f + 26.0f * horizon;
        float dy = ((float)y - half_h) / half_h;
        const int *brow = bayer4x4[y & 3];
        for (int x = 0; x < w; x++) {
            float dith = ((float)brow[x & 3] - 7.5f) * (1.0f / 16.0f);
            int r = (int)(rf + dith);
            int g = (int)(gf + dith);
            int b = (int)(bf + dith);
            a->bg[(size_t)y * w + x] = clamp_rgb(r, g, b);

            float dx = ((float)x - half_w) / half_w;
            float shade = 1.0f - 0.22f * (dx * dx + dy * dy);
            if (shade < 0.0f) shade = 0.0f;
            a->vig[(size_t)y * w + x] = (uint8_t)(shade * 255.0f);
        }
    }

    /* Deterministic starry sky with subtle color temperatures */
    uint32_t seed = 987654321u;
    for (int i = 0; i < a->star_count; i++) {
        seed = (seed * 1103515245u + 12345u) & 0x7FFFFFFFu;
        float rx = (float)(seed % 10000u) / 10000.0f;
        seed = (seed * 1103515245u + 12345u) & 0x7FFFFFFFu;
        float ry = (float)(seed % 10000u) / 10000.0f;
        seed = (seed * 1103515245u + 12345u) & 0x7FFFFFFFu;
        float rb = (float)(seed % 10000u) / 10000.0f;
        seed = (seed * 1103515245u + 12345u) & 0x7FFFFFFFu;
        uint32_t tint = seed % 10u;

        a->stars[i].x = rx * (float)w;
        a->stars[i].y = ry * (float)h * 0.88f;
        a->stars[i].br = 35.0f + rb * 195.0f;
        a->stars[i].phase = (float)i * 0.73f;
        if (tint < 3) { a->stars[i].cr = 215; a->stars[i].cg = 230; a->stars[i].cb = 255; }
        else if (tint < 5) { a->stars[i].cr = 255; a->stars[i].cg = 240; a->stars[i].cb = 210; }
        else { a->stars[i].cr = 245; a->stars[i].cg = 248; a->stars[i].cb = 255; }
    }

    for (int i = 0; i < AURORA_WORKERS; i++) {
        a->ev_start[i] = CreateEventA(NULL, FALSE, FALSE, NULL);
        a->ev_done[i]  = CreateEventA(NULL, FALSE, FALSE, NULL);
        AuroraArg *aa = (AuroraArg*)malloc(sizeof(AuroraArg));
        aa->a = a; aa->idx = i;
        a->threads[i] = CreateThread(NULL, 0, aurora_worker_proc, aa, 0, NULL);
    }
    return a;
}

void gfx_aurora_destroy(GfxAurora* a) {
    if (!a) return;
    a->quit = 1;
    for (int i = 0; i < AURORA_WORKERS; i++) {
        if (a->ev_start[i]) SetEvent(a->ev_start[i]);
    }
    for (int i = 0; i < AURORA_WORKERS; i++) {
        if (a->threads[i]) {
            WaitForSingleObject(a->threads[i], 1000);
            CloseHandle(a->threads[i]);
        }
        if (a->ev_start[i]) CloseHandle(a->ev_start[i]);
        if (a->ev_done[i])  CloseHandle(a->ev_done[i]);
    }
    free(a->bg); free(a->vig); free(a->sin_tab); free(a->stars);
    free(a->col_y0); free(a->col_y1); free(a->col_t2); free(a->col_t72);
    free(a->col_rays); free(a->col_rk); free(a->col_gk); free(a->col_bk);
    free(a);
}

static inline void add_px(uint32_t *fb, int w, int h, int x, int y, int ar, int ag, int ab) {
    if ((unsigned)x >= (unsigned)w || (unsigned)y >= (unsigned)h) return;
    uint32_t c = fb[(size_t)y * w + x];
    int r = (int)((c >> 16) & 255) + ar;
    int g = (int)((c >> 8) & 255) + ag;
    int b = (int)(c & 255) + ab;
    fb[(size_t)y * w + x] = clamp_rgb(r, g, b);
}

static inline void blend_px(uint32_t *fb, int w, int h, int x, int y, int nr, int ng, int nb, float alpha) {
    if ((unsigned)x >= (unsigned)w || (unsigned)y >= (unsigned)h) return;
    uint32_t c = fb[(size_t)y * w + x];
    int or_ = (int)((c >> 16) & 255);
    int og  = (int)((c >> 8) & 255);
    int ob  = (int)(c & 255);
    int r = (int)(or_ + (nr - or_) * alpha);
    int g = (int)(og  + (ng - og)  * alpha);
    int b = (int)(ob  + (nb - ob)  * alpha);
    fb[(size_t)y * w + x] = clamp_rgb(r, g, b);
}

void gfx_aurora_render(GfxAurora* a, uint32_t* fb, double anim_time) {
    if (!a || !fb) return;
    int w = a->w, h = a->h;
    float t = (float)anim_time;
    const float *tab = a->sin_tab;
    float scale_y = (float)h / 360.0f;

    /* 1. Compute per-column aurora curves (1D, fast) */
    for (int x = 0; x < w; x++) {
        float fx = (float)x / (float)w;
        float y0 = (float)h * 0.40f
            + a_fast_sin(tab, fx * 6.2f + t * 0.33f) * (34.0f * scale_y)
            + a_fast_sin(tab, fx * 13.7f - t * 0.19f) * (16.0f * scale_y);
        float thick = (58.0f + 20.0f * a_fast_sin(tab, fx * 4.1f + t * 0.27f)) * scale_y;
        float rays = 0.62f + 0.38f * a_fast_sin(tab, fx * 61.0f + a_fast_sin(tab, fx * 17.0f + t * 0.8f) * 2.2f + t * 1.25f);
        float hue = fx * 2.6f + t * 0.045f;
        float rk = 48.0f + 95.0f * (0.5f + 0.5f * a_fast_sin(tab, hue * 3.1f + 1.4f));
        float gk = 150.0f + 80.0f * (0.5f + 0.5f * a_fast_sin(tab, hue * 1.7f + 3.2f));
        float bk = 130.0f + 110.0f * (0.5f + 0.5f * a_fast_sin(tab, hue * 2.3f + 4.7f));
        float y1 = y0 + (30.0f + 16.0f * a_fast_sin(tab, fx * 9.3f - t * 0.23f)) * scale_y;

        a->col_y0[x] = y0;
        a->col_y1[x] = y1;
        a->col_t2[x] = thick * thick;
        a->col_t72[x] = (thick * 0.72f) * (thick * 0.72f);
        a->col_rays[x] = rays;
        a->col_rk[x] = rk;
        a->col_gk[x] = gk;
        a->col_bk[x] = bk;
    }

    /* 2. Parallel dithered sky + aurora + vignette */
    a->job_fb = fb;
    int strips = AURORA_WORKERS + 1;
    for (int s = 0; s < strips; s++) {
        a->y0[s] = (h * s) / strips;
        a->y1[s] = (h * (s + 1)) / strips;
    }
    for (int i = 0; i < AURORA_WORKERS; i++) SetEvent(a->ev_start[i]);
    aurora_strip(a, a->y0[AURORA_WORKERS], a->y1[AURORA_WORKERS]);
    WaitForMultipleObjects(AURORA_WORKERS, a->ev_done, TRUE, INFINITE);

    /* 3. Anti-aliased stars (drawn on top with soft twinkle halo) */
    for (int i = 0; i < a->star_count; i++) {
        const Star *st = &a->stars[i];
        float tw = 0.55f + 0.45f * a_fast_sin(tab, t * 1.35f + st->phase);
        float br = st->br * tw;
        int px = (int)st->x, py = (int)st->y;
        int ar = (int)(br * st->cr / 255.0f);
        int ag = (int)(br * st->cg / 255.0f);
        int ab = (int)(br * st->cb / 255.0f);
        add_px(fb, w, h, px, py, ar, ag, ab);
        if (st->br > 145.0f) {
            int hr = ar / 3, hg = ag / 3, hb = ab / 3;
            add_px(fb, w, h, px + 1, py, hr, hg, hb);
            add_px(fb, w, h, px - 1, py, hr, hg, hb);
            add_px(fb, w, h, px, py + 1, hr, hg, hb);
            add_px(fb, w, h, px, py - 1, hr, hg, hb);
        }
    }

    /* 4. Anti-aliased moon with soft glow */
    float cx = (float)w * 0.78f;
    float cy = (float)h * 0.22f + a_fast_sin(tab, t * 0.11f) * (3.0f * scale_y);
    float radius = 38.0f * scale_y;
    float glow = 54.0f * scale_y;
    int y_min = (int)(cy - radius - glow); if (y_min < 0) y_min = 0;
    int y_max = (int)(cy + radius + glow); if (y_max >= h) y_max = h - 1;
    int x_min = (int)(cx - radius - glow); if (x_min < 0) x_min = 0;
    int x_max = (int)(cx + radius + glow); if (x_max >= w) x_max = w - 1;

    for (int y = y_min; y <= y_max; y++) {
        float dy = (float)y - cy;
        for (int x = x_min; x <= x_max; x++) {
            float dx = (float)x - cx;
            float d = sqrtf(dx * dx + dy * dy);
            if (d < radius + 1.0f) {
                float edge = 1.0f - d / radius;
                if (edge < 0.0f) edge = 0.0f;
                /* Subtle surface shading so the disc looks dimensional */
                float shade = 0.94f + 0.06f * a_fast_sin(tab, dx * 0.14f + dy * 0.09f);
                int cr = (int)((205.0f + 35.0f * edge) * shade);
                int cg = (int)((218.0f + 30.0f * edge) * shade);
                int cb = (int)((238.0f + 17.0f * edge) * shade);
                if (d <= radius - 0.5f) {
                    fb[(size_t)y * w + x] = clamp_rgb(cr, cg, cb);
                } else {
                    float cov = (radius + 1.0f - d) / 1.5f;
                    if (cov < 0.0f) cov = 0.0f;
                    if (cov > 1.0f) cov = 1.0f;
                    blend_px(fb, w, h, x, y, cr, cg, cb, cov);
                }
            } else if (d <= radius + glow) {
                float u = 1.0f - (d - radius) / glow;
                float v = u * u * 36.0f;
                add_px(fb, w, h, x, y, (int)(v * 0.5f), (int)(v * 0.58f), (int)v);
            }
        }
    }
}
