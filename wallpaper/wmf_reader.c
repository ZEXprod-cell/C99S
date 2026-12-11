#define COBJMACROS
#define _WIN32_WINNT 0x0602
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "wmf_reader.h"

/* Ring buffer ceiling: 128 MB allows 8 buffers at 2560x1440 (14.7 MB each) */
#define MAX_RING_BUFFER_BYTES (128 * 1024 * 1024)
#define MAX_QUEUE_CAPACITY 8
#define MIN_TOTAL_BUFFERS 4
#define WMF_CONV_WORKERS 3 /* + worker thread = 4 parallel strips */

static const GUID kGuidNull = { 0x00000000, 0x0000, 0x0000, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } };

static volatile LONG s_wmf_refcount = 0;

/* Color conversion LUTs: 4 variants (BT.709/BT.601 x Limited/Full range) */
typedef struct {
    int32_t ytab[256];
    int32_t vr[256];
    int32_t ug[256];
    int32_t vg[256];
    int32_t ub[256];
} YuvMatrixLut;

static volatile LONG s_lut_init = 0;
static YuvMatrixLut s_luts[4]; /* bit0: 1=BT.601 (0=BT.709), bit1: 1=Full 0..255 (0=Limited 16..235) */
static uint8_t s_clamp_storage[1024];

static void build_lut(YuvMatrixLut *lut, int is_601, int is_full) {
    /* Fixed-point scale 256 */
    double y_scale = is_full ? 256.0 : (256.0 * 255.0 / 219.0);
    double c_scale = is_full ? 256.0 : (256.0 * 255.0 / 224.0);
    int y_off = is_full ? 0 : 16;

    /* Kr, Kb: BT.709 (0.2126, 0.0722) vs BT.601 (0.299, 0.114) */
    double kr = is_601 ? 0.2990 : 0.2126;
    double kb = is_601 ? 0.1140 : 0.0722;
    double kg = 1.0 - kr - kb;

    double vr_k = 2.0 * (1.0 - kr);
    double ub_k = 2.0 * (1.0 - kb);
    double vg_k = -2.0 * kr * (1.0 - kr) / kg;
    double ug_k = -2.0 * kb * (1.0 - kb) / kg;

    for (int i = 0; i < 256; i++) {
        int cy = i - y_off;
        int d = i - 128;
        lut->ytab[i] = (int32_t)(y_scale * cy + 128.0);
        lut->vr[i]   = (int32_t)(c_scale * vr_k * d);
        lut->ub[i]   = (int32_t)(c_scale * ub_k * d);
        lut->vg[i]   = (int32_t)(c_scale * vg_k * d);
        lut->ug[i]   = (int32_t)(c_scale * ug_k * d);
    }
}

static void init_yuv_lut(void) {
    if (InterlockedCompareExchange(&s_lut_init, 1, 0) != 0) {
        while (s_lut_init != 2) Sleep(0);
        return;
    }
    build_lut(&s_luts[0], 0, 0); /* BT.709 Limited */
    build_lut(&s_luts[1], 1, 0); /* BT.601 Limited */
    build_lut(&s_luts[2], 0, 1); /* BT.709 Full */
    build_lut(&s_luts[3], 1, 1); /* BT.601 Full */
    for (int i = 0; i < 1024; i++) {
        int v = i - 256;
        s_clamp_storage[i] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
    MemoryBarrier();
    s_lut_init = 2;
}

static void wmf_system_retain(void) {
    init_yuv_lut();
    if (InterlockedIncrement(&s_wmf_refcount) == 1) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    }
}

static void wmf_system_release(void) {
    if (InterlockedDecrement(&s_wmf_refcount) == 0) {
        MFShutdown();
        CoUninitialize();
    }
}

typedef struct {
    const uint8_t *y_plane;
    const uint8_t *uv_plane;
    int32_t pitch;
    int src_w;
    int src_h;
    int dst_w;
    int dst_h;
    int crop_x0;
    int crop_y0;
    int crop_w;
    int crop_h;
    int exact_1to1;
    uint32_t *dst;
    const YuvMatrixLut *lut;
    const int *yx0_map;
    const int *yx1_map;
    const int *ywx_map;  /* 0..256 */
    const int *ux0_map;  /* even byte index into uv row */
    const int *ux1_map;  /* even byte index into uv row */
    const int *uwx_map;  /* 0..256 */
} WmfConvJob;

struct WmfReader {
    wchar_t filepath[MAX_PATH];
    HANDLE hThread;
    CRITICAL_SECTION cs;
    CONDITION_VARIABLE cv_not_full;
    CONDITION_VARIABLE cv_not_empty;

    volatile LONG running;
    volatile LONG eof;
    uint64_t frame_count;

    int width;
    int height;
    int src_width;
    int src_height;
    int32_t src_stride;
    int use_nv12;
    int color_lut_idx;
    double fps;
    size_t frame_bytes;

    int total_buffers;
    int queue_capacity;
    int watermark;

    uint8_t** all_buffers;
    uint8_t** free_pool;
    int free_count;

    uint8_t** queue;
    int head;
    int tail;
    int count;
    int started;
    int init_ok;
    int bottom_up;
    int cs_ready;
    int once;
    int ended_ok;
    int fps_cap;

    HANDLE conv_threads[WMF_CONV_WORKERS];
    HANDLE conv_start_ev[WMF_CONV_WORKERS];
    HANDLE conv_done_ev[WMF_CONV_WORKERS];
    volatile LONG conv_quit;
    WmfConvJob conv_job;
    int conv_y0[WMF_CONV_WORKERS + 1];
    int conv_y1[WMF_CONV_WORKERS + 1];

    int *yx0_map;
    int *yx1_map;
    int *ywx_map;
    int *ux0_map;
    int *ux1_map;
    int *uwx_map;
    int map_dst_w;
    int map_src_w;
    int map_crop_x0;
    int map_crop_w;
};

/* Bilinear NV12 -> BGRA strip converter (smooth Y and chroma without stair-stepping) */
static void nv12_convert_strip(const WmfConvJob *j, int y_start, int y_end) {
    const uint8_t *clp = s_clamp_storage + 256;
    const YuvMatrixLut *lut = j->lut;
    const int32_t *ytab = lut->ytab;
    const int32_t *vr_t = lut->vr;
    const int32_t *ug_t = lut->ug;
    const int32_t *vg_t = lut->vg;
    const int32_t *ub_t = lut->ub;

    const int dst_w = j->dst_w;
    const int dst_h = j->dst_h;
    const int src_h = j->src_h;
    const int uv_h  = src_h >> 1;
    const int32_t pitch = j->pitch;

    if (j->exact_1to1) {
        for (int y = y_start; y < y_end; y++) {
            const uint8_t *yp = j->y_plane + (int64_t)y * pitch;
            const uint8_t *uv0 = j->uv_plane + (int64_t)(y >> 1) * pitch;
            uint32_t *out = j->dst + (int64_t)y * dst_w;
            for (int x = 0; x < dst_w; x += 2) {
                int u = uv0[x];
                int v = uv0[x + 1];
                int vr = vr_t[v];
                int ugv = ug_t[u] + vg_t[v];
                int ub = ub_t[u];

                int cy0 = ytab[yp[x]];
                int r0 = clp[(cy0 + vr) >> 8];
                int g0 = clp[(cy0 + ugv) >> 8];
                int b0 = clp[(cy0 + ub) >> 8];
                out[x] = (uint32_t)b0 | ((uint32_t)g0 << 8) | ((uint32_t)r0 << 16);

                if (x + 1 < dst_w) {
                    int cy1 = ytab[yp[x + 1]];
                    int r1 = clp[(cy1 + vr) >> 8];
                    int g1 = clp[(cy1 + ugv) >> 8];
                    int b1 = clp[(cy1 + ub) >> 8];
                    out[x + 1] = (uint32_t)b1 | ((uint32_t)g1 << 8) | ((uint32_t)r1 << 16);
                }
            }
        }
        return;
    }

    const int *yx0 = j->yx0_map, *yx1 = j->yx1_map, *ywx = j->ywx_map;
    const int *ux0 = j->ux0_map, *ux1 = j->ux1_map, *uwx = j->uwx_map;
    const int crop_y0 = j->crop_y0;
    const int crop_h  = j->crop_h;

    for (int y = y_start; y < y_end; y++) {
        /* 16.8 fixed-point source Y coordinate centered in pixel */
        int64_t fy256 = ((int64_t)crop_y0 << 8) + (((int64_t)y * 2 + 1) * crop_h * 128) / dst_h - 128;
        if (fy256 < 0) fy256 = 0;
        int sy0 = (int)(fy256 >> 8);
        int wy = (int)(fy256 & 255);
        int sy1 = sy0 + 1;
        if (sy0 >= src_h) { sy0 = src_h - 1; sy1 = sy0; wy = 0; }
        else if (sy1 >= src_h) { sy1 = src_h - 1; }
        int iwy = 256 - wy;

        /* UV plane is half-res and MPEG-2/H.264 sited */
        int64_t fuvy256 = (fy256 >> 1) - 64;
        if (fuvy256 < 0) fuvy256 = 0;
        int uvy0 = (int)(fuvy256 >> 8);
        int uvwy = (int)(fuvy256 & 255);
        int uvy1 = uvy0 + 1;
        if (uvy0 >= uv_h) { uvy0 = uv_h - 1; uvy1 = uvy0; uvwy = 0; }
        else if (uvy1 >= uv_h) { uvy1 = uv_h - 1; }
        int iuvwy = 256 - uvwy;

        const uint8_t *yp0 = j->y_plane + (int64_t)sy0 * pitch;
        const uint8_t *yp1 = j->y_plane + (int64_t)sy1 * pitch;
        const uint8_t *uvp0 = j->uv_plane + (int64_t)uvy0 * pitch;
        const uint8_t *uvp1 = j->uv_plane + (int64_t)uvy1 * pitch;
        uint32_t *out = j->dst + (int64_t)y * dst_w;

        for (int x = 0; x < dst_w; x++) {
            int sx0 = yx0[x], sx1 = yx1[x], wx = ywx[x], iwx = 256 - wx;
            int yt = yp0[sx0] * iwx + yp0[sx1] * wx;
            int yb = yp1[sx0] * iwx + yp1[sx1] * wx;
            int yval = (yt * iwy + yb * wy + 32768) >> 16;

            int cx0 = ux0[x], cx1 = ux1[x], cwx = uwx[x], icwx = 256 - cwx;
            int ut = uvp0[cx0] * icwx + uvp0[cx1] * cwx;
            int ub = uvp1[cx0] * icwx + uvp1[cx1] * cwx;
            int uval = (ut * iuvwy + ub * uvwy + 32768) >> 16;

            int vt = uvp0[cx0 + 1] * icwx + uvp0[cx1 + 1] * cwx;
            int vb = uvp1[cx0 + 1] * icwx + uvp1[cx1 + 1] * cwx;
            int vval = (vt * iuvwy + vb * uvwy + 32768) >> 16;

            int cy = ytab[yval];
            int r = clp[(cy + vr_t[vval]) >> 8];
            int g = clp[(cy + ug_t[uval] + vg_t[vval]) >> 8];
            int b = clp[(cy + ub_t[uval]) >> 8];
            out[x] = (uint32_t)b | ((uint32_t)g << 8) | ((uint32_t)r << 16);
        }
    }
}

typedef struct ConvWorkerCtx {
    WmfReader *wr;
    int idx;
} ConvWorkerCtx;

static DWORD WINAPI nv12_conv_worker(LPVOID param) {
    ConvWorkerCtx *ctx = (ConvWorkerCtx*)param;
    WmfReader *wr = ctx->wr;
    int idx = ctx->idx;
    free(ctx);

    HANDLE ev_start = wr->conv_start_ev[idx];
    HANDLE ev_done  = wr->conv_done_ev[idx];
    for (;;) {
        WaitForSingleObject(ev_start, INFINITE);
        if (wr->conv_quit) break;
        nv12_convert_strip(&wr->conv_job, wr->conv_y0[idx], wr->conv_y1[idx]);
        SetEvent(ev_done);
    }
    return 0;
}

static void init_conv_pool(WmfReader *wr) {
    for (int i = 0; i < WMF_CONV_WORKERS; i++) {
        wr->conv_start_ev[i] = CreateEventA(NULL, FALSE, FALSE, NULL);
        wr->conv_done_ev[i]  = CreateEventA(NULL, FALSE, FALSE, NULL);
        ConvWorkerCtx *ctx = (ConvWorkerCtx*)malloc(sizeof(ConvWorkerCtx));
        ctx->wr = wr;
        ctx->idx = i;
        wr->conv_threads[i] = CreateThread(NULL, 0, nv12_conv_worker, ctx, 0, NULL);
    }
}

static void destroy_conv_pool(WmfReader *wr) {
    wr->conv_quit = 1;
    for (int i = 0; i < WMF_CONV_WORKERS; i++) {
        if (wr->conv_start_ev[i]) SetEvent(wr->conv_start_ev[i]);
    }
    for (int i = 0; i < WMF_CONV_WORKERS; i++) {
        if (wr->conv_threads[i]) {
            WaitForSingleObject(wr->conv_threads[i], 1000);
            CloseHandle(wr->conv_threads[i]);
            wr->conv_threads[i] = NULL;
        }
        if (wr->conv_start_ev[i]) { CloseHandle(wr->conv_start_ev[i]); wr->conv_start_ev[i] = NULL; }
        if (wr->conv_done_ev[i])  { CloseHandle(wr->conv_done_ev[i]);  wr->conv_done_ev[i] = NULL; }
    }
}

static void free_coord_maps(WmfReader *wr) {
    free(wr->yx0_map); wr->yx0_map = NULL;
    free(wr->yx1_map); wr->yx1_map = NULL;
    free(wr->ywx_map); wr->ywx_map = NULL;
    free(wr->ux0_map); wr->ux0_map = NULL;
    free(wr->ux1_map); wr->ux1_map = NULL;
    free(wr->uwx_map); wr->uwx_map = NULL;
    wr->map_dst_w = 0;
}

static void rebuild_coord_maps(WmfReader *wr, int src_w, int dst_w, int crop_x0, int crop_w) {
    if (wr->map_dst_w == dst_w && wr->map_src_w == src_w &&
        wr->map_crop_x0 == crop_x0 && wr->map_crop_w == crop_w) {
        return;
    }
    free_coord_maps(wr);
    wr->yx0_map = (int*)malloc((size_t)dst_w * sizeof(int));
    wr->yx1_map = (int*)malloc((size_t)dst_w * sizeof(int));
    wr->ywx_map = (int*)malloc((size_t)dst_w * sizeof(int));
    wr->ux0_map = (int*)malloc((size_t)dst_w * sizeof(int));
    wr->ux1_map = (int*)malloc((size_t)dst_w * sizeof(int));
    wr->uwx_map = (int*)malloc((size_t)dst_w * sizeof(int));
    wr->map_dst_w = dst_w;
    wr->map_src_w = src_w;
    wr->map_crop_x0 = crop_x0;
    wr->map_crop_w = crop_w;

    int uv_w = src_w >> 1;
    for (int x = 0; x < dst_w; x++) {
        int64_t fx256 = ((int64_t)crop_x0 << 8) + (((int64_t)x * 2 + 1) * crop_w * 128) / dst_w - 128;
        if (fx256 < 0) fx256 = 0;
        int sx0 = (int)(fx256 >> 8);
        int wx  = (int)(fx256 & 255);
        int sx1 = sx0 + 1;
        if (sx0 >= src_w) { sx0 = src_w - 1; sx1 = sx0; wx = 0; }
        else if (sx1 >= src_w) { sx1 = src_w - 1; }
        wr->yx0_map[x] = sx0;
        wr->yx1_map[x] = sx1;
        wr->ywx_map[x] = wx;

        int64_t fux256 = (fx256 >> 1) - 64;
        if (fux256 < 0) fux256 = 0;
        int ux0 = (int)(fux256 >> 8);
        int uwx = (int)(fux256 & 255);
        int ux1 = ux0 + 1;
        if (ux0 >= uv_w) { ux0 = uv_w - 1; ux1 = ux0; uwx = 0; }
        else if (ux1 >= uv_w) { ux1 = uv_w - 1; }
        wr->ux0_map[x] = ux0 << 1;
        wr->ux1_map[x] = ux1 << 1;
        wr->uwx_map[x] = uwx;
    }
}

static void convert_nv12_to_bgra(WmfReader *wr, const uint8_t *y_plane, const uint8_t *uv_plane, int32_t pitch, uint32_t *dst) {
    int sw = wr->src_width, sh = wr->src_height;
    int dw = wr->width, dh = wr->height;
    int cw = sw, ch = sh, x0 = 0, y0 = 0;
    if (sw * dh >= sh * dw) {
        cw = (int)(((int64_t)sh * dw) / dh);
        x0 = (sw - cw) / 2;
    } else {
        ch = (int)(((int64_t)sw * dh) / dw);
        y0 = (sh - ch) / 2;
    }
    int exact = (sw == dw && sh == dh && x0 == 0 && y0 == 0) ? 1 : 0;
    if (!exact) rebuild_coord_maps(wr, sw, dw, x0, cw);

    wr->conv_job.y_plane = y_plane;
    wr->conv_job.uv_plane = uv_plane;
    wr->conv_job.pitch = pitch;
    wr->conv_job.src_w = sw;
    wr->conv_job.src_h = sh;
    wr->conv_job.dst_w = dw;
    wr->conv_job.dst_h = dh;
    wr->conv_job.crop_x0 = x0;
    wr->conv_job.crop_y0 = y0;
    wr->conv_job.crop_w = cw;
    wr->conv_job.crop_h = ch;
    wr->conv_job.exact_1to1 = exact;
    wr->conv_job.dst = dst;
    wr->conv_job.lut = &s_luts[wr->color_lut_idx & 3];
    wr->conv_job.yx0_map = wr->yx0_map;
    wr->conv_job.yx1_map = wr->yx1_map;
    wr->conv_job.ywx_map = wr->ywx_map;
    wr->conv_job.ux0_map = wr->ux0_map;
    wr->conv_job.ux1_map = wr->ux1_map;
    wr->conv_job.uwx_map = wr->uwx_map;

    if (dw * dh >= 640 * 480 && wr->conv_threads[0] != NULL) {
        int strips = WMF_CONV_WORKERS + 1;
        for (int s = 0; s < strips; s++) {
            wr->conv_y0[s] = (dh * s) / strips;
            wr->conv_y1[s] = (dh * (s + 1)) / strips;
        }
        for (int i = 0; i < WMF_CONV_WORKERS; i++) {
            SetEvent(wr->conv_start_ev[i]);
        }
        nv12_convert_strip(&wr->conv_job, wr->conv_y0[WMF_CONV_WORKERS], wr->conv_y1[WMF_CONV_WORKERS]);
        WaitForMultipleObjects(WMF_CONV_WORKERS, wr->conv_done_ev, TRUE, INFINITE);
    } else {
        nv12_convert_strip(&wr->conv_job, 0, dh);
    }
}

static int detect_color_lut(IMFMediaType *pType, int w, int h) {
    UINT32 matrix = 0, range = 0;
    int is_601 = (w < 1280 && h < 720) ? 1 : 0;
    int is_full = 0;
    if (pType) {
        if (SUCCEEDED(IMFAttributes_GetUINT32((IMFAttributes*)pType, &MF_MT_YUV_MATRIX, &matrix))) {
            if (matrix == MFVideoTransferMatrix_BT601) is_601 = 1;
            else if (matrix == MFVideoTransferMatrix_BT709) is_601 = 0;
        }
        if (SUCCEEDED(IMFAttributes_GetUINT32((IMFAttributes*)pType, &MF_MT_VIDEO_NOMINAL_RANGE, &range))) {
            if (range == MFNominalRange_0_255) is_full = 1;
            else if (range == MFNominalRange_16_235) is_full = 0;
        }
    }
    return (is_full << 1) | is_601;
}

static HRESULT open_source_reader(const wchar_t *filepath, int req_w, int req_h, int use_nv12, int adv_proc, IMFSourceReader **out_reader, int *out_w, int *out_h, double *out_fps, int32_t *out_stride, int *out_lut_idx) {
    IMFAttributes* pAttributes = NULL;
    HRESULT hr = MFCreateAttributes(&pAttributes, 3);
    if (SUCCEEDED(hr)) {
        IMFAttributes_SetUINT32(pAttributes, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        if (adv_proc) {
            IMFAttributes_SetUINT32(pAttributes, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        }
    }

    IMFSourceReader* pReader = NULL;
    hr = MFCreateSourceReaderFromURL(filepath, pAttributes, &pReader);
    if (pAttributes) IMFAttributes_Release(pAttributes);
    if (FAILED(hr) || !pReader) return hr;

    IMFSourceReader_SetStreamSelection(pReader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    IMFSourceReader_SetStreamSelection(pReader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

    IMFMediaType* pOutputType = NULL;
    hr = MFCreateMediaType(&pOutputType);
    if (SUCCEEDED(hr)) {
        IMFMediaType_SetGUID(pOutputType, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(pOutputType, &MF_MT_SUBTYPE, use_nv12 ? &MFVideoFormat_NV12 : &MFVideoFormat_RGB32);
        if (!use_nv12 && req_w > 0 && req_h > 0) {
            UINT64 sz = (((UINT64)req_w) << 32) | ((UINT64)req_h);
            IMFAttributes_SetUINT64((IMFAttributes*)pOutputType, &MF_MT_FRAME_SIZE, sz);
        }
        hr = IMFSourceReader_SetCurrentMediaType(pReader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, pOutputType);
        IMFMediaType_Release(pOutputType);
    }
    if (FAILED(hr)) {
        IMFSourceReader_Release(pReader);
        return hr;
    }

    IMFMediaType* pCurType = NULL;
    UINT32 w = 0, h = 0, fps_num = 0, fps_den = 1;
    INT32 stride = 0;
    int lut_idx = 0;
    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(pReader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pCurType)) && pCurType) {
        UINT64 frame_size = 0;
        if (SUCCEEDED(IMFAttributes_GetUINT64((IMFAttributes*)pCurType, &MF_MT_FRAME_SIZE, &frame_size))) {
            w = (UINT32)(frame_size >> 32);
            h = (UINT32)frame_size;
        }
        UINT64 frame_rate = 0;
        if (SUCCEEDED(IMFAttributes_GetUINT64((IMFAttributes*)pCurType, &MF_MT_FRAME_RATE, &frame_rate))) {
            fps_num = (UINT32)(frame_rate >> 32);
            fps_den = (UINT32)frame_rate;
        }
        UINT32 stride_u = 0;
        if (SUCCEEDED(IMFAttributes_GetUINT32((IMFAttributes*)pCurType, &MF_MT_DEFAULT_STRIDE, &stride_u))) {
            stride = (INT32)stride_u;
        }
        lut_idx = detect_color_lut(pCurType, (int)w, (int)h);
        IMFMediaType_Release(pCurType);
    }

    if (out_w) *out_w = (int)w;
    if (out_h) *out_h = (int)h;
    if (out_fps) *out_fps = (fps_den > 0 && fps_num > 0) ? ((double)fps_num / (double)fps_den) : 30.0;
    if (out_stride) *out_stride = stride;
    if (out_lut_idx) *out_lut_idx = lut_idx;
    *out_reader = pReader;
    return S_OK;
}

static DWORD WINAPI wmf_reader_worker(LPVOID param) {
    WmfReader* wr = (WmfReader*)param;
    if (!wr) return 0;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);

    IMFSourceReader* pReader = NULL;
    int sw = 0, sh = 0, lut_idx = 0;
    double fps = 30.0;
    int32_t stride = 0;
    HRESULT hr = open_source_reader(wr->filepath, wr->width, wr->height, wr->use_nv12, wr->use_nv12 ? 0 : 1,
                                    &pReader, &sw, &sh, &fps, &stride, &lut_idx);
    if (FAILED(hr) || !pReader) {
        EnterCriticalSection(&wr->cs);
        wr->eof = 1;
        WakeConditionVariable(&wr->cv_not_empty);
        LeaveCriticalSection(&wr->cs);
        CoUninitialize();
        return 0;
    }

    if (wr->use_nv12) {
        if (sw > 0 && sh > 0) {
            wr->src_width = sw;
            wr->src_height = sh;
        }
        wr->src_stride = (stride > 0) ? stride : wr->src_width;
        wr->color_lut_idx = lut_idx;
        if (wr->conv_threads[0] == NULL) init_conv_pool(wr);
    }

    int src_m = (wr->fps > 1.0) ? (int)(wr->fps * 1000.0) : 30000;
    int out_m = (wr->fps_cap > 0) ? (wr->fps_cap * 1000) : src_m;
    if (out_m > src_m) out_m = src_m;
    int acc = src_m - out_m;

    while (wr->running) {
        DWORD streamIndex = 0, flags = 0;
        LONGLONG llTimestamp = 0;
        IMFSample* pSample = NULL;

        hr = IMFSourceReader_ReadSample(pReader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                        &streamIndex, &flags, &llTimestamp, &pSample);
        if (FAILED(hr)) {
            EnterCriticalSection(&wr->cs);
            wr->eof = 1;
            WakeConditionVariable(&wr->cv_not_empty);
            LeaveCriticalSection(&wr->cs);
            break;
        }

        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            IMFMediaType *pCurType = NULL;
            if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(pReader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pCurType)) && pCurType) {
                UINT64 fsz = 0;
                if (SUCCEEDED(IMFAttributes_GetUINT64((IMFAttributes*)pCurType, &MF_MT_FRAME_SIZE, &fsz))) {
                    wr->src_width = (int)(fsz >> 32);
                    wr->src_height = (int)(uint32_t)fsz;
                    free_coord_maps(wr);
                }
                UINT32 stu = 0;
                if (SUCCEEDED(IMFAttributes_GetUINT32((IMFAttributes*)pCurType, &MF_MT_DEFAULT_STRIDE, &stu)) && (INT32)stu > 0) {
                    wr->src_stride = (INT32)stu;
                }
                wr->color_lut_idx = detect_color_lut(pCurType, wr->src_width, wr->src_height);
                IMFMediaType_Release(pCurType);
            }
        }

        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) && wr->once) {
            EnterCriticalSection(&wr->cs);
            wr->ended_ok = 1;
            wr->eof = 1;
            WakeConditionVariable(&wr->cv_not_empty);
            LeaveCriticalSection(&wr->cs);
            if (pSample) IMFSample_Release(pSample);
            break;
        }

        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            PROPVARIANT var;
            PropVariantInit(&var);
            var.vt = VT_I8;
            var.hVal.QuadPart = 0;
            IMFSourceReader_SetCurrentPosition(pReader, &kGuidNull, &var);
            PropVariantClear(&var);
            if (pSample) IMFSample_Release(pSample);
            continue;
        }

        if (!pSample) continue;

        if (wr->fps_cap > 0) {
            acc += out_m;
            if (acc < src_m) {
                IMFSample_Release(pSample);
                continue;
            }
            acc -= src_m;
        }

        EnterCriticalSection(&wr->cs);
        while (wr->running && (wr->free_count == 0 || wr->count >= wr->queue_capacity)) {
            SleepConditionVariableCS(&wr->cv_not_full, &wr->cs, 40);
        }
        if (!wr->running) {
            LeaveCriticalSection(&wr->cs);
            IMFSample_Release(pSample);
            break;
        }
        uint8_t* write_buf = wr->free_pool[--wr->free_count];
        LeaveCriticalSection(&wr->cs);

        int got_frame = 0;
        if (wr->use_nv12) {
            IMFMediaBuffer* pBuffer = NULL;
            DWORD buf_count = 0;
            IMFSample_GetBufferCount(pSample, &buf_count);
            if (buf_count == 1) {
                hr = IMFSample_GetBufferByIndex(pSample, 0, &pBuffer);
            } else {
                hr = IMFSample_ConvertToContiguousBuffer(pSample, &pBuffer);
            }
            if (SUCCEEDED(hr) && pBuffer) {
                IMF2DBuffer* p2d = NULL;
                if (SUCCEEDED(IMFMediaBuffer_QueryInterface(pBuffer, &IID_IMF2DBuffer, (void**)&p2d)) && p2d) {
                    BYTE* pScan0 = NULL;
                    LONG lPitch = 0;
                    if (SUCCEEDED(IMF2DBuffer_Lock2D(p2d, &pScan0, &lPitch)) && pScan0 && lPitch > 0) {
                        const uint8_t *y_p = pScan0;
                        const uint8_t *uv_p = pScan0 + (int64_t)lPitch * wr->src_height;
                        convert_nv12_to_bgra(wr, y_p, uv_p, lPitch, (uint32_t*)write_buf);
                        IMF2DBuffer_Unlock2D(p2d);
                        got_frame = 1;
                    }
                    IMF2DBuffer_Release(p2d);
                }
                if (!got_frame) {
                    BYTE* pData = NULL;
                    DWORD cbCurrent = 0, cbMax = 0;
                    if (SUCCEEDED(IMFMediaBuffer_Lock(pBuffer, &pData, &cbMax, &cbCurrent)) && pData) {
                        int32_t pitch = wr->src_stride > 0 ? wr->src_stride : wr->src_width;
                        size_t expected = (size_t)pitch * (size_t)wr->src_height * 3 / 2;
                        if (cbCurrent < expected && wr->src_height > 0) {
                            pitch = (int32_t)((cbCurrent * 2) / (3 * (size_t)wr->src_height));
                        }
                        const uint8_t *y_p = pData;
                        const uint8_t *uv_p = pData + (int64_t)pitch * wr->src_height;
                        convert_nv12_to_bgra(wr, y_p, uv_p, pitch, (uint32_t*)write_buf);
                        IMFMediaBuffer_Unlock(pBuffer);
                        got_frame = 1;
                    }
                }
                IMFMediaBuffer_Release(pBuffer);
            }
        } else {
            IMFMediaBuffer* pBuffer = NULL;
            hr = IMFSample_ConvertToContiguousBuffer(pSample, &pBuffer);
            if (SUCCEEDED(hr) && pBuffer) {
                BYTE* pData = NULL;
                DWORD cbCurrent = 0, cbMax = 0;
                hr = IMFMediaBuffer_Lock(pBuffer, &pData, &cbMax, &cbCurrent);
                if (SUCCEEDED(hr)) {
                    size_t bytes_to_copy = cbCurrent < wr->frame_bytes ? cbCurrent : wr->frame_bytes;
                    memcpy(write_buf, pData, bytes_to_copy);
                    IMFMediaBuffer_Unlock(pBuffer);
                    got_frame = 1;
                }
                IMFMediaBuffer_Release(pBuffer);
            }
        }
        IMFSample_Release(pSample);

        EnterCriticalSection(&wr->cs);
        if (got_frame && wr->running) {
            wr->queue[wr->tail] = write_buf;
            wr->tail = (wr->tail + 1) % wr->queue_capacity;
            wr->count++;
            wr->frame_count++;
            WakeConditionVariable(&wr->cv_not_empty);
        } else {
            if (wr->free_count < wr->total_buffers) {
                wr->free_pool[wr->free_count++] = write_buf;
            }
        }
        LeaveCriticalSection(&wr->cs);
    }

    destroy_conv_pool(wr);
    IMFSourceReader_Release(pReader);
    CoUninitialize();
    return 0;
}

WmfReader* wmf_reader_create(const char* filepath, int target_w, int target_h) {
    if (!filepath || !filepath[0]) return NULL;

    wmf_system_retain();

    WmfReader* wr = (WmfReader*)calloc(1, sizeof(WmfReader));
    if (!wr) {
        wmf_system_release();
        return NULL;
    }

    MultiByteToWideChar(CP_UTF8, 0, filepath, -1, wr->filepath, MAX_PATH);

    IMFSourceReader* pProbe = NULL;
    int sw = 0, sh = 0, lut_idx = 0;
    double fps = 30.0;
    int32_t stride = 0;
    int use_nv12 = 1;
    HRESULT hr = open_source_reader(wr->filepath, target_w, target_h, 1, 0, &pProbe, &sw, &sh, &fps, &stride, &lut_idx);
    if (FAILED(hr) || !pProbe) {
        use_nv12 = 0;
        hr = open_source_reader(wr->filepath, target_w, target_h, 0, 1, &pProbe, &sw, &sh, &fps, &stride, &lut_idx);
    }
    if (FAILED(hr) || !pProbe) {
        free(wr);
        wmf_system_release();
        return NULL;
    }
    IMFSourceReader_Release(pProbe);

    wr->use_nv12 = use_nv12;
    wr->color_lut_idx = lut_idx;
    wr->src_width = sw > 0 ? sw : (target_w > 0 ? target_w : 1280);
    wr->src_height = sh > 0 ? sh : (target_h > 0 ? target_h : 720);
    wr->src_stride = (stride > 0) ? stride : wr->src_width;

    if (use_nv12) {
        wr->width  = (target_w > 0) ? target_w : wr->src_width;
        wr->height = (target_h > 0) ? target_h : wr->src_height;
        wr->bottom_up = 0;
    } else {
        wr->width  = (sw > 0) ? sw : ((target_w > 0) ? target_w : 1280);
        wr->height = (sh > 0) ? sh : ((target_h > 0) ? target_h : 720);
        wr->bottom_up = (stride < 0) ? 1 : 0;
    }

    wr->fps = fps;
    wr->frame_bytes = (size_t)wr->width * (size_t)wr->height * 4;

    int min_bufs = (wr->frame_bytes > 12 * 1024 * 1024) ? 4 : MIN_TOTAL_BUFFERS;
    int total_bufs = (int)(MAX_RING_BUFFER_BYTES / wr->frame_bytes);
    if (total_bufs > (MAX_QUEUE_CAPACITY + 2)) total_bufs = MAX_QUEUE_CAPACITY + 2;
    if (total_bufs < min_bufs) total_bufs = min_bufs;

    wr->total_buffers = total_bufs;
    wr->queue_capacity = (total_bufs > 2) ? (total_bufs - 2) : 2;
    if (wr->queue_capacity < 2) wr->queue_capacity = 2;
    wr->watermark = (wr->queue_capacity >= 4) ? 2 : 1;

    wr->all_buffers = (uint8_t**)calloc(wr->total_buffers, sizeof(uint8_t*));
    wr->free_pool = (uint8_t**)calloc(wr->total_buffers, sizeof(uint8_t*));
    wr->queue = (uint8_t**)calloc(wr->queue_capacity, sizeof(uint8_t*));

    if (!wr->all_buffers || !wr->free_pool || !wr->queue) {
        wmf_reader_destroy(wr);
        return NULL;
    }

    for (int i = 0; i < wr->total_buffers; i++) {
        wr->all_buffers[i] = (uint8_t*)malloc(wr->frame_bytes);
        if (!wr->all_buffers[i]) {
            wmf_reader_destroy(wr);
            return NULL;
        }
        memset(wr->all_buffers[i], 0, wr->frame_bytes);
    }

    wr->free_count = 0;
    for (int i = 0; i < wr->total_buffers; i++) {
        wr->free_pool[wr->free_count++] = wr->all_buffers[i];
    }

    InitializeCriticalSection(&wr->cs);
    wr->cs_ready = 1;
    InitializeConditionVariable(&wr->cv_not_full);
    InitializeConditionVariable(&wr->cv_not_empty);
    wr->running = 1;
    wr->eof = 0;
    wr->init_ok = 1;

    return wr;
}

void wmf_reader_start(WmfReader* wr) {
    if (!wr || wr->hThread) return;
    wr->hThread = CreateThread(NULL, 0, wmf_reader_worker, wr, 0, NULL);
    if (wr->hThread) {
        SetThreadPriority(wr->hThread, THREAD_PRIORITY_HIGHEST);
    }
}

static int pop_frame_locked(WmfReader* wr, uint8_t** inout_frame) {
    if (!wr->started) {
        if (wr->count >= wr->watermark || wr->eof) {
            wr->started = 1;
        } else {
            return 0;
        }
    }
    if (wr->count > 0) {
        uint8_t* ready = wr->queue[wr->head];
        wr->head = (wr->head + 1) % wr->queue_capacity;
        wr->count--;

        if (*inout_frame != NULL && *inout_frame != ready) {
            int is_owned = 0;
            for (int i = 0; i < wr->total_buffers; i++) {
                if (wr->all_buffers[i] == *inout_frame) {
                    is_owned = 1;
                    break;
                }
            }
            if (is_owned && wr->free_count < wr->total_buffers) {
                wr->free_pool[wr->free_count++] = *inout_frame;
            }
        }
        *inout_frame = ready;
        WakeConditionVariable(&wr->cv_not_full);
        return 1;
    }
    return 0;
}

int wmf_reader_get_frame(WmfReader* wr, uint8_t** inout_frame) {
    if (!wr || !inout_frame) return 0;
    EnterCriticalSection(&wr->cs);
    int ok = pop_frame_locked(wr, inout_frame);
    LeaveCriticalSection(&wr->cs);
    return ok;
}

int wmf_reader_wait_frame(WmfReader* wr, uint8_t** inout_frame, int timeout_ms) {
    if (!wr || !inout_frame) return 0;
    EnterCriticalSection(&wr->cs);
    int ok = pop_frame_locked(wr, inout_frame);
    if (!ok && !wr->eof && timeout_ms > 0) {
        SleepConditionVariableCS(&wr->cv_not_empty, &wr->cs, (DWORD)timeout_ms);
        ok = pop_frame_locked(wr, inout_frame);
    }
    LeaveCriticalSection(&wr->cs);
    return ok;
}

int wmf_reader_is_eof(WmfReader* wr) {
    return wr ? wr->eof : 1;
}

int wmf_reader_get_dimensions(WmfReader* wr, int* out_w, int* out_h) {
    if (!wr) return 0;
    if (out_w) *out_w = wr->width;
    if (out_h) *out_h = wr->height;
    return 1;
}

void wmf_reader_set_once(WmfReader* wr, int once) {
    if (wr) wr->once = once;
}

void wmf_reader_set_fps_cap(WmfReader* wr, int fps_cap) {
    if (wr) wr->fps_cap = fps_cap > 0 ? fps_cap : 0;
}

int wmf_reader_ended_ok(WmfReader* wr) {
    return wr ? wr->ended_ok : 0;
}

int wmf_reader_is_bottom_up(WmfReader* wr) {
    return wr ? wr->bottom_up : 0;
}

double wmf_reader_get_fps(WmfReader* wr) {
    return wr ? wr->fps : 30.0;
}

void wmf_reader_destroy(WmfReader* wr) {
    if (!wr) return;

    if (wr->cs_ready) {
        EnterCriticalSection(&wr->cs);
        wr->running = 0;
        WakeConditionVariable(&wr->cv_not_full);
        WakeConditionVariable(&wr->cv_not_empty);
        LeaveCriticalSection(&wr->cs);
    }

    if (wr->hThread) {
        WaitForSingleObject(wr->hThread, 2000);
        CloseHandle(wr->hThread);
        wr->hThread = NULL;
    }

    if (wr->cs_ready) DeleteCriticalSection(&wr->cs);

    free_coord_maps(wr);

    if (wr->all_buffers) {
        for (int i = 0; i < wr->total_buffers; i++) {
            if (wr->all_buffers[i]) {
                free(wr->all_buffers[i]);
                wr->all_buffers[i] = NULL;
            }
        }
        free(wr->all_buffers);
        wr->all_buffers = NULL;
    }

    if (wr->free_pool) { free(wr->free_pool); wr->free_pool = NULL; }
    if (wr->queue) { free(wr->queue); wr->queue = NULL; }

    free(wr);
    wmf_system_release();
}
