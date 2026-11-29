package org.nx2a;

import android.os.Binder;
import android.os.IBinder;
import android.os.Process;
import android.os.RemoteException;
import java.util.Objects;
import java.util.function.Consumer;

/** Owner-only Binder death adapter. The future private ServiceConnection must
 * supply the remote worker Binder and PID from an authenticated synchronous
 * registration, not from Intent extras or guest data. Request and teardown
 * callbacks must be synchronous Binder transactions (before clearCallingIdentity).
 * The next-permit callback runs on the death notification thread; the owner
 * must dispatch it to its lifecycle thread and validate the permit at attach.
 * This adapter does not bind, launch, terminate or quiesce a worker itself.
 */
final class CollectionBinderOwner {
    private final CollectionSwitch policy;
    private final Consumer<CollectionSwitch.Launch> next;
    private CollectionSwitch.Launch starting, active;
    private IBinder worker;
    private int workerPid;

    CollectionBinderOwner(long app, int[] indices, Consumer<CollectionSwitch.Launch> next) {
        policy = new CollectionSwitch(app, indices);
        this.next = Objects.requireNonNull(next);
    }

    synchronized CollectionSwitch.Launch begin() {
        CollectionSwitch.Launch permit = policy.begin();
        if (permit != null) starting = permit;
        return permit;
    }

    synchronized boolean attach(CollectionSwitch.Launch launch, IBinder binder, int pid) {
        if (launch == null || launch != starting || worker != null || binder == null ||
                binder instanceof Binder || pid <= 0 || pid == Process.myPid()) return false;
        IBinder.DeathRecipient recipient = () -> onDeath(launch, binder);
        try {
            // Register before admitting startup. A callback racing this lock
            // cannot authorize a switch until the policy has admitted a worker.
            binder.linkToDeath(recipient, 0);
        } catch (RemoteException dead) {
            starting = null;
            return false;
        }
        if (!binder.isBinderAlive()) {
            starting = null;
            return false;
        }
        if (!policy.attach(launch, binder)) {
            binder.unlinkToDeath(recipient, 0);
            starting = null;
            return false;
        }
        worker = binder;
        workerPid = pid;
        active = launch;
        starting = null;
        return true;
    }

    private boolean callerMatches(CollectionSwitch.Launch launch) {
        return launch != null && launch == active && worker != null &&
                worker.isBinderAlive() && Binder.getCallingUid() == Process.myUid() &&
                Binder.getCallingPid() == workerPid;
    }

    synchronized boolean request(CollectionSwitch.Launch launch, int target, byte[] parameter) {
        return callerMatches(launch) && policy.request(launch, worker, target, parameter);
    }

    synchronized boolean quiesced(CollectionSwitch.Launch launch) {
        return callerMatches(launch) && policy.quiesced(launch, worker);
    }

    /** Cancel an unregistered permit without authorizing any replacement. */
    synchronized boolean cancelStartup(CollectionSwitch.Launch launch) {
        if (launch == null || launch != starting || worker != null) return false;
        starting = null;
        return true;
    }

    private void onDeath(CollectionSwitch.Launch launch, IBinder binder) {
        CollectionSwitch.Launch permit;
        synchronized (this) {
            // Only the registered death recipient can reach this path. Never
            // substitute onServiceDisconnected, a guest message, or a timer.
            if (active != launch || worker != binder || binder.isBinderAlive()) return;
            permit = policy.died(launch, binder);
            active = null;
            worker = null;
            workerPid = 0;
            starting = permit;
        }
        if (permit != null) next.accept(permit);
    }
}
