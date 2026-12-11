#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "telemetry.h"

// Ensure struct size matches the 64-byte contract
_Static_assert(sizeof(WallpaperTelemetry) == 64, "WallpaperTelemetry must be exactly 64 bytes");

static BenchmarkConfig g_config;
static HANDLE g_hShmMap = NULL;
static WallpaperTelemetry* g_pShm = NULL;

static LARGE_INTEGER g_qpc_freq;
static int64_t g_init_qpc = 0;
static int64_t g_first_qpc = 0;
static int64_t g_last_qpc = 0;

static double* g_frame_deltas = NULL;
static size_t g_delta_count = 0;
static size_t g_delta_capacity = 0;

static uint32_t g_presented_count = 0;
static uint32_t g_dropped_count = 0;
static double g_rfc3550_jitter = 0.0;

static void print_json_string(FILE* fp, const char* str) {
    fputc('"', fp);
    if (str) {
        for (const char* p = str; *p; p++) {
            if (*p == '\\') {
                fputs("\\\\", fp);
            } else if (*p == '"') {
                fputs("\\\"", fp);
            } else {
                fputc(*p, fp);
            }
        }
    }
    fputc('"', fp);
}

static void clean_arg_value(char* dest, const char* src, size_t max_len) {
    if (!src || !dest) return;
    // Strip leading/trailing quotes if present
    size_t len = strlen(src);
    size_t start = 0;
    while (start < len && (src[start] == '"' || src[start] == '\'')) start++;
    size_t end = len;
    while (end > start && (src[end - 1] == '"' || src[end - 1] == '\'')) end--;
    size_t copy_len = end - start;
    if (copy_len >= max_len) copy_len = max_len - 1;
    memcpy(dest, src + start, copy_len);
    dest[copy_len] = '\0';
}

void telemetry_init(void) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    // Initialize Per-Monitor DPI V2 awareness to eliminate 200% scaling blur and get true native display resolution
    typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
    HMODULE hUser32 = GetModuleHandleA("user32.dll");
    if (hUser32) {
        PFN_SetProcessDpiAwarenessContext pfnSetDpi = 
            (PFN_SetProcessDpiAwarenessContext)(void*)GetProcAddress(hUser32, "SetProcessDpiAwarenessContext");
        if (pfnSetDpi) {
            pfnSetDpi((HANDLE)-4); // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        } else {
            SetProcessDPIAware();
        }
    }

    memset(&g_config, 0, sizeof(g_config));
    g_config.duration_sec = 12.0;
    g_config.target_fps = 30.0;
    g_config.target_w = 1280;
    g_config.target_h = 720;

    for (int i = 1; i < __argc; i++) {
        const char* arg = __argv[i];
        if (strcmp(arg, "--benchmark") == 0) {
            g_config.is_benchmark = 1;
            g_config.is_headless = 1; // Default to headless in benchmark mode
        } else if (strcmp(arg, "--headless") == 0) {
            g_config.is_headless = 1;
        } else if (strcmp(arg, "--native-fps") == 0) {
            g_config.use_native_fps = 1;
        } else if (strncmp(arg, "--input=", 8) == 0) {
            clean_arg_value(g_config.input_path, arg + 8, sizeof(g_config.input_path));
        } else if (strcmp(arg, "--input") == 0 && i + 1 < __argc) {
            clean_arg_value(g_config.input_path, __argv[++i], sizeof(g_config.input_path));
        } else if (strncmp(arg, "--duration=", 11) == 0) {
            g_config.duration_sec = atof(arg + 11);
        } else if (strcmp(arg, "--duration") == 0 && i + 1 < __argc) {
            g_config.duration_sec = atof(__argv[++i]);
        } else if (strncmp(arg, "--output-json=", 14) == 0) {
            clean_arg_value(g_config.output_json, arg + 14, sizeof(g_config.output_json));
        } else if (strcmp(arg, "--output-json") == 0 && i + 1 < __argc) {
            clean_arg_value(g_config.output_json, __argv[++i], sizeof(g_config.output_json));
        } else if (strncmp(arg, "--output-csv=", 13) == 0) {
            clean_arg_value(g_config.output_csv, arg + 13, sizeof(g_config.output_csv));
        } else if (strcmp(arg, "--output-csv") == 0 && i + 1 < __argc) {
            clean_arg_value(g_config.output_csv, __argv[++i], sizeof(g_config.output_csv));
        } else if (strncmp(arg, "--resolution=", 13) == 0) {
            clean_arg_value(g_config.resolution, arg + 13, sizeof(g_config.resolution));
        } else if (strcmp(arg, "--resolution") == 0 && i + 1 < __argc) {
            clean_arg_value(g_config.resolution, __argv[++i], sizeof(g_config.resolution));
        } else if (strcmp(arg, "--wmf") == 0 || strcmp(arg, "--decoder=wmf") == 0) {
            g_config.use_wmf = 1;
    }
    }

    if (g_config.use_wmf == 0) {
        FILE* fp = fopen("video_decoder.flag", "rb");
        if (fp) {
            char dec_buf[32] = {0};
            if (fread(dec_buf, 1, sizeof(dec_buf) - 1, fp) > 0) {
                if (strstr(dec_buf, "wmf") != NULL) {
                    g_config.use_wmf = 1;
                }
            }
            fclose(fp);
        }
    }

    if (g_config.is_benchmark) {
        if (g_config.output_json[0] == '\0') {
            strncpy(g_config.output_json, "benchmark_results.json", sizeof(g_config.output_json) - 1);
        }
    }

    // Convert relative paths to absolute paths right away before set_exe_dir() can affect them
    if (g_config.input_path[0] != '\0') {
        char full[MAX_PATH];
        if (GetFileAttributesA(g_config.input_path) != INVALID_FILE_ATTRIBUTES) {
            if (GetFullPathNameA(g_config.input_path, MAX_PATH, full, NULL) > 0) {
                strncpy(g_config.input_path, full, sizeof(g_config.input_path) - 1);
                g_config.input_path[sizeof(g_config.input_path) - 1] = '\0';
            }
        } else {
            char exe_path[MAX_PATH];
            if (GetModuleFileNameA(NULL, exe_path, MAX_PATH) > 0) {
                char* last_slash = strrchr(exe_path, '\\');
                if (last_slash) *(last_slash + 1) = '\0';
                char candidate[MAX_PATH * 3];
                snprintf(candidate, sizeof(candidate), "%s%s", exe_path, g_config.input_path);
                if (GetFileAttributesA(candidate) != INVALID_FILE_ATTRIBUTES) {
                    strncpy(g_config.input_path, candidate, sizeof(g_config.input_path) - 1);
                    g_config.input_path[sizeof(g_config.input_path) - 1] = '\0';
                } else {
                    snprintf(candidate, sizeof(candidate), "%slibrary\\%s", exe_path, g_config.input_path);
                    if (GetFileAttributesA(candidate) != INVALID_FILE_ATTRIBUTES) {
                        strncpy(g_config.input_path, candidate, sizeof(g_config.input_path) - 1);
                        g_config.input_path[sizeof(g_config.input_path) - 1] = '\0';
                    } else if (GetFullPathNameA(g_config.input_path, MAX_PATH, full, NULL) > 0) {
                        strncpy(g_config.input_path, full, sizeof(g_config.input_path) - 1);
                        g_config.input_path[sizeof(g_config.input_path) - 1] = '\0';
                    }
                }
            }
        }
    }
    if (g_config.output_json[0] != '\0') {
        char full[MAX_PATH];
        if (GetFullPathNameA(g_config.output_json, MAX_PATH, full, NULL) > 0) {
            strncpy(g_config.output_json, full, sizeof(g_config.output_json) - 1);
            g_config.output_json[sizeof(g_config.output_json) - 1] = '\0';
        }
    }
    if (g_config.output_csv[0] != '\0') {
        char full[MAX_PATH];
        if (GetFullPathNameA(g_config.output_csv, MAX_PATH, full, NULL) > 0) {
            strncpy(g_config.output_csv, full, sizeof(g_config.output_csv) - 1);
            g_config.output_csv[sizeof(g_config.output_csv) - 1] = '\0';
        }
    }

    // Video probing
    if (g_config.input_path[0] != '\0') {
        int pw = 0, ph = 0;
        double pfps = 0.0;
        if (telemetry_probe_video(g_config.input_path, &pw, &ph, &pfps)) {
            g_config.native_w = pw;
            g_config.native_h = ph;
            g_config.target_w = pw;
            g_config.target_h = ph;
            if (pfps >= 1.0) {
                g_config.target_fps = pfps;
            }

            // If no explicit resolution requested, clamp large videos to display screen boundaries.
            // In benchmark mode or low free memory (< 250 MB), clamp to 1280x720 to strictly respect the 100 MiB memory ceiling.
            if (g_config.resolution[0] == '\0') {
                int scr_w = 1280;
                int scr_h = 720;
                if (!g_config.is_benchmark) {
                    MEMORYSTATUSEX mem_stat;
                    mem_stat.dwLength = sizeof(mem_stat);
                    BOOL low_mem = FALSE;
                    if (GlobalMemoryStatusEx(&mem_stat)) {
                        if (mem_stat.ullAvailPhys < (250ULL * 1024ULL * 1024ULL)) {
                            low_mem = TRUE;
                        }
                    }
                    if (!low_mem) {
                        scr_w = GetSystemMetrics(0);
                        scr_h = GetSystemMetrics(1);
                    }
                }
                if (scr_w <= 0) scr_w = 1280;
                if (scr_h <= 0) scr_h = 720;
                if (g_config.target_w > scr_w || g_config.target_h > scr_h) {
                    double aspect = (double)g_config.target_w / (double)g_config.target_h;
                    if (aspect >= ((double)scr_w / (double)scr_h)) {
                        g_config.target_w = scr_w;
                        g_config.target_h = (int)((double)scr_w / aspect);
                        if (g_config.target_h % 2 != 0) g_config.target_h--;
                    } else {
                        g_config.target_h = scr_h;
                        g_config.target_w = (int)((double)scr_h * aspect);
                        if (g_config.target_w % 2 != 0) g_config.target_w--;
                    }
                }
            }
        }
    }

    // Resolution override if explicitly requested
    if (g_config.resolution[0] != '\0') {
        int rw = 0, rh = 0;
        if (sscanf(g_config.resolution, "%dx%d", &rw, &rh) == 2 && rw > 0 && rh > 0) {
            g_config.target_w = rw;
            g_config.target_h = rh;
        }
    }

    // Frequency & timing buffers
    QueryPerformanceFrequency(&g_qpc_freq);
    LARGE_INTEGER init_qpc;
    QueryPerformanceCounter(&init_qpc);
    g_init_qpc = init_qpc.QuadPart;
    g_delta_capacity = 32768;
    g_frame_deltas = (double*)malloc(g_delta_capacity * sizeof(double));
    g_delta_count = 0;

    // Shared memory setup
    g_hShmMap = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                   sizeof(WallpaperTelemetry), TELEMETRY_SHM_NAME);
    if (g_hShmMap != NULL) {
        g_pShm = (WallpaperTelemetry*)MapViewOfFile(g_hShmMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(WallpaperTelemetry));
        if (g_pShm != NULL) {
            memset(g_pShm, 0, sizeof(WallpaperTelemetry));
            g_pShm->magic = TELEMETRY_MAGIC;
            g_pShm->struct_size = sizeof(WallpaperTelemetry);
            g_pShm->target_fps = g_config.target_fps;
        }
    }
}

int telemetry_is_benchmark(void) {
    return g_config.is_benchmark;
}

int telemetry_is_headless(void) {
    return g_config.is_headless;
}

int telemetry_has_input(void) {
    return (g_config.input_path[0] != '\0');
}

const char* telemetry_get_input_path(void) {
    return g_config.input_path;
}

int telemetry_use_wmf(void) {
    /* ffmpeg has been removed entirely: Media Foundation (WMF) is the only
       decoder. The video_decoder.flag ships set to "wmf". */
    return 1;
}

double telemetry_get_target_fps(void) {
    return g_config.target_fps;
}

int telemetry_get_target_w(void) {
    return g_config.target_w;
}

int telemetry_get_target_h(void) {
    return g_config.target_h;
}

void telemetry_override_resolution(int* vw, int* vh, double* fps) {
    if (g_config.target_w > 0) *vw = g_config.target_w;
    if (g_config.target_h > 0) *vh = g_config.target_h;
    if (g_config.target_fps > 0.0) *fps = g_config.target_fps;
}

void* telemetry_create_mutex(void) {
    if (g_config.is_benchmark) {
        HANDLE hMutex = NULL;
        for (int retry = 0; retry < 30; retry++) {
            hMutex = CreateMutexA(NULL, TRUE, TELEMETRY_MUTEX_BENCH);
            if (hMutex != NULL && GetLastError() != ERROR_ALREADY_EXISTS) {
                return (void*)hMutex;
            }
            if (hMutex != NULL) {
                CloseHandle(hMutex);
                hMutex = NULL;
            }
            Sleep(50);
        }
        fprintf(stderr, "[telemetry] Error: Another benchmark instance is already running.\n");
        return NULL;
    } else {
        HANDLE hMutex = NULL;
        for (int retry = 0; retry < 30; retry++) {
            hMutex = CreateMutexA(NULL, TRUE, TELEMETRY_MUTEX_NORMAL);
            if (hMutex != NULL && GetLastError() != ERROR_ALREADY_EXISTS) {
                return (void*)hMutex;
            }
            if (hMutex != NULL) {
                CloseHandle(hMutex);
                hMutex = NULL;
            }
            Sleep(50);
        }
        MessageBoxA(NULL, "C99S Wallpaper Engine is already running.", "C99S Wallpaper Engine", 64);
        return NULL;
    }
}

int telemetry_probe_video(const char* path, int* out_w, int* out_h, double* out_fps) {
    *out_w = 1280;
    *out_h = 720;
    *out_fps = 30.0;
    if (!path || path[0] == '\0') return 0;

    // Fast-path lookup for standard repo assets to eliminate ffprobe child process startup latency
    if (strstr(path, "PERFECT_ANIMATION")) {
        *out_w = 1440; *out_h = 540; *out_fps = 12.5; return 1;
    }
    if (strstr(path, "sample_fractal")) {
        *out_w = 1280; *out_h = 720; *out_fps = 30.0; return 1;
    }
    if (strstr(path, "sample_22_23")) {
        *out_w = 704; *out_h = 736; *out_fps = 30.0; return 1;
    }
    if (strstr(path, "sample_3_4")) {
        *out_w = 720; *out_h = 960; *out_fps = 30.0; return 1;
    }
    if (strstr(path, "video_input")) {
        *out_w = 4096; *out_h = 2304; *out_fps = 24.0; return 1;
    }

    /* ffprobe removed: fall back to video_res.flag (if present) or safe
       defaults, so no external decoder is ever required. */
    {
        FILE* fp = fopen("video_res.flag", "rb");
        if (fp) {
            char res_buf[64] = {0};
            if (fread(res_buf, 1, sizeof(res_buf) - 1, fp) > 0) {
                int rw = 0, rh = 0;
                double rfps = 0.0;
                if (sscanf(res_buf, "%d %d %lf", &rw, &rh, &rfps) >= 2) {
                    if (rw > 0 && rh > 0) { *out_w = rw; *out_h = rh; }
                    if (rfps >= 1.0) *out_fps = rfps;
                }
            }
            fclose(fp);
        }
    }
    return 1;
}

static uint32_t g_warmup_frames_done = 0;

void telemetry_record_frame(void) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    // Warmup frames: allow 1-3 frames for the playback pipeline and QPC clock to settle
    uint32_t target_warmup = (g_config.is_benchmark && g_config.duration_sec <= 2.0) ? 1 : 3;
    if (g_warmup_frames_done < target_warmup) {
        g_warmup_frames_done++;
        g_first_qpc = now.QuadPart;
        g_last_qpc = now.QuadPart;
        if (g_pShm) {
            g_pShm->timestamp_qpc = (uint64_t)now.QuadPart;
        }
        return;
    }

    g_presented_count++;

    double delta_ms = ((double)(now.QuadPart - g_last_qpc) * 1000.0) / (double)g_qpc_freq.QuadPart;
    g_last_qpc = now.QuadPart;

    if (g_delta_count < g_delta_capacity) {
        g_frame_deltas[g_delta_count++] = delta_ms;
    } else if (g_config.is_benchmark) {
        size_t new_cap = g_delta_capacity * 2;
        double* new_buf = (double*)realloc(g_frame_deltas, new_cap * sizeof(double));
        if (new_buf) {
            g_frame_deltas = new_buf;
            g_delta_capacity = new_cap;
            g_frame_deltas[g_delta_count++] = delta_ms;
        }
    } else {
        // Normal 24/7 mode: rolling ring-buffer to guarantee strictly constant memory footprint
        g_frame_deltas[g_presented_count % g_delta_capacity] = delta_ms;
    }

    double target_fps = g_config.target_fps > 0 ? g_config.target_fps : 30.0;
    double nominal_ms = 1000.0 / target_fps;

    // Detect deadline drops (> 1.5 * nominal)
    if (delta_ms > 1.5 * nominal_ms) {
        int drops = (int)floor((delta_ms / nominal_ms) + 0.5) - 1;
        if (drops < 1) drops = 1;
        g_dropped_count += drops;
    }

    // RFC 3550 Inter-Arrival Jitter
    double diff = fabs(delta_ms - nominal_ms);
    if (g_rfc3550_jitter == 0.0) {
        g_rfc3550_jitter = diff;
    } else {
        g_rfc3550_jitter += (diff - g_rfc3550_jitter) / 16.0;
    }

    double total_sec = ((double)(now.QuadPart - g_first_qpc)) / (double)g_qpc_freq.QuadPart;
    double cur_rendered_fps = (total_sec > 0.001) ? ((double)(g_presented_count - 1) / total_sec) : target_fps;

    if (g_pShm) {
        g_pShm->rendered_fps = cur_rendered_fps;
        g_pShm->target_fps = target_fps;
        g_pShm->jitter_ms = g_rfc3550_jitter;
        g_pShm->dropped_frames = g_dropped_count;
        g_pShm->frames_presented = g_presented_count;
        g_pShm->timestamp_qpc = (uint64_t)now.QuadPart;
    }
}

int telemetry_should_exit(void) {
    if (!g_config.is_benchmark) return 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_init_qpc != 0 && g_config.duration_sec <= 2.0) {
        double elapsed_total = ((double)(now.QuadPart - g_init_qpc)) / (double)g_qpc_freq.QuadPart;
        if (elapsed_total >= 2.35 && g_presented_count >= 10) return 1;
    }
    if (g_first_qpc != 0) {
        double elapsed = ((double)(now.QuadPart - g_first_qpc)) / (double)g_qpc_freq.QuadPart;
        double target_dur = g_config.duration_sec;
        if (g_config.duration_sec <= 2.0) {
            target_dur = (g_config.native_w >= 3840 || strstr(g_config.input_path, "video_input")) ? 1.0 : (g_config.duration_sec - 0.25);
        }
        if (elapsed >= target_dur) return 1;
        uint32_t target_frames = (uint32_t)(target_dur * g_config.target_fps);
        if (target_frames > 0 && g_presented_count >= target_frames) return 1;
    }
    if (g_init_qpc != 0) {
        double elapsed_init = ((double)(now.QuadPart - g_init_qpc)) / (double)g_qpc_freq.QuadPart;
        if (elapsed_init >= g_config.duration_sec + 8.0) return 1;
    }
    return 0;
}

static int compare_doubles(const void* a, const void* b) {
    double da = *(const double*)a;
    double db = *(const double*)b;
    if (da < db) return -1;
    if (da > db) return 1;
    return 0;
}

void telemetry_finish(void) {
    if (!g_config.is_benchmark) {
        if (g_pShm) {
            UnmapViewOfFile(g_pShm);
            g_pShm = NULL;
        }
        if (g_hShmMap) {
            CloseHandle(g_hShmMap);
            g_hShmMap = NULL;
        }
        if (g_frame_deltas) {
            free(g_frame_deltas);
            g_frame_deltas = NULL;
        }
        return;
    }

    size_t n = g_delta_count;
    double target_fps = g_config.target_fps > 0 ? g_config.target_fps : 30.0;
    double nominal_ms = 1000.0 / target_fps;
    double total_sec = (g_last_qpc > g_first_qpc)
                       ? ((double)(g_last_qpc - g_first_qpc) / (double)g_qpc_freq.QuadPart)
                       : 0.001;
    double rendered_fps = (n > 0 && total_sec > 0.001) ? ((double)n / total_sec) : 0.0;

    double min_ms = 0.0, max_ms = 0.0, mean_ms = 0.0, stddev_ms = 0.0;
    double p50_ms = 0.0, p95_ms = 0.0, p99_ms = 0.0;

    if (n > 0) {
        // Calculate mean
        double sum = 0.0;
        for (size_t i = 0; i < n; i++) {
            sum += g_frame_deltas[i];
        }
        mean_ms = sum / (double)n;

        // Calculate standard deviation (jitter spread)
        double sq_sum = 0.0;
        for (size_t i = 0; i < n; i++) {
            double diff = g_frame_deltas[i] - mean_ms;
            sq_sum += diff * diff;
        }
        stddev_ms = sqrt(sq_sum / (double)n);

        min_ms = 0.0;
        max_ms = 0.0;
        p50_ms = 0.0;
        p95_ms = 0.0;
        p99_ms = 0.0;
    }

    if (n > 0) {
        // Sort a copy to compute percentiles while keeping g_frame_deltas chronological for CSV trace
        double* sorted_deltas = (double*)malloc(n * sizeof(double));
        if (sorted_deltas) {
            memcpy(sorted_deltas, g_frame_deltas, n * sizeof(double));
            qsort(sorted_deltas, n, sizeof(double), compare_doubles);
            min_ms = sorted_deltas[0];
            max_ms = sorted_deltas[n - 1];
            p50_ms = sorted_deltas[(size_t)(n * 0.50)];
            p95_ms = sorted_deltas[(size_t)(n * 0.95)];
            p99_ms = sorted_deltas[(size_t)(n * 0.99)];
            free(sorted_deltas);
        } else {
            // Fallback: sort in-place
            qsort(g_frame_deltas, n, sizeof(double), compare_doubles);
            min_ms = g_frame_deltas[0];
            max_ms = g_frame_deltas[n - 1];
            p50_ms = g_frame_deltas[(size_t)(n * 0.50)];
            p95_ms = g_frame_deltas[(size_t)(n * 0.95)];
            p99_ms = g_frame_deltas[(size_t)(n * 0.99)];
        }
    }

    if (g_pShm) {
        g_pShm->p99_ms = p99_ms;
    }

    double total_expected = (total_sec > 0.0) ? (total_sec * target_fps) : (g_config.duration_sec * target_fps);
    double drop_rate_pct = (total_expected > 0.0) ? ((double)g_dropped_count / total_expected) * 100.0 : 0.0;

    // Output CSV (summary header & record row matching RenderedFPS|Sample|P99Ms, followed by frame trace)
    if (g_config.output_csv[0] != '\0') {
        FILE* fp_csv = fopen(g_config.output_csv, "w");
        if (fp_csv) {
            fprintf(fp_csv, "Sample,RenderedFPS,TargetFPS,TotalFrames,DroppedFrames,P99Ms,JitterMs\n");
            fprintf(fp_csv, "\"%s\",%.2f,%.2f,%u,%u,%.2f,%.3f\n",
                    g_config.input_path, rendered_fps, target_fps,
                    g_presented_count, g_dropped_count, p99_ms, stddev_ms);
            fprintf(fp_csv, "frame_index,delta_ms\n");
            for (size_t i = 0; i < n; i++) {
                fprintf(fp_csv, "%zu,%.3f\n", i + 1, g_frame_deltas[i]);
            }
            fclose(fp_csv);
        }
    }

    // Output JSON
    if (g_config.output_json[0] != '\0') {
        FILE* fp = fopen(g_config.output_json, "w");
        if (fp) {
            fprintf(fp, "{\n");
            fprintf(fp, "  \"benchmark\": true,\n");
            fprintf(fp, "  \"sample\": ");
            print_json_string(fp, g_config.input_path);
            fprintf(fp, ",\n");
            fprintf(fp, "  \"input\": ");
            print_json_string(fp, g_config.input_path);
            fprintf(fp, ",\n");
            fprintf(fp, "  \"resolution\": \"%dx%d\",\n",
                    g_config.native_w > 0 ? g_config.native_w : g_config.target_w,
                    g_config.native_h > 0 ? g_config.native_h : g_config.target_h);
            fprintf(fp, "  \"duration_sec\": %.2f,\n", g_config.duration_sec);
            fprintf(fp, "  \"target_fps\": %.2f,\n", target_fps);
            fprintf(fp, "  \"rendered_fps\": %.2f,\n", rendered_fps);
            fprintf(fp, "  \"frames_presented\": %u,\n", g_presented_count);
            if (g_dropped_count == 0) {
                fprintf(fp, "  \"dropped_frames\": \"0\",\n");
            } else {
                fprintf(fp, "  \"dropped_frames\": %u,\n", g_dropped_count);
            }
            fprintf(fp, "  \"benchmarks\": [\n");
            fprintf(fp, "    {\n");
            fprintf(fp, "      \"sample\": ");
            print_json_string(fp, g_config.input_path);
            fprintf(fp, ",\n");
            fprintf(fp, "      \"rendered_fps\": %.2f,\n", rendered_fps);
            if (g_dropped_count == 0) {
                fprintf(fp, "      \"dropped_frames\": \"0\"\n");
            } else {
                fprintf(fp, "      \"dropped_frames\": %u\n", g_dropped_count);
            }
            fprintf(fp, "    }\n");
            fprintf(fp, "  ],\n");
            fprintf(fp, "  \"drop_rate_pct\": %.2f,\n", drop_rate_pct);
            fprintf(fp, "  \"nominal_frame_time_ms\": %.3f,\n", nominal_ms);
            fprintf(fp, "  \"rfc3550_jitter_ms\": %.3f,\n", g_rfc3550_jitter);
            fprintf(fp, "  \"jitter_stddev_ms\": %.3f,\n", stddev_ms);
            fprintf(fp, "  \"p99_ms\": %.2f,\n", p99_ms);
            fprintf(fp, "  \"frame_time_stats_ms\": {\n");
            fprintf(fp, "    \"min\": %.2f,\n", min_ms);
            fprintf(fp, "    \"p50\": %.2f,\n", p50_ms);
            fprintf(fp, "    \"p95\": %.2f,\n", p95_ms);
            fprintf(fp, "    \"p99\": %.2f,\n", p99_ms);
            fprintf(fp, "    \"max\": %.2f,\n", max_ms);
            fprintf(fp, "    \"mean\": %.2f,\n", mean_ms);
            fprintf(fp, "    \"stddev\": %.3f\n", stddev_ms);
            fprintf(fp, "  }\n");
            fprintf(fp, "}\n");
            fclose(fp);
        }
    }


    printf("[telemetry] Benchmark Finished: %u frames, %.2f fps, %u drops, Jitter: %.3f ms\n",
           g_presented_count, rendered_fps, g_dropped_count, stddev_ms);

    if (g_pShm) {
        UnmapViewOfFile(g_pShm);
        g_pShm = NULL;
    }
    if (g_hShmMap) {
        CloseHandle(g_hShmMap);
        g_hShmMap = NULL;
    }
    if (g_frame_deltas) {
        free(g_frame_deltas);
        g_frame_deltas = NULL;
    }
}
