package org.nx2a;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.util.Log;
import java.io.File;
import java.io.FilterOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.file.Files;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/** Scoped-storage document picker; streams an allowlisted report without allocating an archive in RAM. */
final class DiagnosticsExport {
    static final int REQUEST = 0x6e35; // distinct from DriverDocuments' import result
    private DiagnosticsExport() {}

    private static File pending(Activity activity) {
        return new File(activity.getFilesDir(), "nx2a-pending-diagnostics.zip");
    }

    private static String systemInfo(Activity activity) {
        return "package=" + activity.getPackageName() + "\n" +
                "manufacturer=" + Build.MANUFACTURER + "\nmodel=" + Build.MODEL +
                "\nandroid=" + Build.VERSION.RELEASE + "\napi=" + Build.VERSION.SDK_INT +
                "\nexport_time=" + new Date() + "\n";
    }

    static void request(Activity activity, String root) {
        try {
            new Thread(() -> {
                try {
                    File source = new File(root);
                    File archive = pending(activity);
                    boolean retry = archive.exists();
                    if (retry) {
                        try { DiagnosticArchive.validateMetadataArchive(archive); }
                        catch (IOException invalid) { retry = false; }
                    }
                    final boolean retryExisting = retry;
                    if (!retry && !source.isDirectory())
                        throw new IOException("Game diagnostic folder is unavailable");
                    if (archive.exists() || DiagnosticArchive.isMetadataOnly(source))
                        DiagnosticArchive.preparePendingMetadataArchive(source, archive, systemInfo(activity));
                    activity.runOnUiThread(() -> {
                        try {
                            if (activity.isFinishing() || activity.isDestroyed())
                                throw new IllegalStateException("Activity closed before document picker");
                            Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
                            intent.addCategory(Intent.CATEGORY_OPENABLE);
                            intent.setType("application/zip");
                            String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(
                                    retryExisting ? new Date(archive.lastModified()) : new Date());
                            intent.putExtra(Intent.EXTRA_TITLE, "nx2android-render-diagnostics-" + stamp + ".zip");
                            if (retryExisting) {
                                intent.putExtra(Intent.EXTRA_TITLE, "nx2android-retry-diagnostics-" + stamp + ".zip");
                                new GameUi(activity).feedback("Retrying saved metadata ZIP. Export again for the current capture.");
                            }
                            activity.startActivityForResult(intent, REQUEST);
                        } catch (RuntimeException | OutOfMemoryError error) {
                            startFailed(activity, "Cannot open the document picker", error);
                        }
                    });
                } catch (Exception | OutOfMemoryError error) {
                    startFailed(activity, "Cannot prepare diagnostic ZIP", error);
                }
            }, "nx2a-diagnostic-stage").start();
        } catch (RuntimeException | OutOfMemoryError error) {
            startFailed(activity, "Cannot start diagnostic staging", error);
        }
    }

    private static void startFailed(Activity activity, String message, Throwable error) {
        GameActivity.notifyDiagnosticsExport(0);
        Log.e("nx2a-diag", message, error);
        recordFailure(activity, message, error);
        activity.runOnUiThread(() -> new GameUi(activity).feedback(message));
    }

    private static void recordFailure(Activity activity, String message, Throwable error) {
        try {
            String detail = String.valueOf(error);
            String record = new Date() + " " + message + "\n" +
                    detail.substring(0, Math.min(detail.length(), 2048)) + "\n";
            Files.write(new File(activity.getFilesDir(), "nx2a-diagnostic-export-error.txt").toPath(),
                    record.getBytes(StandardCharsets.UTF_8));
        } catch (Exception | OutOfMemoryError ignored) {
            Log.w("nx2a-diag", "Cannot persist diagnostic export failure");
        }
    }

    static void onResult(Activity activity, String root, int code, Intent data) {
        if (code != Activity.RESULT_OK || data == null || data.getData() == null) {
            GameActivity.notifyDiagnosticsExport(2);
            return;
        }
        Uri target = data.getData();
        if ((root == null || root.isEmpty()) && !pending(activity).isFile()) {
            boolean removed = discard(activity, target);
            GameActivity.notifyDiagnosticsExport(0);
            new GameUi(activity).feedback("Diagnostic folder unavailable. Reopen the game menu."
                    + (removed ? "" : " Remove the incomplete ZIP."));
            return;
        }
        try {
            new Thread(() -> write(activity, root, target), "nx2a-diagnostic-export").start();
        } catch (RuntimeException | OutOfMemoryError error) {
            boolean removed = discard(activity, target);
            startFailed(activity, "Cannot start the diagnostic export"
                    + (removed ? "" : ". Remove the incomplete ZIP."), error);
        }
    }

    // The picker creates a new document. On any failure, remove that
    // incomplete document rather than silently leaving an empty ZIP.
    private static boolean discard(Activity activity, Uri target) {
        try {
            if (DocumentsContract.deleteDocument(activity.getContentResolver(), target)) return true;
        } catch (Exception error) {
            Log.w("nx2a-diag", "Document provider could not remove incomplete ZIP", error);
        }
        try {
            return activity.getContentResolver().delete(target, null, null) > 0;
        } catch (Exception error) {
            Log.w("nx2a-diag", "Cannot remove incomplete ZIP", error);
            return false;
        }
    }

    // A pipe or unsupported stat requires a bounded readback after close.
    // A known zero or truncated size is never a successful export.
    private static void verifyDestination(Activity activity, Uri target, long expected) throws IOException {
        long actual = -1;
        try (ParcelFileDescriptor fd = activity.getContentResolver().openFileDescriptor(target, "r")) {
            if (fd != null) actual = fd.getStatSize();
        } catch (IOException | RuntimeException error) {
            Log.w("nx2a-diag", "Destination size unavailable", error);
        }
        if (expected <= 0 || (actual >= 0 && actual != expected))
            throw new IOException("Destination ZIP is empty or incomplete");
        if (actual < 0) {
            try (InputStream in = activity.getContentResolver().openInputStream(target)) {
                DiagnosticArchive.verifyTransferLength(in, expected);
            }
        }
    }

    // Count the streamed snapshot ZIP without staging hundreds of MiB in RAM or on disk.
    private static final class CountedStream extends FilterOutputStream {
        long bytes;
        CountedStream(OutputStream out) { super(out); }
        @Override public void write(int b) throws IOException { out.write(b); ++bytes; }
        @Override public void write(byte[] b, int off, int len) throws IOException {
            out.write(b, off, len);
            bytes += len;
        }
    }

    private static void write(Activity activity, String root, Uri target) {
        int result = 0;
        File staged = null;
        String failure = "Diagnostic export failed.";
        try {
            File archive = pending(activity);
            if (archive.exists()) {
                DiagnosticArchive.validateMetadataArchive(archive);
                staged = archive;
            } else if (root == null || DiagnosticArchive.isMetadataOnly(new File(root))) {
                throw new IOException("Finalized metadata ZIP is unavailable");
            }
            long expected;
            try (OutputStream stream = activity.getContentResolver().openOutputStream(target, "wt")) {
                if (stream == null) throw new IOException("Destination cannot be opened");
                if (staged == null) {
                    CountedStream counted = new CountedStream(stream);
                    DiagnosticArchive.write(new File(root), counted, systemInfo(activity));
                    expected = counted.bytes;
                } else {
                    expected = staged.length();
                    if (expected <= 0 || Files.copy(staged.toPath(), stream) != expected)
                        throw new IOException("Performance ZIP transfer incomplete");
                }
            }
            if (staged != null) {
                try (InputStream in=activity.getContentResolver().openInputStream(target)) {
                    DiagnosticArchive.verifyMetadataTransfer(in,staged);
                }
            } else verifyDestination(activity, target, expected);
            result = 1;
        } catch (Exception | OutOfMemoryError error) {
            Log.e("nx2a-diag", "Cannot write diagnostics", error);
            recordFailure(activity, "Cannot write diagnostics", error);
            String detail = error.getMessage();
            if (detail != null && !detail.isEmpty())
                failure += " " + detail.substring(0, Math.min(160, detail.length()));
            if (!discard(activity, target)) failure += " Remove the incomplete ZIP.";
            if (pending(activity).isFile()) failure += " Saved locally; choose export again to retry.";
        } finally {
            if (result == 1 && staged != null && !staged.delete())
                Log.w("nx2a-diag", "Cannot remove successfully exported report");
            GameActivity.notifyDiagnosticsExport(result);
            final int status = result;
            final String errorMessage = failure;
            try {
                activity.runOnUiThread(() -> new GameUi(activity).feedback(status == 1
                        ? "Diagnostic ZIP exported" : errorMessage));
            } catch (RuntimeException error) {
                Log.e("nx2a-diag", "Cannot show export status", error);
            }
        }
    }
}
