package com.nx.android.data

import org.junit.Assert.*
import org.junit.Test

class UpgradeInstallSpaceTest {
    @Test fun warnsOnlyWhenAllocatableBytesFallBelowApkSize() {
        assertTrue(UpgradeInstallSpace.evaluate(1024, 1023, true)!!.low)
        assertFalse(UpgradeInstallSpace.evaluate(1024, 1024, true)!!.low)
        assertFalse(UpgradeInstallSpace.evaluate(1024, 1025, false)!!.low)
        assertTrue(UpgradeInstallSpace.evaluate(Long.MAX_VALUE, 0, true)!!.low)
    }

    @Test fun unknownOrInvalidEstimatesNeverClaimInsufficientStorage() {
        assertNull(UpgradeInstallSpace.evaluate(1024, null, true))
        assertNull(UpgradeInstallSpace.evaluate(1024, -1, true))
        assertNull(UpgradeInstallSpace.evaluate(0, 1024, true))
        assertFalse(UpgradeInstallSpace.evaluate(1, 0, false)!!.installedVolume)
        assertTrue(UpgradeInstallSpace.evaluate(1, 0, true)!!.installedVolume)
    }
}
