#ifndef TELEMETRY_H
#define TELEMETRY_H

#include <stdint.h>
#include <stddef.h>

#ifndef MAX_PATH
#define MAX_PATH 260
#endif

#define TELEMETRY_MAGIC 0x54454C4D // 'TELM'
#define TELEMETRY_SHM_NAME "Local\\C99S_Wallpaper_Telemetry"
#define TELEMETRY_MUTEX_BENCH "C99S_Wallpaper_Benchmark_Mutex"
#define TELEMETRY_MUTEX_NORMAL "C99S_Wallpaper_Engine_SingleInstance_v1"

#pragma pack(push, 8)
typedef struct {
    uint32_t magic;            // 0x54454C4D ('TELM')
    uint32_t struct_size;      // sizeof(WallpaperTelemetry) == 64
    double   rendered_fps;     // Moving average rendered FPS
    double   target_fps;       // Target video FPS
    double   jitter_ms;        // RFC 3550 inter-arrival jitter in ms
    double   p99_ms;           // 99th percentile frame time in ms
    uint32_t dropped_frames;   // Cumulative dropped frame count
    uint32_t frames_presented; // Cumulative presented frames count
    uint64_t timestamp_qpc;    // Last update timestamp
    uint32_t reserved[2];      // Pad to exact 64 bytes
} WallpaperTelemetry;
#pragma pack(pop)

typedef struct {
    int is_benchmark;
    int is_headless;
    int use_native_fps;
    char input_path[MAX_PATH];
    double duration_sec;
    char output_json[MAX_PATH];
    char output_csv[MAX_PATH];
    char resolution[64];
    int native_w;
    int native_h;
    int target_w;
    int target_h;
    double target_fps;
    int use_wmf;
} BenchmarkConfig;

void telemetry_init(void);
int telemetry_is_benchmark(void);
int telemetry_is_headless(void);
int telemetry_has_input(void);
const char* telemetry_get_input_path(void);
int telemetry_use_wmf(void);
void* telemetry_create_mutex(void);
int telemetry_probe_video(const char* path, int* out_w, int* out_h, double* out_fps);
void telemetry_record_frame(void);
int telemetry_should_exit(void);
void telemetry_finish(void);
double telemetry_get_target_fps(void);
int telemetry_get_target_w(void);
int telemetry_get_target_h(void);
void telemetry_override_resolution(int* vw, int* vh, double* fps);

#endif // TELEMETRY_H
