#ifndef GFX_PRESENT_H
#define GFX_PRESENT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GfxSurface GfxSurface;
typedef struct GfxAurora GfxAurora;

/* DIBSection surface (zero-copy between user framebuffer and GDI BitBlt) */
GfxSurface* gfx_surface_create(int w, int h);
void        gfx_surface_destroy(GfxSurface* s);
uint32_t*   gfx_surface_pixels(GfxSurface* s);
int         gfx_surface_width(GfxSurface* s);
int         gfx_surface_height(GfxSurface* s);

/* Present full or coalesced dirty tile rectangles using BitBlt (1:1) or StretchBlt */
void gfx_surface_present_tiles(GfxSurface* s, void* hwnd, const int* smin, const int* smax,
                               int tiles_x, int tiles_y, int tile_sz, int full);
void gfx_surface_present_full(GfxSurface* s, void* hwnd);

/* High-resolution QPC clock in microseconds */
int64_t gfx_qpc_us(void);

/* High-quality multi-threaded dithered procedural aurora scene */
GfxAurora* gfx_aurora_create(int w, int h);
void       gfx_aurora_destroy(GfxAurora* a);
void       gfx_aurora_render(GfxAurora* a, uint32_t* fb, double anim_time);

#ifdef __cplusplus
}
#endif

#endif
