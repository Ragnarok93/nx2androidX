#ifndef DM_RADV_TEST_FLAGS_H
#define DM_RADV_TEST_FLAGS_H

#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

enum { RADV_TEST_DLC, RADV_TEST_DCC, RADV_TEST_BC, RADV_TEST_HIZ, RADV_TEST_BC7_SRGB, RADV_TEST_BC_SNORM, RADV_TEST_BC5_ALIAS, RADV_TEST_BC1_CPU, RADV_TEST_BC2_CPU, RADV_TEST_BC3_CPU, RADV_TEST_BC4_CPU, RADV_TEST_BC5_CPU, RADV_TEST_BC6H_CPU, RADV_TEST_BC7_CPU, RADV_TEST_BC4_BC3, RADV_TEST_COUNT };
static const struct {
    const char *env, *property, *test_value;
} radv_test_flags[RADV_TEST_COUNT] = {
    {"RADV_XCLIPSE_DLC", "debug.radv_xclipse_dlc", "1"},
    {"RADV_XCLIPSE_DCC", "debug.radv_xclipse_dcc", "0"},
    {"RADV_XCLIPSE_NO_BC_EMU", "debug.radv_xclipse_no_bc_emu", "1"},
    {"RADV_DEBUG", "debug.radv_debug", "nohiz"},
    {"RADV_XCLIPSE_BC7SRGB_RGBA8", "debug.radv_xclipse_bc7srgb_rgba8", "1"},
    {"RADV_XCLIPSE_BCSNORM_EXACT", "debug.radv_xclipse_bcsnorm_exact", "1"},
    {"RADV_XCLIPSE_BC5_ALIAS", "debug.radv_xclipse_bc5_alias", "0"},
    {"DM_VK_X_BC1_CPU", NULL, "1"},
    {"DM_VK_X_BC2_CPU", NULL, "1"},
    {"DM_VK_X_BC3_CPU", NULL, "1"},
    {"DM_VK_X_BC4_CPU", NULL, "1"},
    {"DM_VK_X_BC5_CPU", NULL, "1"},
    {"DM_VK_X_BC6_CPU", NULL, "1"},
    {"DM_VK_X_BC7_CPU", NULL, "1"},
    {"RADV_XCLIPSE_BC4_BC3", "debug.radv_xclipse_bc4_bc3", "1"},
};

// The NVN BC formats are not ordered by family. Keep the guest format as
// the selection key, including both linear/sRGB and signed/unsigned variants.
static inline unsigned radv_bc_family_bit(int format) {
    switch (format) {
    case 0x41: case 0x42: case 0x45: case 0x46: return 1u << 0;
    case 0x43: case 0x47: return 1u << 1;
    case 0x44: case 0x48: return 1u << 2;
    case 0x49: case 0x4a: return 1u << 3;
    case 0x4b: case 0x4c: return 1u << 4;
    case 0x4f: case 0x50: return 1u << 5;
    case 0x4d: case 0x4e: return 1u << 6;
    default: return 0;
    }
}

static inline unsigned radv_test_cpu_mask(void) {
    unsigned mask = 0;
    for (unsigned i = 0; i < 7; ++i) {
        const char *value = getenv(radv_test_flags[RADV_TEST_BC1_CPU + i].env);
        if (value && !strcmp(value, "1")) mask |= 1u << i;
    }
    return mask;
}

static inline int radv_bc_decode_required(int format, int native_bc, unsigned mask) {
    unsigned bit = radv_bc_family_bit(format);
    return bit && (!native_bc || (mask & bit));
}

static inline int radv_test_driver(const char *driver) {
    return driver && (strstr(driver, "radeon") || strstr(driver, "radv"));
}

static inline int radv_test_path(char *path, size_t cap, const char *root) {
    int n = snprintf(path, cap, "%s/radv-test-flags.txt", root);
    return n > 0 && (size_t)n < cap;
}

// Device/title-specific recommendation. Explicit external values win over
// the first-run defaults. Persisted player masks are authoritative thereafter.
static inline unsigned radv_test_profile(const char *title, const char *model, const char *driver) {
    if (!title || strcmp(title, "01007EF00011E000") || !model ||
        strncmp(model, "SM-S731", 7) || !radv_test_driver(driver)) return 0;
    unsigned mask = (1u << RADV_TEST_DCC) | (1u << RADV_TEST_BC4_BC3);
    for (unsigned i=0; i<RADV_TEST_COUNT; ++i) {
        if (!(mask & (1u << i))) continue;
        const char *v = getenv(radv_test_flags[i].env);
#ifdef __ANDROID__
        char prop[PROP_VALUE_MAX] = {0};
        if ((!v || !*v) && radv_test_flags[i].property &&
            __system_property_get(radv_test_flags[i].property, prop) > 0) v = prop;
#endif
        if (v && *v && strcmp(v, radv_test_flags[i].test_value)) mask &= ~(1u << i);
    }
    return mask;
}

static inline unsigned radv_test_load_default(const char *root, unsigned defaults) {
    char path[620];
    if (!radv_test_path(path, sizeof path, root)) return 0;
    FILE *file = fopen(path, "r");
    if (!file) return errno == ENOENT ? defaults : 0;
    unsigned mask = 0;
    char extra;
    if (fscanf(file, "%u %c", &mask, &extra) != 1 || mask >= (1u << RADV_TEST_COUNT)) mask = 0;
    fclose(file);
    return mask;
}

static inline unsigned radv_test_load(const char *root) { return radv_test_load_default(root, 0); }

static inline int radv_test_save(const char *root, unsigned mask) {
    char path[620], temp[640];
    if (!radv_test_path(path, sizeof path, root) || mask >= (1u << RADV_TEST_COUNT)) return 0;
    snprintf(temp, sizeof temp, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(temp);
    if (fd < 0) return 0;
    FILE *file = fdopen(fd, "w");
    int ok = file && fprintf(file, "%u\n", mask) > 0 && fflush(file) == 0 && fsync(fd) == 0;
    if (file ? fclose(file) != 0 : close(fd) != 0) ok = 0;
    if (ok && rename(temp, path) == 0) return 1;
    unlink(temp);
    return 0;
}

// Append after any negated token and preserve the other flags. The captured
// RADV checks the Android property only when its environment variable is empty.
static inline int radv_test_disable_hiz(void) {
    const char *env = radv_test_flags[RADV_TEST_HIZ].env;
    const char *value = getenv(env);
#ifdef __ANDROID__
    char property[PROP_VALUE_MAX] = {0};
    if ((!value || !*value) &&
        __system_property_get(radv_test_flags[RADV_TEST_HIZ].property, property) > 0)
        value = property;
#endif
    const char *flag = radv_test_flags[RADV_TEST_HIZ].test_value;
    if (!value || !*value) return setenv(env, flag, 1);
    size_t n = strlen(value), f = strlen(flag);
    if (n >= f && !strcmp(value + n - f, flag) &&
        (n == f || strchr(", \n", value[n - f - 1]))) return 0;
    char *combined = malloc(n + f + 2);
    if (!combined) return -1;
    snprintf(combined, n + f + 2, "%s,%s", value, flag);
    int result = setenv(env, combined, 1);
    free(combined);
    return result;
}

// Apply before opening the driver: RADV reads these at instance/device
// creation or caches them at shader compilation. Live changes would mix modes.
static inline unsigned radv_test_apply_mask(unsigned mask) {
    if (!radv_test_driver(getenv("DM_VK_DRIVER"))) return 0;
    for (unsigned i = 0; i < RADV_TEST_COUNT; i++) {
        if (!(mask & (1u << i))) continue;
        int failed = i == RADV_TEST_HIZ ? radv_test_disable_hiz() :
            setenv(radv_test_flags[i].env, radv_test_flags[i].test_value, 1);
        if (failed) mask &= ~(1u << i);
    }
    return mask;
}
static inline unsigned radv_test_apply(const char *root) { return radv_test_apply_mask(radv_test_load(root)); }

#endif
