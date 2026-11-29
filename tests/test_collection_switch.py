"""Exercise the collection owner's platform-independent handoff state machine."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'nxnative/dm/android/java/org/nx2a/CollectionSwitch.java'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'JDK required')
class CollectionSwitch(unittest.TestCase):
    def test_confirmed_exit_and_stale_callbacks(self):
        fixture = r'''
package org.nx2a;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicInteger;
public final class SwitchFixture {
    static void check(boolean ok, String reason) {
        if (!ok) throw new AssertionError(reason);
    }
    public static void main(String[] args) throws Exception {
        CollectionSwitch owner = new CollectionSwitch(0x010099801C4FA000L, new int[]{0, 1, 7});
        Object first = new Object(), second = new Object();
        CollectionSwitch.Launch a = owner.begin();
        check(a != null && a.index == 0 && a.previous == -1, "initial launcher");
        check(owner.begin() == null, "no overlapping start");
        check(owner.attach(a, first), "attach first worker");
        check(!owner.attach(a, second), "second attach refused");
        check(!owner.request(a, second, 1, new byte[0]), "wrong worker");
        check(!owner.request(a, first, 2, new byte[0]), "absent roster member");
        check(!owner.request(a, first, 1, new byte[4097]), "oversized parameter");
        check(!owner.quiesced(a, first), "no unsolicited acknowledgement");
        byte[] parameter = {0, 42, (byte)255};
        AtomicInteger accepted = new AtomicInteger();
        Thread[] callers = new Thread[12];
        for (int i = 0; i < callers.length; i++) {
            callers[i] = new Thread(() -> { if (owner.request(a, first, 1, parameter)) accepted.incrementAndGet(); });
            callers[i].start();
        }
        for (Thread caller : callers) caller.join();
        check(accepted.get() == 1, "one switch admitted");
        parameter[1] = 9;
        check(owner.quiesced(a, first), "teardown acknowledgement");
        check(owner.begin() == null, "acknowledgement alone cannot launch");
        check(owner.died(a, second) == null, "wrong worker death ignored");
        CollectionSwitch.Launch b = owner.died(a, first);
        check(b != null && b.index == 1 && b.previous == 0, "handoff after confirmed death");
        check(b.program == 0x010099801C4FA001L, "derived program identity");
        check(Arrays.equals(b.parameter(), new byte[]{0,42,(byte)255}), "request copied");
        b.parameter()[1] = 3;
        check(b.parameter()[1] == 42, "launch parameter immutable");
        check(owner.died(a, first) == null, "duplicate death ignored");
        check(!owner.attach(b, first), "dead worker cannot attach");
        check(owner.attach(b, second), "new worker attaches");
        check(!owner.request(a, first, 7, new byte[0]), "stale request ignored");
        check(owner.request(b, second, 7, new byte[0]), "valid second handoff");
        check(owner.died(b, second) == null, "unacknowledged exit must not relaunch");
        check(owner.begin() == null, "failed session cannot restart implicitly");
        CollectionSwitch normal = new CollectionSwitch(0x010099801C4FA000L, new int[]{0,1});
        CollectionSwitch.Launch n = normal.begin();
        check(normal.attach(n, first), "normal attach");
        check(normal.died(n, first) == null, "ordinary exit does not relaunch");
        for (int[] invalid : new int[][]{{0}, {1,2}, {0,1,1}, {0,256}}) {
            try { new CollectionSwitch(0x010099801C4FA000L, invalid); throw new AssertionError("invalid roster"); }
            catch (IllegalArgumentException expected) { }
        }
    }
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'SwitchFixture.java').write_text(fixture, encoding='utf-8')
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-d', tmp, str(SOURCE),
                            str(root / 'SwitchFixture.java')], check=True)
            subprocess.run(['java', '-cp', tmp, 'org.nx2a.SwitchFixture'], check=True)


if __name__ == '__main__':
    unittest.main()
