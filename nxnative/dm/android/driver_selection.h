#ifndef DM_DRIVER_SELECTION_H
#define DM_DRIVER_SELECTION_H
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
enum { DM_DRIVER_LEGACY, DM_DRIVER_SYSTEM, DM_DRIVER_CUSTOM, DM_DRIVER_INVALID, DM_DRIVER_APK };
// v1 records are committed by the Java startup and settings UI. Accept
// unversioned selections from older APKs without changing their meaning.
static inline int dm_driver_selection(const char *internal, char *out, size_t cap, int *configured) {
    *configured = 0;
    char marker[1024], value[384];
    if (!internal || !*internal || snprintf(marker, sizeof marker, "%s/driver-selection", internal) >= (int)sizeof marker)
        return DM_DRIVER_INVALID;
    FILE *f = fopen(marker, "rb");
    if (!f) return errno == ENOENT ? DM_DRIVER_LEGACY : DM_DRIVER_INVALID;
    size_t n = fread(value, 1, sizeof value - 1, f);
    int bad = ferror(f) || !feof(f);
    fclose(f);
    if (bad || !n || memchr(value, 0, n)) return DM_DRIVER_INVALID;
    while (n && (value[n-1] == '\n' || value[n-1] == '\r')) n--;
    value[n] = 0;
    const char *choice = value;
    if (!strncmp(choice, "v1\n", 3)) {
        choice += 3;
        n -= 3;
        *configured = 1;
        if (!strcmp(choice, "reset")) {
            *configured = 0;
            return DM_DRIVER_LEGACY;
        }
        if (!strcmp(choice, "apk-default")) return DM_DRIVER_APK;
    }
    if (!strcmp(choice, "system")) return DM_DRIVER_SYSTEM;
    if (n < 45 || n > 161 || strncmp(choice, "drivers/", 8) || choice[40] != '/') return DM_DRIVER_INVALID;
    for (int i = 8; i < 40; i++) if (!((choice[i] >= '0' && choice[i] <= '9') ||
                                         (choice[i] >= 'a' && choice[i] <= 'f'))) return DM_DRIVER_INVALID;
    const char *name = choice + 41;
    if (!(('0' <= *name && *name <= '9') || ('A' <= *name && *name <= 'Z') ||
          ('a' <= *name && *name <= 'z')) || strcmp(choice + n - 3, ".so")) return DM_DRIVER_INVALID;
    for (const char *p = name; *p; p++)
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
              (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' || *p == '-')) return DM_DRIVER_INVALID;
    if (snprintf(out, cap, "%s/%s", internal, choice) >= (int)cap || access(out, R_OK))
        return DM_DRIVER_INVALID;
    return DM_DRIVER_CUSTOM;
}

static inline int dm_driver_write_startup_receipt(const char *internal, const char *name,
                                                  const char *choice, const char *detail) {
    char target[1024], staged[1024];
    if (!internal || !*internal || !choice || !*choice ||
        snprintf(target, sizeof target, "%s/%s", internal, name) >= (int)sizeof target ||
        snprintf(staged, sizeof staged, "%s/%s.pending", internal, name) >= (int)sizeof staged)
        return 0;
    FILE *file = fopen(staged, "wb");
    if (!file) return 0;
    int ok = fprintf(file, "%s\n%.300s\n", choice, detail) > 0 && fflush(file) == 0;
    if (fclose(file)) ok = 0;
    if (ok && rename(staged, target) == 0) return 1;
    unlink(staged);
    return 0;
}
#endif
