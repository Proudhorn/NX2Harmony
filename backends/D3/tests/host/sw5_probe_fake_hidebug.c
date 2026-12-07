/* A stand-in libohhidebug.so for the host tests of Samurai Warriors 5's probe Q3 (tests/host/run_sw5_probe.py builds it
   and puts it on LD_LIBRARY_PATH): the two calls ohos/sw5_probe.inc looks up with dlopen, with the structs of the SDK's
   hidebug_type.h (HiDebug_MemoryLimit: rssLimit, vssLimit in KiB; HiDebug_SystemMemInfo: totalMem, freeMem, availableMem
   in KiB). The resident-set limit is set so that 0.8 x it is the caller's VmRSS now plus FAKE_HIDEBUG_HEADROOM_MB (Q3(a)'s
   rss_limit guard then trips after about that many MiB), or FAKE_HIDEBUG_RSS_KB as it is. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t rssLimit, vssLimit; } HiDebug_MemoryLimit;
typedef struct { uint32_t totalMem, freeMem, availableMem; } HiDebug_SystemMemInfo;

static long field_kib(const char *file, const char *name) {
    FILE *f = fopen(file, "r"); char line[256]; long v = -1; size_t n = strlen(name);
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) if (!strncmp(line, name, n) && line[n] == ':') { v = strtol(line + n + 1, NULL, 10); break; }
    fclose(f); return v;
}
void OH_HiDebug_GetAppMemoryLimit(HiDebug_MemoryLimit *l) {
    const char *fixed = getenv("FAKE_HIDEBUG_RSS_KB"), *head = getenv("FAKE_HIDEBUG_HEADROOM_MB");
    if (fixed && *fixed) l->rssLimit = strtoull(fixed, NULL, 10);
    else l->rssLimit = ((uint64_t)field_kib("/proc/self/status", "VmRSS") + (uint64_t)(head ? atol(head) : 65536) * 1024) / 4 * 5;
    l->vssLimit = 512ull << 20;
}
void OH_HiDebug_GetSystemMemInfo(HiDebug_SystemMemInfo *m) {
    m->totalMem = (uint32_t)field_kib("/proc/meminfo", "MemTotal"); m->freeMem = (uint32_t)field_kib("/proc/meminfo", "MemFree");
    m->availableMem = (uint32_t)field_kib("/proc/meminfo", "MemAvailable");
}
