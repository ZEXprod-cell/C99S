// ============================================================================
// tile_codec.c - High-speed sliced tile-delta codec (v3 + parallel v4).
// ============================================================================
#include "tile_codec.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <emmintrin.h>
#include <stdlib.h>
#include <string.h>

#define NP          256
#define P_TMODE     0
#define P_STRUCT    2
#define P_QUAD      4
#define P_SUB       12
#define P_PIX       20
#define P_MASK      28
#define P_MAG       40
#define P_GAP       136
#define MAG_STEPS   8
#define GAP_STEPS   8

#define C9V_MAX_SLICES 8

static const int quad_off[4][2] = { {0,0}, {0,8}, {8,0}, {8,8} };

int c9v_tiles_x(int w) { return (w + C9V_TILE - 1) / C9V_TILE; }
int c9v_tiles_y(int h) { return (h + C9V_TILE - 1) / C9V_TILE; }

static inline int abs_i(int v) { return v < 0 ? -v : v; }
static inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

static inline int med_pred(int a, int b, int c)
{
    int mx = b, mn = a;
    if (a > b) { mx = a; mn = b; }
    if (c >= mx) return mn;
    if (c <= mn) return mx;
    return a + b - c;
}

static inline uint32_t zigzag(int v)
{
    return v >= 0 ? ((uint32_t)v << 1) : ((((uint32_t)(-v)) << 1) - 1u);
}
static inline int unzigzag(uint32_t m)
{
    return (m & 1u) ? -(int)((m + 1u) >> 1) : (int)(m >> 1);
}

static inline int mag_ctx(const int *mq, int i, int cc, int r)
{
    int a = 0;
    if (cc > 0) a = abs_i(mq[i - 1]);
    if (r > 0) a += abs_i(mq[i - C9V_TILE]);
    if (cc > 0 && r > 0) a += abs_i(mq[i - C9V_TILE - 1]);
    if (a == 0) return 0;
    if (a <= 2) return 1;
    if (a <= 8) return 2;
    return 3;
}

static inline int gap_ctx(int prev_gap)
{
    if (prev_gap < 1) return 0;
    if (prev_gap < 3) return 1;
    if (prev_gap < 12) return 2;
    return 3;
}

static inline uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}
static inline void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 255);
    p[1] = (uint8_t)((v >> 8) & 255);
    p[2] = (uint8_t)((v >> 16) & 255);
    p[3] = (uint8_t)((v >> 24) & 255);
}
static inline void wr_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 255);
    p[1] = (uint8_t)((v >> 8) & 255);
}

/* ---------------------------------------------------------------------------
 * Adaptive binary range coder (LZMA style) - encoder
 * ------------------------------------------------------------------------- */
typedef struct {
    uint8_t *out;
    int cap, pos, overflow;
    uint64_t low;
    uint32_t range;
    uint8_t cache;
    uint64_t cachesize;
} rc_enc;

static void rce_init(rc_enc *rc, uint8_t *out, int cap)
{
    rc->out = out; rc->cap = cap; rc->pos = 0; rc->overflow = 0;
    rc->low = 0; rc->range = 0xFFFFFFFFu; rc->cache = 0; rc->cachesize = 1;
}
static inline void rce_put(rc_enc *rc, uint8_t b)
{
    if (rc->pos < rc->cap) rc->out[rc->pos] = b;
    else rc->overflow = 1;
    rc->pos++;
}
static void rce_shift(rc_enc *rc)
{
    uint64_t low = rc->low;
    if ((uint32_t)low < 0xFF000000u || (low >> 32) != 0) {
        uint8_t t = rc->cache;
        uint32_t carry = (uint32_t)(low >> 32);
        while (rc->cachesize != 0) {
            rce_put(rc, (uint8_t)(t + carry));
            t = 0xFF;
            rc->cachesize--;
        }
        rc->cache = (uint8_t)((low >> 24) & 255);
    }
    rc->cachesize++;
    rc->low = (low & 0x00FFFFFFu) << 8;
}
static inline void rce_norm(rc_enc *rc)
{
    while (rc->range < 16777216u) { rc->range <<= 8; rce_shift(rc); }
}
static inline void rce_bit(rc_enc *rc, uint16_t *probs, int idx, int bit)
{
    uint32_t pv = probs[idx];
    uint32_t bound = (rc->range >> 11) * pv;
    if (bit == 0) {
        rc->range = bound;
        probs[idx] = (uint16_t)(pv + ((2048u - pv) >> 5));
    } else {
        rc->low += bound;
        rc->range -= bound;
        probs[idx] = (uint16_t)(pv - (pv >> 5));
    }
    rce_norm(rc);
}
static inline void rce_direct(rc_enc *rc, uint32_t v, int n)
{
    while (n > 0) {
        n--;
        rc->range >>= 1;
        if ((v >> n) & 1u) rc->low += rc->range;
        rce_norm(rc);
    }
}
static void rce_flush(rc_enc *rc)
{
    int i;
    for (i = 0; i < 5; i++) rce_shift(rc);
}

static void rce_num(rc_enc *rc, uint16_t *probs, int base, int steps, uint32_t v)
{
    int j;
    for (j = 0; j < steps; j++) {
        int bit = (v > (uint32_t)j) ? 1 : 0;
        rce_bit(rc, probs, base + j, bit);
        if (!bit) return;
    }
    {
        uint32_t r = v - (uint32_t)steps + 1u;
        int nb = 0;
        while ((r >> nb) > 1u) nb++;
        rce_direct(rc, (1u << nb) - 1u, nb);
        rce_direct(rc, 0u, 1);
        rce_direct(rc, r & ((1u << nb) - 1u), nb);
    }
}

/* ---------------------------------------------------------------------------
 * Adaptive binary range coder - decoder
 * ------------------------------------------------------------------------- */
typedef struct {
    const uint8_t *in;
    int size, pos;
    uint32_t range, code;
} rc_dec;

static inline uint8_t rcd_get(rc_dec *rc)
{
    if (rc->pos < rc->size) return rc->in[rc->pos++];
    return 0;
}
static void rcd_init(rc_dec *rc, const uint8_t *in, int size)
{
    int i;
    rc->in = in; rc->size = size; rc->pos = 0;
    rc->range = 0xFFFFFFFFu; rc->code = 0;
    for (i = 0; i < 5; i++) rc->code = (rc->code << 8) | rcd_get(rc);
}
static inline void rcd_dnorm(rc_dec *rc)
{
    while (rc->range < 16777216u) {
        rc->range <<= 8;
        rc->code = (rc->code << 8) | rcd_get(rc);
    }
}
static inline int rcd_bit(rc_dec *rc, uint16_t *probs, int idx)
{
    uint32_t pv = probs[idx];
    uint32_t bound = (rc->range >> 11) * pv;
    int bit;
    if (rc->code < bound) {
        rc->range = bound;
        probs[idx] = (uint16_t)(pv + ((2048u - pv) >> 5));
        bit = 0;
    } else {
        rc->code -= bound;
        rc->range -= bound;
        probs[idx] = (uint16_t)(pv - (pv >> 5));
        bit = 1;
    }
    rcd_dnorm(rc);
    return bit;
}
static inline uint32_t rcd_direct(rc_dec *rc, int n)
{
    uint32_t r = 0;
    while (n > 0) {
        uint32_t t;
        n--;
        rc->range >>= 1;
        t = (rc->code - rc->range) >> 31;
        rc->code -= rc->range & (t - 1u);
        r = (r << 1) | (1u - t);
        rcd_dnorm(rc);
    }
    return r;
}
static uint32_t rcd_num(rc_dec *rc, uint16_t *probs, int base, int steps)
{
    int j;
    for (j = 0; j < steps; j++) {
        if (rcd_bit(rc, probs, base + j) == 0) return (uint32_t)j;
    }
    {
        int nb = 0;
        uint32_t v;
        while (rcd_direct(rc, 1) != 0) {
            nb++;
            if (nb > 28) return 0;
        }
        v = (1u << nb) | rcd_direct(rc, nb);
        return (uint32_t)steps + v - 1u;
    }
}

static void models_reset(uint16_t *probs)
{
    int i;
    for (i = 0; i < NP; i++) probs[i] = 1024;
}

static inline int quant_res(int res, int q)
{
    if (q <= 1) return res;
    if (res >= 0) return (res + (q >> 1)) / q;
    return -((-res + (q >> 1)) / q);
}

static inline int sym_bits(uint32_t u)
{
    int b = 1;
    if (u == 0) return 1;
    while (u > 1) { b++; u >>= 1; }
    return b + 2;
}

/* ---------------------------------------------------------------------------
 * Slice worker state (shared between encoder and decoder instances)
 * ------------------------------------------------------------------------- */
typedef struct {
    uint16_t probs[NP];
    int m[2][3 * 256];
    int r[2][3 * 256];
    int qb[3 * 256];
    int rec[3 * 256];
    uint8_t *slice_buf;
    int slice_cap;
    int slice_bytes;
    int slice_tiles;
    int overflow;
} slice_ctx;

struct c9v_enc {
    int w, h, tx, ty, tol, q;
    int num_slices;
    slice_ctx slices[C9V_MAX_SLICES];
    HANDLE threads[C9V_MAX_SLICES - 1];
    HANDLE ev_start[C9V_MAX_SLICES - 1];
    HANDLE ev_done[C9V_MAX_SLICES - 1];
    volatile LONG quit;

    /* Per-record job parameters */
    const uint32_t *job_cur;
    uint32_t *job_disp;
    int job_keyframe;
    int job_tol;
    int slice_y0[C9V_MAX_SLICES];
    int slice_y1[C9V_MAX_SLICES];
};

static int detect_num_slices(int ty)
{
    SYSTEM_INFO si;
    int n;
    GetSystemInfo(&si);
    n = (int)si.dwNumberOfProcessors;
    if (n < 1) n = 1;
    if (n > C9V_MAX_SLICES) n = C9V_MAX_SLICES;
    if (ty < n * 2) {
        n = ty / 2;
        if (n < 1) n = 1;
    }
    return n;
}

/* Fast SSE2 tile difference check (4 pixels per step with early exit) */
static int tile_changed_fast(const uint32_t *cur, const uint32_t *disp, int w, int h,
                             int txp, int typ, int tol)
{
    int x0 = txp * C9V_TILE, y0 = typ * C9V_TILE;
    int ymax = y0 + C9V_TILE;
    int xmax = x0 + C9V_TILE;
    if (ymax > h) ymax = h;
    if (xmax > w) xmax = w;
    int cw = xmax - x0;

    if (cw == C9V_TILE) {
        const __m128i mask = _mm_set1_epi32(0x00FFFFFF);
        if (tol == 0) {
            for (int y = y0; y < ymax; y++) {
                const uint32_t *cp = cur + (int64_t)y * w + x0;
                const uint32_t *dp = disp + (int64_t)y * w + x0;
                for (int x = 0; x < 16; x += 4) {
                    __m128i va = _mm_and_si128(_mm_loadu_si128((const __m128i*)(cp + x)), mask);
                    __m128i vb = _mm_and_si128(_mm_loadu_si128((const __m128i*)(dp + x)), mask);
                    __m128i eq = _mm_cmpeq_epi32(va, vb);
                    if (_mm_movemask_epi8(eq) != 0xFFFF) return 1;
                }
            }
            return 0;
        }
        const __m128i vtol = _mm_set1_epi8((char)(tol > 255 ? 255 : tol));
        const __m128i vzero = _mm_setzero_si128();
        for (int y = y0; y < ymax; y++) {
            const uint32_t *cp = cur + (int64_t)y * w + x0;
            const uint32_t *dp = disp + (int64_t)y * w + x0;
            for (int x = 0; x < 16; x += 4) {
                __m128i va = _mm_loadu_si128((const __m128i*)(cp + x));
                __m128i vb = _mm_loadu_si128((const __m128i*)(dp + x));
                __m128i diff = _mm_and_si128(_mm_or_si128(_mm_subs_epu8(va, vb), _mm_subs_epu8(vb, va)), mask);
                __m128i over = _mm_subs_epu8(diff, vtol);
                if (_mm_movemask_epi8(_mm_cmpeq_epi8(over, vzero)) != 0xFFFF) return 1;
            }
        }
        return 0;
    }

    for (int y = y0; y < ymax; y++) {
        const uint32_t *cp = cur + (int64_t)y * w + x0;
        const uint32_t *dp = disp + (int64_t)y * w + x0;
        for (int x = 0; x < cw; x++) {
            uint32_t a = cp[x];
            uint32_t b = dp[x];
            if (((a ^ b) & 0x00FFFFFFu) != 0) {
                if (tol == 0) return 1;
                int db = abs_i((int)(a & 255) - (int)(b & 255));
                if (db > tol) return 1;
                int dg = abs_i((int)((a >> 8) & 255) - (int)((b >> 8) & 255));
                if (dg > tol) return 1;
                int dr = abs_i((int)((a >> 16) & 255) - (int)((b >> 16) & 255));
                if (dr > tol) return 1;
            }
        }
    }
    return 0;
}

/* Compute spatial (mode 0) and temporal (mode 1) residuals in one tile pass */
static void tile_residual_enc(slice_ctx *sc, const uint32_t *cur, const uint32_t *disp,
                              int w, int h, int tol, int qstep, int txp, int typ,
                              int slice_y_min_px, int keyframe)
{
    int x0 = txp * C9V_TILE, y0 = typ * C9V_TILE;
    int *m0 = sc->m[0], *r0 = sc->r[0];
    int *m1 = sc->m[1], *r1 = sc->r[1];

    uint8_t cur_ch[3][256];
    uint8_t disp_ch[3][256];

    for (int r = 0; r < C9V_TILE; r++) {
        int y = y0 + r;
        if (y >= h) {
            memset(cur_ch[0] + r * 16, 0, 16);
            memset(cur_ch[1] + r * 16, 0, 16);
            memset(cur_ch[2] + r * 16, 0, 16);
            memset(disp_ch[0] + r * 16, 0, 16);
            memset(disp_ch[1] + r * 16, 0, 16);
            memset(disp_ch[2] + r * 16, 0, 16);
            continue;
        }
        const uint32_t *crow = cur + (int64_t)y * w + x0;
        const uint32_t *drow = disp + (int64_t)y * w + x0;
        int row_off = r * 16;
        for (int cc = 0; cc < C9V_TILE; cc++) {
            int i = row_off + cc;
            if (x0 + cc >= w) {
                cur_ch[0][i] = cur_ch[1][i] = cur_ch[2][i] = 0;
                disp_ch[0][i] = disp_ch[1][i] = disp_ch[2][i] = 0;
            } else {
                uint32_t cv = crow[cc];
                uint32_t dv = drow[cc];
                cur_ch[0][i] = (uint8_t)(cv & 255);
                cur_ch[1][i] = (uint8_t)((cv >> 8) & 255);
                cur_ch[2][i] = (uint8_t)((cv >> 16) & 255);
                disp_ch[0][i] = (uint8_t)(dv & 255);
                disp_ch[1][i] = (uint8_t)((dv >> 8) & 255);
                disp_ch[2][i] = (uint8_t)((dv >> 16) & 255);
            }
        }
    }

    for (int c = 0; c < 3; c++) {
        int *mc0 = m0 + c * 256;
        int *rc0 = r0 + c * 256;
        const uint8_t *cc_buf = cur_ch[c];
        const uint8_t *dc_buf = disp_ch[c];

        for (int r = 0; r < C9V_TILE; r++) {
            int y = y0 + r;
            int row_off = r * 16;
            for (int cc = 0; cc < C9V_TILE; cc++) {
                int i = row_off + cc;
                int x = x0 + cc;
                if (x >= w || y >= h) {
                    mc0[i] = 0; rc0[i] = 0;
                    continue;
                }
                int val = cc_buf[i];
                int a, b, cn;
                if (cc > 0) a = rc0[i - 1];
                else a = (x > 0) ? (int)((disp[(int64_t)y * w + x - 1] >> (c * 8)) & 255) : 0;

                if (r > 0) b = rc0[i - C9V_TILE];
                else b = (y > slice_y_min_px) ? (int)((disp[(int64_t)(y - 1) * w + x] >> (c * 8)) & 255) : 0;

                if (cc > 0 && r > 0) cn = rc0[i - C9V_TILE - 1];
                else if (cc == 0 && r > 0) cn = (x > 0) ? (int)((disp[(int64_t)(y - 1) * w + x - 1] >> (c * 8)) & 255) : 0;
                else if (r == 0 && cc > 0) cn = (y > slice_y_min_px) ? (int)((disp[(int64_t)(y - 1) * w + x - 1] >> (c * 8)) & 255) : 0;
                else cn = (x > 0 && y > slice_y_min_px) ? (int)((disp[(int64_t)(y - 1) * w + x - 1] >> (c * 8)) & 255) : 0;

                int pred = med_pred(a, b, cn);
                if (abs_i(val - pred) <= tol) {
                    mc0[i] = 0; rc0[i] = pred;
                } else {
                    int mq = quant_res(val - pred, qstep);
                    mc0[i] = mq;
                    rc0[i] = clamp255(pred + mq * qstep);
                }
            }
        }

        if (!keyframe) {
            int *mc1 = m1 + c * 256;
            int *rc1 = r1 + c * 256;
            for (int r = 0; r < C9V_TILE; r++) {
                int y = y0 + r;
                int row_off = r * 16;
                for (int cc = 0; cc < C9V_TILE; cc++) {
                    int i = row_off + cc;
                    int x = x0 + cc;
                    if (x >= w || y >= h) {
                        mc1[i] = 0; rc1[i] = 0;
                        continue;
                    }
                    int val = cc_buf[i];
                    int pred = dc_buf[i];
                    if (abs_i(val - pred) <= tol) {
                        mc1[i] = 0; rc1[i] = pred;
                    } else {
                        int mq = quant_res(val - pred, qstep);
                        mc1[i] = mq;
                        rc1[i] = clamp255(pred + mq * qstep);
                    }
                }
            }
        }
    }
}

static int cost_dense(const int *m)
{
    int bits = 0;
    for (int i = 0; i < 768; i++) bits += sym_bits(zigzag(m[i]));
    return bits;
}

static int cost_sparse(const int *m)
{
    int bits = 0;
    for (int q = 0; q < 4; q++) {
        int ox = quad_off[q][0], oy = quad_off[q][1];
        int anyq = 0;
        for (int rr = 0; rr < 8 && !anyq; rr++)
            for (int cc = 0; cc < 8; cc++) {
                int i = (oy + rr) * 16 + (ox + cc);
                if (m[i] | m[256 + i] | m[512 + i]) { anyq = 1; break; }
            }
        bits += 1;
        if (!anyq) continue;
        for (int sq = 0; sq < 4; sq++) {
            int sx = ox + ((sq & 1) << 2), sy = oy + ((sq >> 1) << 2);
            int anys = 0;
            for (int rr = 0; rr < 4 && !anys; rr++)
                for (int cc = 0; cc < 4; cc++) {
                    int i = (sy + rr) * 16 + (sx + cc);
                    if (m[i] | m[256 + i] | m[512 + i]) { anys = 1; break; }
                }
            bits += 1;
            if (!anys) continue;
            for (int rr = 0; rr < 4; rr++)
                for (int cc = 0; cc < 4; cc++) {
                    int i = (sy + rr) * 16 + (sx + cc);
                    bits += 1;
                    int v0 = m[i], v1 = m[256 + i], v2 = m[512 + i];
                    if ((v0 | v1 | v2) == 0) continue;
                    bits += 3;
                    if (v0) bits += sym_bits(zigzag(v0) - 1u);
                    if (v1) bits += sym_bits(zigzag(v1) - 1u);
                    if (v2) bits += sym_bits(zigzag(v2) - 1u);
                }
        }
    }
    return bits;
}

static void enc_tile_ctx(slice_ctx *sc, rc_enc *rc, const uint32_t *cur, uint32_t *disp,
                         int w, int h, int tol, int qstep, int txp, int typ,
                         int slice_y_min_px, int keyframe, int *prev_mode)
{
    int x0 = txp * C9V_TILE, y0 = typ * C9V_TILE;
    tile_residual_enc(sc, cur, disp, w, h, tol, qstep, txp, typ, slice_y_min_px, keyframe);

    int c0d = cost_dense(sc->m[0]);
    int c0s = cost_sparse(sc->m[0]);
    int mode = 0, dense = (c0d <= c0s), best = dense ? c0d : c0s;

    if (!keyframe) {
        int c1d = cost_dense(sc->m[1]);
        int c1s = cost_sparse(sc->m[1]);
        int b1 = (c1d < c1s) ? c1d : c1s;
        if (b1 < best) { mode = 1; dense = (c1d <= c1s); }
    }

    const int *m = sc->m[mode];
    const int *rec = sc->r[mode];

    rce_bit(rc, sc->probs, P_TMODE + (*prev_mode), mode);
    *prev_mode = mode;
    rce_bit(rc, sc->probs, P_STRUCT + mode, dense ? 0 : 1);

    if (dense) {
        for (int c = 0; c < 3; c++) {
            const int *mc = m + c * 256;
            int base = P_MAG + c * 32;
            for (int i = 0; i < 256; i++) {
                int r = i >> 4, cc = i & 15;
                int ctx = mag_ctx(mc, i, cc, r);
                rce_num(rc, sc->probs, base + ctx * 8, MAG_STEPS, zigzag(mc[i]));
            }
        }
    } else {
        int qflag[4];
        uint8_t psig[256];
        memset(psig, 0, sizeof(psig));
        for (int q = 0; q < 4; q++) {
            int qx = q & 1, qy = q >> 1, any = 0;
            int ox = quad_off[q][0], oy = quad_off[q][1];
            for (int rr = 0; rr < 8 && !any; rr++)
                for (int cc = 0; cc < 8; cc++) {
                    int i = (oy + rr) * 16 + (ox + cc);
                    if (m[i] | m[256 + i] | m[512 + i]) { any = 1; break; }
                }
            qflag[q] = any;
            int lq = (qx > 0) ? qflag[q - 1] : 0;
            int uq = (qy > 0) ? qflag[q - 2] : 0;
            rce_bit(rc, sc->probs, P_QUAD + mode * 4 + lq * 2 + uq, any);
            if (!any) continue;
            for (int sq = 0; sq < 4; sq++) {
                int sx = ox + ((sq & 1) << 2), sy = oy + ((sq >> 1) << 2);
                any = 0;
                for (int rr = 0; rr < 4 && !any; rr++)
                    for (int cc = 0; cc < 4; cc++) {
                        int i = (sy + rr) * 16 + (sx + cc);
                        if (m[i] | m[256 + i] | m[512 + i]) { any = 1; break; }
                    }
                rce_bit(rc, sc->probs, P_SUB + mode * 4 + sq, any);
                if (!any) continue;
                for (int rr = 0; rr < 4; rr++)
                    for (int cc = 0; cc < 4; cc++) {
                        int i = (sy + rr) * 16 + (sx + cc);
                        int sig = (m[i] | m[256 + i] | m[512 + i]) ? 1 : 0;
                        int r = i >> 4, cx = i & 15;
                        int lp = (cx > 0) ? psig[i - 1] : 0;
                        int up = (r > 0) ? psig[i - 16] : 0;
                        psig[i] = (uint8_t)sig;
                        rce_bit(rc, sc->probs, P_PIX + mode * 4 + lp * 2 + up, sig);
                    }
                for (int rr = 0; rr < 4; rr++)
                    for (int cc = 0; cc < 4; cc++) {
                        int i = (sy + rr) * 16 + (sx + cc);
                        if (!psig[i]) continue;
                        int mask = 0;
                        int prev_any = (i > 0 && psig[i - 1]) ? 1 : 0;
                        if (m[i]) mask |= 1;
                        if (m[256 + i]) mask |= 2;
                        if (m[512 + i]) mask |= 4;
                        for (int c = 0; c < 3; c++)
                            rce_bit(rc, sc->probs, P_MASK + mode * 4 + prev_any * 2 + c, (mask >> c) & 1);
                        for (int c = 0; c < 3; c++) {
                            if (!((mask >> c) & 1)) continue;
                            const int *mc = m + c * 256;
                            int ctx = mag_ctx(mc, i, i & 15, i >> 4);
                            rce_num(rc, sc->probs, P_MAG + c * 32 + ctx * 8, MAG_STEPS,
                                    zigzag(mc[i]) - 1u);
                        }
                    }
            }
        }
    }

    for (int r = 0; r < C9V_TILE; r++) {
        int y = y0 + r;
        if (y >= h) break;
        uint32_t *drow = disp + (int64_t)y * w + x0;
        int xmax = w - x0;
        if (xmax > C9V_TILE) xmax = C9V_TILE;
        int row_off = r * C9V_TILE;
        for (int cc = 0; cc < xmax; cc++) {
            int i = row_off + cc;
            drow[cc] = (uint32_t)(rec[i] & 255) |
                       ((uint32_t)(rec[256 + i] & 255) << 8) |
                       ((uint32_t)(rec[512 + i] & 255) << 16);
        }
    }
}

static void encode_slice_work(c9v_enc *e, int s)
{
    slice_ctx *sc = &e->slices[s];
    int ty0 = e->slice_y0[s], ty1 = e->slice_y1[s];
    int tx = e->tx;
    int slice_y_min_px = ty0 * C9V_TILE;
    int n_slice_tiles = (ty1 - ty0) * tx;
    int prev_idx = -1, prev_gap = 0, prev_mode = 0, coded = 0;

    rc_enc rc;
    models_reset(sc->probs);
    rce_init(&rc, sc->slice_buf, sc->slice_cap);

    for (int n = 0; n < n_slice_tiles; n++) {
        int rel_ty = n / tx;
        int txp = n - rel_ty * tx;
        int typ = ty0 + rel_ty;
        if (!e->job_keyframe && !tile_changed_fast(e->job_cur, e->job_disp, e->w, e->h, txp, typ, e->job_tol)) {
            continue;
        }
        int gap = n - prev_idx - 1;
        int ctx = gap_ctx(prev_gap);
        rce_num(&rc, sc->probs, P_GAP + ctx * 8, GAP_STEPS, (uint32_t)gap);
        prev_idx = n;
        prev_gap = gap;
        enc_tile_ctx(sc, &rc, e->job_cur, e->job_disp, e->w, e->h, e->job_tol, e->q,
                     txp, typ, slice_y_min_px, e->job_keyframe, &prev_mode);
        coded++;
    }
    rce_flush(&rc);
    sc->slice_bytes = coded ? rc.pos : 0;
    sc->slice_tiles = coded;
    sc->overflow = rc.overflow;
}

typedef struct { void *owner; int idx; } pool_arg;

static DWORD WINAPI enc_worker_proc(LPVOID param)
{
    pool_arg *pa = (pool_arg*)param;
    c9v_enc *e = (c9v_enc*)pa->owner;
    int idx = pa->idx;
    free(pa);
    for (;;) {
        WaitForSingleObject(e->ev_start[idx], INFINITE);
        if (e->quit) break;
        encode_slice_work(e, idx);
        SetEvent(e->ev_done[idx]);
    }
    return 0;
}

c9v_enc *c9v_enc_new(int w, int h, int skip_tol, int qstep)
{
    if (w < 16 || h < 16 || w > 16384 || h > 16384) return NULL;
    c9v_enc *e = (c9v_enc*)calloc(1, sizeof(c9v_enc));
    if (!e) return NULL;
    e->w = w; e->h = h;
    e->tx = c9v_tiles_x(w); e->ty = c9v_tiles_y(h);
    e->tol = skip_tol < 0 ? 0 : skip_tol;
    e->q = qstep < 1 ? 1 : qstep;
    e->num_slices = detect_num_slices(e->ty);

    for (int s = 0; s < e->num_slices; s++) {
        e->slice_y0[s] = (e->ty * s) / e->num_slices;
        e->slice_y1[s] = (e->ty * (s + 1)) / e->num_slices;
        int rows = e->slice_y1[s] - e->slice_y0[s];
        e->slices[s].slice_cap = 256 + rows * e->tx * 2800;
        e->slices[s].slice_buf = (uint8_t*)malloc((size_t)e->slices[s].slice_cap);
        if (!e->slices[s].slice_buf) { c9v_enc_free(e); return NULL; }
    }

    for (int i = 0; i < e->num_slices - 1; i++) {
        e->ev_start[i] = CreateEventA(NULL, FALSE, FALSE, NULL);
        e->ev_done[i]  = CreateEventA(NULL, FALSE, FALSE, NULL);
        pool_arg *pa = (pool_arg*)malloc(sizeof(pool_arg));
        pa->owner = e; pa->idx = i;
        e->threads[i] = CreateThread(NULL, 0, enc_worker_proc, pa, 0, NULL);
    }
    return e;
}

int c9v_enc_get_tol(c9v_enc *e) { return e ? e->tol : 0; }
void c9v_enc_set_tol(c9v_enc *e, int tol) { if (e) e->tol = tol < 0 ? 0 : tol; }

void c9v_enc_free(c9v_enc *e)
{
    if (!e) return;
    e->quit = 1;
    for (int i = 0; i < e->num_slices - 1; i++) {
        if (e->ev_start[i]) SetEvent(e->ev_start[i]);
    }
    for (int i = 0; i < e->num_slices - 1; i++) {
        if (e->threads[i]) {
            WaitForSingleObject(e->threads[i], 2000);
            CloseHandle(e->threads[i]);
        }
        if (e->ev_start[i]) CloseHandle(e->ev_start[i]);
        if (e->ev_done[i])  CloseHandle(e->ev_done[i]);
    }
    for (int s = 0; s < e->num_slices; s++) free(e->slices[s].slice_buf);
    free(e);
}

int c9v_enc_record(c9v_enc *e, const uint32_t *cur, uint32_t *disp, int keyframe,
                   uint8_t *out, int out_cap, int *out_size, int *out_tiles)
{
    if (!e || !cur || !disp || !out || out_cap < 64) return -1;
    e->job_cur = cur;
    e->job_disp = disp;
    e->job_keyframe = keyframe ? 1 : 0;
    e->job_tol = keyframe ? 0 : e->tol;

    int S = e->num_slices;
    for (int i = 0; i < S - 1; i++) SetEvent(e->ev_start[i]);
    encode_slice_work(e, S - 1);
    if (S > 1) WaitForMultipleObjects((DWORD)(S - 1), e->ev_done, TRUE, INFINITE);

    int total_tiles = 0;
    for (int s = 0; s < S; s++) {
        if (e->slices[s].overflow) return -1;
        total_tiles += e->slices[s].slice_tiles;
    }
    if (out_tiles) *out_tiles = total_tiles;
    if (total_tiles == 0) {
        if (out_size) *out_size = 0;
        return 0;
    }

    int hdr_bytes = 4 + S * 8;
    if (hdr_bytes > out_cap) return -1;
    wr_u16(out, (uint16_t)S);
    wr_u16(out + 2, 0);

    int pos = hdr_bytes;
    for (int s = 0; s < S; s++) {
        int sb = e->slices[s].slice_bytes;
        int st = e->slices[s].slice_tiles;
        wr_u32(out + 4 + s * 8, (uint32_t)sb);
        wr_u32(out + 4 + s * 8 + 4, (uint32_t)st);
        if (pos + sb > out_cap) return -1;
        if (sb > 0) memcpy(out + pos, e->slices[s].slice_buf, (size_t)sb);
        pos += sb;
    }
    if (out_size) *out_size = pos;
    return 0;
}

/* ---------------------------------------------------------------------------
 * Decoder (supports both v3 single-stream and v4 multi-slice parallel decode)
 * ------------------------------------------------------------------------- */
struct c9v_dec {
    int w, h, tx, ty, q, version;
    int num_workers;
    slice_ctx slices[C9V_MAX_SLICES];
    HANDLE threads[C9V_MAX_SLICES - 1];
    HANDLE ev_start[C9V_MAX_SLICES - 1];
    HANDLE ev_done[C9V_MAX_SLICES - 1];
    volatile LONG quit;

    /* Per-record decode job */
    const uint8_t *job_body;
    uint32_t *job_fb;
    int *job_rowmin;
    int *job_rowmax;
    int job_slices;
    int slice_y0[C9V_MAX_SLICES];
    int slice_y1[C9V_MAX_SLICES];
    int slice_off[C9V_MAX_SLICES];
    int slice_len[C9V_MAX_SLICES];
    int slice_cnt[C9V_MAX_SLICES];
    int slice_err[C9V_MAX_SLICES];
};

static void dec_tile_ctx(c9v_dec *d, slice_ctx *sc, rc_dec *rc, uint32_t *fb,
                         int txp, int typ, int slice_y_min_px, int mode, int dense)
{
    int x0 = txp * C9V_TILE, y0 = typ * C9V_TILE;
    int *qb = sc->qb, *rec = sc->rec;

    memset(qb, 0, sizeof(sc->qb));

    if (dense) {
        for (int c = 0; c < 3; c++) {
            int *qbc = qb + c * 256;
            int base = P_MAG + c * 32;
            for (int i = 0; i < 256; i++) {
                int r = i >> 4, cc = i & 15;
                int ctx = mag_ctx(qbc, i, cc, r);
                uint32_t u = rcd_num(rc, sc->probs, base + ctx * 8, MAG_STEPS);
                qbc[i] = unzigzag(u);
            }
        }
    } else {
        int qflag[4], sflag[4];
        uint8_t psig[256];
        memset(psig, 0, sizeof(psig));
        memset(sflag, 0, sizeof(sflag));
        memset(qflag, 0, sizeof(qflag));
        for (int q = 0; q < 4; q++) {
            int qx = q & 1, qy = q >> 1;
            int ox = quad_off[q][0], oy = quad_off[q][1];
            int lq = (qx > 0) ? qflag[q - 1] : 0;
            int uq = (qy > 0) ? qflag[q - 2] : 0;
            qflag[q] = rcd_bit(rc, sc->probs, P_QUAD + mode * 4 + lq * 2 + uq);
            if (!qflag[q]) continue;
            for (int sq = 0; sq < 4; sq++) {
                int sx = ox + ((sq & 1) << 2), sy = oy + ((sq >> 1) << 2);
                sflag[sq] = rcd_bit(rc, sc->probs, P_SUB + mode * 4 + sq);
                if (!sflag[sq]) continue;
                for (int rr = 0; rr < 4; rr++)
                    for (int cc = 0; cc < 4; cc++) {
                        int i = (sy + rr) * 16 + (sx + cc);
                        int r = i >> 4, cx = i & 15;
                        int lp = (cx > 0) ? psig[i - 1] : 0;
                        int up = (r > 0) ? psig[i - 16] : 0;
                        psig[i] = (uint8_t)rcd_bit(rc, sc->probs, P_PIX + mode * 4 + lp * 2 + up);
                    }
                for (int rr = 0; rr < 4; rr++)
                    for (int cc = 0; cc < 4; cc++) {
                        int i = (sy + rr) * 16 + (sx + cc);
                        if (!psig[i]) continue;
                        int mask = 0;
                        int prev_any = (i > 0 && psig[i - 1]) ? 1 : 0;
                        for (int c = 0; c < 3; c++)
                            if (rcd_bit(rc, sc->probs, P_MASK + mode * 4 + prev_any * 2 + c))
                                mask |= (1 << c);
                        for (int c = 0; c < 3; c++) {
                            if (!((mask >> c) & 1)) continue;
                            int *qbc = qb + c * 256;
                            int ctx = mag_ctx(qbc, i, i & 15, i >> 4);
                            qbc[i] = unzigzag(rcd_num(rc, sc->probs, P_MAG + c * 32 + ctx * 8, MAG_STEPS) + 1u);
                        }
                    }
            }
        }
    }

    int w = d->w, h = d->h, qstep = d->q;
    if (mode == 1) {
        /* Fast temporal path: unpack, add residual, repack directly into fb */
        for (int r = 0; r < C9V_TILE; r++) {
            int y = y0 + r;
            if (y >= h) break;
            uint32_t *frow = fb + (int64_t)y * w + x0;
            int xmax = w - x0;
            if (xmax > C9V_TILE) xmax = C9V_TILE;
            int row_off = r * C9V_TILE;
            for (int cc = 0; cc < xmax; cc++) {
                int i = row_off + cc;
                int q0 = qb[i], q1 = qb[256 + i], q2 = qb[512 + i];
                if ((q0 | q1 | q2) == 0) continue;
                uint32_t p = frow[cc];
                int b = clamp255((int)(p & 255) + q0 * qstep);
                int g = clamp255((int)((p >> 8) & 255) + q1 * qstep);
                int rv = clamp255((int)((p >> 16) & 255) + q2 * qstep);
                frow[cc] = (uint32_t)b | ((uint32_t)g << 8) | ((uint32_t)rv << 16);
            }
        }
        return;
    }

    /* Spatial MED reconstruction */
    for (int c = 0; c < 3; c++) {
        const int *mc = qb + c * 256;
        int *rc2 = rec + c * 256;
        for (int r = 0; r < C9V_TILE; r++) {
            int y = y0 + r;
            int row_off = r * C9V_TILE;
            for (int cc = 0; cc < C9V_TILE; cc++) {
                int i = row_off + cc;
                int x = x0 + cc;
                if (x >= w || y >= h) { rc2[i] = 0; continue; }
                int a, b, cn;
                if (cc > 0) a = rc2[i - 1];
                else a = (x > 0) ? (int)((fb[(int64_t)y * w + x - 1] >> (c * 8)) & 255) : 0;

                if (r > 0) b = rc2[i - C9V_TILE];
                else b = (y > slice_y_min_px) ? (int)((fb[(int64_t)(y - 1) * w + x] >> (c * 8)) & 255) : 0;

                if (cc > 0 && r > 0) cn = rc2[i - C9V_TILE - 1];
                else if (cc == 0 && r > 0) cn = (x > 0) ? (int)((fb[(int64_t)(y - 1) * w + x - 1] >> (c * 8)) & 255) : 0;
                else if (r == 0 && cc > 0) cn = (y > slice_y_min_px) ? (int)((fb[(int64_t)(y - 1) * w + x - 1] >> (c * 8)) & 255) : 0;
                else cn = (x > 0 && y > slice_y_min_px) ? (int)((fb[(int64_t)(y - 1) * w + x - 1] >> (c * 8)) & 255) : 0;

                int pred = med_pred(a, b, cn);
                rc2[i] = clamp255(pred + mc[i] * qstep);
            }
        }
    }

    for (int r = 0; r < C9V_TILE; r++) {
        int y = y0 + r;
        if (y >= h) break;
        uint32_t *frow = fb + (int64_t)y * w + x0;
        int xmax = w - x0;
        if (xmax > C9V_TILE) xmax = C9V_TILE;
        int row_off = r * C9V_TILE;
        for (int cc = 0; cc < xmax; cc++) {
            int i2 = row_off + cc;
            frow[cc] = (uint32_t)(rec[i2] & 255) |
                       ((uint32_t)(rec[256 + i2] & 255) << 8) |
                       ((uint32_t)(rec[512 + i2] & 255) << 16);
        }
    }
}

static void decode_slice_work(c9v_dec *d, int s)
{
    int cnt = d->slice_cnt[s];
    if (cnt <= 0) { d->slice_err[s] = 0; return; }

    slice_ctx *sc = &d->slices[s];
    int ty0 = d->slice_y0[s], ty1 = d->slice_y1[s];
    int slice_ntiles = (ty1 - ty0) * d->tx;
    int slice_y_min_px = ty0 * C9V_TILE;

    rc_dec rc;
    models_reset(sc->probs);
    rcd_init(&rc, d->job_body + d->slice_off[s], d->slice_len[s]);

    int prev_idx = -1, prev_gap = 0, prev_mode = 0;
    for (int n = 0; n < cnt; n++) {
        int ctx = gap_ctx(prev_gap);
        uint32_t gap = rcd_num(&rc, sc->probs, P_GAP + ctx * 8, GAP_STEPS);
        if (gap > (uint32_t)slice_ntiles) { d->slice_err[s] = -1; return; }
        int idx = prev_idx + (int)gap + 1;
        if (idx < 0 || idx >= slice_ntiles) { d->slice_err[s] = -1; return; }
        prev_idx = idx;
        prev_gap = (int)gap;
        int rel_ty = idx / d->tx;
        int txp = idx - rel_ty * d->tx;
        int typ = ty0 + rel_ty;

        int mode = rcd_bit(&rc, sc->probs, P_TMODE + prev_mode);
        prev_mode = mode;
        int dense = rcd_bit(&rc, sc->probs, P_STRUCT + mode) ? 0 : 1;

        dec_tile_ctx(d, sc, &rc, d->job_fb, txp, typ, slice_y_min_px, mode, dense);

        if (d->job_rowmin && d->job_rowmax) {
            if (txp < d->job_rowmin[typ]) d->job_rowmin[typ] = txp;
            if (txp > d->job_rowmax[typ]) d->job_rowmax[typ] = txp;
        }
    }
    d->slice_err[s] = 0;
}

static DWORD WINAPI dec_worker_proc(LPVOID param)
{
    pool_arg *pa = (pool_arg*)param;
    c9v_dec *d = (c9v_dec*)pa->owner;
    int idx = pa->idx;
    free(pa);
    for (;;) {
        WaitForSingleObject(d->ev_start[idx], INFINITE);
        if (d->quit) break;
        decode_slice_work(d, idx);
        SetEvent(d->ev_done[idx]);
    }
    return 0;
}

c9v_dec *c9v_dec_new(int w, int h, int qstep)
{
    if (w < 16 || h < 16 || w > 16384 || h > 16384) return NULL;
    c9v_dec *d = (c9v_dec*)calloc(1, sizeof(c9v_dec));
    if (!d) return NULL;
    d->w = w; d->h = h;
    d->tx = c9v_tiles_x(w); d->ty = c9v_tiles_y(h);
    d->q = qstep < 1 ? 1 : qstep;
    d->version = C9V_VERSION;
    d->num_workers = C9V_MAX_SLICES - 1;

    for (int i = 0; i < d->num_workers; i++) {
        d->ev_start[i] = CreateEventA(NULL, FALSE, FALSE, NULL);
        d->ev_done[i]  = CreateEventA(NULL, FALSE, FALSE, NULL);
        pool_arg *pa = (pool_arg*)malloc(sizeof(pool_arg));
        pa->owner = d; pa->idx = i;
        d->threads[i] = CreateThread(NULL, 0, dec_worker_proc, pa, 0, NULL);
    }
    return d;
}

void c9v_dec_set_version(c9v_dec *d, int version)
{
    if (d) d->version = version;
}

void c9v_dec_free(c9v_dec *d)
{
    if (!d) return;
    d->quit = 1;
    for (int i = 0; i < d->num_workers; i++) {
        if (d->ev_start[i]) SetEvent(d->ev_start[i]);
    }
    for (int i = 0; i < d->num_workers; i++) {
        if (d->threads[i]) {
            WaitForSingleObject(d->threads[i], 2000);
            CloseHandle(d->threads[i]);
        }
        if (d->ev_start[i]) CloseHandle(d->ev_start[i]);
        if (d->ev_done[i])  CloseHandle(d->ev_done[i]);
    }
    free(d);
}

static int dec_v2_record(c9v_dec *d, const uint8_t *payload, int size, int count,
                         uint32_t *fb, int *rowmin, int *rowmax)
{
    if (count * 2 > size) return -1;
    slice_ctx *sc = &d->slices[0];
    rc_dec rc;
    rc.in = payload; rc.size = size; rc.pos = count * 2;
    rc.range = 0xFFFFFFFFu; rc.code = 0;
    for (int i = 0; i < 5; i++) rc.code = (rc.code << 8) | rcd_get(&rc);
    for (int i = 0; i < 253; i++) sc->probs[i] = 1024;

    int w = d->w, h = d->h, tx = d->tx, ty = d->ty, s = d->q;
    int *dq = sc->qb, *drec = sc->rec;
    for (int n = 0; n < count; n++) {
        int idx = (int)payload[n * 2] | ((int)payload[n * 2 + 1] << 8);
        int rty = idx / tx;
        int rtx = idx - rty * tx;
        if (rty < 0 || rty >= ty) return -1;

        int m = rcd_bit(&rc, sc->probs, 252);
        int x0 = rtx * 16, y0 = rty * 16;
        for (int ch = 0; ch < 3; ch++) {
            int off = ch * 256;
            for (int i = 0; i < 256; i++) {
                int r = i >> 4, cc = i & 15;
                int ql = (cc > 0) ? dq[off + i - 1] : 0;
                int qu = (r > 0) ? dq[off + i - 16] : 0;
                int ctx = abs_i(ql) + abs_i(qu);
                if (ctx > 5) ctx = 5;
                int qv = unzigzag(rcd_num(&rc, sc->probs, (ch * 6 + ctx) * 14, 14));
                dq[off + i] = qv;
                int x = x0 + cc, y = y0 + r;
                if (x < w && y < h) {
                    int pred;
                    if (m == 1) {
                        pred = (int)((fb[(int64_t)y * w + x] >> (ch * 8)) & 255);
                    } else {
                        int a = (cc > 0) ? drec[off + i - 1] : (x > 0 ? (int)((fb[(int64_t)y * w + x - 1] >> (ch * 8)) & 255) : 0);
                        int b = (r > 0) ? drec[off + i - 16] : (y > 0 ? (int)((fb[(int64_t)(y - 1) * w + x] >> (ch * 8)) & 255) : 0);
                        int cn = (cc > 0 && r > 0) ? drec[off + i - 17] : ((x > 0 && y > 0) ? (int)((fb[(int64_t)(y - 1) * w + x - 1] >> (ch * 8)) & 255) : 0);
                        pred = med_pred(a, b, cn);
                    }
                    drec[off + i] = clamp255(pred + qv * s);
                } else {
                    drec[off + i] = 0;
                }
            }
        }
        for (int r2 = 0; r2 < 16; r2++) {
            int y = y0 + r2;
            if (y >= h) break;
            uint32_t *frow = fb + (int64_t)y * w + x0;
            int xmax = w - x0;
            if (xmax > 16) xmax = 16;
            int ro = r2 * 16;
            for (int c2 = 0; c2 < xmax; c2++) {
                int i2 = ro + c2;
                frow[c2] = (uint32_t)(drec[i2] & 255) |
                           ((uint32_t)(drec[256 + i2] & 255) << 8) |
                           ((uint32_t)(drec[512 + i2] & 255) << 16);
            }
        }
        if (rowmin && rowmax) {
            if (rtx < rowmin[rty]) rowmin[rty] = rtx;
            if (rtx > rowmax[rty]) rowmax[rty] = rtx;
        }
    }
    return count;
}

int c9v_dec_record(c9v_dec *d, const uint8_t *payload, int size, int count,
                   uint32_t *fb, int *rowmin, int *rowmax)
{
    if (!d || !fb || size < 0) return -1;
    int ntiles = d->tx * d->ty;
    if (count < 0 || count > ntiles) return -1;

    if (rowmin && rowmax) {
        for (int r = 0; r < d->ty; r++) { rowmin[r] = d->tx; rowmax[r] = -1; }
    }
    if (count == 0) return 0;
    if (!payload) return -1;

    if (d->version == 2) {
        return dec_v2_record(d, payload, size, count, fb, rowmin, rowmax);
    }

    d->job_body = payload;
    d->job_fb = fb;
    d->job_rowmin = rowmin;
    d->job_rowmax = rowmax;

    if (d->version == 3) {
        d->job_slices = 1;
        d->slice_y0[0] = 0;
        d->slice_y1[0] = d->ty;
        d->slice_off[0] = 0;
        d->slice_len[0] = size;
        d->slice_cnt[0] = count;
        decode_slice_work(d, 0);
        return d->slice_err[0] < 0 ? -1 : count;
    }

    /* Format v4: [u16 S][u16 0][S * (u32 len, u32 tiles)][slice payloads...] */
    if (size < 4) return -1;
    int S = (int)rd_u16(payload);
    if (S < 1 || S > C9V_MAX_SLICES) return -1;
    int hdr_bytes = 4 + S * 8;
    if (size < hdr_bytes) return -1;

    d->job_slices = S;
    int off = hdr_bytes;
    int sum_cnt = 0;
    for (int s = 0; s < S; s++) {
        d->slice_y0[s] = (d->ty * s) / S;
        d->slice_y1[s] = (d->ty * (s + 1)) / S;
        uint32_t sb = rd_u32(payload + 4 + s * 8);
        uint32_t st = rd_u32(payload + 4 + s * 8 + 4);
        if (off + (int64_t)sb > size) return -1;
        d->slice_off[s] = off;
        d->slice_len[s] = (int)sb;
        d->slice_cnt[s] = (int)st;
        d->slice_err[s] = 0;
        off += (int)sb;
        sum_cnt += (int)st;
    }
    if (sum_cnt != count) return -1;

    if (S > 1 && count >= 16) {
        int active = S - 1;
        for (int i = 0; i < active; i++) SetEvent(d->ev_start[i]);
        decode_slice_work(d, S - 1);
        WaitForMultipleObjects((DWORD)active, d->ev_done, TRUE, INFINITE);
    } else {
        for (int s = 0; s < S; s++) decode_slice_work(d, s);
    }

    for (int s = 0; s < S; s++) {
        if (d->slice_err[s] < 0) return -1;
    }
    return count;
}
