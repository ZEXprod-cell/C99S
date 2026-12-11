/* memsnap.c - process memory telemetry (Windows PSAPI + GDI/USER handle counts).
 * The point is that a "it eats N MB and jitters" report can be answered from the
 * log instead of from a guess: the ws/peak/private numbers say how big we are,
 * gdi/user/handles say whether something is leaking, and the buffer lines say
 * exactly which allocation is the big one.                                 */
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include "memsnap.h"

void c99s_mem_log(const char *path)
{
    PROCESS_MEMORY_COUNTERS_EX pmc;
    FILE *f;
    DWORD gdi = 0, user = 0, handles = 0;
    pmc.cb = (DWORD)sizeof(pmc);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc,
                              (DWORD)sizeof(pmc)))
        return;
    gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    f = fopen(path, "ab");
    if (!f) return;
    fprintf(f, "mem: ws=%.1fMB peak=%.1fMB private=%.1fMB faults=%lu gdi=%lu user=%lu handles=%lu\n",
            (double)pmc.WorkingSetSize / (1024.0 * 1024.0),
            (double)pmc.PeakWorkingSetSize / (1024.0 * 1024.0),
            (double)pmc.PrivateUsage / (1024.0 * 1024.0),
            (unsigned long)pmc.PageFaultCount,
            (unsigned long)gdi, (unsigned long)user, (unsigned long)handles);
    fflush(f);
    fclose(f);
}

void c99s_mem_budget(const char *path, const char *tag, long bytes, int w, int h)
{
    FILE *f = fopen(path, "ab");
    if (!f) return;
    if (w > 0 && h > 0)
        fprintf(f, "mem: buffer %s %.1f MB (%dx%d)\n", tag,
                (double)bytes / (1024.0 * 1024.0), w, h);
    else
        fprintf(f, "mem: buffer %s %.1f MB\n", tag, (double)bytes / (1024.0 * 1024.0));
    fflush(f);
    fclose(f);
}
