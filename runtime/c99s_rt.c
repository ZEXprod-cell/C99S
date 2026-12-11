#include "c99s_rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct C99SGcNode { void *ptr; size_t serial; struct C99SGcNode *next; } C99SGcNode;
static C99SGcNode *c99s_gc_head;
static size_t c99s_gc_serial;
static C99STryFrame *c99s_try_top;
void c99s_try_push(C99STryFrame*frame){frame->previous=c99s_try_top;frame->message=NULL;frame->code=0;frame->gc_mark=c99s_gc_mark();c99s_try_top=frame;}
void c99s_try_pop(C99STryFrame*frame){if(c99s_try_top==frame)c99s_try_top=frame->previous;}
void c99s_println_str(const char*s){printf("%s\n",s?s:"(null)");}
void c99s_println_i32(int32_t x){printf("%d\n",(int)x);}
void c99s_print_str(const char*s){printf("%s",s?s:"(null)");}
void c99s_print_i32(int32_t x){printf("%d",(int)x);}
void c99s_panic_str(const char*msg){if(c99s_try_top){c99s_try_top->message=msg;c99s_try_top->code=1;c99s_gc_release(c99s_try_top->gc_mark);longjmp(c99s_try_top->env,1);}fprintf(stderr,"%s\n",msg?msg:"panic");exit(1);}
void c99s_panic_i32(int32_t code){if(c99s_try_top){c99s_try_top->message=NULL;c99s_try_top->code=code;c99s_gc_release(c99s_try_top->gc_mark);longjmp(c99s_try_top->env,1);}exit((int)code);}
size_t c99s_gc_mark(void){return c99s_gc_serial;}
void c99s_gc_release(size_t mark){while(c99s_gc_head&&c99s_gc_head->serial>mark){C99SGcNode*n=c99s_gc_head;c99s_gc_head=n->next;free(n->ptr);free(n);}}
void*c99s_gc_new(size_t size,const void*initial_value){void*p=calloc(1,size?size:1);C99SGcNode*n;if(!p)return NULL;if(initial_value&&size)memcpy(p,initial_value,size);n=(C99SGcNode*)malloc(sizeof(*n));if(!n){free(p);return NULL;}n->ptr=p;n->serial=++c99s_gc_serial;n->next=c99s_gc_head;c99s_gc_head=n;return p;}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static HWND s_rt_hwnd = NULL;
static HDC s_rt_hdc = NULL;
static BITMAPINFO s_rt_bmi;
static int s_rt_w = 0, s_rt_h = 0, s_rt_scale = 1;

static LRESULT CALLBACK rt_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DESTROY || msg == WM_CLOSE) {
        PostQuitMessage(0);
        s_rt_hwnd = NULL;
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

void c99s_win_open(const char* title, int32_t width, int32_t height, int32_t scale) {
    WNDCLASSEXA wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = rt_wnd_proc;
    wc.lpszClassName = "C99S_DoomWindow";
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    RegisterClassExA(&wc);

    s_rt_w = width;
    s_rt_h = height;
    s_rt_scale = scale > 0 ? scale : 1;

    RECT rc = {0, 0, width * s_rt_scale, height * s_rt_scale};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

    s_rt_hwnd = CreateWindowExA(0, "C99S_DoomWindow", title ? title : "C99S Game",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        NULL, NULL, NULL, NULL);

    s_rt_hdc = GetDC(s_rt_hwnd);

    memset(&s_rt_bmi, 0, sizeof(s_rt_bmi));
    s_rt_bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    s_rt_bmi.bmiHeader.biWidth = width;
    s_rt_bmi.bmiHeader.biHeight = -height;
    s_rt_bmi.bmiHeader.biPlanes = 1;
    s_rt_bmi.bmiHeader.biBitCount = 32;
    s_rt_bmi.bmiHeader.biCompression = BI_RGB;
}

int32_t c99s_win_poll(void) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return 0;
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return s_rt_hwnd != NULL ? 1 : 0;
}

void c99s_win_present(const uint32_t* pixels) {
    if (!s_rt_hwnd || !s_rt_hdc || !pixels) return;
    RECT rc;
    GetClientRect(s_rt_hwnd, &rc);
    int dest_w = rc.right - rc.left;
    int dest_h = rc.bottom - rc.top;
    StretchDIBits(s_rt_hdc, 0, 0, dest_w, dest_h, 0, 0, s_rt_w, s_rt_h, pixels, &s_rt_bmi, DIB_RGB_COLORS, SRCCOPY);
}

int32_t c99s_win_key(int32_t vk) {
    return (GetAsyncKeyState(vk) & 0x8000) ? 1 : 0;
}

void c99s_win_title(const char* title) {
    if (s_rt_hwnd && title) {
        SetWindowTextA(s_rt_hwnd, title);
    }
}

static DWORD WINAPI rt_beep_thread(LPVOID param) {
    DWORD dw = (DWORD)(uintptr_t)param;
    int freq = (int)(dw & 0xFFFF);
    int ms = (int)((dw >> 16) & 0xFFFF);
    if (freq > 37 && freq < 32767 && ms > 0) {
        Beep(freq, ms);
    }
    return 0;
}

void c99s_audio_beep(int32_t freq, int32_t ms) {
    if (freq > 37 && freq < 32767 && ms > 0) {
        DWORD dw = (DWORD)((freq & 0xFFFF) | (((DWORD)ms & 0xFFFF) << 16));
        HANDLE h = CreateThread(NULL, 0, rt_beep_thread, (LPVOID)(uintptr_t)dw, 0, NULL);
        if (h) CloseHandle(h);
    }
}

uint32_t c99s_time_ms(void) {
    static LARGE_INTEGER freq;
    static int initialized = 0;
    if (!initialized) {
        QueryPerformanceFrequency(&freq);
        initialized = 1;
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (uint32_t)((now.QuadPart * 1000) / freq.QuadPart);
}

void c99s_sleep(int32_t ms) {
    if (ms > 0) {
        Sleep((DWORD)ms);
    }
}

void c99s_save_bmp(const char* filename, const uint32_t* pixels, int32_t width, int32_t height) {
    if (!filename || !pixels || width <= 0 || height <= 0) return;
    FILE* f = fopen(filename, "wb");
    if (!f) return;
    uint32_t row_bytes = width * 3;
    uint32_t pad = (4 - (row_bytes % 4)) % 4;
    uint32_t image_size = (row_bytes + pad) * height;
    uint32_t file_size = 54 + image_size;
    uint8_t header[54] = {
        'B','M',
        (uint8_t)(file_size & 0xFF), (uint8_t)((file_size >> 8) & 0xFF), (uint8_t)((file_size >> 16) & 0xFF), (uint8_t)((file_size >> 24) & 0xFF),
        0, 0, 0, 0,
        54, 0, 0, 0,
        40, 0, 0, 0,
        (uint8_t)(width & 0xFF), (uint8_t)((width >> 8) & 0xFF), (uint8_t)((width >> 16) & 0xFF), (uint8_t)((width >> 24) & 0xFF),
        (uint8_t)(height & 0xFF), (uint8_t)((height >> 8) & 0xFF), (uint8_t)((height >> 16) & 0xFF), (uint8_t)((height >> 24) & 0xFF),
        1, 0, 24, 0,
        0, 0, 0, 0,
        (uint8_t)(image_size & 0xFF), (uint8_t)((image_size >> 8) & 0xFF), (uint8_t)((image_size >> 16) & 0xFF), (uint8_t)((image_size >> 24) & 0xFF),
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    fwrite(header, 1, 54, f);
    uint8_t pad_bytes[4] = {0};
    for (int y = height - 1; y >= 0; y--) {
        for (int x = 0; x < width; x++) {
            uint32_t c = pixels[y * width + x];
            uint8_t bgr[3] = { (uint8_t)(c & 0xFF), (uint8_t)((c >> 8) & 0xFF), (uint8_t)((c >> 16) & 0xFF) };
            fwrite(bgr, 1, 3, f);
        }
        if (pad > 0) fwrite(pad_bytes, 1, pad, f);
    }
    fclose(f);
}
#else
void c99s_win_open(const char* title, int32_t width, int32_t height, int32_t scale) { (void)title;(void)width;(void)height;(void)scale; }
int32_t c99s_win_poll(void) { return 0; }
void c99s_win_present(const uint32_t* pixels) { (void)pixels; }
int32_t c99s_win_key(int32_t vk) { (void)vk; return 0; }
void c99s_win_title(const char* title) { (void)title; }
void c99s_audio_beep(int32_t freq, int32_t ms) { (void)freq; (void)ms; }
uint32_t c99s_time_ms(void) { return 0; }
void c99s_sleep(int32_t ms) { (void)ms; }
#endif

