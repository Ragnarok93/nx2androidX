"""Test the actual Binder owner adapter against a controllable Binder boundary."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'nxnative/dm/android/java/org/nx2a'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
class CollectionBinderOwner(unittest.TestCase):
    def test_registration_authentication_and_confirmed_death(self):
        # Only android.os is simulated. The production owner and switch policy
        # run unchanged, including their synchronization and callback checks.
        sources = {
            'android/os/IBinder.java': '''package android.os;
public interface IBinder {
    interface DeathRecipient { void binderDied(); }
    void linkToDeath(DeathRecipient callback, int flags) throws RemoteException;
    boolean unlinkToDeath(DeathRecipient callback, int flags);
    boolean isBinderAlive();
}''',
            'android/os/RemoteException.java': '''package android.os;
public class RemoteException extends Exception {
    private static final long serialVersionUID = 1L;
}''',
            'android/os/Binder.java': '''package android.os;
public class Binder {
    public static int uid = 1000, pid = 42;
    public static int getCallingUid() { return uid; }
    public static int getCallingPid() { return pid; }
}''',
            'android/os/Process.java': '''package android.os;
public class Process {
    public static int myUid() { return 1000; }
    public static int myPid() { return 1; }
}''',
            'org/nx2a/BinderFixture.java': '''package org.nx2a;
import android.os.Binder;
import android.os.IBinder;
import android.os.RemoteException;
import java.util.ArrayList;
import java.util.List;
public class BinderFixture {
    static void check(boolean condition, String reason) {
        if (!condition) throw new AssertionError(reason);
    }
    static final class Worker implements IBinder {
        DeathRecipient recipient;
        boolean alive = true, failLink, dieInLink;
        public void linkToDeath(DeathRecipient callback, int flags) throws RemoteException {
            if (failLink) throw new RemoteException();
            recipient = callback;
            if (dieInLink) die();
        }
        public boolean unlinkToDeath(DeathRecipient callback, int flags) {
            if (recipient == callback) { recipient = null; return true; }
            return false;
        }
        public boolean isBinderAlive() { return alive; }
        void die() { alive = false; if (recipient != null) recipient.binderDied(); }
    }
    static CollectionBinderOwner owner(List<CollectionSwitch.Launch> permits) {
        return new CollectionBinderOwner(0x010099801C4FA000L, new int[]{0, 1}, permits::add);
    }
    public static void main(String[] args) {
        List<CollectionSwitch.Launch> permits = new ArrayList<>();
        CollectionBinderOwner owner = owner(permits);
        CollectionSwitch.Launch first = owner.begin();
        check(first != null, "initial permit");
        Worker old = new Worker();
        check(!owner.attach(first, old, 1), "local process rejected");
        check(owner.attach(first, old, 42), "registered worker attached");
        check(old.recipient != null, "death registered before startup");
        Binder.pid = 43;
        check(!owner.request(first, 1, new byte[0]), "wrong pid rejected");
        Binder.pid = 42; Binder.uid = 999;
        check(!owner.request(first, 1, new byte[0]), "wrong uid rejected");
        Binder.uid = 1000;
        check(owner.request(first, 1, new byte[]{1, 2}), "valid request");
        check(owner.quiesced(first), "valid acknowledgement");
        check(permits.isEmpty(), "ack alone cannot authorize launch");
        old.recipient.binderDied();
        check(permits.isEmpty(), "live worker notification ignored");
        old.die();
        check(permits.size() == 1 && permits.get(0).index == 1 && permits.get(0).previous == 0,
              "confirmed death authorizes one new permit");
        CollectionSwitch.Launch next = permits.get(0);
        old.die();
        check(permits.size() == 1, "duplicate death ignored");
        Worker nextWorker = new Worker();
        check(owner.attach(next, nextWorker, 43), "fresh worker attaches");
        check(!owner.request(first, 0, new byte[0]), "old launch callback rejected");
        Binder.pid = 43;
        check(owner.request(next, 0, new byte[0]), "second request");
        nextWorker.die();
        check(permits.size() == 1, "unacknowledged death cannot relaunch");
        for (boolean immediate : new boolean[]{false, true}) {
            CollectionBinderOwner broken = owner(permits);
            CollectionSwitch.Launch launch = broken.begin();
            Worker bad = new Worker(); bad.failLink = !immediate; bad.dieInLink = immediate;
            check(!broken.attach(launch, bad, 42), "failed registration cannot start");
            check(!broken.attach(launch, new Worker(), 43), "failed session cannot retry implicitly");
            check(permits.size() == 1, "registration failure does not relaunch");
        }
        CollectionBinderOwner timeout = owner(permits);
        CollectionSwitch.Launch launch = timeout.begin();
        check(timeout.cancelStartup(launch), "unattached startup can be cancelled");
        check(!timeout.attach(launch, new Worker(), 42), "late connection rejected");
    }
}''',
        }
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            files = []
            for name, content in sources.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content, encoding='utf-8')
                files.append(str(path))
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', tmp,
                            str(SRC / 'CollectionSwitch.java'), str(SRC / 'CollectionBinderOwner.java'),
                            *files], check=True)
            subprocess.run(['java', '-cp', tmp, 'org.nx2a.BinderFixture'], check=True)


if __name__ == '__main__':
    unittest.main()
