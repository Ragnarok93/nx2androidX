// Exercise exact FIFO boundaries without relying on the host scheduler.
#include <assert.h>
#include "aaudio_pacer.h"

enum { N = 240, CAPACITY = PACE_SLOTS * N };

int main(void) {
    audio_batch b = {0};
    uint64_t t = 0;
    // A one-off startup batch followed by regular 5 ms requests stays direct.
    for (int i = 0; i < 8; ++i) assert(!audio_batch_observe(&b, t, N, N));
    for (int i = 0; i < 10; ++i) assert(!audio_batch_observe(&b, t += PACE_NS, N, N));
    for (int i = 0; i < 3; ++i) {
        t += 4 * PACE_NS;
        for (int j = 0; j < 4; ++j) assert(!audio_batch_observe(&b, t, N, N));
    }
    assert(audio_batch_observe(&b, t + 4 * PACE_NS, N, N) == 4 * N);
    assert(audio_prefill(N, N + 1) == (2 + PACE_MARGIN) * N);
    assert(audio_prefill(N, UINT32_MAX) <= CAPACITY - 2 * N);

    uint32_t pcm[CAPACITY], dst[4 * N];
    for (unsigned i = 0; i < CAPACITY; ++i) pcm[i] = i + 1;
    // Give the writer whole blocks and the reader a partial block near wrap.
    uint64_t wrap = CAPACITY * (1ull + UINT32_MAX / CAPACITY);
    audio_fifo q = {.quantum = N, .stride = sizeof *pcm, .capacity = CAPACITY,
                    .pcm = (uint8_t *)pcm,
                    .goal = 5 * N};
    memset(dst, 0xff, sizeof dst);
    q.written = 4 * N;
    audio_fifo_read(&q, dst, N);
    for (int i = 0; i < N; ++i) assert(!dst[i]);
    assert(!q.read && !q.missing && !q.primed);

    q.read = wrap - 77; q.written = wrap + 5 * N;
    audio_fifo_read(&q, dst, 553);
    for (int i = 0; i < 553; ++i) assert(dst[i] == pcm[(CAPACITY - 77 + i) % CAPACITY]);
    assert(q.read == wrap + 476 && q.primed);
    // Consume the remaining 724 frames once, then pad only the shortfall.
    audio_fifo_read(&q, dst, 4 * N);
    for (int i = 0; i < 4 * N; ++i) assert(dst[i] == (i < 724 ? pcm[476 + i] : 0));
    assert(q.read == q.written && q.missing == 236 && !q.primed && q.goal > 5 * N);

    q.written += N;
    audio_fifo_read(&q, dst, N);
    assert(!q.primed && q.read == wrap + 5 * N && q.missing == 236 + N);
    q.written += N;
    audio_fifo_read(&q, dst, N);
    for (int i = 0; i < N; ++i) assert(dst[i] == pcm[5 * N + i]);
    assert(q.primed && q.read == wrap + 6 * N);
    return 0;
}
