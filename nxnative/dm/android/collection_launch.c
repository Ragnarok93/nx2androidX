#include "collection_launch.h"
#include <pthread.h>
#include <string.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int configured, frozen, previous_index = -1;
static size_t remaining;
static unsigned char parameter_bytes[DM_COLLECTION_PARAM_MAX];

int dm_collection_prepare(uint64_t application, uint64_t program, uint64_t compiled_program,
                          int previous, const void *parameter, size_t size) {
    if (!application || (application & 0xfff) || program < application ||
        program - application > 255 || program != compiled_program ||
        previous < -1 || previous > 255 || size > DM_COLLECTION_PARAM_MAX ||
        (size && (!parameter || previous < 0))) return 0;
    pthread_mutex_lock(&lock);
    int ok = !configured && !frozen;
    if (ok) {
        if (size) memcpy(parameter_bytes, parameter, size);
        remaining = size;
        previous_index = previous;
        configured = 1;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

void dm_collection_freeze(void) {
    pthread_mutex_lock(&lock);
    frozen = 1;
    pthread_mutex_unlock(&lock);
}

unsigned dm_collection_pop(size_t *out, void *buffer, size_t capacity) {
    if (out) *out = 0;
    pthread_mutex_lock(&lock);
    unsigned ok = frozen && remaining && buffer && capacity >= remaining;
    if (ok) {
        memcpy(buffer, parameter_bytes, remaining);
        if (out) *out = remaining;
        memset(parameter_bytes, 0, remaining);
        remaining = 0;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

int dm_collection_previous(void) {
    pthread_mutex_lock(&lock);
    int index = frozen ? previous_index : -1;
    pthread_mutex_unlock(&lock);
    return index;
}
