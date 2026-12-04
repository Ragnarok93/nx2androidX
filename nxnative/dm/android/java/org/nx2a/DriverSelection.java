package org.nx2a;

import android.content.Context;
import android.util.AtomicFile;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.regex.Pattern;

/** The private, versioned preference also read by the standalone native host. */
final class DriverSelection {
    static final String DEFAULT = "apk-default";
    static final String SYSTEM = "system";
    private static final String VERSION = "v1\n";
    private static final Pattern CUSTOM = Pattern.compile(
            "drivers/[0-9a-f]{32}/[A-Za-z0-9][A-Za-z0-9._-]{0,119}\\.so");
    private static final Object LOCK = new Object();

    final String choice;
    final String problem;

    private DriverSelection(String choice, String problem) {
        this.choice = choice;
        this.problem = problem;
    }

    boolean incomplete() { return choice == null && problem == null; }

    static DriverSelection read(Context context, boolean migrateLegacy) throws IOException {
        synchronized (LOCK) {
            File files = context.getFilesDir();
            AtomicFile marker = marker(files);
            String raw;
            try {
                raw = readBounded(marker, 383);
            } catch (FileNotFoundException missing) {
                if (marker.getBaseFile().exists()) throw missing;
                if (migrateLegacy && hasRun(files)) {
                    save(context, DEFAULT);
                    return new DriverSelection(DEFAULT, null);
                }
                return new DriverSelection(null, null);
            }
            boolean versioned = raw.startsWith(VERSION);
            String choice = (versioned ? raw.substring(VERSION.length()) : raw).replaceFirst("[\\r\\n]+$", "");
            if (versioned && "reset".equals(choice)) return new DriverSelection(null, null);
            if (!valid(choice))
                return new DriverSelection(null, "The saved Vulkan driver preference could not be read.");
            if (!versioned && migrateLegacy) save(context, choice);
            if (CUSTOM.matcher(choice).matches()) {
                File library = new File(files, choice);
                if (!library.isFile() || !library.canRead())
                    return new DriverSelection(choice, "The selected driver is missing or inaccessible.");
                try {
                    DriverDocuments.checkElf(library);
                } catch (IOException error) {
                    return new DriverSelection(choice, "The selected driver is not a valid ARM64 Vulkan library.");
                }
            }
            String failure = startupFailure(files, choice);
            return new DriverSelection(choice, failure);
        }
    }

    private static boolean hasRun(File files) {
        // A prepared data pack alone does not prove the game was launched.
        return new File(files, "save").isDirectory()
                || new File(files, "player-settings.txt").isFile()
                || new File(files, "vulkan-cache").isDirectory();
    }

    static String startupFailure(File files, String choice) throws IOException {
        try {
            String report = readBounded(failureFile(files), 512);
            int separator = report.indexOf('\n');
            if (separator >= 0 && choice.equals(report.substring(0, separator)))
                return report.substring(separator + 1).trim();
        } catch (FileNotFoundException absent) {
            if (failureFile(files).getBaseFile().exists()) throw absent;
        }
        return null;
    }

    private static String readBounded(AtomicFile marker, int limit) throws IOException {
        try (FileInputStream in = marker.openRead()) {
            byte[] bytes = new byte[limit + 1];
            int size = 0;
            while (size < bytes.length) {
                int n = in.read(bytes, size, bytes.length - size);
                if (n < 0) break;
                size += n;
            }
            return new String(bytes, 0, size, StandardCharsets.US_ASCII);
        }
    }

    private static boolean valid(String choice) {
        return DEFAULT.equals(choice) || SYSTEM.equals(choice) || CUSTOM.matcher(choice).matches();
    }

    static void save(Context context, String choice) throws IOException {
        if (!valid(choice)) throw new IOException("Invalid Vulkan driver choice");
        synchronized (LOCK) {
            write(marker(context.getFilesDir()), VERSION + choice + "\n");
        }
    }

    private static void write(AtomicFile marker, String value) throws IOException {
        FileOutputStream out = marker.startWrite();
        try {
            out.write(value.getBytes(StandardCharsets.US_ASCII));
            out.getFD().sync();
            marker.finishWrite(out);
        } catch (IOException error) {
            marker.failWrite(out);
            throw error;
        }
        // AtomicFile.finishWrite logs a failed rename without throwing it.
        if (!value.equals(readBounded(marker, 383)))
            throw new IOException("Cannot persist Vulkan driver choice");
    }

    static void clearStartupFailure(Context context) throws IOException {
        synchronized (LOCK) {
            File files = context.getFilesDir();
            AtomicFile failure = failureFile(files);
            AtomicFile attempt = new AtomicFile(new File(files, "driver-startup-attempt"));
            failure.delete();
            attempt.delete();
            if (failure.getBaseFile().exists() || attempt.getBaseFile().exists())
                throw new IOException("Cannot clear previous Vulkan driver error");
        }
    }

    static void reset(Context context) throws IOException {
        synchronized (LOCK) {
            // A reset also suppresses migration from older game data.
            write(marker(context.getFilesDir()), VERSION + "reset\n");
            clearStartupFailure(context);
        }
    }

    private static AtomicFile marker(File files) {
        return new AtomicFile(new File(files, "driver-selection"));
    }

    private static AtomicFile failureFile(File files) {
        return new AtomicFile(new File(files, "driver-startup-error"));
    }
}
