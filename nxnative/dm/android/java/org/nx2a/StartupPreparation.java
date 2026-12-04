package org.nx2a;

import java.io.File;
import java.io.IOException;

/** Visual first-run state only; it must never bypass data or driver checks. */
final class StartupPreparation {
    private static final String RECEIPT = "startup-prepared-v1";
    private StartupPreparation() { }

    static boolean shouldShow(File noBackup, boolean legacyLaunched) {
        return !legacyLaunched && !new File(noBackup, RECEIPT).isFile();
    }

    static void markComplete(File noBackup) throws IOException {
        File receipt = new File(noBackup, RECEIPT);
        if (!receipt.createNewFile() && !receipt.isFile())
            throw new IOException("Cannot record startup preparation");
    }
}
