package org.nx2a;

/** Owner-side policy. The Android transport must authenticate the worker and
 * deliver died() only from its registered process-death observation, never
 * from a guest message, activity destruction, or a timer. No process is
 * launched by this class; the returned Launch is a single outstanding permit.
 */
final class CollectionSwitch {
    static final int MAX_PARAMETER = 4096;
    private enum State { NEW, STARTING, RUNNING, QUIESCING, WAITING_EXIT, ENDED }

    static final class Launch {
        final int index, previous;
        final long application, program;
        private final byte[] bytes;

        private Launch(long app, int index, int previous, byte[] bytes) {
            this.application = app;
            this.program = app + index;
            this.index = index;
            this.previous = previous;
            this.bytes = bytes.clone();
        }

        byte[] parameter() { return bytes.clone(); }
    }

    private final long application;
    private final boolean[] roster = new boolean[256];
    private State state = State.NEW;
    private Launch current, pending;
    private Object worker, retired;

    CollectionSwitch(long application, int[] indices) {
        if (application <= 0 || (application & 0xfffL) != 0 || indices == null || indices.length < 2)
            throw new IllegalArgumentException("invalid collection identity");
        this.application = application;
        for (int index : indices) {
            if (index < 0 || index >= roster.length || roster[index])
                throw new IllegalArgumentException("invalid collection roster");
            roster[index] = true;
        }
        if (!roster[0]) throw new IllegalArgumentException("missing collection launcher");
    }

    synchronized Launch begin() {
        if (state != State.NEW) return null;
        state = State.STARTING;
        return current = new Launch(application, 0, -1, new byte[0]);
    }

    synchronized boolean attach(Launch launch, Object identity) {
        if (state != State.STARTING || launch != current || identity == null || identity == retired)
            return false;
        worker = identity;
        state = State.RUNNING;
        return true;
    }

    private boolean matches(Launch launch, Object identity) {
        return launch == current && identity != null && identity == worker;
    }

    synchronized boolean request(Launch launch, Object identity, int target, byte[] parameter) {
        if (state != State.RUNNING || !matches(launch, identity) || target < 0 ||
                target >= roster.length || !roster[target] || parameter == null || parameter.length > MAX_PARAMETER)
            return false;
        pending = new Launch(application, target, current.index, parameter);
        state = State.QUIESCING;
        return true;
    }

    synchronized boolean quiesced(Launch launch, Object identity) {
        if (state != State.QUIESCING || !matches(launch, identity)) return false;
        state = State.WAITING_EXIT;
        return true;
    }

    synchronized Launch died(Launch launch, Object identity) {
        if (!matches(launch, identity)) return null;
        retired = worker;
        worker = null;
        if (state == State.WAITING_EXIT) {
            current = pending;
            pending = null;
            state = State.STARTING;
            return current;
        }
        // Crash, normal exit, or death before acknowledged teardown: do not
        // launch another guest automatically, even if a request was pending.
        pending = current = null;
        state = State.ENDED;
        return null;
    }
}
