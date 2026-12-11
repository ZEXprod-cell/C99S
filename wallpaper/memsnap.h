#ifndef MEMSNAP_H
#define MEMSNAP_H
/* Memory telemetry for wallpaper.log / bake.log.
 *
 *   c99s_mem_log(path)
 *     -> "mem: ws=41.7MB peak=41.8MB private=6.7MB faults=0 gdi=12 user=5 handles=143"
 *   c99s_mem_budget(path, tag, bytes, w, h)
 *     -> "mem: buffer bfb 14.7 MB (2560x1440)"
 *
 * Both append to the given log file and are no-ops if it cannot be opened.   */
void c99s_mem_log(const char *path);
void c99s_mem_budget(const char *path, const char *tag, long bytes, int w, int h);
#endif
