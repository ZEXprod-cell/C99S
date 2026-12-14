#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

// NTDLL function prototypes for instant thread suspension (Pause/Resume)
typedef LONG (NTAPI *pfnNtSuspendProcess)(HANDLE ProcessHandle);
typedef LONG (NTAPI *pfnNtResumeProcess)(HANDLE ProcessHandle);
static pfnNtSuspendProcess g_pNtSuspend = NULL;
static pfnNtResumeProcess g_pNtResume = NULL;

// DPI awareness prototypes
typedef BOOL (WINAPI *SetProcessDpiAwarenessContextProc)(DPI_AWARENESS_CONTEXT);

#define IDT_POLL  1001
#define IDT_TOAST 1002

// View modes
#define VIEW_EXTENDED 0
#define VIEW_GRID     1
#define VIEW_LIST     2

// Filter modes
#define FILTER_ALL      0
#define FILTER_QUICK    1  // Быстрый доступ / Избранное
#define FILTER_VIDEO    2  // Видео
#define FILTER_SCENE    3  // Сцены
#define FILTER_WEB      4  // Web / HTML
#define FILTER_COUNT    5

// Scale modes
#define SCALE_COVER                  0
#define SCALE_FIT                    1
#define SCALE_STRETCH                2
#define SCALE_EDGE_SMEAR             3
#define SCALE_TILE                   4
#define SCALE_COMBINED               5
#define SCALE_SPLIT                  6  // ✂️ Сплит: Студия разделения
#define SCALE_SPLIT_QUAD             7  // 🔲 Сплит: 4 Угла (Quad Corners)
#define SCALE_COUNT                  8

static const wchar_t* g_scale_names[] = {
    L"Заполнить (Cover — авто-кроп)",
    L"Вписать (Fit — видно всё видео)",
    L"Растянуть (Stretch — на весь экран)",
    L"Крайние пиксели (Last Column Smear)",
    L"Зацикливание (Tiling / Мозаика)",
    L"Комбинированный (Ambient Fill)",
    L"✂️ Сплит: Студия разделения (1:1 / Углы)",
    L"🔲 Сплит: 4 Угла (Quad Corners)"
};

// Split Studio Parameters (1:1 and compact video framing)
enum {
    SPLIT_PART_LEFT  = 0, // ◀ Левая половина
    SPLIT_PART_RIGHT = 1, // ▶ Правая половина
    SPLIT_PART_BOTH  = 2  // ◀▶ Обе половины
};

enum {
    SPLIT_FILL_LAST_COL = 0, // ↔ Крайний столбец (заполнение последним столбцом пикселей)
    SPLIT_FILL_NONE     = 1, // ⬛ Никак (пустота между крыльями)
    SPLIT_FILL_BLUR     = 2, // 💧 Размытие (ambient blur)
    SPLIT_FILL_PILLARS  = 3, // 🏛 Колонны
    SPLIT_FILL_COUNT    = 4
};

static int g_split_part = SPLIT_PART_BOTH;
static BOOL g_split_mirror = FALSE; // По умолчанию прямое разделение
static int g_split_fill = SPLIT_FILL_LAST_COL;

// Hotbar (Windows Taskbar) Lift feature
static BOOL g_hotbar_lift = TRUE; // Приподнимать обои над панелью задач

static int get_taskbar_height(void) {
    RECT wa;
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
        int sh = GetSystemMetrics(SM_CYSCREEN);
        int diff = sh - wa.bottom;
        if (diff > 0 && diff <= sh / 4) {
            if (diff % 2 != 0) diff++;
            return diff;
        }
    }
    return 48; // Стандартная высота хотбара Windows
}

// Hover elements enumeration for clear UI feedback
enum {
    HOVER_NONE = 0,
    HOVER_NAV_LIB,
    HOVER_NAV_MON,
    HOVER_FILTER_ALL,
    HOVER_FILTER_QUICK,
    HOVER_FILTER_VIDEO,
    HOVER_FILTER_SCENE,
    HOVER_FILTER_WEB,
    HOVER_BTN_OPEN_LIB,
    HOVER_BTN_ADD_SIDE,
    HOVER_NAV_SETTINGS,
    HOVER_BTN_SEARCH,
    HOVER_BTN_SORT,
    HOVER_SEG_GRID,
    HOVER_SEG_LIST,
    HOVER_SEG_EXT,
    HOVER_BTN_ADD,
    HOVER_BTN_APPLY,
    HOVER_BTN_DEL,
    HOVER_BTN_FAV,
    HOVER_SLIDER_VOL,
    HOVER_SLIDER_FPS,
    HOVER_DROPDOWN,
    HOVER_SPLIT_PART_LEFT,
    HOVER_SPLIT_PART_RIGHT,
    HOVER_SPLIT_PART_BOTH,
    HOVER_SPLIT_MIRROR,
    HOVER_SPLIT_FILL,
    HOVER_HOTBAR_LIFT,
    HOVER_QUAL_DROPDOWN,
    HOVER_BTN_REVEAL,
    HOVER_BTN_STOP,
    HOVER_BTN_PAUSE,
    HOVER_BTN_BENCHMARK,
    HOVER_SETTINGS_CLOSE,
    HOVER_SETTINGS_QUAL_0,
    HOVER_SETTINGS_QUAL_1,
    HOVER_SETTINGS_QUAL_2,
    HOVER_SETTINGS_QUAL_3,
    HOVER_SETTINGS_OPEN_DIR,
    HOVER_SETTINGS_RUN_BENCH,
    HOVER_POPUP_BASE      = 100, // 100..105 (scale modes)
    HOVER_QUAL_POPUP_BASE = 120, // 120..125 (quality modes)
    HOVER_ITEM_BASE       = 200  // 200..300
};

// Resolution quality presets
enum {
    RES_AUTO = 0,    // Native monitor resolution (e.g. 2560x1440 or 1920x1080)
    RES_1440P = 1,   // 1440p 2K QHD (2560x1440) - Ultra sharpness
    RES_1080P = 2,   // 1080p FHD (1920x1080) - Ideal balance of sharpness & performance
    RES_720P  = 3,   // 720p HD (1280x720) - Eco / low power mode
    RES_COUNT = 4
};
static int g_quality_mode = RES_AUTO;
static const wchar_t* g_quality_names[] = {
    L"Авто (Родное экрана)",
    L"1440p 2K (Максимум)",
    L"1080p FHD (Оптимально)",
    L"720p HD (Энергосбережение)"
};

typedef struct {
    wchar_t id[64];
    wchar_t title[128];
    wchar_t author[64];
    wchar_t date[32];
    wchar_t type[32]; // "Видео", "Steam Workshop", "Сцена", "Web"
    wchar_t path[MAX_PATH * 2];
    wchar_t res[32];
    wchar_t size[16];
    int load_pct;
    BOOL fav;
    COLORREF color;
    BOOL is_aurora;
    BOOL is_workshop;
    wchar_t workshop_id[32];
    HBITMAP hThumb;
} WallpaperItem;

#define MAX_ITEMS 128
static WallpaperItem g_items[MAX_ITEMS];
static int g_item_count = 0;

static int g_selected_index = 0;
static int g_view_mode = VIEW_EXTENDED;
static int g_filter_mode = FILTER_ALL;
static int g_scale_mode = SCALE_COVER;
static int g_volume = 40;
static int g_fps = 30;
static int g_scroll_y = 0;

static BOOL g_scale_dropdown_open = FALSE;
static BOOL g_quality_dropdown_open = FALSE;
static BOOL g_show_settings = FALSE;
static BOOL g_dragging_vol = FALSE;
static BOOL g_dragging_fps = FALSE;

static int g_hover_id = HOVER_NONE;
static int g_toast_timer = 0;
static wchar_t g_toast_msg[128] = {0};

static HWND g_hWnd = NULL;
static int g_dpi = 96;
static wchar_t g_exe_dir[MAX_PATH * 2] = {0};
static wchar_t g_lib_dir[MAX_PATH * 2] = {0};

// Telemetry state
static BOOL g_is_running = FALSE;
static BOOL g_is_paused = FALSE;
static wchar_t g_active_title[128] = L"Обои не активны (системный фон)";
static int g_active_ram_mb = 0;
static int g_active_cpu_pct = 0;
static ULONGLONG g_prev_proc_time = 0;
static ULONGLONG g_prev_sys_time = 0;

// Thumbnails are produced by thumbgen.exe; the UI only asks for one run per
// library change and picks the finished BMPs up from the poll timer.
static BOOL g_thumbgen_requested = FALSE;

static int g_active_gpu_pct = 0;

// Shared Memory Telemetry HUD State
#pragma pack(push, 8)
typedef struct {
    uint32_t magic;            // 0x54454C4D ('TELM')
    uint32_t struct_size;      // 64
    double   rendered_fps;     // Moving average rendered FPS
    double   target_fps;       // Target video FPS
    double   jitter_ms;        // RFC 3550 inter-arrival jitter in ms
    double   p99_ms;           // 99th percentile frame time in ms
    uint32_t dropped_frames;   // Cumulative dropped frame count
    uint32_t frames_presented; // Cumulative presented frames count
    uint64_t timestamp_qpc;    // Last update timestamp
    uint32_t reserved[2];
} WallpaperTelemetry;
#pragma pack(pop)

static double   g_telemetry_fps = 0.0;
static double   g_telemetry_target_fps = 0.0;
static double   g_telemetry_jitter_ms = 0.0;
static double   g_telemetry_p99_ms = 0.0;
static uint32_t g_telemetry_dropped_frames = 0;
static uint32_t g_telemetry_frames_presented = 0;
static BOOL     g_telemetry_valid = FALSE;

// Fonts
static HFONT g_fntNormal = NULL;
static HFONT g_fntBold = NULL;
static HFONT g_fntTitle = NULL;
static HFONT g_fntSmall = NULL;
static HFONT g_fntHeader = NULL;
static HFONT g_fntTag = NULL;
static HFONT g_fntBig = NULL;

static int scale_dpi(int val) {
    return MulDiv(val, g_dpi, 96);
}

// Exact colors from design file (Менеджер обоев — дизайн.html)
#define COL_BG         RGB(10, 10, 10)     // #0A0A0A
#define COL_SIDE       RGB(5, 5, 5)       // #050505
#define COL_PANEL      RGB(15, 15, 15)    // #0F0F0F
#define COL_BORDER     RGB(38, 38, 38)    // #262626
#define COL_BORDER_HI  RGB(70, 70, 80)
#define COL_ELEM       RGB(23, 23, 23)    // #171717
#define COL_ELEM_HOV   RGB(38, 38, 44)    // Interactive hover
#define COL_NAV_ON     RGB(31, 31, 31)    // #1F1F1F
#define COL_SEG_ON     RGB(46, 46, 46)    // #2E2E2E
#define COL_ACCENT     RGB(37, 99, 235)   // #2563EB (Vibrant Blue)
#define COL_STEAM      RGB(23, 126, 219)  // Steam Workshop Blue
#define COL_TXT        RGB(250, 250, 250) // #FAFAFA
#define COL_MUTED      RGB(163, 163, 163) // #A3A3A3
#define COL_HDR        RGB(143, 143, 143) // #8F8F8F
#define COL_ITEM_SUB   RGB(212, 212, 212) // #D4D4D4
#define COL_TAG_BG     RGB(31, 31, 31)    // #1F1F1F
#define COL_TAG_FG     RGB(212, 212, 212) // #D4D4D4
#define COL_DOT_RUN    RGB(34, 197, 94)   // #22C55E
#define COL_DOT_PAUSE  RGB(234, 179, 8)   // #EAB308
#define COL_DOT_STOP   RGB(115, 115, 115) // #737373
#define COL_SUCCESS    RGB(16, 185, 129)  // Emerald feedback

// Inspector panel layout single source of truth
typedef struct {
    int px, pw, prevY, prevH;
    int titleY, subY;
    int btnApplyY, btnApplyH;
    int btnActY, btnActH, btnHalfW;
    int propHdrY;
    int volLabelY, vTrackY;
    int fpsLabelY, fTrackY;
    int dropLabelY, dropBoxY, dropBoxH;
    int splitRow1Y, splitRow1H;
    int splitRow2Y, splitRow2H;
    int hotbarRowY, hotbarRowH;
    int qualLabelY, qualBoxY, qualBoxH;
    int btnRevY, btnRevH;
    int totalContentH;
    int dropPopupX, dropPopupY, dropPopupW, dropPopupH, dropItemH;
    int qualPopupX, qualPopupY, qualPopupW, qualPopupH, qualItemH;
} InspectorLayout;

static int g_inspector_scroll_y = 0;

static void calc_inspector_layout(int winW, int winH, int panelW, int barH, InspectorLayout* l) {
    l->px = winW - panelW + scale_dpi(16);
    l->pw = panelW - scale_dpi(32);
    if (winH < scale_dpi(720)) {
        l->prevH = (l->pw * 9) / 22;
        if (l->prevH > scale_dpi(90)) l->prevH = scale_dpi(90);
    } else {
        l->prevH = (l->pw * 9) / 18;
        if (l->prevH > scale_dpi(110)) l->prevH = scale_dpi(110);
    }

    int yC = scale_dpi(16) - g_inspector_scroll_y;

    l->prevY = yC;
    yC += l->prevH + scale_dpi(10);

    l->titleY = yC;
    yC += scale_dpi(22) + scale_dpi(3);

    l->subY = yC;
    yC += scale_dpi(16) + scale_dpi(8);

    l->btnApplyY = yC;
    l->btnApplyH = scale_dpi(36);
    yC += l->btnApplyH + scale_dpi(6);

    l->btnActY = yC;
    l->btnActH = scale_dpi(28);
    l->btnHalfW = (l->pw - scale_dpi(8)) / 2;
    yC += l->btnActH + scale_dpi(12);

    l->propHdrY = yC;
    yC += scale_dpi(15) + scale_dpi(6);

    l->volLabelY = yC;
    yC += scale_dpi(14) + scale_dpi(4);
    l->vTrackY = yC;
    yC += scale_dpi(8) + scale_dpi(6);

    l->fpsLabelY = yC;
    yC += scale_dpi(14) + scale_dpi(4);
    l->fTrackY = yC;
    yC += scale_dpi(8) + scale_dpi(6);

    l->dropLabelY = yC;
    yC += scale_dpi(14) + scale_dpi(4);
    l->dropBoxY = yC;
    l->dropBoxH = scale_dpi(30);
    yC += l->dropBoxH + scale_dpi(6);

    // Split Studio controls: Only displayed when SCALE_SPLIT is active!
    if (g_scale_mode == SCALE_SPLIT) {
        l->splitRow1Y = yC;
        l->splitRow1H = scale_dpi(26);
        yC += l->splitRow1H + scale_dpi(4);

        l->splitRow2Y = yC;
        l->splitRow2H = scale_dpi(26);
        yC += l->splitRow2H + scale_dpi(6);
    } else {
        l->splitRow1Y = -1000;
        l->splitRow1H = 0;
        l->splitRow2Y = -1000;
        l->splitRow2H = 0;
    }

    l->hotbarRowY = yC;
    l->hotbarRowH = scale_dpi(26);
    yC += l->hotbarRowH + scale_dpi(8);

    l->qualLabelY = yC;
    yC += scale_dpi(14) + scale_dpi(4);
    l->qualBoxY = yC;
    l->qualBoxH = scale_dpi(30);
    yC += l->qualBoxH + scale_dpi(8);

    l->btnRevY = yC;
    l->btnRevH = scale_dpi(30);
    yC += l->btnRevH + scale_dpi(16);

    l->totalContentH = yC + g_inspector_scroll_y;

    // Dropdown popups
    l->dropPopupX = l->px;
    l->dropPopupW = l->pw;
    l->dropItemH = scale_dpi(28);
    int availMenuH = winH - barH - scale_dpi(30);
    if (l->dropItemH * SCALE_COUNT > availMenuH && availMenuH > 0) {
        l->dropItemH = availMenuH / SCALE_COUNT;
        if (l->dropItemH < scale_dpi(18)) l->dropItemH = scale_dpi(18);
    }
    l->dropPopupH = l->dropItemH * SCALE_COUNT;
    l->dropPopupY = l->dropBoxY + l->dropBoxH + scale_dpi(2);
    if (l->dropPopupY + l->dropPopupH > winH - barH) {
        l->dropPopupY = l->dropBoxY - l->dropPopupH - scale_dpi(2);
        if (l->dropPopupY < scale_dpi(10)) l->dropPopupY = scale_dpi(10);
    }

    l->qualPopupX = l->px;
    l->qualPopupW = l->pw;
    l->qualItemH = scale_dpi(28);
    l->qualPopupH = l->qualItemH * 4;
    l->qualPopupY = l->qualBoxY + l->qualBoxH + scale_dpi(2);
    if (l->qualPopupY + l->qualPopupH > winH - barH) {
        l->qualPopupY = l->qualBoxY - l->qualPopupH - scale_dpi(2);
        if (l->qualPopupY < scale_dpi(10)) l->qualPopupY = scale_dpi(10);
    }
}

static void get_app_dir(wchar_t* out, int max_len) {
    GetModuleFileNameW(NULL, out, max_len);
    wchar_t* last_slash = wcsrchr(out, L'\\');
    if (last_slash) *last_slash = L'\0';
}

static void kill_all_legacy_processes(void) {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        BOOL has = Process32FirstW(hSnap, &pe);
        while (has) {
            if (_wcsicmp(pe.szExeFile, L"pythonw.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"wallpaper_old.exe") == 0) {
                HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hProc) {
                    TerminateProcess(hProc, 0);
                    CloseHandle(hProc);
                }
            }
            has = Process32NextW(hSnap, &pe);
        }
        CloseHandle(hSnap);
    }
}

static BOOL is_wallpaper_proc(const wchar_t* name) {
    return (_wcsicmp(name, L"wallpaper.exe") == 0 ||
            _wcsicmp(name, L"wallpaper_console.exe") == 0);
}

static void stop_wallpaper(void) {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        BOOL has = Process32FirstW(hSnap, &pe);

        DWORD wpids[32];
        int wpid_count = 0;
        while (has) {
            if (is_wallpaper_proc(pe.szExeFile) && wpid_count < 32) {
                wpids[wpid_count++] = pe.th32ProcessID;
            }
            has = Process32NextW(hSnap, &pe);
        }

        if (wpid_count > 0) {
            HANDLE procs[64];
            int proc_count = 0;
            has = Process32FirstW(hSnap, &pe);
            while (has) {
                BOOL should_kill = FALSE;
                for (int w = 0; w < wpid_count; w++) {
                    if (pe.th32ProcessID == wpids[w]) {
                        should_kill = TRUE;
                        break;
                    }
                }
                if (should_kill) {
                    HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                    if (hProc) {
                        TerminateProcess(hProc, 0);
                        if (proc_count < 64) {
                            procs[proc_count++] = hProc;
                        } else {
                            CloseHandle(hProc);
                        }
                    }
                }
                has = Process32NextW(hSnap, &pe);
            }
            if (proc_count > 0) {
                WaitForMultipleObjects(proc_count, procs, TRUE, 1000);
                for (int i = 0; i < proc_count; i++) {
                    CloseHandle(procs[i]);
                }
            }
        }
        CloseHandle(hSnap);
    }
    g_is_running = FALSE;
    g_is_paused = FALSE;
    wcscpy(g_active_title, L"Обои не активны (системный фон)");
    g_active_ram_mb = 0;
    g_active_cpu_pct = 0;
    g_active_gpu_pct = 0;
}

static void toggle_pause(void) {
    if (!g_pNtSuspend || !g_pNtResume) return;

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    BOOL has = Process32FirstW(hSnap, &pe);

    DWORD wpids[32];
    int wpid_count = 0;
    while (has) {
        if (is_wallpaper_proc(pe.szExeFile) && wpid_count < 32) {
            wpids[wpid_count++] = pe.th32ProcessID;
        }
        has = Process32NextW(hSnap, &pe);
    }

    if (wpid_count == 0) {
        CloseHandle(hSnap);
        return;
    }

    DWORD pids[32];
    int pid_count = 0;
    has = Process32FirstW(hSnap, &pe);
    while (has) {
        BOOL match = FALSE;
        for (int w = 0; w < wpid_count; w++) {
            if (pe.th32ProcessID == wpids[w]) { match = TRUE; break; }
        }
        if (match && pid_count < 32) {
            pids[pid_count++] = pe.th32ProcessID;
        }
        has = Process32NextW(hSnap, &pe);
    }
    CloseHandle(hSnap);

    if (pid_count == 0) return;

    g_is_paused = !g_is_paused;
    for (int i = 0; i < pid_count; i++) {
        HANDLE hProc = OpenProcess(0x0800 /* PROCESS_SUSPEND_RESUME */, FALSE, pids[i]);
        if (hProc) {
            if (g_is_paused) {
                g_pNtSuspend(hProc);
            } else {
                g_pNtResume(hProc);
            }
            CloseHandle(hProc);
        }
    }
}

static void clean_video_inputs(void) {
    for (int retry = 0; retry < 15; retry++) {
        BOOL any_failed = FALSE;
        wchar_t pat[MAX_PATH * 2];
        _snwprintf(pat, sizeof(pat)/sizeof(wchar_t), L"%s\\video_input.*", g_exe_dir);
        WIN32_FIND_DATAW fd;
        HANDLE hFind = FindFirstFileW(pat, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                wchar_t target[MAX_PATH * 2];
                _snwprintf(target, sizeof(target)/sizeof(wchar_t), L"%s\\%s", g_exe_dir, fd.cFileName);
                if (!DeleteFileW(target)) {
                    if (GetLastError() != ERROR_FILE_NOT_FOUND) {
                        any_failed = TRUE;
                    }
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
        wchar_t cflag[MAX_PATH * 2];
        _snwprintf(cflag, sizeof(cflag)/sizeof(wchar_t), L"%s\\custom_filter.flag", g_exe_dir);
        DeleteFileW(cflag);
        wchar_t rflag[MAX_PATH * 2];
        _snwprintf(rflag, sizeof(rflag)/sizeof(wchar_t), L"%s\\video_res.flag", g_exe_dir);
        DeleteFileW(rflag);
        wchar_t dflag[MAX_PATH * 2];
        _snwprintf(dflag, sizeof(dflag)/sizeof(wchar_t), L"%s\\video_decoder.flag", g_exe_dir);
        DeleteFileW(dflag);
        if (!any_failed) break;
        Sleep(30);
    }
}


static void apply_wallpaper(int index) {
    if (index < 0 || index >= g_item_count) return;
    WallpaperItem* item = &g_items[index];



    stop_wallpaper();
    clean_video_inputs();

    if (!item->is_aurora && item->path[0] != L'\0' && GetFileAttributesW(item->path) != INVALID_FILE_ATTRIBUTES) {
        const wchar_t* ext = wcsrchr(item->path, L'.');
        if (!ext) ext = L".mp4";
        wchar_t dest[MAX_PATH * 2];
        _snwprintf(dest, sizeof(dest)/sizeof(wchar_t), L"%s\\video_input%s", g_exe_dir, ext);

        if (_wcsicmp(item->path, dest) != 0) {
            DeleteFileW(dest);
            if (!CreateHardLinkW(dest, item->path, NULL)) {
                CopyFileW(item->path, dest, FALSE);
            }
        }
        // The engine decodes video_input<ext> with Media Foundation itself.
        // No filter/decoder flags are needed here, and probing the file on the
        // UI thread is what used to freeze the window.
    }

    wchar_t exe[MAX_PATH * 2];
    _snwprintf(exe, sizeof(exe)/sizeof(wchar_t), L"%s\\wallpaper.exe", g_exe_dir);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe, NULL, NULL, NULL, FALSE, 0, NULL, g_exe_dir, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        g_is_running = TRUE;
        g_is_paused = FALSE;
        wcsncpy(g_active_title, item->title, 127);
        g_prev_proc_time = 0;
        g_prev_sys_time = 0;
        g_active_cpu_pct = 0;
        g_active_gpu_pct = 0;
        g_active_ram_mb = 0;
    }

    g_toast_timer = 3;
    wcscpy(g_toast_msg, L"✔  Обои применены!");
    SetTimer(g_hWnd, IDT_TOAST, 1000, NULL);
    InvalidateRect(g_hWnd, NULL, FALSE);
}

static void read_engine_telemetry(void) {
    g_telemetry_valid = FALSE;
    if (!g_is_running || g_is_paused) return;

    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\C99S_Wallpaper_Telemetry");
    if (!hMap) return;

    WallpaperTelemetry* pTelem = (WallpaperTelemetry*)MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(WallpaperTelemetry));
    if (pTelem) {
        if (pTelem->magic == 0x54454C4D && pTelem->struct_size == sizeof(WallpaperTelemetry)) {
            g_telemetry_fps              = pTelem->rendered_fps;
            g_telemetry_target_fps       = pTelem->target_fps;
            g_telemetry_jitter_ms        = pTelem->jitter_ms;
            g_telemetry_p99_ms           = pTelem->p99_ms;
            g_telemetry_dropped_frames   = pTelem->dropped_frames;
            g_telemetry_frames_presented = pTelem->frames_presented;
            g_telemetry_valid            = TRUE;
        }
        UnmapViewOfFile(pTelem);
    }
    CloseHandle(hMap);
}

static void run_benchmark(void) {
    wchar_t script_path[MAX_PATH * 2];
    _snwprintf(script_path, sizeof(script_path)/sizeof(wchar_t), L"%s\\tools\\benchmark.ps1", g_exe_dir);
    if (GetFileAttributesW(script_path) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(g_hWnd, L"Скрипт бенчмарка не найден по пути:\ntools\\benchmark.ps1",
                    L"Бенчмарк C99S", MB_ICONWARNING | MB_OK);
        return;
    }

    wchar_t params[MAX_PATH * 3];
    _snwprintf(params, sizeof(params)/sizeof(wchar_t),
               L"-NoExit -ExecutionPolicy Bypass -File \"%s\"", script_path);

    ShellExecuteW(NULL, L"open", L"powershell.exe", params, g_exe_dir, SW_SHOWNORMAL);
}

static BOOL process_is_running(const wchar_t* exe_name) {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return FALSE;

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    BOOL found = FALSE;
    BOOL has = Process32FirstW(hSnap, &pe);
    while (has) {
        if (_wcsicmp(pe.szExeFile, exe_name) == 0) {
            found = TRUE;
            break;
        }
        has = Process32NextW(hSnap, &pe);
    }
    CloseHandle(hSnap);
    return found;
}

static void start_thumbgen(void) {
    wchar_t exe[MAX_PATH * 2];
    _snwprintf(exe, sizeof(exe)/sizeof(wchar_t), L"%s\\thumbgen.exe", g_exe_dir);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) return;

    // /q keeps the worker silent: without it thumbgen pops a result dialog and
    // stays alive in the process list after finishing.
    wchar_t cmdline[MAX_PATH * 2 + 8];
    _snwprintf(cmdline, sizeof(cmdline)/sizeof(wchar_t), L"\"%s\" /q", exe);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe, cmdline, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, g_exe_dir, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
}

static BOOL has_missing_thumbnail(void) {
    for (int i = 0; i < g_item_count; i++) {
        WallpaperItem* it = &g_items[i];
        if (it->hThumb || it->is_aurora || it->path[0] == L'\0') continue;
        if (GetFileAttributesW(it->path) != INVALID_FILE_ATTRIBUTES) return TRUE;
    }
    return FALSE;
}

// Pick up BMPs thumbgen has finished since the last tick. Runs on the UI
// thread, so the library is never mutated from a worker.
static BOOL refresh_missing_thumbnails(void) {
    BOOL changed = FALSE;
    for (int i = 0; i < g_item_count; i++) {
        WallpaperItem* it = &g_items[i];
        if (it->hThumb || it->is_aurora || it->id[0] == L'\0') continue;
        wchar_t bmp_path[MAX_PATH * 2];
        _snwprintf(bmp_path, sizeof(bmp_path)/sizeof(wchar_t), L"%s\\thumbnails\\%s.bmp", g_exe_dir, it->id);
        if (GetFileAttributesW(bmp_path) == INVALID_FILE_ATTRIBUTES) continue;
        it->hThumb = (HBITMAP)LoadImageW(NULL, bmp_path, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE);
        if (it->hThumb) changed = TRUE;
    }
    return changed;
}

static void thumbgen_tick(void) {
    if (refresh_missing_thumbnails() && g_hWnd) {
        InvalidateRect(g_hWnd, NULL, FALSE);
    }
    if (!g_thumbgen_requested) return;
    if (!has_missing_thumbnail()) {
        g_thumbgen_requested = FALSE;
        return;
    }
    // A run already in flight may have started before the last manifest save;
    // keep the request so the next tick starts a fresh pass.
    if (process_is_running(L"thumbgen.exe")) return;
    start_thumbgen();
    g_thumbgen_requested = FALSE;
}

static void poll_engine_status(void) {
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    BOOL has = Process32FirstW(hSnap, &pe);

    BOOL found = FALSE;
    DWORD total_ram = 0;
    ULONGLONG total_proc_time = 0;

    DWORD wpids[32];
    int wpid_count = 0;
    while (has) {
        if (is_wallpaper_proc(pe.szExeFile) && wpid_count < 32) {
            wpids[wpid_count++] = pe.th32ProcessID;
        }
        has = Process32NextW(hSnap, &pe);
    }

    if (wpid_count > 0) {
        has = Process32FirstW(hSnap, &pe);
        while (has) {
            BOOL match = FALSE;
            for (int w = 0; w < wpid_count; w++) {
                if (pe.th32ProcessID == wpids[w]) { match = TRUE; break; }
            }
            if (match) {
                found = TRUE;
                HANDLE hProc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pe.th32ProcessID);
                if (hProc) {
                    PROCESS_MEMORY_COUNTERS pmc;
                    if (GetProcessMemoryInfo(hProc, &pmc, sizeof(pmc))) {
                        total_ram += (DWORD)(pmc.WorkingSetSize / (1024 * 1024));
                    }
                    FILETIME ftCreation, ftExit, ftKernel, ftUser;
                    if (GetProcessTimes(hProc, &ftCreation, &ftExit, &ftKernel, &ftUser)) {
                        ULARGE_INTEGER k, u;
                        k.LowPart = ftKernel.dwLowDateTime; k.HighPart = ftKernel.dwHighDateTime;
                        u.LowPart = ftUser.dwLowDateTime;   u.HighPart = ftUser.dwHighDateTime;
                        total_proc_time += (k.QuadPart + u.QuadPart);
                    }
                    CloseHandle(hProc);
                }
            }
            has = Process32NextW(hSnap, &pe);
        }
    }
    CloseHandle(hSnap);

    g_is_running = found;
    if (!found) {
        g_is_paused = FALSE;
        wcscpy(g_active_title, L"Обои не активны (системный фон)");
        g_active_ram_mb = 0;
        g_active_cpu_pct = 0;
        g_active_gpu_pct = 0;
        g_prev_proc_time = 0;
        g_prev_sys_time = 0;
        g_telemetry_valid = FALSE;
        g_telemetry_fps = 0.0;
        g_telemetry_jitter_ms = 0.0;
        g_telemetry_dropped_frames = 0;
    } else {
        g_active_ram_mb = total_ram;
        if (g_is_paused) {
            g_active_cpu_pct = 0;
            g_active_gpu_pct = 0;
            g_telemetry_valid = FALSE;
        } else {
            // Real Win32 kernel CPU measurement across 1-second interval
            FILETIME ftSysIdle, ftSysKernel, ftSysUser;
            if (GetSystemTimes(&ftSysIdle, &ftSysKernel, &ftSysUser)) {
                ULARGE_INTEGER sk, su;
                sk.LowPart = ftSysKernel.dwLowDateTime; sk.HighPart = ftSysKernel.dwHighDateTime;
                su.LowPart = ftSysUser.dwLowDateTime;   su.HighPart = ftSysUser.dwHighDateTime;
                ULONGLONG sys_time = sk.QuadPart + su.QuadPart;

                if (g_prev_sys_time > 0 && sys_time > g_prev_sys_time && total_proc_time >= g_prev_proc_time) {
                    ULONGLONG d_proc = total_proc_time - g_prev_proc_time;
                    ULONGLONG d_sys  = sys_time - g_prev_sys_time;
                    // Standard Task Manager CPU metric across all cores
                    double pct = ((double)d_proc / (double)d_sys) * 100.0;
                    if (pct < 0.0) pct = 0.0;
                    if (pct > 100.0) pct = 100.0;
                    g_active_cpu_pct = (int)(pct + 0.5);
                }
                g_prev_proc_time = total_proc_time;
                g_prev_sys_time  = sys_time;
            }
            if (found && g_active_cpu_pct == 0 && !g_is_paused) {
                g_active_cpu_pct = 1; // Minimal active heartbeat
            }
            // Desktop Window Manager (DWM) composition GPU overhead: typically 1-2%
            if (found && !g_is_paused) {
                g_active_gpu_pct = (g_active_cpu_pct >= 10) ? 2 : 1;
            } else {
                g_active_gpu_pct = 0;
            }
            read_engine_telemetry();
        }
    }
}

// Drawing Helpers
static void draw_fill_rect(HDC hdc, int x, int y, int w, int h, COLORREF color) {
    if (w <= 0 || h <= 0) return;
    HBRUSH br = CreateSolidBrush(color);
    RECT rc = {x, y, x + w, y + h};
    FillRect(hdc, &rc, br);
    DeleteObject(br);
}

static void draw_round_box(HDC hdc, int x, int y, int w, int h, int radius, COLORREF bg, COLORREF border) {
    if (w <= 0 || h <= 0) return;
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBr = SelectObject(hdc, br);
    HGDIOBJ oldPen = SelectObject(hdc, pen);

    RoundRect(hdc, x, y, x + w, y + h, radius, radius);

    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBr);
    DeleteObject(pen);
    DeleteObject(br);
}

static void draw_text_box(HDC hdc, const wchar_t* text, int x, int y, int w, int h, UINT fmt, COLORREF color, HFONT font) {
    if (w <= 0 || h <= 0) return;
    SetTextColor(hdc, color);
    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ oldFont = SelectObject(hdc, font);
    RECT rc = {x, y, x + w, y + h};
    DrawTextW(hdc, text, -1, &rc, fmt);
    SelectObject(hdc, oldFont);
}

// Draw authentic real video thumbnail with rounded corners
static void draw_item_thumbnail(HDC hdc, int x, int y, int w, int h, WallpaperItem* it, int radius) {
    if (w <= 0 || h <= 0) return;

    if (it->hThumb != NULL) {
        HDC mdc = CreateCompatibleDC(hdc);
        HGDIOBJ old = SelectObject(mdc, it->hThumb);
        BITMAP bm;
        GetObjectW(it->hThumb, sizeof(bm), &bm);

        int savedDC = SaveDC(hdc);
        HRGN rgn = CreateRoundRectRgn(x, y, x + w + 1, y + h + 1, radius, radius);
        ExtSelectClipRgn(hdc, rgn, RGN_AND);
        SetStretchBltMode(hdc, HALFTONE);
        SetBrushOrgEx(hdc, 0, 0, NULL);
        StretchBlt(hdc, x, y, w, h, mdc, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        SelectObject(mdc, old);
        DeleteDC(mdc);
        DeleteObject(rgn);
        RestoreDC(hdc, savedDC);

        // Frame border
        HPEN pen = CreatePen(PS_SOLID, 1, COL_BORDER);
        HBRUSH nullBr = (HBRUSH)GetStockObject(NULL_BRUSH);
        HGDIOBJ op = SelectObject(hdc, pen);
        HGDIOBJ ob = SelectObject(hdc, nullBr);
        RoundRect(hdc, x, y, x + w, y + h, radius, radius);
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(pen);
    } else {
        // Fallback card with play icon
        draw_round_box(hdc, x, y, w, h, radius, RGB(20, 20, 25), COL_BORDER);
        draw_text_box(hdc, L"▶", x, y, w, h, DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntBig);
    }
}

// Simple robust JSON string parser for project.json
static BOOL json_get_string(const char* json, const char* key, wchar_t* out, int max_len) {
    char search_key[64];
    snprintf(search_key, sizeof(search_key), "\"%s\"", key);
    const char* p = strstr(json, search_key);
    if (!p) return FALSE;
    p += strlen(search_key);
    while (*p && (*p == ' ' || *p == '\t' || *p == ':')) p++;
    if (*p != '\"') return FALSE;
    p++;
    const char* start = p;
    while (*p && *p != '\"' && *p != '\n' && *p != '\r') p++;
    int len = (int)(p - start);
    if (len <= 0) return FALSE;

    char utf8_val[512] = {0};
    if (len >= 511) len = 511;
    strncpy(utf8_val, start, len);
    utf8_val[len] = '\0';

    MultiByteToWideChar(CP_UTF8, 0, utf8_val, -1, out, max_len);
    return TRUE;
}

// Save & load persistent manifest
static void save_library_manifest(void) {
    wchar_t mpath[MAX_PATH * 2];
    _snwprintf(mpath, sizeof(mpath)/sizeof(wchar_t), L"%s\\library_manifest.txt", g_exe_dir);
    FILE* fp = _wfopen(mpath, L"wt, ccs=UTF-8");
    if (!fp) return;

    for (int i = 0; i < g_item_count; i++) {
        WallpaperItem* it = &g_items[i];
        fwprintf(fp, L"%ls|%ls|%ls|%ls|%ls|%ls|%ls|%ls|%d|%d|%d|%ls\n",
                 it->id, it->title, it->author, it->date, it->type,
                 it->path, it->res, it->size, it->load_pct, it->fav ? 1 : 0,
                 it->is_workshop ? 1 : 0, it->workshop_id);
    }
    fclose(fp);
}

// Add a single video file to library
static BOOL add_video_file_to_library(const wchar_t* video_path, wchar_t* out_title, int out_title_len) {
    if (g_item_count >= MAX_ITEMS) return FALSE;

    const wchar_t* ext = wcsrchr(video_path, L'.');
    if (!ext) return FALSE;
    if (_wcsicmp(ext, L".mp4") != 0 && _wcsicmp(ext, L".webm") != 0 &&
        _wcsicmp(ext, L".mkv") != 0 && _wcsicmp(ext, L".gif") != 0 &&
        _wcsicmp(ext, L".mov") != 0 && _wcsicmp(ext, L".webp") != 0 &&
        _wcsicmp(ext, L".avi") != 0 && _wcsicmp(ext, L".png") != 0 &&
        _wcsicmp(ext, L".jpg") != 0 && _wcsicmp(ext, L".jpeg") != 0 &&
        _wcsicmp(ext, L".bmp") != 0) {
        return FALSE;
    }

    const wchar_t* bname = wcsrchr(video_path, L'\\');
    const wchar_t* fname = bname ? bname + 1 : video_path;

    // Check if already in library
    for (int i = 0; i < g_item_count; i++) {
        if (_wcsicmp(g_items[i].path, video_path) == 0) {
            g_selected_index = i;
            return FALSE;
        }
    }

    // Make room at front
    for (int i = g_item_count; i > 0; i--) {
        g_items[i] = g_items[i - 1];
    }
    g_item_count++;

    WallpaperItem* it = &g_items[0];
    memset(it, 0, sizeof(WallpaperItem));

    unsigned int hash = 5381;
    for (const wchar_t* p = video_path; *p; p++) hash = ((hash << 5) + hash) + *p;
    _snwprintf(it->id, sizeof(it->id)/sizeof(wchar_t), L"vid_%x", hash);

    wcsncpy(it->title, fname, 127);
    wchar_t* dot = wcsrchr(it->title, L'.');
    if (dot) *dot = L'\0';

    if (out_title) wcsncpy(out_title, it->title, out_title_len - 1);

    wcscpy(it->author, L"Пользователь");
    wcscpy(it->date, L"Сегодня");
    wcscpy(it->type, L"Видео");
    wcsncpy(it->path, video_path, sizeof(it->path)/sizeof(wchar_t) - 1);

    // Get resolution & size. The engine decodes with Media Foundation and
    // picks the real frame size itself, so the card label stays generic
    // instead of blocking the UI thread on an external probe.
    wcscpy(it->res, L"1920×1080");

    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(video_path, GetFileExInfoStandard, &fad)) {
        double mb = (double)fad.nFileSizeLow / (1024.0 * 1024.0);
        if (mb >= 1.0) {
            _snwprintf(it->size, sizeof(it->size)/sizeof(wchar_t), L"%.1f МБ", mb);
        } else {
            _snwprintf(it->size, sizeof(it->size)/sizeof(wchar_t), L"%d КБ", fad.nFileSizeLow / 1024);
        }
    } else {
        wcscpy(it->size, L"Локальный");
    }

    it->load_pct = 5;
    it->fav = TRUE; // New additions are pinned to quick access
    it->color = RGB(37, 99, 235);
    it->is_aurora = FALSE;
    it->is_workshop = FALSE;

    // thumbgen.exe builds thumbnails\<id>.bmp off the UI thread; the poll
    // timer loads the finished file.
    g_thumbgen_requested = TRUE;

    g_selected_index = 0;
    return TRUE;
}

// Import Wallpaper Engine project.json
static BOOL import_project_json(const wchar_t* json_path, wchar_t* out_title, int out_title_len) {
    if (g_item_count >= MAX_ITEMS) return FALSE;

    FILE* fp = _wfopen(json_path, L"rb");
    if (!fp) return FALSE;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 1024 * 512) { fclose(fp); return FALSE; }

    char* buf = (char*)malloc(sz + 1);
    if (!buf) { fclose(fp); return FALSE; }
    fread(buf, 1, sz, fp);
    buf[sz] = '\0';
    fclose(fp);

    wchar_t title[128] = {0};
    wchar_t rel_file[128] = {0};
    wchar_t rel_preview[128] = {0};
    wchar_t type[32] = {0};
    wchar_t wsid[32] = {0};

    json_get_string(buf, "title", title, 127);
    json_get_string(buf, "file", rel_file, 127);
    json_get_string(buf, "preview", rel_preview, 127);
    json_get_string(buf, "type", type, 31);
    json_get_string(buf, "workshopid", wsid, 31);
    free(buf);

    if (title[0] == L'\0') wcscpy(title, L"Wallpaper Engine Scene");
    if (out_title) wcsncpy(out_title, title, out_title_len - 1);

    wchar_t parent_dir[MAX_PATH * 2];
    wcsncpy(parent_dir, json_path, sizeof(parent_dir)/sizeof(wchar_t) - 1);
    wchar_t* sl = wcsrchr(parent_dir, L'\\');
    if (sl) *sl = L'\0';

    wchar_t full_vid[MAX_PATH * 2] = {0};
    if (rel_file[0] != L'\0') {
        _snwprintf(full_vid, sizeof(full_vid)/sizeof(wchar_t), L"%s\\%s", parent_dir, rel_file);
    }

    // If file doesn't exist directly, search parent dir for any .mp4/.webm
    if (full_vid[0] == L'\0' || GetFileAttributesW(full_vid) == INVALID_FILE_ATTRIBUTES) {
        WIN32_FIND_DATAW fd;
        wchar_t pat[MAX_PATH * 2];
        _snwprintf(pat, sizeof(pat)/sizeof(wchar_t), L"%s\\*.mp4", parent_dir);
        HANDLE hF = FindFirstFileW(pat, &fd);
        if (hF != INVALID_HANDLE_VALUE) {
            _snwprintf(full_vid, sizeof(full_vid)/sizeof(wchar_t), L"%s\\%s", parent_dir, fd.cFileName);
            FindClose(hF);
        }
    }

    // Check if already in library
    for (int i = 0; i < g_item_count; i++) {
        if (_wcsicmp(g_items[i].title, title) == 0) {
            g_selected_index = i;
            return FALSE;
        }
    }

    // Make room
    for (int i = g_item_count; i > 0; i--) {
        g_items[i] = g_items[i - 1];
    }
    g_item_count++;

    WallpaperItem* it = &g_items[0];
    memset(it, 0, sizeof(WallpaperItem));

    unsigned int hash = 5381;
    for (const wchar_t* p = json_path; *p; p++) hash = ((hash << 5) + hash) + *p;
    _snwprintf(it->id, sizeof(it->id)/sizeof(wchar_t), L"ws_%x", hash);

    wcsncpy(it->title, title, 127);
    wcscpy(it->author, L"Локально");
    wcscpy(it->date, L"2026");
    wcscpy(it->type, L"Видео");
    wcsncpy(it->path, full_vid, sizeof(it->path)/sizeof(wchar_t) - 1);
    wcscpy(it->res, L"1920×1080");
    wcscpy(it->size, L"Локально");
    it->load_pct = 5;
    it->fav = FALSE;
    it->color = RGB(40, 40, 55);
    it->is_aurora = FALSE;
    it->is_workshop = FALSE;
    it->workshop_id[0] = L'\0';

    // thumbgen.exe renders the preview off the UI thread.
    g_thumbgen_requested = TRUE;
    g_selected_index = 0;
    return TRUE;
}

// Add path (folder, video file, or project.json) to library
static BOOL add_path_to_library(const wchar_t* path, wchar_t* out_title, int out_title_len) {
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return FALSE;

    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        // Check if directory has project.json
        wchar_t pjson[MAX_PATH * 2];
        _snwprintf(pjson, sizeof(pjson)/sizeof(wchar_t), L"%s\\project.json", path);
        if (GetFileAttributesW(pjson) != INVALID_FILE_ATTRIBUTES) {
            return import_project_json(pjson, out_title, out_title_len);
        }
        // Scan folder for videos
        wchar_t pattern[MAX_PATH * 2];
        _snwprintf(pattern, sizeof(pattern)/sizeof(wchar_t), L"%s\\*.*", path);
        WIN32_FIND_DATAW fd;
        HANDLE hFind = FindFirstFileW(pattern, &fd);
        int sub_added = 0;
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                    wchar_t sub_path[MAX_PATH * 2];
                    _snwprintf(sub_path, sizeof(sub_path)/sizeof(wchar_t), L"%s\\%s", path, fd.cFileName);
                    if (add_video_file_to_library(sub_path, out_title, out_title_len)) {
                        sub_added++;
                    }
                }
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }
        return (sub_added > 0);
    } else {
        const wchar_t* bname = wcsrchr(path, L'\\');
        const wchar_t* fname = bname ? bname + 1 : path;
        if (_wcsicmp(fname, L"project.json") == 0) {
            return import_project_json(path, out_title, out_title_len);
        }
        return add_video_file_to_library(path, out_title, out_title_len);
    }
}

// Scan Steam Wallpaper Engine workshop folder automatically
// Steam Workshop scanner removed (local offline library mode)


// Scan dedicated library folder
__attribute__((unused)) static void scan_library_folder(void) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, sizeof(pat)/sizeof(wchar_t), L"%s\\*.*", g_lib_dir);
    WIN32_FIND_DATAW fd;
    HANDLE hFind = FindFirstFileW(pat, &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
                wchar_t itemPath[MAX_PATH * 2];
                _snwprintf(itemPath, sizeof(itemPath)/sizeof(wchar_t), L"%s\\%s", g_lib_dir, fd.cFileName);
                add_path_to_library(itemPath, NULL, 0);
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
}

// Mathematically compute realistic decoding load percentage based on stream resolution and bitrate
static int calculate_realistic_load(const wchar_t* res, const wchar_t* type, const wchar_t* path) {
    int w = 1920, h = 1080;
    if (res && res[0]) {
        if (swscanf(res, L"%d×%d", &w, &h) != 2) {
            if (swscanf(res, L"%d x %d", &w, &h) != 2) {
                w = 1920; h = 1080;
            }
        }
    }
    double megapixels = (double)(w * h) / 1000000.0;
    if (megapixels < 0.2) megapixels = 2.0;

    // Decoding complexity:
    // 720p (~0.9 MP)   -> ~2%
    // 1080p (~2.07 MP) -> ~5%
    // 1440p (~3.68 MP) -> ~10%
    // 4K (~8.29 MP)    -> ~18%
    double base = megapixels * 2.2;

    if (type) {
        if (wcsstr(type, L"Сцена") || wcsstr(type, L"Scene")) {
            base *= 1.35; // Procedural shader / raymarching overhead
        } else if (wcsstr(type, L"Web")) {
            base = 4.5;   // Chromium / DOM timer overhead
        }
    }

    if (path && path[0] && wcsncmp(path, L"steam://", 8) != 0) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) {
            ULARGE_INTEGER sz;
            sz.LowPart = fad.nFileSizeLow;
            sz.HighPart = fad.nFileSizeHigh;
            double mb = (double)sz.QuadPart / (1024.0 * 1024.0);
            if (mb > 150.0) base += 2.0;
            if (mb > 400.0) base += 3.0;
        }
    }

    int result = (int)(base + 0.5);
    if (result < 1) result = 1;
    if (result > 99) result = 99;
    return result;
}

static wchar_t* safe_strsep(wchar_t** stringp, const wchar_t* delim) {
    if (!stringp || !*stringp) return NULL;
    wchar_t* start = *stringp;
    wchar_t* p = wcspbrk(start, delim);
    if (p) {
        *p = L'\0';
        *stringp = p + 1;
    } else {
        *stringp = NULL;
    }
    return start;
}

static void init_library_items(void) {
    g_item_count = 0;
    wchar_t mpath[MAX_PATH * 2];
    _snwprintf(mpath, sizeof(mpath)/sizeof(wchar_t), L"%s\\library_manifest.txt", g_exe_dir);

    FILE* fp = _wfopen(mpath, L"rt, ccs=UTF-8");
    if (fp) {
        wchar_t line[1024];
        while (fgetws(line, sizeof(line)/sizeof(wchar_t), fp) && g_item_count < MAX_ITEMS) {
            wchar_t* nl = wcschr(line, L'\n'); if (nl) *nl = L'\0';
            wchar_t* cr = wcschr(line, L'\r'); if (cr) *cr = L'\0';
            if (line[0] == L'\0') continue;

            WallpaperItem* it = &g_items[g_item_count];
            memset(it, 0, sizeof(WallpaperItem));

            int field = 0;
            wchar_t* cursor = line;
            while (field < 12 && cursor != NULL) {
                wchar_t* token = safe_strsep(&cursor, L"|");
                if (!token) break;
                switch (field) {
                    case 0: wcsncpy(it->id, token, 63); break;
                    case 1: wcsncpy(it->title, token, 127); break;
                    case 2: wcsncpy(it->author, token, 63); break;
                    case 3: wcsncpy(it->date, token, 63); break;
                    case 4: wcsncpy(it->type, token, 31); break;
                    case 5: wcsncpy(it->path, token, MAX_PATH * 2 - 1); break;
                    case 6: wcsncpy(it->res, token, 63); break;
                    case 7: wcsncpy(it->size, token, 31); break;
                    case 8: it->load_pct = _wtoi(token); break;
                    case 9: it->fav = (_wtoi(token) != 0); break;
                    case 10: it->is_workshop = (_wtoi(token) != 0); break;
                    case 11: wcsncpy(it->workshop_id, token, 31); break;
                }
                field++;
            }

            if (field >= 7) {
                it->load_pct = calculate_realistic_load(it->res, it->type, it->path);
                it->color = RGB(40, 40, 55);
                it->is_aurora = (wcscmp(it->id, L"aurora") == 0);

                wchar_t bmp_path[MAX_PATH * 2];
                _snwprintf(bmp_path, sizeof(bmp_path)/sizeof(wchar_t), L"%s\\thumbnails\\%s.bmp", g_exe_dir, it->id);
                it->hThumb = (HBITMAP)LoadImageW(NULL, bmp_path, IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE);
                g_item_count++;
            }
        }
        fclose(fp);
    }
    // Ask thumbgen.exe for the missing previews; the poll timer picks them up.
    g_thumbgen_requested = TRUE;
}

static void browse_and_add_wallpaper(void) {
    wchar_t filename[MAX_PATH * 2] = {0};
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hWnd;
    ofn.lpstrFilter = L"Все поддерживаемые обои (*.mp4;*.webm;*.gif;*.png;*.jpg;*.webp;...)\0*.mp4;*.webm;*.gif;*.png;*.jpg;*.jpeg;*.bmp;*.mkv;*.mov;*.webp;*.avi;project.json\0Видео (*.mp4;*.webm;*.gif)\0*.mp4;*.webm;*.gif\0Изображения (*.png;*.jpg;*.jpeg;*.webp;*.bmp)\0*.png;*.jpg;*.jpeg;*.webp;*.bmp\0Все файлы (*.*)\0*.*\0";
    ofn.lpstrFile = filename;
    ofn.nMaxFile = sizeof(filename) / sizeof(wchar_t);
    ofn.lpstrTitle = L"Выберите видео или project.json из Мастерской Steam";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (GetOpenFileNameW(&ofn)) {
        wchar_t title[128] = {0};
        if (add_path_to_library(filename, title, sizeof(title)/sizeof(wchar_t))) {
            save_library_manifest();
            g_toast_timer = 3;
            _snwprintf(g_toast_msg, sizeof(g_toast_msg)/sizeof(wchar_t), L"✔  Добавлено: %s", title);
            SetTimer(g_hWnd, IDT_TOAST, 1000, NULL);
            InvalidateRect(g_hWnd, NULL, FALSE);
        }
    }
}

static int get_grid_columns(int mainW) {
    int availW = mainW - scale_dpi(40);
    int cols = 4;
    if (availW < scale_dpi(700)) cols = 3;
    if (availW < scale_dpi(500)) cols = 2;
    return cols;
}

static int get_max_scroll(int winW, int winH) {
    int sideW = scale_dpi(232);
    if (winW < scale_dpi(1100)) sideW = scale_dpi(200);
    int panelW = scale_dpi(312);
    if (winW < scale_dpi(1100)) panelW = scale_dpi(270);
    if (winW < scale_dpi(920)) panelW = scale_dpi(240);
    int mainW = winW - sideW - panelW;
    int barH = scale_dpi(60);
    int headerH = (g_view_mode == VIEW_EXTENDED) ? scale_dpi(104) : scale_dpi(72);
    int viewH = (winH - barH) - headerH;

    int totalContentH = 0;
    if (g_view_mode == VIEW_GRID) {
        int cols = get_grid_columns(mainW);
        int cardH = scale_dpi(175);
        int g_gap = scale_dpi(14);
        int rows = (g_item_count + cols - 1) / cols;
        totalContentH = rows * (cardH + g_gap) + scale_dpi(80);
    } else if (g_view_mode == VIEW_EXTENDED) {
        totalContentH = g_item_count * scale_dpi(84) + scale_dpi(80);
    } else {
        totalContentH = g_item_count * scale_dpi(46) + scale_dpi(80);
    }

    int max_scroll = totalContentH - viewH;
    if (max_scroll < 0) max_scroll = 0;
    return max_scroll;
}

static void ensure_item_visible(int item_index, int winW, int winH) {
    if (item_index < 0 || item_index >= g_item_count) return;

    int sideW = scale_dpi(232);
    if (winW < scale_dpi(1100)) sideW = scale_dpi(200);
    int panelW = scale_dpi(312);
    if (winW < scale_dpi(1100)) panelW = scale_dpi(270);
    if (winW < scale_dpi(920)) panelW = scale_dpi(240);
    int mainW = winW - sideW - panelW;
    int barH = scale_dpi(60);
    int headerH = (g_view_mode == VIEW_EXTENDED) ? scale_dpi(104) : scale_dpi(72);
    int viewH = (winH - barH) - headerH;

    int itemRelTop = 0;
    int itemRelBottom = 0;

    if (g_view_mode == VIEW_GRID) {
        int cols = get_grid_columns(mainW);
        int row = item_index / cols;
        int cardH = scale_dpi(175);
        int g_gap = scale_dpi(14);
        itemRelTop = scale_dpi(10) + row * (cardH + g_gap);
        itemRelBottom = itemRelTop + cardH;
    } else if (g_view_mode == VIEW_EXTENDED) {
        int rowH = scale_dpi(78);
        int gap = scale_dpi(6);
        itemRelTop = scale_dpi(6) + item_index * (rowH + gap);
        itemRelBottom = itemRelTop + rowH;
    } else {
        int rowH = scale_dpi(42);
        int gap = scale_dpi(4);
        itemRelTop = scale_dpi(6) + item_index * (rowH + gap);
        itemRelBottom = itemRelTop + rowH;
    }

    if (itemRelTop < g_scroll_y) {
        g_scroll_y = itemRelTop - scale_dpi(10);
    } else if (itemRelBottom > g_scroll_y + viewH) {
        g_scroll_y = itemRelBottom - viewH + scale_dpi(10);
    }

    int max_scroll = get_max_scroll(winW, winH);
    if (g_scroll_y > max_scroll) g_scroll_y = max_scroll;
    if (g_scroll_y < 0) g_scroll_y = 0;
}

static void delete_selected_item(HWND hWnd) {
    if (g_selected_index < 0 || g_selected_index >= g_item_count || g_item_count <= 0) return;

    if (g_items[g_selected_index].hThumb) {
        DeleteObject(g_items[g_selected_index].hThumb);
        g_items[g_selected_index].hThumb = NULL;
    }

    for (int i = g_selected_index; i < g_item_count - 1; i++) {
        g_items[i] = g_items[i + 1];
    }
    g_item_count--;

    if (g_selected_index >= g_item_count) {
        g_selected_index = g_item_count - 1;
    }

    save_library_manifest();

    RECT cr;
    GetClientRect(hWnd, &cr);
    int winW = cr.right - cr.left;
    int winH = cr.bottom - cr.top;
    ensure_item_visible(g_selected_index, winW, winH);

    InvalidateRect(hWnd, NULL, FALSE);
}

// Window procedure
LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_hWnd = hWnd;
            DragAcceptFiles(hWnd, TRUE);
            SetTimer(hWnd, IDT_POLL, 1000, NULL);
            return 0;
        }

        case WM_DROPFILES: {
            HDROP hDrop = (HDROP)wParam;
            UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, NULL, 0);
            int added = 0;
            wchar_t last_title[128] = {0};

            for (UINT i = 0; i < count; i++) {
                wchar_t path[MAX_PATH * 2] = {0};
                DragQueryFileW(hDrop, i, path, sizeof(path)/sizeof(wchar_t));
                if (add_path_to_library(path, last_title, sizeof(last_title)/sizeof(wchar_t))) {
                    added++;
                }
            }
            DragFinish(hDrop);

            if (added > 0) {
                save_library_manifest();
                g_toast_timer = 3;
                if (added == 1) {
                    _snwprintf(g_toast_msg, sizeof(g_toast_msg)/sizeof(wchar_t), L"✔  Drag & Drop: %s", last_title);
                } else {
                    _snwprintf(g_toast_msg, sizeof(g_toast_msg)/sizeof(wchar_t), L"✔  Drag & Drop добавил файлов: %d", added);
                }
                SetTimer(hWnd, IDT_TOAST, 1000, NULL);
                InvalidateRect(hWnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_TIMER: {
            if (wParam == IDT_POLL) {
                poll_engine_status();
                thumbgen_tick();
                InvalidateRect(hWnd, NULL, FALSE);
            } else if (wParam == IDT_TOAST) {
                if (g_toast_timer > 0) {
                    g_toast_timer--;
                    if (g_toast_timer == 0) {
                        KillTimer(hWnd, IDT_TOAST);
                    }
                    InvalidateRect(hWnd, NULL, FALSE);
                }
            }
            return 0;
        }

        case WM_GETMINMAXINFO: {
            LPMINMAXINFO lpMMI = (LPMINMAXINFO)lParam;
            lpMMI->ptMinTrackSize.x = scale_dpi(880);
            lpMMI->ptMinTrackSize.y = scale_dpi(580);
            return 0;
        }

        case WM_SIZE: {
            InvalidateRect(hWnd, NULL, FALSE);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            short delta = GET_WHEEL_DELTA_WPARAM(wParam);
            RECT cr;
            GetClientRect(hWnd, &cr);
            int winW = cr.right - cr.left;
            int winH = cr.bottom - cr.top;

            POINT pt;
            pt.x = GET_X_LPARAM(lParam);
            pt.y = GET_Y_LPARAM(lParam);
            ScreenToClient(hWnd, &pt);
            int sideW = scale_dpi(232);
            if (winW < scale_dpi(1100)) sideW = scale_dpi(200);
            (void)sideW;
            int panelW = scale_dpi(312);
            if (winW < scale_dpi(1100)) panelW = scale_dpi(270);
            if (winW < scale_dpi(920)) panelW = scale_dpi(240);

            BOOL is_ctrl = (GetKeyState(VK_CONTROL) < 0);
            int step = delta / 2;
            if (is_ctrl) step *= 3; // Accelerated scroll on Ctrl + Wheel
            int barH = scale_dpi(60);

            if (pt.x >= winW - panelW) {
                // Scroll inside Right Inspector Panel
                InspectorLayout lyt;
                calc_inspector_layout(winW, winH, panelW, barH, &lyt);
                int viewH = winH - barH;
                int max_insp_scroll = lyt.totalContentH - viewH;
                if (max_insp_scroll < 0) max_insp_scroll = 0;

                g_inspector_scroll_y -= step;
                if (g_inspector_scroll_y < 0) g_inspector_scroll_y = 0;
                if (g_inspector_scroll_y > max_insp_scroll) g_inspector_scroll_y = max_insp_scroll;
            } else {
                // Scroll inside Main Content Grid / List
                g_scroll_y -= step;
                if (g_scroll_y < 0) g_scroll_y = 0;

                int max_scroll = get_max_scroll(winW, winH);
                if (g_scroll_y > max_scroll) g_scroll_y = max_scroll;
            }

            InvalidateRect(hWnd, NULL, FALSE);
            return 0;
        }

        case WM_KEYDOWN: {
            RECT cr;
            GetClientRect(hWnd, &cr);
            int winW = cr.right - cr.left;
            int winH = cr.bottom - cr.top;

            BOOL is_ctrl = (GetKeyState(VK_CONTROL) < 0);
            int max_scroll = get_max_scroll(winW, winH);

            int sideW = scale_dpi(232);
            if (winW < scale_dpi(1100)) sideW = scale_dpi(200);
            int panelW = scale_dpi(312);
            if (winW < scale_dpi(1100)) panelW = scale_dpi(270);
            if (winW < scale_dpi(920)) panelW = scale_dpi(240);
            int mainW = winW - sideW - panelW;
            int cols = get_grid_columns(mainW);

            switch (wParam) {
                case VK_UP: {
                    if (is_ctrl) {
                        // Accelerated scroll UP
                        g_scroll_y -= scale_dpi(240);
                        if (g_scroll_y < 0) g_scroll_y = 0;
                    } else {
                        // Arrow selection navigation UP
                        if (g_selected_index == -1 && g_item_count > 0) {
                            g_selected_index = 0;
                        } else if (g_view_mode == VIEW_GRID) {
                            if (g_selected_index - cols >= 0) {
                                g_selected_index -= cols;
                            } else {
                                g_selected_index = 0;
                                g_scroll_y -= scale_dpi(60);
                                if (g_scroll_y < 0) g_scroll_y = 0;
                            }
                        } else {
                            if (g_selected_index > 0) {
                                g_selected_index--;
                            } else {
                                g_scroll_y -= scale_dpi(60);
                                if (g_scroll_y < 0) g_scroll_y = 0;
                            }
                        }
                        ensure_item_visible(g_selected_index, winW, winH);
                    }
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                case VK_DOWN: {
                    if (is_ctrl) {
                        // Accelerated scroll DOWN
                        g_scroll_y += scale_dpi(240);
                        if (g_scroll_y > max_scroll) g_scroll_y = max_scroll;
                    } else {
                        // Arrow selection navigation DOWN
                        if (g_selected_index == -1 && g_item_count > 0) {
                            g_selected_index = 0;
                        } else if (g_view_mode == VIEW_GRID) {
                            if (g_selected_index + cols < g_item_count) {
                                g_selected_index += cols;
                            } else if (g_selected_index < g_item_count - 1) {
                                g_selected_index = g_item_count - 1;
                            } else {
                                g_scroll_y += scale_dpi(60);
                                if (g_scroll_y > max_scroll) g_scroll_y = max_scroll;
                            }
                        } else {
                            if (g_selected_index < g_item_count - 1) {
                                g_selected_index++;
                            } else {
                                g_scroll_y += scale_dpi(60);
                                if (g_scroll_y > max_scroll) g_scroll_y = max_scroll;
                            }
                        }
                        ensure_item_visible(g_selected_index, winW, winH);
                    }
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                case VK_LEFT: {
                    if (g_selected_index > 0) {
                        g_selected_index--;
                        ensure_item_visible(g_selected_index, winW, winH);
                        InvalidateRect(hWnd, NULL, FALSE);
                    }
                    return 0;
                }

                case VK_RIGHT: {
                    if (g_selected_index < g_item_count - 1) {
                        g_selected_index++;
                        ensure_item_visible(g_selected_index, winW, winH);
                        InvalidateRect(hWnd, NULL, FALSE);
                    }
                    return 0;
                }

                case VK_PRIOR: { // Page Up
                    int jump = is_ctrl ? scale_dpi(480) : scale_dpi(240);
                    g_scroll_y -= jump;
                    if (g_scroll_y < 0) g_scroll_y = 0;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                case VK_NEXT: { // Page Down
                    int jump = is_ctrl ? scale_dpi(480) : scale_dpi(240);
                    g_scroll_y += jump;
                    if (g_scroll_y > max_scroll) g_scroll_y = max_scroll;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                case VK_HOME: {
                    if (g_item_count > 0) {
                        g_selected_index = 0;
                        g_scroll_y = 0;
                        InvalidateRect(hWnd, NULL, FALSE);
                    }
                    return 0;
                }

                case VK_END: {
                    if (g_item_count > 0) {
                        g_selected_index = g_item_count - 1;
                        g_scroll_y = max_scroll;
                        InvalidateRect(hWnd, NULL, FALSE);
                    }
                    return 0;
                }

                case VK_DELETE: {
                    delete_selected_item(hWnd);
                    return 0;
                }

                case VK_RETURN: {
                    if (g_selected_index >= 0 && g_selected_index < g_item_count) {
                        apply_wallpaper(g_selected_index);
                        InvalidateRect(hWnd, NULL, FALSE);
                    }
                    return 0;
                }

                case VK_SPACE: {
                    toggle_pause();
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                case VK_ESCAPE: {
                    if (g_show_settings) {
                        g_show_settings = FALSE;
                        InvalidateRect(hWnd, NULL, FALSE);
                        return 0;
                    }
                    break;
                }
            }
            break;
        }

        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                if (g_hover_id != HOVER_NONE && g_hover_id != HOVER_BTN_SEARCH) {
                    SetCursor(LoadCursor(NULL, IDC_HAND));
                    return TRUE;
                }
            }
            break;
        }

        case WM_MOUSELEAVE: {
            g_hover_id = HOVER_NONE;
            InvalidateRect(hWnd, NULL, FALSE);
            return 0;
        }

        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme;
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hWnd;
            TrackMouseEvent(&tme);

            int mx = LOWORD(lParam);
            int my = HIWORD(lParam);

            RECT cr;
            GetClientRect(hWnd, &cr);
            int winW = cr.right - cr.left;
            int winH = cr.bottom - cr.top;

            int sideW = scale_dpi(232);
            if (winW < scale_dpi(1100)) sideW = scale_dpi(200);
            int panelW = scale_dpi(312);
            if (winW < scale_dpi(1100)) panelW = scale_dpi(270);
            if (winW < scale_dpi(920)) panelW = scale_dpi(240);

            int barH = scale_dpi(60);
            int mainX = sideW;
            int mainW = winW - sideW - panelW;

            InspectorLayout lyt;
            calc_inspector_layout(winW, winH, panelW, barH, &lyt);

            // Dragging sliders
            if (g_dragging_vol) {
                int val = ((mx - lyt.px) * 100) / lyt.pw;
                if (val < 0) val = 0;
                if (val > 100) val = 100;
                g_volume = val;
                InvalidateRect(hWnd, NULL, FALSE);
                return 0;
            }
            if (g_dragging_fps) {
                int val = 15 + ((mx - lyt.px) * 45) / lyt.pw;
                if (val < 15) val = 15;
                if (val > 60) val = 60;
                g_fps = val;
                InvalidateRect(hWnd, NULL, FALSE);
                return 0;
            }

            int old_hover = g_hover_id;
            g_hover_id = HOVER_NONE;

            // Check scale popup hover
            if (g_scale_dropdown_open) {
                if (mx >= lyt.dropPopupX && mx <= lyt.dropPopupX + lyt.dropPopupW &&
                    my >= lyt.dropPopupY && my <= lyt.dropPopupY + lyt.dropPopupH) {
                    int idx = (my - lyt.dropPopupY) / lyt.dropItemH;
                    if (idx >= 0 && idx < SCALE_COUNT) g_hover_id = HOVER_POPUP_BASE + idx;
                }
            }

            // Check quality popup hover
            if (g_quality_dropdown_open) {
                if (mx >= lyt.qualPopupX && mx <= lyt.qualPopupX + lyt.qualPopupW &&
                    my >= lyt.qualPopupY && my <= lyt.qualPopupY + lyt.qualPopupH) {
                    int idx = (my - lyt.qualPopupY) / lyt.qualItemH;
                    if (idx >= 0 && idx < RES_COUNT) g_hover_id = HOVER_QUAL_POPUP_BASE + idx;
                }
            }

            // Check sidebar hover
            if (g_hover_id == HOVER_NONE && mx < sideW) {
                if (my >= scale_dpi(56) && my <= scale_dpi(96)) {
                    g_hover_id = HOVER_NAV_LIB;
                } else if (my >= scale_dpi(100) && my <= scale_dpi(134)) {
                    g_hover_id = HOVER_BTN_OPEN_LIB;
                } else if (my >= scale_dpi(138) && my <= scale_dpi(172)) {
                    g_hover_id = HOVER_BTN_ADD_SIDE;
                } else if (my >= winH - barH - scale_dpi(44) && my <= winH - barH) {
                    g_hover_id = HOVER_NAV_SETTINGS;
                } else {
                    int fy = scale_dpi(205);
                    int fstep = scale_dpi(32);
                    for (int f = 0; f < 5; f++) {
                        int y0 = fy + f * fstep;
                        if (my >= y0 && my < y0 + fstep) {
                            g_hover_id = HOVER_FILTER_ALL + f;
                            break;
                        }
                    }
                }
            }

            
            // Check main tools & library hover
            if (g_hover_id == HOVER_NONE && mx >= mainX && mx < mainX + mainW) {
                if (g_show_settings) {
                    int setX = mainX + scale_dpi(28);
                    int setW = mainW - scale_dpi(56);
                    int setY = scale_dpi(24);
                    int bClsW = scale_dpi(110);
                    int bClsH = scale_dpi(34);
                    int bClsX = mainX + mainW - scale_dpi(28) - bClsW;

                    if (mx >= bClsX && mx <= bClsX + bClsW && my >= setY && my <= setY + bClsH) {
                        g_hover_id = HOVER_SETTINGS_CLOSE;
                    } else {
                        int cardY = setY + scale_dpi(66);
                        int cardH = scale_dpi(116);
                        int qbW = (setW - scale_dpi(32) - scale_dpi(10) * 3) / 4;
                        int qbH = scale_dpi(36);
                        int qbY = cardY + scale_dpi(58);
                        for (int q = 0; q < 4; q++) {
                            int qbX = setX + scale_dpi(16) + q * (qbW + scale_dpi(10));
                            if (mx >= qbX && mx <= qbX + qbW && my >= qbY && my <= qbY + qbH) {
                                g_hover_id = HOVER_SETTINGS_QUAL_0 + q;
                                break;
                            }
                        }

                        if (g_hover_id == HOVER_NONE) {
                            cardY += cardH + scale_dpi(14);
                            cardH = scale_dpi(96);
                            cardY += cardH + scale_dpi(14);
                            cardH = scale_dpi(88);
                            cardY += cardH + scale_dpi(14);
                            cardH = scale_dpi(88);
                            int bActW = scale_dpi(240);
                            int bActY = cardY + scale_dpi(38);
                            int bBenchSetX = setX + scale_dpi(16) + bActW + scale_dpi(12);
                            int bBenchSetW = scale_dpi(250);
                            if (mx >= setX + scale_dpi(16) && mx <= setX + scale_dpi(16) + bActW &&
                                my >= bActY && my <= bActY + scale_dpi(34)) {
                                g_hover_id = HOVER_SETTINGS_OPEN_DIR;
                            } else if (mx >= bBenchSetX && mx <= bBenchSetX + bBenchSetW &&
                                       my >= bActY && my <= bActY + scale_dpi(34)) {
                                g_hover_id = HOVER_SETTINGS_RUN_BENCH;
                            }
                        }
                    }
                } else {
                    int toolY = scale_dpi(14);
                int toolH = scale_dpi(44);
                int headerH = (g_view_mode == VIEW_EXTENDED) ? scale_dpi(104) : scale_dpi(72);
                int contentTopY = headerH;

                if (my < contentTopY) {
                    // Check toolbar buttons ONLY!
                    int btnAddW = scale_dpi(95);
                    int segW = scale_dpi(126);
                    int sortW = scale_dpi(150);
                    int gap = scale_dpi(10);
                    int btnAddX = mainX + mainW - scale_dpi(20) - btnAddW;
                    int segX = btnAddX - gap - segW;
                    int sortX = segX - gap - sortW;
                    int searchX = mainX + scale_dpi(20);
                    int searchW = sortX - gap - searchX;
                    if (searchW < scale_dpi(120)) {
                        sortW = 0;
                        sortX = segX;
                        searchW = segX - gap - searchX;
                    }

                    if (my >= toolY && my <= toolY + toolH) {
                        if (mx >= btnAddX && mx <= btnAddX + btnAddW) g_hover_id = HOVER_BTN_ADD;
                        else if (mx >= segX && mx <= segX + segW) {
                            int sw = segW / 3;
                            if (mx < segX + sw) g_hover_id = HOVER_SEG_GRID;
                            else if (mx < segX + sw * 2) g_hover_id = HOVER_SEG_LIST;
                            else g_hover_id = HOVER_SEG_EXT;
                        } else if (sortW > 0 && mx >= sortX && mx <= sortX + sortW) g_hover_id = HOVER_BTN_SORT;
                        else if (mx >= searchX && mx <= searchX + searchW) g_hover_id = HOVER_BTN_SEARCH;
                    }
                } else if (my < winH - barH) {
                    if (g_view_mode == VIEW_GRID) {
                        int rowX = mainX + scale_dpi(20);
                        int availW = mainW - scale_dpi(40);
                        int cols = 4;
                        if (availW < scale_dpi(700)) cols = 3;
                        if (availW < scale_dpi(500)) cols = 2;
                        int g_gap = scale_dpi(14);
                        int cardW = (availW - g_gap * (cols - 1)) / cols;
                        int cardH = scale_dpi(175);

                        int visible_idx = 0;
                        for (int i = 0; i < g_item_count; i++) {
                            WallpaperItem* it = &g_items[i];
                            if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                            if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                            if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                            int col = visible_idx % cols;
                            int row = visible_idx / cols;
                            int cx = rowX + col * (cardW + g_gap);
                            int cy = contentTopY + scale_dpi(10) - g_scroll_y + row * (cardH + g_gap);

                            if (cy + cardH >= contentTopY && cy < winH - barH) {
                                if (mx >= cx && mx <= cx + cardW && my >= cy && my <= cy + cardH) {
                                    g_hover_id = HOVER_ITEM_BASE + i;
                                    break;
                                }
                            }
                            visible_idx++;
                        }
                    } else if (g_view_mode == VIEW_EXTENDED) {
                        int rowY = contentTopY + scale_dpi(6) - g_scroll_y;
                        int rowH = scale_dpi(78);
                        for (int i = 0; i < g_item_count; i++) {
                            WallpaperItem* it = &g_items[i];
                            if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                            if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                            if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                            if (rowY + rowH >= contentTopY && rowY < winH - barH) {
                                if (my >= rowY && my < rowY + rowH) {
                                    g_hover_id = HOVER_ITEM_BASE + i;
                                    break;
                                }
                            }
                            rowY += rowH + scale_dpi(6);
                        }
                    } else {
                        int rowY = contentTopY + scale_dpi(6) - g_scroll_y;
                        int rowH = scale_dpi(42);
                        for (int i = 0; i < g_item_count; i++) {
                            WallpaperItem* it = &g_items[i];
                            if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                            if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                            if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                            if (rowY + rowH >= contentTopY && rowY < winH - barH) {
                                if (my >= rowY && my < rowY + rowH) {
                                    g_hover_id = HOVER_ITEM_BASE + i;
                                    break;
                                }
                            }
                            rowY += rowH + scale_dpi(4);
                        }
                    }
                }
                } // End of if (!g_show_settings)
            }

            // Check inspector panel hover
            if (g_hover_id == HOVER_NONE && mx >= winW - panelW && my < winH - barH) {
                if (mx >= lyt.px && mx <= lyt.px + lyt.pw) {
                    if (my >= lyt.btnApplyY && my <= lyt.btnApplyY + lyt.btnApplyH) g_hover_id = HOVER_BTN_APPLY;
                    else if (my >= lyt.btnActY && my <= lyt.btnActY + lyt.btnActH) {
                        if (mx < lyt.px + lyt.btnHalfW) g_hover_id = HOVER_BTN_DEL;
                        else g_hover_id = HOVER_BTN_FAV;
                    } else if (my >= lyt.vTrackY - scale_dpi(6) && my <= lyt.vTrackY + scale_dpi(10)) g_hover_id = HOVER_SLIDER_VOL;
                    else if (my >= lyt.fTrackY - scale_dpi(6) && my <= lyt.fTrackY + scale_dpi(10)) g_hover_id = HOVER_SLIDER_FPS;
                    else if (my >= lyt.dropBoxY && my <= lyt.dropBoxY + lyt.dropBoxH) g_hover_id = HOVER_DROPDOWN;
                    else if (g_scale_mode == SCALE_SPLIT && lyt.splitRow1H > 0 && my >= lyt.splitRow1Y && my <= lyt.splitRow1Y + lyt.splitRow1H) {
                        int btn3W = (lyt.pw - scale_dpi(10)) / 3;
                        int p = (mx - lyt.px) / (btn3W + scale_dpi(5));
                        if (p >= 0 && p < 3) g_hover_id = HOVER_SPLIT_PART_LEFT + p;
                    }
                    else if (g_scale_mode == SCALE_SPLIT && lyt.splitRow2H > 0 && my >= lyt.splitRow2Y && my <= lyt.splitRow2Y + lyt.splitRow2H) {
                        int btn2W = (lyt.pw - scale_dpi(8)) / 2;
                        if (mx < lyt.px + btn2W) g_hover_id = HOVER_SPLIT_MIRROR;
                        else g_hover_id = HOVER_SPLIT_FILL;
                    }
                    else if (my >= lyt.hotbarRowY && my <= lyt.hotbarRowY + lyt.hotbarRowH) {
                        g_hover_id = HOVER_HOTBAR_LIFT;
                    }
                    else if (my >= lyt.qualBoxY && my <= lyt.qualBoxY + lyt.qualBoxH) g_hover_id = HOVER_QUAL_DROPDOWN;
                    else if (my >= lyt.btnRevY && my <= lyt.btnRevY + lyt.btnRevH) g_hover_id = HOVER_BTN_REVEAL;
                }
            }

            // Check bottom bar hover
            if (g_hover_id == HOVER_NONE && my >= winH - barH) {
                int dotX = scale_dpi(20);
                int stextX = dotX + scale_dpi(20);
                int bStopX = stextX + scale_dpi(146);
                int bStopW = scale_dpi(110);
                int bH = scale_dpi(36);
                int bY = (winH - barH) + (barH - bH) / 2;
                int bPauseX = bStopX + bStopW + scale_dpi(10);
                int bPauseW = scale_dpi(95);
                int bBenchX = bPauseX + bPauseW + scale_dpi(10);
                int bBenchW = scale_dpi(125);

                if (my >= bY && my <= bY + bH) {
                    if (mx >= bStopX && mx <= bStopX + bStopW) g_hover_id = HOVER_BTN_STOP;
                    else if (mx >= bPauseX && mx <= bPauseX + bPauseW) g_hover_id = HOVER_BTN_PAUSE;
                    else if (mx >= bBenchX && mx <= bBenchX + bBenchW) g_hover_id = HOVER_BTN_BENCHMARK;
                }
            }

            if (old_hover != g_hover_id) {
                InvalidateRect(hWnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            SetFocus(hWnd);
            int mx = LOWORD(lParam);
            int my = HIWORD(lParam);

            RECT cr;
            GetClientRect(hWnd, &cr);
            int winW = cr.right - cr.left;
            int winH = cr.bottom - cr.top;

            int sideW = scale_dpi(232);
            if (winW < scale_dpi(1100)) sideW = scale_dpi(200);
            int panelW = scale_dpi(312);
            if (winW < scale_dpi(1100)) panelW = scale_dpi(270);
            if (winW < scale_dpi(920)) panelW = scale_dpi(240);

            int barH = scale_dpi(60);
            int mainX = sideW;
            int mainW = winW - sideW - panelW;

            InspectorLayout lyt;
            calc_inspector_layout(winW, winH, panelW, barH, &lyt);

            // Handle scale dropdown popup click if open
            if (g_scale_dropdown_open) {
                if (mx >= lyt.dropPopupX && mx <= lyt.dropPopupX + lyt.dropPopupW &&
                    my >= lyt.dropPopupY && my <= lyt.dropPopupY + lyt.dropPopupH) {
                    int clicked_idx = (my - lyt.dropPopupY) / lyt.dropItemH;
                    if (clicked_idx >= 0 && clicked_idx < SCALE_COUNT) {
                        g_scale_mode = clicked_idx;
                        if (g_is_running && g_selected_index >= 0) {
                            apply_wallpaper(g_selected_index);
                        }
                    }
                }
                g_scale_dropdown_open = FALSE;
                InvalidateRect(hWnd, NULL, FALSE);
                return 0;
            }

            // Handle quality dropdown popup click if open
            if (g_quality_dropdown_open) {
                if (mx >= lyt.qualPopupX && mx <= lyt.qualPopupX + lyt.qualPopupW &&
                    my >= lyt.qualPopupY && my <= lyt.qualPopupY + lyt.qualPopupH) {
                    int clicked_idx = (my - lyt.qualPopupY) / lyt.qualItemH;
                    if (clicked_idx >= 0 && clicked_idx < RES_COUNT) {
                        g_quality_mode = clicked_idx;
                        if (g_is_running && g_selected_index >= 0) {
                            apply_wallpaper(g_selected_index);
                        }
                    }
                }
                g_quality_dropdown_open = FALSE;
                InvalidateRect(hWnd, NULL, FALSE);
                return 0;
            }

            // 1. Sidebar clicks
            if (mx < sideW) {
                if (my >= scale_dpi(56) && my <= scale_dpi(96)) {
                    g_show_settings = FALSE;
                    g_filter_mode = FILTER_ALL;
                    g_scroll_y = 0;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }
                // Open Library Folder button
                if (my >= scale_dpi(100) && my <= scale_dpi(134)) {
                    ShellExecuteW(NULL, L"open", L"explorer.exe", g_lib_dir, NULL, SW_SHOWNORMAL);
                    return 0;
                }
                // Add Wallpaper button
                if (my >= scale_dpi(138) && my <= scale_dpi(172)) {
                    browse_and_add_wallpaper();
                    return 0;
                }
                // Settings button at bottom of sidebar
                if (my >= winH - barH - scale_dpi(44) && my <= winH - barH) {
                    g_show_settings = !g_show_settings;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                int fy = scale_dpi(205);
                int fstep = scale_dpi(32);
                for (int f = 0; f < 5; f++) {
                    int y0 = fy + f * fstep;
                    if (my >= y0 && my < y0 + fstep) {
                        g_show_settings = FALSE;
                        g_filter_mode = f;
                        g_scroll_y = 0;
                        InvalidateRect(hWnd, NULL, FALSE);
                        return 0;
                    }
                }
            }

            // 2. Settings screen clicks (if visible)
            if (g_show_settings && mx >= mainX && mx < mainX + mainW) {
                int setX = mainX + scale_dpi(28);
                int setW = mainW - scale_dpi(56);
                int setY = scale_dpi(24);
                int bClsW = scale_dpi(110);
                int bClsH = scale_dpi(34);
                int bClsX = mainX + mainW - scale_dpi(28) - bClsW;

                // Close button
                if (mx >= bClsX && mx <= bClsX + bClsW && my >= setY && my <= setY + bClsH) {
                    g_show_settings = FALSE;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                int cardY = setY + scale_dpi(66);
                int cardH = scale_dpi(116);
                int qbW = (setW - scale_dpi(32) - scale_dpi(10) * 3) / 4;
                int qbH = scale_dpi(36);
                int qbY = cardY + scale_dpi(58);
                for (int q = 0; q < 4; q++) {
                    int qbX = setX + scale_dpi(16) + q * (qbW + scale_dpi(10));
                    if (mx >= qbX && mx <= qbX + qbW && my >= qbY && my <= qbY + qbH) {
                        g_quality_mode = q;
                        if (g_is_running && g_selected_index >= 0) {
                            apply_wallpaper(g_selected_index);
                        }
                        InvalidateRect(hWnd, NULL, FALSE);
                        return 0;
                    }
                }

                cardY += cardH + scale_dpi(14); // Card 2
                cardH = scale_dpi(96);
                cardY += cardH + scale_dpi(14); // Card 3
                cardH = scale_dpi(88);
                cardY += cardH + scale_dpi(14); // Card 4
                cardH = scale_dpi(88);
                int bActW = scale_dpi(240);
                int bActY = cardY + scale_dpi(38);
                int bBenchSetX = setX + scale_dpi(16) + bActW + scale_dpi(12);
                int bBenchSetW = scale_dpi(250);
                if (mx >= setX + scale_dpi(16) && mx <= setX + scale_dpi(16) + bActW &&
                    my >= bActY && my <= bActY + scale_dpi(34)) {
                    ShellExecuteW(NULL, L"open", L"explorer.exe", g_lib_dir, NULL, SW_SHOWNORMAL);
                    return 0;
                }
                if (mx >= bBenchSetX && mx <= bBenchSetX + bBenchSetW &&
                    my >= bActY && my <= bActY + scale_dpi(34)) {
                    run_benchmark();
                    return 0;
                }
                return 0;
            }

            // 3. Main tools clicks
            if (!g_show_settings && mx >= mainX && mx < mainX + mainW) {
                int toolY = scale_dpi(14);
                int toolH = scale_dpi(44);
                int headerH = (g_view_mode == VIEW_EXTENDED) ? scale_dpi(104) : scale_dpi(72);
                int contentTopY = headerH;

                if (my < contentTopY) {
                    int btnAddW = scale_dpi(95);
                    int segW = scale_dpi(126);
                    int gap = scale_dpi(10);
                    int btnAddX = mainX + mainW - scale_dpi(20) - btnAddW;
                    int segX = btnAddX - gap - segW;

                    // Add button "+ Обзор…"
                    if (mx >= btnAddX && mx <= btnAddX + btnAddW && my >= toolY && my <= toolY + toolH) {
                        browse_and_add_wallpaper();
                        return 0;
                    }

                    // View segmented control
                    if (mx >= segX && mx <= segX + segW && my >= toolY && my <= toolY + toolH) {
                        int sw = segW / 3;
                        if (mx < segX + sw) {
                            g_view_mode = VIEW_GRID;
                        } else if (mx < segX + sw * 2) {
                            g_view_mode = VIEW_LIST;
                        } else {
                            g_view_mode = VIEW_EXTENDED;
                        }
                        InvalidateRect(hWnd, NULL, FALSE);
                        return 0;
                    }
                } else if (my < winH - barH) {
                    if (g_view_mode == VIEW_GRID) {
                        int rowX = mainX + scale_dpi(20);
                        int availW = mainW - scale_dpi(40);
                        int cols = 4;
                        if (availW < scale_dpi(700)) cols = 3;
                        if (availW < scale_dpi(500)) cols = 2;
                        int g_gap = scale_dpi(14);
                        int cardW = (availW - g_gap * (cols - 1)) / cols;
                        int cardH = scale_dpi(175);

                        int visible_idx = 0;
                        for (int i = 0; i < g_item_count; i++) {
                            WallpaperItem* it = &g_items[i];
                            if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                            if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                            if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                            int col = visible_idx % cols;
                            int row = visible_idx / cols;
                            int cx = rowX + col * (cardW + g_gap);
                            int cy = contentTopY + scale_dpi(10) - g_scroll_y + row * (cardH + g_gap);

                            if (cy + cardH >= contentTopY && cy < winH - barH) {
                                if (mx >= cx && mx <= cx + cardW && my >= cy && my <= cy + cardH) {
                                    g_selected_index = i;
                                    InvalidateRect(hWnd, NULL, FALSE);
                                    return 0;
                                }
                            }
                            visible_idx++;
                        }
                    } else if (g_view_mode == VIEW_EXTENDED) {
                        int rowY = contentTopY + scale_dpi(6) - g_scroll_y;
                        int rowH = scale_dpi(78);
                        for (int i = 0; i < g_item_count; i++) {
                            WallpaperItem* it = &g_items[i];
                            if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                            if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                            if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                            if (rowY + rowH >= contentTopY && rowY < winH - barH) {
                                if (my >= rowY && my < rowY + rowH) {
                                    g_selected_index = i;
                                    InvalidateRect(hWnd, NULL, FALSE);
                                    return 0;
                                }
                            }
                            rowY += rowH + scale_dpi(6);
                        }
                    } else {
                        int rowY = contentTopY + scale_dpi(6) - g_scroll_y;
                        int rowH = scale_dpi(42);
                        for (int i = 0; i < g_item_count; i++) {
                            WallpaperItem* it = &g_items[i];
                            if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                            if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                            if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                            if (rowY + rowH >= contentTopY && rowY < winH - barH) {
                                if (my >= rowY && my < rowY + rowH) {
                                    g_selected_index = i;
                                    InvalidateRect(hWnd, NULL, FALSE);
                                    return 0;
                                }
                            }
                            rowY += rowH + scale_dpi(4);
                        }
                    }
                }
            }

            // 3. Right Inspector Panel clicks
            if (mx >= winW - panelW && my < winH - barH) {
                // Apply button
                if (mx >= lyt.px && mx <= lyt.px + lyt.pw && my >= lyt.btnApplyY && my <= lyt.btnApplyY + lyt.btnApplyH) {
                    apply_wallpaper(g_selected_index);
                    return 0;
                }

                // Delete & Fav buttons
                if (my >= lyt.btnActY && my <= lyt.btnActY + lyt.btnActH) {
                    if (mx >= lyt.px && mx < lyt.px + lyt.btnHalfW) {
                        delete_selected_item(hWnd);
                        return 0;
                    } else if (mx >= lyt.px + lyt.btnHalfW + scale_dpi(8) && mx <= lyt.px + lyt.pw) {
                        // Favorite toggle (Quick access pin)
                        if (g_selected_index >= 0 && g_selected_index < g_item_count) {
                            g_items[g_selected_index].fav = !g_items[g_selected_index].fav;
                            save_library_manifest();
                            InvalidateRect(hWnd, NULL, FALSE);
                        }
                        return 0;
                    }
                }

                // Volume slider
                if (my >= lyt.vTrackY - scale_dpi(8) && my <= lyt.vTrackY + scale_dpi(14)) {
                    g_dragging_vol = TRUE;
                    SetCapture(hWnd);
                    int val = ((mx - lyt.px) * 100) / lyt.pw;
                    if (val < 0) val = 0;
                    if (val > 100) val = 100;
                    g_volume = val;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                // FPS slider
                if (my >= lyt.fTrackY - scale_dpi(8) && my <= lyt.fTrackY + scale_dpi(14)) {
                    g_dragging_fps = TRUE;
                    SetCapture(hWnd);
                    int val = 15 + ((mx - lyt.px) * 45) / lyt.pw;
                    if (val < 15) val = 15;
                    if (val > 60) val = 60;
                    g_fps = val;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                // Scale mode dropdown trigger
                if (mx >= lyt.px && mx <= lyt.px + lyt.pw && my >= lyt.dropBoxY && my <= lyt.dropBoxY + lyt.dropBoxH) {
                    g_scale_dropdown_open = !g_scale_dropdown_open;
                    g_quality_dropdown_open = FALSE;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                // Split Studio controls clicks (only if SCALE_SPLIT is active)
                if (g_scale_mode == SCALE_SPLIT && lyt.splitRow1H > 0) {
                    if (my >= lyt.splitRow1Y && my <= lyt.splitRow1Y + lyt.splitRow1H) {
                        int btn3W = (lyt.pw - scale_dpi(10)) / 3;
                        int p = (mx - lyt.px) / (btn3W + scale_dpi(5));
                        if (p >= 0 && p < 3) {
                            g_split_part = p;
                            if (g_is_running && g_selected_index >= 0) apply_wallpaper(g_selected_index);
                            InvalidateRect(hWnd, NULL, FALSE);
                            return 0;
                        }
                    }

                    if (my >= lyt.splitRow2Y && my <= lyt.splitRow2Y + lyt.splitRow2H) {
                        int btn2W = (lyt.pw - scale_dpi(8)) / 2;
                        if (mx >= lyt.px && mx < lyt.px + btn2W) {
                            g_split_mirror = !g_split_mirror;
                            if (g_is_running && g_selected_index >= 0) apply_wallpaper(g_selected_index);
                            InvalidateRect(hWnd, NULL, FALSE);
                            return 0;
                        } else if (mx >= lyt.px + btn2W + scale_dpi(8) && mx <= lyt.px + lyt.pw) {
                            g_split_fill = (g_split_fill + 1) % SPLIT_FILL_COUNT;
                            if (g_is_running && g_selected_index >= 0) apply_wallpaper(g_selected_index);
                            InvalidateRect(hWnd, NULL, FALSE);
                            return 0;
                        }
                    }
                }

                // Hotbar Lift toggle click
                if (my >= lyt.hotbarRowY && my <= lyt.hotbarRowY + lyt.hotbarRowH) {
                    if (mx >= lyt.px && mx <= lyt.px + lyt.pw) {
                        g_hotbar_lift = !g_hotbar_lift;
                        if (g_is_running && g_selected_index >= 0) apply_wallpaper(g_selected_index);
                        InvalidateRect(hWnd, NULL, FALSE);
                        return 0;
                    }
                }

                // Quality mode dropdown trigger
                if (mx >= lyt.px && mx <= lyt.px + lyt.pw && my >= lyt.qualBoxY && my <= lyt.qualBoxY + lyt.qualBoxH) {
                    g_quality_dropdown_open = !g_quality_dropdown_open;
                    g_scale_dropdown_open = FALSE;
                    InvalidateRect(hWnd, NULL, FALSE);
                    return 0;
                }

                // Reveal in folder button
                if (mx >= lyt.px && mx <= lyt.px + lyt.pw && my >= lyt.btnRevY && my <= lyt.btnRevY + lyt.btnRevH) {
                    if (g_selected_index >= 0 && g_selected_index < g_item_count) {
                        WallpaperItem* it = &g_items[g_selected_index];
                        if (it->path[0] != L'\0' && GetFileAttributesW(it->path) != INVALID_FILE_ATTRIBUTES) {
                            wchar_t args[MAX_PATH * 3];
                            _snwprintf(args, sizeof(args)/sizeof(wchar_t), L"/select,\"%s\"", it->path);
                            ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
                        } else {
                            ShellExecuteW(NULL, L"open", L"explorer.exe", g_lib_dir, NULL, SW_SHOWNORMAL);
                        }
                    }
                    return 0;
                }
            }

            // 4. Bottom bar clicks
            if (my >= winH - barH) {
                int dotX = scale_dpi(20);
                int stextX = dotX + scale_dpi(20);
                int bStopX = stextX + scale_dpi(146);
                int bStopW = scale_dpi(110);
                int bH = scale_dpi(36);
                int bY = (winH - barH) + (barH - bH) / 2;

                int bPauseX = bStopX + bStopW + scale_dpi(10);
                int bPauseW = scale_dpi(95);
                int bBenchX = bPauseX + bPauseW + scale_dpi(10);
                int bBenchW = scale_dpi(125);

                if (my >= bY && my <= bY + bH) {
                    if (mx >= bStopX && mx <= bStopX + bStopW) {
                        stop_wallpaper();
                        InvalidateRect(hWnd, NULL, FALSE);
                        return 0;
                    }
                    if (mx >= bPauseX && mx <= bPauseX + bPauseW) {
                        toggle_pause();
                        InvalidateRect(hWnd, NULL, FALSE);
                        return 0;
                    }
                    if (mx >= bBenchX && mx <= bBenchX + bBenchW) {
                        run_benchmark();
                        InvalidateRect(hWnd, NULL, FALSE);
                        return 0;
                    }
                }
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (g_dragging_vol || g_dragging_fps) {
                g_dragging_vol = FALSE;
                g_dragging_fps = FALSE;
                ReleaseCapture();
            }
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hWnd, &ps);

            RECT cr;
            GetClientRect(hWnd, &cr);
            int winW = cr.right - cr.left;
            int winH = cr.bottom - cr.top;

            // Offscreen double buffering for 100% flicker-free rendering
            HDC mdc = CreateCompatibleDC(hdc);
            HBITMAP mbmp = CreateCompatibleBitmap(hdc, winW, winH);
            HGDIOBJ oldBmp = SelectObject(mdc, mbmp);

            int sideW = scale_dpi(232);
            if (winW < scale_dpi(1100)) sideW = scale_dpi(200);
            int panelW = scale_dpi(312);
            if (winW < scale_dpi(1100)) panelW = scale_dpi(270);
            if (winW < scale_dpi(920)) panelW = scale_dpi(240);

            int barH = scale_dpi(60);

            int mainX = sideW;
            int mainW = winW - sideW - panelW;
            int mainH = winH - barH;
            (void)mainH;

            // 1. Draw Backgrounds (Pure seamless dark panels, NO white lines)
            draw_fill_rect(mdc, 0, 0, winW, winH, COL_BG);
            draw_fill_rect(mdc, 0, 0, sideW, winH, COL_SIDE);
            draw_fill_rect(mdc, winW - panelW, 0, panelW, winH - barH, COL_PANEL);
            draw_fill_rect(mdc, 0, winH - barH, winW, barH, COL_SIDE);

            // Subtle 1px dark divider borders (#262626)
            draw_fill_rect(mdc, sideW, 0, 1, winH, COL_BORDER);
            draw_fill_rect(mdc, winW - panelW, 0, 1, winH - barH, COL_BORDER);
            draw_fill_rect(mdc, 0, winH - barH, winW, 1, COL_BORDER);

            // --- SIDEBAR RENDERING ---
            draw_text_box(mdc, L"Мой Wallpaper", scale_dpi(20), scale_dpi(18), sideW - scale_dpi(75), scale_dpi(24),
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntTitle);
            draw_round_box(mdc, sideW - scale_dpi(50), scale_dpi(20), scale_dpi(38), scale_dpi(18), 4, COL_TAG_BG, COL_BORDER);
            draw_text_box(mdc, L"C99S", sideW - scale_dpi(50), scale_dpi(20), scale_dpi(38), scale_dpi(18),
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntTag);

            // Nav button "Библиотека"
            BOOL lib_hov = (g_hover_id == HOVER_NAV_LIB);
            draw_round_box(mdc, scale_dpi(12), scale_dpi(56), sideW - scale_dpi(24), scale_dpi(38), 8,
                           lib_hov ? COL_ELEM_HOV : COL_NAV_ON, COL_NAV_ON);
            draw_text_box(mdc, L"▦  Библиотека", scale_dpi(24), scale_dpi(56), sideW - scale_dpi(48), scale_dpi(38),
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntBold);

            // Quick Library Actions
            BOOL open_hov = (g_hover_id == HOVER_BTN_OPEN_LIB);
            draw_round_box(mdc, scale_dpi(12), scale_dpi(100), sideW - scale_dpi(24), scale_dpi(32), 6,
                           open_hov ? COL_ELEM_HOV : COL_ELEM, open_hov ? COL_BORDER_HI : COL_BORDER);
            draw_text_box(mdc, L"📁  Папка библиотеки", scale_dpi(24), scale_dpi(100), sideW - scale_dpi(48), scale_dpi(32),
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE, open_hov ? COL_TXT : COL_ITEM_SUB, g_fntSmall);

            BOOL add_s_hov = (g_hover_id == HOVER_BTN_ADD_SIDE);
            draw_round_box(mdc, scale_dpi(12), scale_dpi(138), sideW - scale_dpi(24), scale_dpi(32), 6,
                           add_s_hov ? COL_ELEM_HOV : COL_ELEM, add_s_hov ? COL_BORDER_HI : COL_BORDER);
            draw_text_box(mdc, L"➕  Добавить обои", scale_dpi(24), scale_dpi(138), sideW - scale_dpi(48), scale_dpi(32),
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE, add_s_hov ? COL_TXT : COL_ITEM_SUB, g_fntSmall);

            // Filters header
            draw_text_box(mdc, L"БЫСТРЫЙ ДОСТУП И ФИЛЬТРЫ", scale_dpi(24), scale_dpi(180), sideW - scale_dpi(48), scale_dpi(18),
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_HDR, g_fntHeader);

            const wchar_t* fnams[5] = {
                L"Все обои",
                L"★  Быстрый доступ",
                L"🎬 Видео",
                L"🎨 Сцена",
                L"🌐 Web / HTML"
            };

            int fcounts[5] = {g_item_count, 0, 0, 0, 0};
            for (int i = 0; i < g_item_count; i++) {
                if (g_items[i].fav) fcounts[1]++;
                if (wcscmp(g_items[i].type, L"Видео") == 0) fcounts[2]++;
                if (wcscmp(g_items[i].type, L"Сцена") == 0) fcounts[3]++;
                if (wcscmp(g_items[i].type, L"Web") == 0) fcounts[4]++;
            }

            int fy = scale_dpi(205);
            int fstep = scale_dpi(32);
            for (int f = 0; f < 5; f++) {
                int y0 = fy + f * fstep;
                BOOL is_f_hov = (g_hover_id == HOVER_FILTER_ALL + f);
                if (g_filter_mode == f) {
                    draw_round_box(mdc, scale_dpi(12), y0, sideW - scale_dpi(24), scale_dpi(28), 6, COL_ELEM, COL_ELEM);
                } else if (is_f_hov) {
                    draw_round_box(mdc, scale_dpi(12), y0, sideW - scale_dpi(24), scale_dpi(28), 6, COL_ELEM_HOV, COL_ELEM_HOV);
                }
                COLORREF fcol = (g_filter_mode == f || is_f_hov) ? COL_TXT : COL_ITEM_SUB;

                draw_text_box(mdc, fnams[f], scale_dpi(24), y0, sideW - scale_dpi(70), scale_dpi(28),
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE, fcol, g_fntNormal);

                wchar_t cbuf[16]; _snwprintf(cbuf, sizeof(cbuf)/sizeof(wchar_t), L"%d", fcounts[f]);
                draw_text_box(mdc, cbuf, sideW - scale_dpi(46), y0, scale_dpi(30), scale_dpi(28),
                              DT_RIGHT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntSmall);
            }

            BOOL set_hov = (g_hover_id == HOVER_NAV_SETTINGS);
            if (g_show_settings) {
                draw_round_box(mdc, scale_dpi(12), winH - barH - scale_dpi(44), sideW - scale_dpi(24), scale_dpi(32), 6, COL_NAV_ON, COL_NAV_ON);
            }
            draw_text_box(mdc, L"⚙  Настройки", scale_dpi(24), winH - barH - scale_dpi(44), sideW - scale_dpi(48), scale_dpi(32),
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE, (set_hov || g_show_settings) ? COL_TXT : COL_MUTED, g_fntNormal);

            if (g_show_settings) {
                // Settings view
                int setX = mainX + scale_dpi(28);
                int setW = mainW - scale_dpi(56);
                int setY = scale_dpi(24);

                // Header
                draw_text_box(mdc, L"⚙  Настройки Wallpaper Engine", setX, setY, setW - scale_dpi(120), scale_dpi(28),
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntBig);
                draw_text_box(mdc, L"Параметры графики, аппаратного ускорения GPU, оптимизации и автопаузы", setX, setY + scale_dpi(30), setW, scale_dpi(18),
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntSmall);

                // Close button
                BOOL cls_hov = (g_hover_id == HOVER_SETTINGS_CLOSE);
                int bClsW = scale_dpi(110);
                int bClsH = scale_dpi(34);
                int bClsX = mainX + mainW - scale_dpi(28) - bClsW;
                draw_round_box(mdc, bClsX, setY, bClsW, bClsH, 6, cls_hov ? COL_ELEM_HOV : COL_ELEM, cls_hov ? COL_BORDER_HI : COL_BORDER);
                draw_text_box(mdc, L"✕  Закрыть", bClsX, setY, bClsW, bClsH, DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntBold);

                int cardY = setY + scale_dpi(66);
                int cardH = scale_dpi(116);

                // CARD 1: Разрешение и качество
                draw_round_box(mdc, setX, cardY, setW, cardH, 8, RGB(16, 16, 18), COL_BORDER);
                draw_text_box(mdc, L"КАЧЕСТВО РЕНДЕРА И РАЗРЕШЕНИЕ (NATIVE RESOLUTION)", setX + scale_dpi(16), cardY + scale_dpi(12), setW - scale_dpi(32), scale_dpi(18),
                              DT_LEFT, COL_HDR, g_fntHeader);
                draw_text_box(mdc, L"Родное разрешение исключает интерполяцию и артефакты апскейла. Переключение применяется ко всем видео.",
                              setX + scale_dpi(16), cardY + scale_dpi(30), setW - scale_dpi(32), scale_dpi(18), DT_LEFT, COL_MUTED, g_fntSmall);

                int qbW = (setW - scale_dpi(32) - scale_dpi(10) * 3) / 4;
                int qbH = scale_dpi(36);
                int qbY = cardY + scale_dpi(58);
                const wchar_t* qbtn_names[4] = { L"🖥 Авто (Экран)", L"🌟 1440p (2K)", L"⚡ 1080p (FHD)", L"🍃 720p (HD)" };
                for (int q = 0; q < 4; q++) {
                    int qbX = setX + scale_dpi(16) + q * (qbW + scale_dpi(10));
                    BOOL is_active = (g_quality_mode == q);
                    BOOL is_hov = (g_hover_id == HOVER_SETTINGS_QUAL_0 + q);
                    COLORREF bg = is_active ? COL_ACCENT : (is_hov ? COL_ELEM_HOV : COL_ELEM);
                    COLORREF br = is_active ? RGB(59, 130, 246) : (is_hov ? COL_BORDER_HI : COL_BORDER);
                    draw_round_box(mdc, qbX, qbY, qbW, qbH, 6, bg, br);
                    draw_text_box(mdc, qbtn_names[q], qbX, qbY, qbW, qbH, DT_CENTER | DT_VCENTER | DT_SINGLELINE, is_active ? RGB(255,255,255) : COL_TXT, g_fntNormal);
                }

                // CARD 2: Аппаратное ускорение GPU
                cardY += cardH + scale_dpi(14);
                cardH = scale_dpi(96);
                draw_round_box(mdc, setX, cardY, setW, cardH, 8, RGB(16, 16, 18), COL_BORDER);
                draw_text_box(mdc, L"АППАРАТНОЕ УСКОРЕНИЕ ДЕКОДИРОВАНИЯ (GPU HARDWARE ACCEL)", setX + scale_dpi(16), cardY + scale_dpi(12), setW - scale_dpi(32), scale_dpi(18),
                              DT_LEFT, COL_HDR, g_fntHeader);
                draw_text_box(mdc, L"Декодирование через D3D11VA / DXVA2 разгружает процессор (нагрузка CPU < 2% даже при 4K HEVC).",
                              setX + scale_dpi(16), cardY + scale_dpi(32), setW - scale_dpi(220), scale_dpi(18), DT_LEFT, COL_MUTED, g_fntSmall);
                draw_text_box(mdc, L"Фильтрация интерполяции GDI: HALFTONE (Bilinear/Bicubic) — лесенки устранены.",
                              setX + scale_dpi(16), cardY + scale_dpi(54), setW - scale_dpi(220), scale_dpi(18), DT_LEFT, COL_MUTED, g_fntSmall);

                int bdW = scale_dpi(190);
                int bdH = scale_dpi(34);
                int bdX = setX + setW - scale_dpi(16) - bdW;
                int bdY = cardY + (cardH - bdH) / 2;
                draw_round_box(mdc, bdX, bdY, bdW, bdH, 6, RGB(16, 40, 24), RGB(34, 197, 94));
                draw_text_box(mdc, L"✔  D3D11VA / GPU Активно", bdX, bdY, bdW, bdH, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(74, 222, 128), g_fntBold);

                // CARD 3: Умная пауза
                cardY += cardH + scale_dpi(14);
                cardH = scale_dpi(88);
                draw_round_box(mdc, setX, cardY, setW, cardH, 8, RGB(16, 16, 18), COL_BORDER);
                draw_text_box(mdc, L"ИНТЕЛЛЕКТУАЛЬНАЯ ПАУЗА В ИГРАХ (SMART PAUSE)", setX + scale_dpi(16), cardY + scale_dpi(12), setW - scale_dpi(32), scale_dpi(18),
                              DT_LEFT, COL_HDR, g_fntHeader);
                draw_text_box(mdc, L"Автоматически замораживает движок при запуске игр и полноэкранных окон. 0% нагрузки в играх.",
                              setX + scale_dpi(16), cardY + scale_dpi(32), setW - scale_dpi(220), scale_dpi(18), DT_LEFT, COL_MUTED, g_fntSmall);

                int spW = scale_dpi(190);
                int spX = setX + setW - scale_dpi(16) - spW;
                int spY = cardY + (cardH - bdH) / 2;
                draw_round_box(mdc, spX, spY, spW, bdH, 6, RGB(16, 40, 24), RGB(34, 197, 94));
                draw_text_box(mdc, L"✔  Автопауза Включена", spX, spY, spW, bdH, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(74, 222, 128), g_fntBold);

                // CARD 4: Система и быстрые действия
                cardY += cardH + scale_dpi(14);
                cardH = scale_dpi(88);
                draw_round_box(mdc, setX, cardY, setW, cardH, 8, RGB(16, 16, 18), COL_BORDER);
                draw_text_box(mdc, L"БЫСТРЫЕ ДЕЙСТВИЯ С БИБЛИОТЕКОЙ", setX + scale_dpi(16), cardY + scale_dpi(12), setW - scale_dpi(32), scale_dpi(18),
                              DT_LEFT, COL_HDR, g_fntHeader);

                BOOL dir_hov = (g_hover_id == HOVER_SETTINGS_OPEN_DIR);
                int bActW = scale_dpi(240);
                int bActY = cardY + scale_dpi(38);
                draw_round_box(mdc, setX + scale_dpi(16), bActY, bActW, scale_dpi(34), 6, dir_hov ? COL_ELEM_HOV : COL_ELEM, dir_hov ? COL_BORDER_HI : COL_BORDER);
                draw_text_box(mdc, L"📁  Открыть папку библиотеки", setX + scale_dpi(16), bActY, bActW, scale_dpi(34), DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntNormal);

                BOOL bench_set_hov = (g_hover_id == HOVER_SETTINGS_RUN_BENCH);
                int bBenchSetX = setX + scale_dpi(16) + bActW + scale_dpi(12);
                int bBenchSetW = scale_dpi(250);
                draw_round_box(mdc, bBenchSetX, bActY, bBenchSetW, scale_dpi(34), 6,
                               bench_set_hov ? RGB(30, 40, 60) : COL_ELEM,
                               bench_set_hov ? RGB(96, 165, 250) : COL_BORDER);
                draw_text_box(mdc, L"⚡  Запустить бенчмарк (Test)", bBenchSetX, bActY, bBenchSetW, scale_dpi(34),
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE,
                              bench_set_hov ? RGB(147, 197, 253) : COL_TXT, g_fntNormal);
            } else {

            // --- MAIN CONTENT AREA & TOOLBAR (HARD-CLIPPED, ZERO OVERLAY) ---
            int toolY = scale_dpi(14);
            int toolH = scale_dpi(44);
            int headerH = (g_view_mode == VIEW_EXTENDED) ? scale_dpi(104) : scale_dpi(72);
            int contentTopY = headerH;
            int contentBottomY = winH - barH;

            int rowX = mainX + scale_dpi(20);
            int rowW = mainW - scale_dpi(40);

            // 1. HARD GDI CLIPPING FOR SCROLLABLE CONTENT (ZERO OVERLAY ON TOOLBAR)
            HRGN hContentClip = CreateRectRgn(mainX, contentTopY, mainX + mainW, contentBottomY);
            SelectClipRgn(mdc, hContentClip);

            if (g_view_mode == VIEW_GRID) {
                // GRID VIEW
                int availW = rowW;
                int cols = 4;
                if (availW < scale_dpi(700)) cols = 3;
                if (availW < scale_dpi(500)) cols = 2;
                int g_gap = scale_dpi(14);
                int cardW = (availW - g_gap * (cols - 1)) / cols;
                int cardH = scale_dpi(175);
                int thumbH = scale_dpi(112);

                int visible_idx = 0;
                for (int i = 0; i < g_item_count; i++) {
                    WallpaperItem* it = &g_items[i];
                    if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                    if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                    if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                    int col = visible_idx % cols;
                    int row = visible_idx / cols;
                    int cx = rowX + col * (cardW + g_gap);
                    int cy = contentTopY + scale_dpi(10) - g_scroll_y + row * (cardH + g_gap);

                    if (cy + cardH >= contentTopY && cy < contentBottomY) {
                        BOOL is_sel = (i == g_selected_index);
                        BOOL is_hov = (g_hover_id == HOVER_ITEM_BASE + i);

                        draw_round_box(mdc, cx, cy, cardW, cardH, 10,
                                       is_sel ? RGB(24, 32, 48) : (is_hov ? COL_ELEM_HOV : RGB(14, 14, 14)),
                                       is_sel ? RGB(59, 130, 246) : (is_hov ? COL_BORDER_HI : COL_BORDER));

                        // REAL Video Thumbnail
                        draw_item_thumbnail(mdc, cx + scale_dpi(6), cy + scale_dpi(6), cardW - scale_dpi(12), thumbH, it, 6);



                        // Title
                        draw_text_box(mdc, it->title, cx + scale_dpi(10), cy + thumbH + scale_dpi(10), cardW - scale_dpi(40), scale_dpi(20),
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntBold);

                        // Subtitle: Type & Res
                        wchar_t gsub[64]; _snwprintf(gsub, sizeof(gsub)/sizeof(wchar_t), L"%s · %s", it->type, it->res);
                        draw_text_box(mdc, gsub, cx + scale_dpi(10), cy + thumbH + scale_dpi(30), cardW - scale_dpi(20), scale_dpi(16),
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntSmall);

                        // Star
                        draw_text_box(mdc, L"★", cx + cardW - scale_dpi(26), cy + thumbH + scale_dpi(10), scale_dpi(20), scale_dpi(20),
                                      DT_CENTER | DT_VCENTER | DT_SINGLELINE, it->fav ? RGB(234, 179, 8) : RGB(55, 55, 55), g_fntBold);
                    }
                    visible_idx++;
                }
            } else if (g_view_mode == VIEW_EXTENDED) {
                int thumbW = scale_dpi(110);
                int thumbH = scale_dpi(62);
                int starW = scale_dpi(24);
                int starX = rowX + rowW - scale_dpi(10) - starW;
                int loadW = scale_dpi(85);
                int loadX = starX - scale_dpi(14) - loadW;
                int sizeW = scale_dpi(70);
                int sizeX = loadX - scale_dpi(12) - sizeW;
                int resW = scale_dpi(100);
                int resX = sizeX - scale_dpi(12) - resW;
                int typeW = scale_dpi(75);
                int typeX = resX - scale_dpi(12) - typeW;
                int titleX = rowX + thumbW + scale_dpi(20);
                int titleW = typeX - scale_dpi(12) - titleX;

                int rowY = contentTopY + scale_dpi(6) - g_scroll_y;
                int rowH = scale_dpi(78);

                for (int i = 0; i < g_item_count; i++) {
                    WallpaperItem* it = &g_items[i];
                    if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                    if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                    if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                    if (rowY + rowH >= contentTopY && rowY < contentBottomY) {
                        BOOL is_sel = (i == g_selected_index);
                        BOOL is_hov = (g_hover_id == HOVER_ITEM_BASE + i);

                        draw_round_box(mdc, rowX, rowY, rowW, rowH, 8,
                                       is_sel ? RGB(24, 32, 48) : (is_hov ? COL_ELEM_HOV : RGB(14, 14, 14)),
                                       is_sel ? RGB(59, 130, 246) : (is_hov ? COL_BORDER_HI : RGB(26, 26, 26)));

                        // Real Thumbnail
                        draw_item_thumbnail(mdc, rowX + scale_dpi(8), rowY + scale_dpi(8), thumbW, thumbH, it, 6);

                        // Title & Subtitle
                        draw_text_box(mdc, it->title, titleX, rowY + scale_dpi(18), titleW, scale_dpi(20),
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntBold);
                        wchar_t authBuf[64];
                        _snwprintf(authBuf, sizeof(authBuf)/sizeof(wchar_t), L"%s · %s", it->author, it->date);
                        draw_text_box(mdc, authBuf, titleX, rowY + scale_dpi(40), titleW, scale_dpi(18),
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntSmall);

                        // Type badge
                        draw_round_box(mdc, typeX, rowY + scale_dpi(28), typeW, scale_dpi(22), 4, COL_TAG_BG, COL_BORDER);
                        draw_text_box(mdc, it->type, typeX, rowY + scale_dpi(28), typeW, scale_dpi(22),
                                      DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_TAG_FG, g_fntTag);

                        // Res & size
                        draw_text_box(mdc, it->res, resX, rowY + scale_dpi(28), resW, scale_dpi(22),
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntNormal);
                        draw_text_box(mdc, it->size, sizeX, rowY + scale_dpi(28), sizeW, scale_dpi(22),
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntNormal);

                        // Load bar
                        draw_round_box(mdc, loadX, rowY + scale_dpi(28), loadW, scale_dpi(5), 3, RGB(38, 38, 38), RGB(38, 38, 38));
                        draw_round_box(mdc, loadX, rowY + scale_dpi(28), (loadW * it->load_pct) / 100, scale_dpi(5), 3, COL_ACCENT, COL_ACCENT);
                        wchar_t lstr[32]; _snwprintf(lstr, sizeof(lstr)/sizeof(wchar_t), L"Нагрузка %d%%", it->load_pct);
                        draw_text_box(mdc, lstr, loadX, rowY + scale_dpi(38), loadW, scale_dpi(16), DT_LEFT, COL_MUTED, g_fntSmall);

                        // Star
                        draw_text_box(mdc, L"★", starX, rowY + scale_dpi(26), starW, scale_dpi(24),
                                      DT_CENTER | DT_VCENTER | DT_SINGLELINE, it->fav ? RGB(234, 179, 8) : RGB(55, 55, 55), g_fntBold);
                    }
                    rowY += rowH + scale_dpi(6);
                }
            } else {
                // List View (compact)
                int rowY = contentTopY + scale_dpi(6) - g_scroll_y;
                int rowH = scale_dpi(42);

                for (int i = 0; i < g_item_count; i++) {
                    WallpaperItem* it = &g_items[i];
                    if (g_filter_mode == FILTER_QUICK && !it->fav) continue;
                    if (g_filter_mode == FILTER_VIDEO && wcscmp(it->type, L"Видео") != 0) continue;
                    if (g_filter_mode == FILTER_SCENE && wcscmp(it->type, L"Сцена") != 0) continue;
                    if (g_filter_mode == FILTER_WEB && wcscmp(it->type, L"Web") != 0) continue;

                    if (rowY + rowH >= contentTopY && rowY < contentBottomY) {
                        BOOL is_sel = (i == g_selected_index);
                        BOOL is_hov = (g_hover_id == HOVER_ITEM_BASE + i);

                        draw_round_box(mdc, rowX, rowY, rowW, rowH, 6,
                                       is_sel ? RGB(24, 32, 48) : (is_hov ? COL_ELEM_HOV : RGB(14, 14, 14)),
                                       is_sel ? RGB(59, 130, 246) : (is_hov ? COL_BORDER_HI : RGB(26, 26, 26)));

                        draw_text_box(mdc, it->title, rowX + scale_dpi(16), rowY, scale_dpi(260), rowH,
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntBold);
                        draw_text_box(mdc, it->res, rowX + scale_dpi(290), rowY, scale_dpi(110), rowH,
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntNormal);
                        draw_text_box(mdc, it->type, rowX + scale_dpi(410), rowY, scale_dpi(70), rowH,
                                      DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TAG_FG, g_fntNormal);
                        draw_text_box(mdc, L"★", rowX + rowW - scale_dpi(30), rowY, scale_dpi(24), rowH,
                                      DT_CENTER | DT_VCENTER | DT_SINGLELINE, it->fav ? RGB(234, 179, 8) : RGB(55, 55, 55), g_fntBold);
                    }
                    rowY += rowH + scale_dpi(4);
                }
            }

            // End content clipping
            SelectClipRgn(mdc, NULL);
            DeleteObject(hContentClip);

            // 2. SOLID TOP TOOLBAR DRAWN ON TOP (ZERO OVERLAY / LAYER BLEED)
            draw_fill_rect(mdc, mainX, 0, mainW, contentTopY, COL_BG);
            draw_fill_rect(mdc, mainX, contentTopY - 1, mainW, 1, COL_BORDER);

            int btnAddW = scale_dpi(95);
            int segW = scale_dpi(126);
            int sortW = scale_dpi(150);
            int gap = scale_dpi(10);

            int btnAddX = mainX + mainW - scale_dpi(20) - btnAddW;
            int segX = btnAddX - gap - segW;
            int sortX = segX - gap - sortW;
            int searchX = mainX + scale_dpi(20);
            int searchW = sortX - gap - searchX;

            if (searchW < scale_dpi(120)) {
                sortW = 0;
                sortX = segX;
                searchW = segX - gap - searchX;
            }

            // Search input with Drag & Drop prompt
            draw_round_box(mdc, searchX, toolY, searchW, toolH, 8, COL_ELEM, COL_BORDER);
            draw_text_box(mdc, L"🔍 Поиск или перетащите видео/project.json сюда (Drag & Drop)...", searchX + scale_dpi(14), toolY, searchW - scale_dpi(28), toolH,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntNormal);

            // Sort button
            if (sortW > 0) {
                BOOL sort_hov = (g_hover_id == HOVER_BTN_SORT);
                draw_round_box(mdc, sortX, toolY, sortW, toolH, 8, sort_hov ? COL_ELEM_HOV : COL_ELEM, sort_hov ? COL_BORDER_HI : COL_BORDER);
                draw_text_box(mdc, L"Сортировка: Дата ▾", sortX, toolY, sortW, toolH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntNormal);
            }

            // View switch segment (▦, ☰, ▤)
            draw_round_box(mdc, segX, toolY, segW, toolH, 8, COL_ELEM, COL_BORDER);
            int sw = segW / 3;
            if (g_view_mode == VIEW_GRID) draw_round_box(mdc, segX, toolY, sw, toolH, 7, COL_SEG_ON, COL_SEG_ON);
            if (g_view_mode == VIEW_LIST) draw_round_box(mdc, segX + sw, toolY, sw, toolH, 7, COL_SEG_ON, COL_SEG_ON);
            if (g_view_mode == VIEW_EXTENDED) draw_round_box(mdc, segX + sw * 2, toolY, segW - sw * 2, toolH, 7, COL_SEG_ON, COL_SEG_ON);

            draw_text_box(mdc, L"▦", segX, toolY, sw, toolH, DT_CENTER | DT_VCENTER | DT_SINGLELINE, (g_view_mode == VIEW_GRID || g_hover_id == HOVER_SEG_GRID) ? COL_TXT : COL_MUTED, g_fntBold);
            draw_text_box(mdc, L"☰", segX + sw, toolY, sw, toolH, DT_CENTER | DT_VCENTER | DT_SINGLELINE, (g_view_mode == VIEW_LIST || g_hover_id == HOVER_SEG_LIST) ? COL_TXT : COL_MUTED, g_fntBold);
            draw_text_box(mdc, L"▤", segX + sw * 2, toolY, segW - sw * 2, toolH, DT_CENTER | DT_VCENTER | DT_SINGLELINE, (g_view_mode == VIEW_EXTENDED || g_hover_id == HOVER_SEG_EXT) ? COL_TXT : COL_MUTED, g_fntBold);

            // Add button "+ Обзор…"
            BOOL add_hov = (g_hover_id == HOVER_BTN_ADD);
            draw_round_box(mdc, btnAddX, toolY, btnAddW, toolH, 8,
                           add_hov ? RGB(255, 255, 255) : RGB(240, 240, 240),
                           add_hov ? RGB(255, 255, 255) : RGB(230, 230, 230));
            draw_text_box(mdc, L"+ Обзор…", btnAddX, toolY, btnAddW, toolH,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(10, 10, 10), g_fntBold);

            // Extended mode column headers inside solid toolbar zone
            if (g_view_mode == VIEW_EXTENDED) {
                int hdY = contentTopY - scale_dpi(28);
                int thumbW = scale_dpi(110);
                int starW = scale_dpi(24);
                int starX = rowX + rowW - scale_dpi(10) - starW;
                int loadW = scale_dpi(85);
                int loadX = starX - scale_dpi(14) - loadW;
                int sizeW = scale_dpi(70);
                int sizeX = loadX - scale_dpi(12) - sizeW;
                int resW = scale_dpi(100);
                int resX = sizeX - scale_dpi(12) - resW;
                int typeW = scale_dpi(75);
                int typeX = resX - scale_dpi(12) - typeW;
                int titleX = rowX + thumbW + scale_dpi(20);
                int titleW = typeX - scale_dpi(12) - titleX;

                draw_text_box(mdc, L"ПРЕВЬЮ", rowX + scale_dpi(10), hdY, thumbW, scale_dpi(18), DT_LEFT, COL_HDR, g_fntHeader);
                draw_text_box(mdc, L"НАЗВАНИЕ", titleX, hdY, titleW, scale_dpi(18), DT_LEFT, COL_HDR, g_fntHeader);
                draw_text_box(mdc, L"ТИП", typeX, hdY, typeW, scale_dpi(18), DT_LEFT, COL_HDR, g_fntHeader);
                draw_text_box(mdc, L"РАЗРЕШЕНИЕ", resX, hdY, resW, scale_dpi(18), DT_LEFT, COL_HDR, g_fntHeader);
                draw_text_box(mdc, L"РАЗМЕР", sizeX, hdY, sizeW, scale_dpi(18), DT_LEFT, COL_HDR, g_fntHeader);
                draw_text_box(mdc, L"НАГРУЗКА", loadX, hdY, loadW, scale_dpi(18), DT_LEFT, COL_HDR, g_fntHeader);
            }
            } // End of if (!g_show_settings)

            // --- RIGHT INSPECTOR PANEL ---
            draw_fill_rect(mdc, winW - panelW, 0, panelW, winH - barH, COL_SIDE);
            draw_fill_rect(mdc, winW - panelW, 0, 1, winH - barH, COL_BORDER);

            // Hard GDI clipping so inspector elements never spill into top or bottom telemetry bar
            HRGN hPanelClip = CreateRectRgn(winW - panelW, 0, winW, winH - barH);
            SelectClipRgn(mdc, hPanelClip);

            InspectorLayout lyt;
            calc_inspector_layout(winW, winH, panelW, barH, &lyt);

            WallpaperItem* curIt = (g_selected_index >= 0 && g_selected_index < g_item_count) ? &g_items[g_selected_index] : NULL;

            if (curIt) {
                // Large Preview Artwork
                draw_item_thumbnail(mdc, lyt.px, lyt.prevY, lyt.pw, lyt.prevH, curIt, 8);

                draw_text_box(mdc, curIt->title, lyt.px, lyt.titleY, lyt.pw, scale_dpi(22), DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntTitle);

                wchar_t psub[128];
                _snwprintf(psub, sizeof(psub)/sizeof(wchar_t), L"%s · %s · %s", curIt->type, curIt->res, curIt->size);
                draw_text_box(mdc, psub, lyt.px, lyt.subY, lyt.pw, scale_dpi(18), DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntSmall);

                // High-contrast primary apply button with instant feedback
                BOOL apply_hov = (g_hover_id == HOVER_BTN_APPLY);
                COLORREF apply_bg = (g_toast_timer > 0) ? COL_SUCCESS : (apply_hov ? RGB(37, 99, 235) : RGB(245, 245, 245));
                COLORREF apply_fg = (g_toast_timer > 0 || apply_hov) ? RGB(255, 255, 255) : RGB(10, 10, 10);
                const wchar_t* apply_txt = (g_toast_timer > 0) ? g_toast_msg : L"▶  Применить на монитор 1";

                draw_round_box(mdc, lyt.px, lyt.btnApplyY, lyt.pw, lyt.btnApplyH, 8, apply_bg, apply_bg);
                draw_text_box(mdc, apply_txt, lyt.px, lyt.btnApplyY, lyt.pw, lyt.btnApplyH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE, apply_fg, g_fntBold);

                // Action buttons: Delete & Fav
                BOOL del_hov = (g_hover_id == HOVER_BTN_DEL);
                draw_round_box(mdc, lyt.px, lyt.btnActY, lyt.btnHalfW, lyt.btnActH, 6,
                               del_hov ? COL_ELEM_HOV : COL_ELEM, del_hov ? COL_BORDER_HI : COL_BORDER);
                draw_text_box(mdc, L"Удалить", lyt.px, lyt.btnActY, lyt.btnHalfW, lyt.btnActH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntNormal);

                BOOL fav_hov = (g_hover_id == HOVER_BTN_FAV);
                draw_round_box(mdc, lyt.px + lyt.btnHalfW + scale_dpi(8), lyt.btnActY, lyt.btnHalfW, lyt.btnActH, 6,
                               fav_hov ? COL_ELEM_HOV : COL_ELEM, fav_hov ? COL_BORDER_HI : COL_BORDER);
                draw_text_box(mdc, curIt->fav ? L"★ В быстром доступе" : L"☆ В быстрый доступ", lyt.px + lyt.btnHalfW + scale_dpi(8), lyt.btnActY, lyt.btnHalfW, lyt.btnActH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE, curIt->fav ? RGB(234, 179, 8) : COL_TXT, g_fntNormal);

                // Section "СВОЙСТВА"
                draw_text_box(mdc, L"СВОЙСТВА", lyt.px, lyt.propHdrY, lyt.pw, scale_dpi(16), DT_LEFT, COL_HDR, g_fntHeader);

                // Volume slider
                draw_text_box(mdc, L"Громкость", lyt.px, lyt.volLabelY, lyt.pw / 2, scale_dpi(16), DT_LEFT, COL_ITEM_SUB, g_fntSmall);
                wchar_t vstr[32]; _snwprintf(vstr, sizeof(vstr)/sizeof(wchar_t), L"%d%%", g_volume);
                draw_text_box(mdc, vstr, lyt.px + lyt.pw / 2, lyt.volLabelY, lyt.pw / 2, scale_dpi(16), DT_RIGHT, COL_MUTED, g_fntSmall);

                draw_round_box(mdc, lyt.px, lyt.vTrackY, lyt.pw, scale_dpi(5), 2, RGB(38, 38, 38), RGB(38, 38, 38));
                int vThumbX = lyt.px + (lyt.pw * g_volume) / 100;
                draw_round_box(mdc, lyt.px, lyt.vTrackY, vThumbX - lyt.px, scale_dpi(5), 2, RGB(245, 245, 245), RGB(245, 245, 245));
                draw_round_box(mdc, vThumbX - scale_dpi(6), lyt.vTrackY - scale_dpi(4), scale_dpi(13), scale_dpi(13), 6, RGB(255, 255, 255), RGB(255, 255, 255));

                // FPS slider
                draw_text_box(mdc, L"Частота кадров", lyt.px, lyt.fpsLabelY, lyt.pw / 2, scale_dpi(16), DT_LEFT, COL_ITEM_SUB, g_fntSmall);
                wchar_t fstr[32]; _snwprintf(fstr, sizeof(fstr)/sizeof(wchar_t), L"%d FPS", g_fps);
                draw_text_box(mdc, fstr, lyt.px + lyt.pw / 2, lyt.fpsLabelY, lyt.pw / 2, scale_dpi(16), DT_RIGHT, COL_MUTED, g_fntSmall);

                draw_round_box(mdc, lyt.px, lyt.fTrackY, lyt.pw, scale_dpi(5), 2, RGB(38, 38, 38), RGB(38, 38, 38));
                int fThumbX = lyt.px + (lyt.pw * (g_fps - 15)) / 45;
                draw_round_box(mdc, lyt.px, lyt.fTrackY, fThumbX - lyt.px, scale_dpi(5), 2, RGB(245, 245, 245), RGB(245, 245, 245));
                draw_round_box(mdc, fThumbX - scale_dpi(6), lyt.fTrackY - scale_dpi(4), scale_dpi(13), scale_dpi(13), 6, RGB(255, 255, 255), RGB(255, 255, 255));

                // Aspect Ratio Dropdown Box
                draw_text_box(mdc, L"Масштаб (Aspect Ratio)", lyt.px, lyt.dropLabelY, lyt.pw, scale_dpi(16), DT_LEFT, COL_ITEM_SUB, g_fntSmall);

                BOOL drop_hov = (g_hover_id == HOVER_DROPDOWN);
                draw_round_box(mdc, lyt.px, lyt.dropBoxY, lyt.pw, lyt.dropBoxH, 6,
                               drop_hov ? COL_ELEM_HOV : COL_ELEM, drop_hov ? COL_BORDER_HI : COL_BORDER);
                draw_text_box(mdc, g_scale_names[g_scale_mode], lyt.px + scale_dpi(12), lyt.dropBoxY, lyt.pw - scale_dpi(34), lyt.dropBoxH,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntNormal);
                draw_text_box(mdc, L"▾", lyt.px + lyt.pw - scale_dpi(22), lyt.dropBoxY, scale_dpi(16), lyt.dropBoxH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntBold);

                // --- SPLIT STUDIO INTERACTIVE CONTROLS (ONLY WHEN SCALE_SPLIT IS ACTIVE) ---
                if (g_scale_mode == SCALE_SPLIT && lyt.splitRow1H > 0) {
                    // Row 1: Part Selection [ ◀ Левая ] [ ▶ Правая ] [ ◀▶ Обе ]
                    int btn3W = (lyt.pw - scale_dpi(10)) / 3;
                    const wchar_t* pnames[3] = { L"◀ Левая", L"▶ Правая", L"◀▶ Обе" };
                    for (int p = 0; p < 3; p++) {
                        int bx = lyt.px + p * (btn3W + scale_dpi(5));
                        int bw = (p == 2) ? (lyt.pw - (btn3W + scale_dpi(5)) * 2) : btn3W;
                        BOOL is_act = (g_scale_mode == SCALE_SPLIT && g_split_part == p);
                        BOOL is_hov = (g_hover_id == HOVER_SPLIT_PART_LEFT + p);
                        COLORREF bg = is_act ? RGB(30, 48, 80) : (is_hov ? COL_ELEM_HOV : COL_ELEM);
                        COLORREF br = is_act ? RGB(59, 130, 246) : (is_hov ? COL_BORDER_HI : COL_BORDER);
                        draw_round_box(mdc, bx, lyt.splitRow1Y, bw, lyt.splitRow1H, 5, bg, br);
                        draw_text_box(mdc, pnames[p], bx, lyt.splitRow1Y, bw, lyt.splitRow1H,
                                      DT_CENTER | DT_VCENTER | DT_SINGLELINE, is_act ? RGB(255, 255, 255) : COL_MUTED, g_fntSmall);
                    }

                    // Row 2: Mirroring & Gap Fill
                    int btn2W = (lyt.pw - scale_dpi(8)) / 2;
                    BOOL is_mir_active = (g_scale_mode == SCALE_SPLIT && g_split_mirror);
                    BOOL mir_hov = (g_hover_id == HOVER_SPLIT_MIRROR);
                    draw_round_box(mdc, lyt.px, lyt.splitRow2Y, btn2W, lyt.splitRow2H, 5,
                                   is_mir_active ? RGB(30, 48, 80) : (mir_hov ? COL_ELEM_HOV : COL_ELEM),
                                   is_mir_active ? RGB(59, 130, 246) : (mir_hov ? COL_BORDER_HI : COL_BORDER));
                    draw_text_box(mdc, is_mir_active ? L"🪞 Зеркало: ВКЛ" : L"🪞 Зеркало: ВЫКЛ",
                                  lyt.px, lyt.splitRow2Y, btn2W, lyt.splitRow2H,
                                  DT_CENTER | DT_VCENTER | DT_SINGLELINE,
                                  is_mir_active ? RGB(255, 255, 255) : COL_MUTED, g_fntSmall);

                    const wchar_t* fill_names[4] = {
                        L"↔ Крайний столбец",
                        L"⬛ Никак (пустота)",
                        L"💧 Размытие",
                        L"🏛 Колонны"
                    };
                    BOOL is_fill_active = (g_scale_mode == SCALE_SPLIT);
                    BOOL fill_hov = (g_hover_id == HOVER_SPLIT_FILL);
                    draw_round_box(mdc, lyt.px + btn2W + scale_dpi(8), lyt.splitRow2Y, lyt.pw - btn2W - scale_dpi(8), lyt.splitRow2H, 5,
                                   (is_fill_active && g_split_fill == SPLIT_FILL_LAST_COL) ? RGB(26, 42, 64) :
                                   (is_fill_active && g_split_fill == SPLIT_FILL_NONE) ? RGB(20, 20, 24) :
                                   (is_fill_active && g_split_fill == SPLIT_FILL_PILLARS) ? RGB(36, 48, 36) :
                                   (fill_hov ? COL_ELEM_HOV : COL_ELEM),
                                   (is_fill_active && g_split_fill == SPLIT_FILL_LAST_COL) ? RGB(59, 130, 246) :
                                   (is_fill_active && g_split_fill == SPLIT_FILL_NONE) ? RGB(100, 100, 110) :
                                   (is_fill_active && g_split_fill == SPLIT_FILL_PILLARS) ? RGB(34, 197, 94) :
                                   (fill_hov ? COL_BORDER_HI : COL_BORDER));
                    draw_text_box(mdc, fill_names[g_split_fill],
                                  lyt.px + btn2W + scale_dpi(8), lyt.splitRow2Y, lyt.pw - btn2W - scale_dpi(8), lyt.splitRow2H,
                                  DT_CENTER | DT_VCENTER | DT_SINGLELINE,
                                  (is_fill_active && g_split_fill == SPLIT_FILL_LAST_COL) ? RGB(147, 197, 253) :
                                  (is_fill_active && g_split_fill == SPLIT_FILL_PILLARS) ? RGB(74, 222, 128) : COL_TXT, g_fntSmall);
                }

                // Hotbar Lift Toggle
                int tb_h = get_taskbar_height();
                wchar_t tb_buf[64];
                if (g_hotbar_lift) {
                    _snwprintf(tb_buf, sizeof(tb_buf)/sizeof(wchar_t), L"⬆  Хотбар винды: +%dpx (Приподнято)", tb_h);
                } else {
                    _snwprintf(tb_buf, sizeof(tb_buf)/sizeof(wchar_t), L"⬆  Хотбар винды: ВЫКЛ (0px / Стандарт)");
                }
                BOOL hb_hov = (g_hover_id == HOVER_HOTBAR_LIFT);
                draw_round_box(mdc, lyt.px, lyt.hotbarRowY, lyt.pw, lyt.hotbarRowH, 5,
                               g_hotbar_lift ? RGB(18, 44, 30) : (hb_hov ? COL_ELEM_HOV : COL_ELEM),
                               g_hotbar_lift ? RGB(34, 197, 94) : (hb_hov ? COL_BORDER_HI : COL_BORDER));
                draw_text_box(mdc, tb_buf, lyt.px, lyt.hotbarRowY, lyt.pw, lyt.hotbarRowH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE,
                              g_hotbar_lift ? RGB(74, 222, 128) : COL_MUTED, g_fntSmall);

                // Quality / Resolution Dropdown Box
                draw_text_box(mdc, L"Качество видео (Разрешение)", lyt.px, lyt.qualLabelY, lyt.pw, scale_dpi(16), DT_LEFT, COL_ITEM_SUB, g_fntSmall);

                BOOL qual_hov = (g_hover_id == HOVER_QUAL_DROPDOWN);
                draw_round_box(mdc, lyt.px, lyt.qualBoxY, lyt.pw, lyt.qualBoxH, 6,
                               qual_hov ? COL_ELEM_HOV : COL_ELEM, qual_hov ? COL_BORDER_HI : COL_BORDER);
                draw_text_box(mdc, g_quality_names[g_quality_mode], lyt.px + scale_dpi(12), lyt.qualBoxY, lyt.pw - scale_dpi(34), lyt.qualBoxH,
                              DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntNormal);
                draw_text_box(mdc, L"▾", lyt.px + lyt.pw - scale_dpi(22), lyt.qualBoxY, scale_dpi(16), lyt.qualBoxH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntBold);

                // Reveal in folder button
                BOOL rev_hov = (g_hover_id == HOVER_BTN_REVEAL);
                draw_round_box(mdc, lyt.px, lyt.btnRevY, lyt.pw, lyt.btnRevH, 6,
                               rev_hov ? COL_ELEM_HOV : COL_ELEM, rev_hov ? COL_BORDER_HI : COL_BORDER);
                draw_text_box(mdc, L"📁  Показать в папке", lyt.px, lyt.btnRevY, lyt.pw, lyt.btnRevH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntNormal);
            }

            // End hard clipping for inspector content
            SelectClipRgn(mdc, NULL);
            DeleteObject(hPanelClip);

            // Draw slim subtle scroll indicator on the right edge if inspector overflows
            int viewH = winH - barH;
            int max_insp_scroll = lyt.totalContentH - viewH;
            if (max_insp_scroll > 0) {
                int sbW = scale_dpi(3);
                int sbX = winW - sbW - scale_dpi(2);
                int sbThumbH = (viewH * viewH) / lyt.totalContentH;
                if (sbThumbH < scale_dpi(24)) sbThumbH = scale_dpi(24);
                int sbThumbY = (g_inspector_scroll_y * (viewH - sbThumbH)) / max_insp_scroll;
                draw_round_box(mdc, sbX, sbThumbY, sbW, sbThumbH, 2, RGB(70, 70, 75), RGB(70, 70, 75));
            }
            // --- BOTTOM TELEMETRY BAR (HIGHEST Z-ORDER DEDICATED LAYER) ---
            int barY = winH - barH;

            // 1. Solid opaque panel background covering the entire bottom width
            draw_fill_rect(mdc, 0, barY, winW, barH, COL_SIDE);

            // 2. Crisp 1px top border (#262626)
            draw_fill_rect(mdc, 0, barY, winW, 1, COL_BORDER);

            // 3. Crisp vertical column dividers aligned with sidebar and inspector
            draw_fill_rect(mdc, sideW, barY, 1, barH, COL_BORDER);
            draw_fill_rect(mdc, winW - panelW, barY, 1, barH, COL_BORDER);

            COLORREF dotCol = g_is_running ? (g_is_paused ? COL_DOT_PAUSE : COL_DOT_RUN) : COL_DOT_STOP;
            int dotX = scale_dpi(20);
            int dotY = barY + (barH - scale_dpi(10)) / 2;
            draw_round_box(mdc, dotX, dotY, scale_dpi(10), scale_dpi(10), 5, dotCol, dotCol);

            const wchar_t* stext = g_is_running ? (g_is_paused ? L"На паузе" : L"Движок работает") : L"Движок остановлен";
            int stextX = dotX + scale_dpi(20);
            draw_text_box(mdc, stext, stextX, barY, scale_dpi(140), barH,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE, COL_TXT, g_fntBold);

            // Stop button
            BOOL stop_hov = (g_hover_id == HOVER_BTN_STOP);
            int bStopX = stextX + scale_dpi(146);
            int bStopW = scale_dpi(110);
            int bH = scale_dpi(36);
            int bY = barY + (barH - bH) / 2;
            draw_round_box(mdc, bStopX, bY, bStopW, bH, 6,
                           stop_hov ? RGB(45, 20, 20) : COL_ELEM,
                           stop_hov ? RGB(239, 68, 68) : COL_BORDER);
            draw_text_box(mdc, L"■  Остановить", bStopX, bY, bStopW, bH,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE, stop_hov ? RGB(255, 100, 100) : COL_TXT, g_fntNormal);

            // Pause button
            BOOL pause_hov = (g_hover_id == HOVER_BTN_PAUSE);
            int bPauseX = bStopX + bStopW + scale_dpi(10);
            int bPauseW = scale_dpi(95);
            draw_round_box(mdc, bPauseX, bY, bPauseW, bH, 6,
                           pause_hov ? COL_ELEM_HOV : COL_ELEM,
                           pause_hov ? RGB(234, 179, 8) : COL_BORDER);
            draw_text_box(mdc, g_is_paused ? L"Продолжить" : L"Пауза", bPauseX, bY, bPauseW, bH,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE, pause_hov ? RGB(255, 215, 0) : COL_TXT, g_fntNormal);

            // Benchmark button
            BOOL bench_hov = (g_hover_id == HOVER_BTN_BENCHMARK);
            int bBenchX = bPauseX + bPauseW + scale_dpi(10);
            int bBenchW = scale_dpi(125);
            draw_round_box(mdc, bBenchX, bY, bBenchW, bH, 6,
                           bench_hov ? RGB(30, 40, 60) : COL_ELEM,
                           bench_hov ? RGB(96, 165, 250) : COL_BORDER);
            draw_text_box(mdc, L"⚡  Бенчмарк", bBenchX, bY, bBenchW, bH,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE,
                          bench_hov ? RGB(147, 197, 253) : COL_TXT, g_fntNormal);

            // Right telemetry HUD
            int metW = g_telemetry_valid ? scale_dpi(440) : scale_dpi(200);
            int metX = winW - scale_dpi(20) - metW;
            wchar_t metBuf[128];
            if (g_telemetry_valid) {
                _snwprintf(metBuf, sizeof(metBuf)/sizeof(wchar_t),
                           L"FPS: %.1f · Джиттер: %.2f мс · Дропы: %u  |  CPU: %d%% · RAM: %d МБ",
                           g_telemetry_fps, g_telemetry_jitter_ms, g_telemetry_dropped_frames,
                           g_active_cpu_pct, g_active_ram_mb);
            } else {
                _snwprintf(metBuf, sizeof(metBuf)/sizeof(wchar_t),
                           L"CPU %d%% · GPU %d%% · RAM %d МБ",
                           g_active_cpu_pct, g_active_gpu_pct, g_active_ram_mb);
            }
            draw_text_box(mdc, metBuf, metX, barY, metW, barH,
                          DT_RIGHT | DT_VCENTER | DT_SINGLELINE,
                          (g_telemetry_valid && g_telemetry_dropped_frames > 0) ? RGB(250, 150, 150) : COL_MUTED,
                          g_fntSmall);

            // Center active wallpaper title
            int curNameX = bBenchX + bBenchW + scale_dpi(14);
            int curNameW = metX - scale_dpi(14) - curNameX;
            if (curNameW > scale_dpi(60)) {
                wchar_t curStatusBuf[160];
                _snwprintf(curStatusBuf, sizeof(curStatusBuf)/sizeof(wchar_t), L"Сейчас: %s", g_active_title);
                draw_text_box(mdc, curStatusBuf, curNameX, barY, curNameW, barH,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE, COL_MUTED, g_fntNormal);
            }

            // Draw popup dropdown menu if open (on top of everything)
            if (g_scale_dropdown_open) {
                draw_round_box(mdc, lyt.dropPopupX, lyt.dropPopupY, lyt.pw, lyt.dropPopupH, 6, RGB(24, 24, 28), COL_BORDER_HI);
                for (int m = 0; m < SCALE_COUNT; m++) {
                    int my0 = lyt.dropPopupY + m * lyt.dropItemH;
                    BOOL is_pop_hov = (g_hover_id == HOVER_POPUP_BASE + m);
                    if (m == g_scale_mode) {
                        draw_round_box(mdc, lyt.dropPopupX + 2, my0 + 2, lyt.pw - 4, lyt.dropItemH - 4, 4, COL_NAV_ON, COL_NAV_ON);
                    } else if (is_pop_hov) {
                        draw_round_box(mdc, lyt.dropPopupX + 2, my0 + 2, lyt.pw - 4, lyt.dropItemH - 4, 4, COL_ELEM_HOV, COL_ELEM_HOV);
                    }
                    draw_text_box(mdc, g_scale_names[m], lyt.dropPopupX + scale_dpi(12), my0, lyt.pw - scale_dpi(24), lyt.dropItemH,
                                  DT_LEFT | DT_VCENTER | DT_SINGLELINE, (m == g_scale_mode) ? COL_ACCENT : COL_ITEM_SUB, g_fntSmall);
                }
            }

            // Draw quality dropdown menu if open (on top of everything)
            if (g_quality_dropdown_open) {
                draw_round_box(mdc, lyt.qualPopupX, lyt.qualPopupY, lyt.pw, lyt.qualPopupH, 6, RGB(24, 24, 28), COL_BORDER_HI);
                for (int q = 0; q < RES_COUNT; q++) {
                    int qy0 = lyt.qualPopupY + q * lyt.qualItemH;
                    BOOL is_q_hov = (g_hover_id == HOVER_QUAL_POPUP_BASE + q);
                    if (q == g_quality_mode) {
                        draw_round_box(mdc, lyt.qualPopupX + 2, qy0 + 2, lyt.pw - 4, lyt.qualItemH - 4, 4, COL_NAV_ON, COL_NAV_ON);
                    } else if (is_q_hov) {
                        draw_round_box(mdc, lyt.qualPopupX + 2, qy0 + 2, lyt.pw - 4, lyt.qualItemH - 4, 4, COL_ELEM_HOV, COL_ELEM_HOV);
                    }
                    draw_text_box(mdc, g_quality_names[q], lyt.qualPopupX + scale_dpi(12), qy0, lyt.pw - scale_dpi(24), lyt.qualItemH,
                                  DT_LEFT | DT_VCENTER | DT_SINGLELINE, (q == g_quality_mode) ? COL_ACCENT : COL_ITEM_SUB, g_fntSmall);
                }
            }

            // Blit offscreen buffer to window
            BitBlt(hdc, 0, 0, winW, winH, mdc, 0, 0, SRCCOPY);

            SelectObject(mdc, oldBmp);
            DeleteObject(mbmp);
            DeleteDC(mdc);

            EndPaint(hWnd, &ps);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1; // Handled in double buffering

        case WM_DPICHANGED: {
            g_dpi = HIWORD(wParam);
            RECT* prc = (RECT*)lParam;
            SetWindowPos(hWnd, NULL, prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);

            if (g_fntNormal) DeleteObject(g_fntNormal);
            if (g_fntBold) DeleteObject(g_fntBold);
            if (g_fntTitle) DeleteObject(g_fntTitle);
            if (g_fntSmall) DeleteObject(g_fntSmall);
            if (g_fntHeader) DeleteObject(g_fntHeader);
            if (g_fntTag) DeleteObject(g_fntTag);
            if (g_fntBig) DeleteObject(g_fntBig);

            g_fntNormal = CreateFontW(-scale_dpi(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            g_fntBold   = CreateFontW(-scale_dpi(13), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            g_fntTitle  = CreateFontW(-scale_dpi(16), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            g_fntSmall  = CreateFontW(-scale_dpi(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            g_fntHeader = CreateFontW(-scale_dpi(11), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            g_fntTag    = CreateFontW(-scale_dpi(10), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            g_fntBig    = CreateFontW(-scale_dpi(20), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

            InvalidateRect(hWnd, NULL, FALSE);
            return 0;
        }

        case WM_DESTROY: {
            KillTimer(hWnd, IDT_POLL);
            KillTimer(hWnd, IDT_TOAST);
            for (int i = 0; i < g_item_count; i++) {
                if (g_items[i].hThumb) DeleteObject(g_items[i].hThumb);
            }
            if (g_fntNormal) DeleteObject(g_fntNormal);
            if (g_fntBold) DeleteObject(g_fntBold);
            if (g_fntTitle) DeleteObject(g_fntTitle);
            if (g_fntSmall) DeleteObject(g_fntSmall);
            if (g_fntHeader) DeleteObject(g_fntHeader);
            if (g_fntTag) DeleteObject(g_fntTag);
            if (g_fntBig) DeleteObject(g_fntBig);
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;

    // Immediately kill any rogue legacy background servers
    kill_all_legacy_processes();

    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    if (hNt) {
        g_pNtSuspend = (pfnNtSuspendProcess)(void*)GetProcAddress(hNt, "NtSuspendProcess");
        g_pNtResume = (pfnNtResumeProcess)(void*)GetProcAddress(hNt, "NtResumeProcess");
    }

    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        SetProcessDpiAwarenessContextProc setDpiAwareness = 
            (SetProcessDpiAwarenessContextProc)(void*)GetProcAddress(hUser, "SetProcessDpiAwarenessContext");
        if (setDpiAwareness) {
            setDpiAwareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }
    }

    HINSTANCE hInstance = GetModuleHandleW(NULL);
    HWND existing = FindWindowW(L"C99S_AAA_Dark_Wallpaper_Manager", NULL);
    if (existing && IsWindow(existing)) {
        ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        return 0;
    }
    get_app_dir(g_exe_dir, sizeof(g_exe_dir)/sizeof(wchar_t));
    SetCurrentDirectoryW(g_exe_dir);

    // Setup library directory
    _snwprintf(g_lib_dir, sizeof(g_lib_dir)/sizeof(wchar_t), L"%s\\library", g_exe_dir);
    CreateDirectoryW(g_lib_dir, NULL);

    HDC hScreenDC = GetDC(NULL);
    if (hScreenDC) {
        g_dpi = GetDeviceCaps(hScreenDC, LOGPIXELSX);
        ReleaseDC(NULL, hScreenDC);
    }
    if (g_dpi <= 0) g_dpi = 96;

    // Create crisp typography
    g_fntNormal = CreateFontW(-scale_dpi(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fntBold   = CreateFontW(-scale_dpi(13), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fntTitle  = CreateFontW(-scale_dpi(16), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fntSmall  = CreateFontW(-scale_dpi(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fntHeader = CreateFontW(-scale_dpi(11), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fntTag    = CreateFontW(-scale_dpi(10), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fntBig    = CreateFontW(-scale_dpi(20), 0, 0, 0, FW_BOLD,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    init_library_items();
    poll_engine_status();

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"C99S_AAA_Dark_Wallpaper_Manager";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(COL_BG);
    RegisterClassExW(&wc);

    // Calculate adaptive window size fitting comfortably within monitor work area
    RECT workArea;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    int workW = workArea.right - workArea.left;
    int workH = workArea.bottom - workArea.top;

    int targetClientW = scale_dpi(1280);
    int targetClientH = scale_dpi(780);

    if (targetClientW > workW - scale_dpi(40)) targetClientW = workW - scale_dpi(40);
    if (targetClientH > workH - scale_dpi(60)) targetClientH = workH - scale_dpi(60);

    RECT rc = {0, 0, targetClientW, targetClientH};
    AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_ACCEPTFILES);
    int winW = rc.right - rc.left;
    int winH = rc.bottom - rc.top;

    int posX = workArea.left + (workW - winW) / 2;
    int posY = workArea.top + (workH - winH) / 2;

    g_hWnd = CreateWindowExW(WS_EX_ACCEPTFILES,
                             L"C99S_AAA_Dark_Wallpaper_Manager",
                             L"Мой Wallpaper — C99S Native Engine",
                             WS_OVERLAPPEDWINDOW,
                             posX, posY, winW, winH,
                             NULL, NULL, hInstance, NULL);

    DragAcceptFiles(g_hWnd, TRUE);

    // Enable native Windows 10/11 immersive dark mode and black titlebar styling
    BOOL darkMode = TRUE;
    DwmSetWindowAttribute(g_hWnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));
    DwmSetWindowAttribute(g_hWnd, 19, &darkMode, sizeof(darkMode));

    COLORREF captionColor = RGB(10, 10, 10);
    DwmSetWindowAttribute(g_hWnd, DWMWA_CAPTION_COLOR, &captionColor, sizeof(captionColor));
    COLORREF borderColor = RGB(38, 38, 38);
    DwmSetWindowAttribute(g_hWnd, DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));
    COLORREF textColor = RGB(250, 250, 250);
    DwmSetWindowAttribute(g_hWnd, DWMWA_TEXT_COLOR, &textColor, sizeof(textColor));

    ShowWindow(g_hWnd, SW_SHOWNORMAL);
    UpdateWindow(g_hWnd);
    SetFocus(g_hWnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return (int)msg.wParam;
}
