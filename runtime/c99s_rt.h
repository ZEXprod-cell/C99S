#ifndef C99S_RT_H
#define C99S_RT_H
#include <stdint.h>
void c99s_println_str(const char *s);
void c99s_println_i32(int32_t x);
void c99s_print_str(const char *s);
void c99s_print_i32(int32_t x);
void c99s_panic_str(const char *msg);
void c99s_panic_i32(int32_t code);
#include <stddef.h>
size_t c99s_gc_mark(void);
void c99s_gc_release(size_t mark);
void *c99s_gc_new(size_t size,const void *initial_value);
#include <setjmp.h>
typedef struct C99STryFrame { jmp_buf env; struct C99STryFrame *previous; const char *message; int32_t code; size_t gc_mark; } C99STryFrame;
void c99s_try_push(C99STryFrame *frame);
void c99s_try_pop(C99STryFrame *frame);
#define c99s_try_setjmp(frame) (c99s_try_push(&(frame)), setjmp((frame).env))

/* C99S Windowing & Multimedia Runtime Extensions */
void c99s_win_open(const char* title, int32_t width, int32_t height, int32_t scale);
int32_t c99s_win_poll(void);
void c99s_win_present(const uint32_t* pixels);
int32_t c99s_win_key(int32_t vk);
void c99s_win_title(const char* title);
void c99s_audio_beep(int32_t freq, int32_t ms);
uint32_t c99s_time_ms(void);
void c99s_sleep(int32_t ms);
void c99s_save_bmp(const char* filename, const uint32_t* pixels, int32_t width, int32_t height);

#endif
