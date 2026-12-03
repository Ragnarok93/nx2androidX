package org.nx2a;

import android.app.Activity;
import android.app.Dialog;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.StatFs;
import android.provider.DocumentsContract;
import android.util.Log;
import android.widget.LinearLayout;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Locale;
import org.json.JSONObject;

/**
 * First-run companion data importer for large independently installable game APKs.
 * No raw access to another app's Android/data folder, no ZIP64 APK, no nx2android
 * dependency, and no third-party file picker. Works with document providers and
 * long (>4 GiB) individual game assets via streaming FileOutputStream writes.
 */
final class CompanionImporter {
    static final int REQUEST_FOLDER = 0x6e32;
    private static final String DESCRIPTOR = "nx2a-companion.json";
    private static final String MANIFEST = "nx2a-data.json";
    private static final String RECEIPT = "nx2a-companion.sha256";
    private static final long MARGIN = 128L << 20;

    private CompanionImporter() { }

    private static JSONObject descriptor(Activity activity) throws Exception {
        try (InputStream in = activity.getAssets().open(DESCRIPTOR)) {
            java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
            byte[] b = new byte[1024];
            int n;
            while ((n = in.read(b)) != -1) {
                if (out.size() + n > 4096) throw new IOException("oversized game-data descriptor");
                out.write(b, 0, n);
            }
            if (out.size() == 0) throw new IOException("empty game-data descriptor");
            JSONObject info = new JSONObject(new String(out.toByteArray(), StandardCharsets.UTF_8));
            String folder = info.getString("folder");
            String hash = info.getString("manifest_sha256");
            if (info.getInt("schema") != 1 || !safeName(folder) ||
                    !hash.matches("[a-f0-9]{64}") || info.getLong("bytes") < 0)
                throw new IOException("invalid game-data descriptor");
            return info;
        }
    }

    private static String bakedDataPath(Activity activity) {
        try (InputStream in = activity.getAssets().open("nx2a-data.txt")) {
            byte[] value = new byte[1024];
            int n = in.read(value);
            if (n <= 0) return null;
            String raw = new String(value, 0, n, StandardCharsets.UTF_8).trim();
            return raw.startsWith("/") && raw.indexOf('\0') < 0 ? raw : null;
        } catch (Exception ignored) {
            return null;
        }
    }

    private static boolean exists(Activity activity) {
        try (InputStream in = activity.getAssets().open(DESCRIPTOR)) {
            return in.read() >= 0;
        } catch (java.io.FileNotFoundException missing) {
            return false;
        } catch (IOException error) {
            // Malformed descriptors must show an error, not silently run the native host.
            return true;
        }
    }

    private static File previousCompanion(Context context, File installed, File backup) {
        try (InputStream stream = context.getAssets().open("nx2a-previous-companion.json")) {
            byte[] buffer = new byte[8192];
            int size = 0;
            for (int count; size < buffer.length &&
                    (count = stream.read(buffer, size, buffer.length - size)) > 0; size += count) {}
            if (size == buffer.length) return null;
            JSONObject previous = new JSONObject(new String(buffer, 0, size, StandardCharsets.UTF_8));
            String digest = previous.getString("manifest_sha256");
            if (cached(installed, digest)) return installed;
            if (cached(backup, digest)) return backup;
            File folder = new File(previous.getString("path"));
            File manifest = new File(folder, MANIFEST);
            if (folder.isAbsolute() && manifest.isFile() && manifest.length() <= (1 << 20) &&
                    digest.equals(digestFile(manifest))) return folder;
        } catch (java.io.FileNotFoundException ignored) {
            // First install or a runtime-only update.
        } catch (Exception error) {
            Log.w("nx2a-companion", "Cannot read previous companion metadata", error);
        }
        return null;
    }

    // Settings of old ports lived inside their mutable data pack, including public
    // zero-copy companions. Migrate them before an upgrade activates new data.
    static synchronized void preservePlayerSettings(Context context, File activeCompanion) {
        File files = context.getFilesDir();
        File saved = new File(files, "player-settings.txt");
        if (saved.exists()) return;
        File installed = new File(files, "nx2a-data");
        File backup = new File(files, "nx2a-data.backup");
        File source = previousCompanion(context, installed, backup);
        if (source == null) {
            if (activeCompanion != null && !new File(installed, "nx2a-export.sha256").isFile())
                source = activeCompanion;
            else source = installed.isDirectory() ? installed : backup;
        }
        File settings = new File(source, "settings.txt");
        if (!settings.isFile() || settings.length() > 64 * 1024) return;
        File partial = new File(files, "player-settings.migrating");
        try {
            GameActivity.copyFile(settings, partial);
            if (!saved.exists() && !partial.renameTo(saved))
                throw new IOException("Cannot retain game settings");
        } catch (IOException error) {
            Log.w("nx2a-companion", "Could not migrate the previous game settings", error);
        } finally {
            partial.delete();
        }
    }

    // Embedded and companion imports stage into the same private directory.
    static final Object PACK_LOCK = new Object();

    static boolean prepare(Activity activity) {
        if (!exists(activity)) return false;
        if (activity instanceof BootstrapActivity) {
            prepareCompanion(activity);
        } else {
            new Thread(() -> prepareCompanion(activity), "nx2a-companion-prepare").start();
        }
        return true;
    }

    private static void prepareCompanion(Activity activity) {
        synchronized (PACK_LOCK) {
            prepareLocked(activity);
        }
    }

    private static boolean prepareLocked(Activity activity) {
        final boolean bootstrap = activity instanceof BootstrapActivity;
        final JSONObject info;
        try {
            info = descriptor(activity);
            File root = new File(activity.getFilesDir(), "nx2a-data");
            File backup = new File(activity.getFilesDir(), "nx2a-data.backup");
            // A killed import may leave the previously working pack in backup
            // between the two atomic renames. Recover it before deciding that
            // a new import is required, preserving settings and old game data.
            if (!root.exists() && backup.isDirectory() && !backup.renameTo(root))
                throw new IOException("Cannot recover the previous game data");
            if (cached(root, info.getString("manifest_sha256"))) {
                preservePlayerSettings(activity, root);
                GameActivity.preserveVulkanCache(activity.getFilesDir(), backup);
                if (bootstrap) activity.runOnUiThread(() -> ((BootstrapActivity) activity).launchGame(null));
                else activity.runOnUiThread(() -> {
                    if (!activity.isFinishing() && !activity.isDestroyed()) GameActivity.embeddedPackReady();
                });
                return true;
            }
            // The bootstrap checks zero-copy paths without calling native code.
            // Only a running NativeActivity may call the libdmhost JNI bridge.
            if (!bootstrap && activity.getIntent() != null) {
                String verified = activity.getIntent().getStringExtra(BootstrapActivity.VERIFIED_DATA_PATH);
                if (verified != null) {
                    File folder = new File(verified);
                    File manifest = new File(folder, MANIFEST);
                    if (!folder.isDirectory() || !folder.canWrite() || !manifest.isFile()
                            || !info.getString("manifest_sha256").equals(digestFile(manifest)))
                        throw new IOException("Cannot start the game from the verified data folder");
                    openPublicPack(activity, folder.getCanonicalPath());
                    return true;
                }
            }
            // When the exported folder is still at its original location
            // and the OS gives this installed game raw read/write access,
            // use it in place. This avoids an additional 20+ GiB copy.
            // The path is signed into this APK, not provided by a third party.
            String baked = bakedDataPath(activity);
            if (baked != null) {
                File folder = new File(baked);
                if (folder.isDirectory() && folder.canRead() && folder.canWrite()) {
                    File probe = null;
                    try {
                        // Android's scoped-storage filesystem may report
                        // canRead()/isFile() as true, but actually opening the
                        // manifest then fails with EACCES. Verification is
                        // optional here; it must never abort the SAF fallback.
                        File manifest = new File(folder, MANIFEST);
                        if (manifest.isFile() &&
                                info.getString("manifest_sha256").equals(digestFile(manifest))) {
                            probe = File.createTempFile(".nx2a-write-", ".tmp", folder);
                            preservePlayerSettings(activity, folder);
                            if (bootstrap) {
                                String verified = folder.getCanonicalPath();
                                activity.runOnUiThread(() -> ((BootstrapActivity) activity).launchGame(verified));
                                return true;
                            }
                            openPublicPack(activity, folder.getCanonicalPath());
                            return true;
                        }
                    } catch (IOException | SecurityException inaccessible) {
                        // The APK is valid; only direct shared-storage access is
                        // denied. Android's document picker can grant access
                        // to the exact folder without broad storage permissions.
                        Log.w("nx2a-companion", "Direct access denied for " + baked +
                                "; offering system document picker instead", inaccessible);
                    } finally {
                        if (probe != null && !probe.delete())
                            Log.w("nx2a-companion", "Could not remove direct-write probe from " + baked);
                    }
                }
            }
        } catch (Exception error) {
            failure(activity, "Cannot read game-data instructions", error);
            return true;
        }
        String lastTree = activity.getSharedPreferences("companion-source", Context.MODE_PRIVATE)
                .getString(info.optString("manifest_sha256"), null);
        activity.runOnUiThread(() -> {
            if (activity.isFinishing() || activity.isDestroyed()) return;
            if (lastTree != null) startImport(activity, Uri.parse(lastTree));
            else showFolder(activity, info.optString("folder"), null);
        });
        return true;
    }

    private static void openPublicPack(Activity activity, String path) {
        activity.runOnUiThread(() -> {
            if (!activity.isFinishing() && !activity.isDestroyed()
                    && !GameActivity.companionPackReady(path)) {
                showFolder(activity, "game data", "The runtime could not open the verified game data. Choose the folder to import a private copy.");
            }
        });
    }

    private static void showFolder(Activity activity, String folder, String error) {
        if (activity.isFinishing() || activity.isDestroyed()) return;
        GameUi ui = new GameUi(activity);
        String description = error == null
                ? "Choose " + (folder == null ? "the exported game data folder" : "the exported " + folder + " folder") +
                  ". The game will verify its contents and copy them to private storage."
                : error;
        LinearLayout page = ui.page(error == null ? "Choose game data folder" : "Game data not ready", description);
        Dialog dialog = ui.dialog(page, false);
        ui.action(page, "Choose data folder", true, () -> {
            dialog.dismiss();
            Intent picker = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            picker.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
            try {
                activity.startActivityForResult(picker, REQUEST_FOLDER);
            } catch (Exception failure) {
                failure(activity, "Cannot open the system folder picker", failure);
            }
        });
        ui.action(page, "Close", false, () -> {
            dialog.dismiss();
            activity.finish();
        });
        ui.show(dialog);
    }

    static void onActivityResult(Activity activity, int requestCode, int resultCode, Intent data) {
        if (requestCode != REQUEST_FOLDER) return;
        if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) {
            showFolder(activity, null, null);
            return;
        }
        startImport(activity, data.getData());
    }

    private static void startImport(Activity activity, Uri tree) {
        GameUi.Progress progress = new GameUi(activity).progress("Importing game data", "Checking selected folder…");
        progress.show();
        new Thread(() -> {
            try {
                JSONObject info = descriptor(activity);
                synchronized (PACK_LOCK) {
                    importFolder(activity, tree, info, progress);
                }
                activity.runOnUiThread(() -> {
                    if (activity.isFinishing() || activity.isDestroyed()) return;
                    progress.dismiss();
                    if (activity instanceof BootstrapActivity)
                        ((BootstrapActivity) activity).launchGame(null);
                    else GameActivity.embeddedPackReady();
                });
            } catch (Exception error) {
                Log.e("nx2a-companion", "Game-data import failed", error);
                activity.runOnUiThread(() -> {
                    if (activity.isFinishing() || activity.isDestroyed()) return;
                    progress.dismiss();
                    showFolder(activity, "game data", error.getMessage() == null ? error.toString() : error.getMessage());
                });
            }
        }, "nx2a-companion-import").start();
    }

    private static boolean cached(File root, String expected) throws Exception {
        File receipt = new File(root, RECEIPT);
        File manifest = new File(root, MANIFEST);
        return root.isDirectory() && receipt.isFile() && manifest.isFile() &&
                expected.equals(readText(receipt).trim()) &&
                expected.equals(digestFile(manifest));
    }

    private static Uri child(Activity activity, Uri tree, Uri parent, String name,
                             boolean directory) throws Exception {
        ContentResolver resolver = activity.getContentResolver();
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(
                tree, DocumentsContract.getDocumentId(parent));
        try (Cursor rows = resolver.query(children,
                new String[]{DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                        DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                        DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null)) {
            if (rows == null) throw new IOException("Cannot list selected data folder");
            while (rows.moveToNext()) {
                if (name.equals(rows.getString(1)) &&
                        (DocumentsContract.Document.MIME_TYPE_DIR.equals(rows.getString(2)) == directory))
                    return DocumentsContract.buildDocumentUriUsingTree(tree, rows.getString(0));
            }
        }
        return null;
    }

    private static Uri selectFolder(Activity activity, Uri tree, JSONObject info) throws Exception {
        Uri root = DocumentsContract.buildDocumentUriUsingTree(
                tree, DocumentsContract.getTreeDocumentId(tree));
        if (child(activity, tree, root, MANIFEST, false) != null) return root;
        Uri nested = child(activity, tree, root, info.getString("folder"), true);
        if (nested != null && child(activity, tree, nested, MANIFEST, false) != null)
            return nested;
        throw new IOException("Select the exported " + info.getString("folder") +
                " directory, or the parent directory containing it.");
    }

    private static String digestFile(File file) throws Exception {
        try (InputStream in = new FileInputStream(file)) { return digest(in); }
    }

    private static String digest(InputStream input) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        byte[] buffer = new byte[1 << 16];
        int n;
        while ((n = input.read(buffer)) != -1) if (n > 0) md.update(buffer, 0, n);
        StringBuilder result = new StringBuilder(64);
        for (byte b : md.digest()) result.append(String.format(Locale.US, "%02x", b & 0xff));
        return result.toString();
    }

    private static boolean safeName(String name) {
        return name != null && !name.isEmpty() && name.length() <= 255 &&
                !name.equals(".") && !name.equals("..") &&
                name.indexOf('/') < 0 && name.indexOf('\\') < 0 &&
                name.indexOf(':') < 0 && name.indexOf('\0') < 0;
    }

    private static final class CopyState {
        final Activity activity;
        final GameUi.Progress dialog;
        final byte[] buffer = new byte[1 << 20];
        final long expected;
        final long allowance;
        long written;
        long lastReported;
        CopyState(Activity activity, GameUi.Progress dialog, long expected) {
            this.activity = activity;
            this.dialog = dialog;
            this.expected = expected;
            this.allowance = expected > Long.MAX_VALUE - MARGIN ? Long.MAX_VALUE : expected + MARGIN;
        }
        void add(int bytes) throws IOException {
            if (written > allowance - bytes)
                throw new IOException("Selected folder contains more data than this game export expects");
            written += bytes;
            if (written - lastReported >= (64L << 20)) {
                lastReported = written;
                long count = written;
                int percent = expected > 0 ? (int) Math.min(99, 100.0 * count / expected) : -1;
                activity.runOnUiThread(() -> {
                    if (!activity.isFinishing() && !activity.isDestroyed())
                        dialog.update(String.format(Locale.US, "Importing %.2f / %.2f GiB",
                                count / 1073741824.0, expected / 1073741824.0), percent);
                });
            }
        }
    }

    private static void copyTree(Activity activity, Uri tree, Uri src, File dst,
                                 CopyState state, int depth) throws Exception {
        if (depth > 64) throw new IOException("Game-data folder nesting is too deep");
        if (!dst.isDirectory() && !dst.mkdirs()) throw new IOException("Cannot create " + dst);
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(
                tree, DocumentsContract.getDocumentId(src));
        try (Cursor rows = activity.getContentResolver().query(children,
                new String[]{DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                        DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                        DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null)) {
            if (rows == null) throw new IOException("Could not read folder " + dst.getName());
            while (rows.moveToNext()) {
                String name = rows.getString(1);
                if (!safeName(name)) throw new IOException("Unsafe file name in selected folder");
                File next = new File(dst, name);
                if (!next.getCanonicalPath().startsWith(dst.getCanonicalPath() + File.separator))
                    throw new IOException("Unsafe game-data file path");
                Uri uri = DocumentsContract.buildDocumentUriUsingTree(tree, rows.getString(0));
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(rows.getString(2))) {
                    copyTree(activity, tree, uri, next, state, depth + 1);
                } else {
                    try (InputStream raw = activity.getContentResolver().openInputStream(uri)) {
                        if (raw == null) throw new IOException("Cannot open " + name);
                        try (FileOutputStream output = new FileOutputStream(next)) {
                            int n;
                            while ((n = raw.read(state.buffer)) != -1) {
                                if (n == 0) continue;
                                state.add(n);
                                output.write(state.buffer, 0, n);
                            }
                        }
                    }
                }
            }
        }
    }

    private static void importFolder(Activity activity, Uri tree, JSONObject info,
                                     GameUi.Progress progress) throws Exception {
        String expected = info.getString("manifest_sha256");
        File installed = new File(activity.getFilesDir(), "nx2a-data");
        if (cached(installed, expected)) return;
        Uri source = selectFolder(activity, tree, info);
        Uri manifest = child(activity, tree, source, MANIFEST, false);
        if (manifest == null) throw new IOException("Selected folder has no game manifest");
        try (InputStream in = activity.getContentResolver().openInputStream(manifest)) {
            if (in == null || !expected.equals(digest(in)))
                throw new IOException("That data folder does not match this exported APK");
        }
        // Keep a valid SAF choice for recovery after a killed process. A
        // provider without persistable access can still complete this import.
        try {
            activity.getContentResolver().takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            activity.getSharedPreferences("companion-source", Context.MODE_PRIVATE).edit()
                    .clear().putString(expected, tree.toString()).commit();
        } catch (SecurityException unavailable) {
            Log.w("nx2a-companion", "The document provider did not offer persistent access", unavailable);
        }
        File base = activity.getFilesDir();
        File target = new File(base, "nx2a-data");
        File partial = new File(base, "nx2a-data.partial");
        File backup = new File(base, "nx2a-data.backup");
        // A previous interrupted import can occupy many gigabytes. Reclaim it
        // BEFORE checking available storage; otherwise retries deadlock at ENOSPC.
        GameActivity.deleteTree(partial);
        long bytes = info.getLong("bytes");
        long free = new StatFs(base.getAbsolutePath()).getAvailableBytes();
        if (free < bytes || free - bytes < (64L << 20))
            throw new IOException(String.format(Locale.US,
                "Not enough free storage for game data: %.2f GiB required, %.2f GiB available",
                (bytes + (64L << 20)) / 1073741824.0, free / 1073741824.0));
        if (!partial.mkdirs()) throw new IOException("Cannot create temporary game-data folder");
        try {
            CopyState state = new CopyState(activity, progress, bytes);
            copyTree(activity, tree, source, partial, state, 0);
            File copied = new File(partial, MANIFEST);
            if (!copied.isFile() || !expected.equals(digestFile(copied)))
                throw new IOException("Game-data manifest changed or is incomplete");
            preservePlayerSettings(activity, null);
            File existingSettings = new File(target, "settings.txt");
            if (existingSettings.isFile())
                GameActivity.copyFile(existingSettings, new File(partial, "settings.txt"));
            GameActivity.writeText(new File(partial, RECEIPT), expected + "\n");
            GameActivity.deleteTree(backup);
            if (target.exists() && !target.renameTo(backup))
                throw new IOException("Cannot back up previous game data");
            if (!partial.renameTo(target)) {
                if (backup.exists()) backup.renameTo(target);
                throw new IOException("Cannot activate imported game data");
            }
            GameActivity.preserveVulkanCache(base, backup);
            GameActivity.deleteTree(backup);
        } finally {
            GameActivity.deleteTree(partial);
        }
    }

    private static String readText(File file) throws Exception {
        try (InputStream in = new FileInputStream(file)) {
            byte[] buffer = new byte[128];
            int n = in.read(buffer);
            return n < 0 ? "" : new String(buffer, 0, n, StandardCharsets.US_ASCII);
        }
    }

    private static void failure(Activity activity, String title, Exception error) {
        Log.e("nx2a-companion", title, error);
        activity.runOnUiThread(() -> new GameUi(activity).message(title,
                error.getMessage() == null ? error.toString() : error.getMessage(), "Close", activity::finish));
    }
}
