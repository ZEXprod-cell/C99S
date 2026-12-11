#ifndef WMF_READER_H
#define WMF_READER_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WmfReader WmfReader;

WmfReader* wmf_reader_create(const char* filepath, int target_w, int target_h);
void wmf_reader_start(WmfReader* wr);
int wmf_reader_get_frame(WmfReader* wr, uint8_t** inout_frame);
int wmf_reader_wait_frame(WmfReader* wr, uint8_t** inout_frame, int timeout_ms);
int wmf_reader_is_eof(WmfReader* wr);
void wmf_reader_destroy(WmfReader* wr);

int wmf_reader_get_dimensions(WmfReader* wr, int* out_w, int* out_h);
double wmf_reader_get_fps(WmfReader* wr);
void wmf_reader_set_once(WmfReader* wr, int once);     /* call BEFORE wmf_reader_start: stop at end of clip */
void wmf_reader_set_fps_cap(WmfReader* wr, int fps_cap); /* skip NV12->RGB conversion on dropped frames */
int wmf_reader_ended_ok(WmfReader* wr);                /* 1 if eof was a clean end of clip */
int wmf_reader_is_bottom_up(WmfReader* wr);            /* 1 if MF reports a negative stride for the RGB32 output */

#ifdef __cplusplus
}
#endif

#endif // WMF_READER_H
