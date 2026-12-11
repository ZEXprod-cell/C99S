// ============================================================================
// tile_codec.h - C9S wallpaper cache codec (format v4, multi-threaded slices)
//
// Supports encoding v4 (up to 8 parallel horizontal tile-row slices) and
// decoding both v3 (single-stream) and v4 (sliced).
// ============================================================================
#ifndef TILE_CODEC_H
#define TILE_CODEC_H

#include <stdint.h>

#define C9V_VERSION   4
#define C9V_TILE      16

typedef struct c9v_enc c9v_enc;
typedef struct c9v_dec c9v_dec;

c9v_enc *c9v_enc_new(int w, int h, int skip_tol, int qstep);
void     c9v_enc_free(c9v_enc *e);
int      c9v_enc_get_tol(c9v_enc *e);
void     c9v_enc_set_tol(c9v_enc *e, int tol);

int c9v_enc_record(c9v_enc *e, const uint32_t *cur, uint32_t *disp, int keyframe,
                   uint8_t *body, int cap, int *out_size, int *out_tiles);

c9v_dec *c9v_dec_new(int w, int h, int qstep);
void     c9v_dec_free(c9v_dec *d);
void     c9v_dec_set_version(c9v_dec *d, int version);

int c9v_dec_record(c9v_dec *d, const uint8_t *body, int size, int count,
                   uint32_t *fb, int *rowmin, int *rowmax);

int c9v_tiles_x(int w);
int c9v_tiles_y(int h);

#endif
