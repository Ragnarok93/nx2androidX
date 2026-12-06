package org.nx2a;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.util.Log;
import java.io.File;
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

    static void request(Activity activity) {
        activity.runOnUiThread(() -> {
            try {
                Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("application/zip");
                String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date());
                intent.putExtra(Intent.EXTRA_TITLE, "nx2android-render-diagnostics-" + stamp + ".zip");
                activity.startActivityForResult(intent, REQUEST);
            } catch (RuntimeException | OutOfMemoryError error) {
                startFailed(activity, "Cannot open the document picker", error);
            }
        });
    }

    private static void startFailed(Activity activity, String message, Throwable error) {
        GameActivity.notifyDiagnosticsExport(0);
        Log.e("nx2a-diag", message, error);
        new GameUi(activity).feedback(message);
    }

    static void onResult(Activity activity, String root, int code, Intent data) {
        if (code != Activity.RESULT_OK || data == null || data.getData() == null) {
            GameActivity.notifyDiagnosticsExport(2);
            return;
        }
        Uri target = data.getData();
        if (root == null || root.isEmpty()) {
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

    // Some cloud providers return a pipe (unknown size). A reported zero
    // or truncated size is never a successful export.
    private static void verifyDestination(Activity activity, Uri target, long expected) throws IOException {
        long actual = -1;
        try (ParcelFileDescriptor fd = activity.getContentResolver().openFileDescriptor(target, "r")) {
            if (fd != null) actual = fd.getStatSize();
        } catch (IOException | RuntimeException error) {
            Log.w("nx2a-diag", "Destination size unavailable", error);
        }
        if (actual == 0 || (actual > 0 && expected >= 0 && actual != expected))
            throw new IOException("Destination ZIP is empty or incomplete");
    }

    private static void write(Activity activity, String root, Uri target) {
        int result = 0;
        File staged = null;
        String failure = "Diagnostic export failed.";
        try {
            String info = "package=" + activity.getPackageName() + "\n" +
                    "manufacturer=" + Build.MANUFACTURER + "\nmodel=" + Build.MODEL +
                    "\nandroid=" + Build.VERSION.RELEASE + "\napi=" + Build.VERSION.SDK_INT +
                    "\nexport_time=" + new Date() + "\n";
            File source = new File(root);
            // Finalize and inspect lightweight reports before touching the
            // destination stream. Keep large GPU snapshots streamed directly.
            if (DiagnosticArchive.isMetadataOnly(source))
                staged = DiagnosticArchive.prepareMetadataArchive(source, activity.getCacheDir(), info);
            long expected = staged == null ? -1 : staged.length();
            try (OutputStream stream = activity.getContentResolver().openOutputStream(target, "wt")) {
                if (stream == null) throw new IOException("Destination cannot be opened");
                if (staged == null) {
                    DiagnosticArchive.write(source, stream, info);
                } else if (expected <= 0 || Files.copy(staged.toPath(), stream) != expected) {
                    throw new IOException("Performance ZIP transfer incomplete");
                }
            }
            verifyDestination(activity, target, expected);
            result = 1;
        } catch (Exception | OutOfMemoryError error) {
            Log.e("nx2a-diag", "Cannot write diagnostics", error);
            String detail = error.getMessage();
            if (detail != null && !detail.isEmpty())
                failure += " " + detail.substring(0, Math.min(160, detail.length()));
            if (!discard(activity, target)) failure += " Remove the incomplete ZIP.";
        } finally {
            if (staged != null && !staged.delete()) Log.w("nx2a-diag", "Cannot remove staged report");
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
