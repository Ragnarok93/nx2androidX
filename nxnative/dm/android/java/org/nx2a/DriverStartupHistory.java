package org.nx2a;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Build;
import android.util.Log;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/** Identifies a process crash during Vulkan initialization without confusing it with a force stop or LMK. */
final class DriverStartupHistory {
    private DriverStartupHistory() {}

    static String failure(Context context, String choice) {
        if (Build.VERSION.SDK_INT < 30) return null;
        File attempt = new File(context.getFilesDir(), "driver-startup-attempt");
        if (!attempt.isFile() || attempt.length() > 512) return null;
        try (BufferedReader reader = Files.newBufferedReader(attempt.toPath(), StandardCharsets.US_ASCII)) {
            if (!choice.equals(reader.readLine())) return null;
            int pid = Integer.parseInt(reader.readLine());
            long started = Long.parseLong(reader.readLine());
            if (pid <= 0 || started <= 0) return null;
            ActivityManager manager = context.getSystemService(ActivityManager.class);
            if (manager == null) return null;
            for (ApplicationExitInfo exit : manager.getHistoricalProcessExitReasons(null, pid, 1)) {
                int reason = exit.getReason();
                if (exit.getTimestamp() >= started && (reason == ApplicationExitInfo.REASON_CRASH_NATIVE
                        || reason == ApplicationExitInfo.REASON_CRASH))
                    return "The game closed while initializing the selected Vulkan driver.";
            }
        } catch (IOException | RuntimeException unavailable) {
            Log.w("nx2a-driver", "Vulkan startup history unavailable", unavailable);
        }
        return null;
    }
}
