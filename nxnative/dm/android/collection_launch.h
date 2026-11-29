#ifndef DM_COLLECTION_LAUNCH_H
#define DM_COLLECTION_LAUNCH_H
#include <stddef.h>
#include <stdint.h>

/* Internal Android handoff policy bound, not a claim about the guest SDK limit. */
#define DM_COLLECTION_PARAM_MAX 4096

/* Called only by the Android owner before starting the guest. The owner must
 * independently verify the collection roster and the prior process's exit. */
int dm_collection_prepare(uint64_t application, uint64_t program, uint64_t compiled_program,
                          int previous, const void *parameter, size_t size);
void dm_collection_freeze(void);
/* A failed/undersized pop does not consume the parameter. One successful pop
 * consumes it even when multiple guest threads race. No path or env input. */
unsigned dm_collection_pop(size_t *out, void *buffer, size_t capacity);
int dm_collection_previous(void);
#endif
