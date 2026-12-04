package org.nx2a;

import android.app.Activity;
import android.app.Dialog;
import android.content.res.ColorStateList;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.util.Log;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import org.json.JSONObject;

/** Per-game driver import. The selected library is outside the replaceable game pack. */
final class DriverDocuments {
    private static final int REQUEST = 0x6e34;
    private static final long LIMIT = 512L * 1024 * 1024;
    private final Activity activity;
    private final boolean prelaunch;
    private final Runnable changed;
    private boolean busy;
    private Dialog chooser;
    DriverDocuments(GameActivity activity) { this(activity, false, () -> {}); }
    DriverDocuments(Activity activity, boolean prelaunch, Runnable changed) {
        this.activity = activity;
        this.prelaunch = prelaunch;
        this.changed = changed;
    }
    boolean isBusy() { return busy; }
    private static final String ENTRY = ".driver-entry.json";

    private static final class DriverEntry {
        final String path, label;
        DriverEntry(String path, String label) {
            this.path = path;
            this.label = label;
        }
    }

    private static JSONObject readJson(File file) throws Exception {
        if (!file.isFile() || file.length() > 65536) throw new IOException("Invalid driver metadata");
        byte[] bytes = new byte[(int) file.length()];
        try (DataInputStream in = new DataInputStream(new FileInputStream(file))) { in.readFully(bytes); }
        return new JSONObject(new String(bytes, StandardCharsets.UTF_8));
    }

    private static void writeEntry(File stage, String library, String display) throws Exception {
        JSONObject entry = new JSONObject();
        entry.put("library", library);
        entry.put("label", display == null || display.trim().isEmpty() ? library : display.substring(0, Math.min(180, display.length())));
        try (FileOutputStream out = new FileOutputStream(new File(stage, ENTRY))) {
            out.write(entry.toString().getBytes(StandardCharsets.UTF_8));
            out.getFD().sync();
        }
    }

    // Older builds already retained UUID directories. Recover their exact entry
    // point from the selection marker, ZIP metadata, or the old import heuristic.
    private List<DriverEntry> installed(String current) {
        ArrayList<DriverEntry> entries = new ArrayList<>();
        File[] dirs = new File(activity.getFilesDir(), "drivers").listFiles();
        if (dirs == null) return entries;
        for (File dir : dirs) {
            String id = dir.getName();
            if (!dir.isDirectory() || !id.matches("[0-9a-f]{32}")) continue;
            String prefix = "drivers/" + id + "/";
            try {
                String library = null, label = null;
                File manifest = new File(dir, ENTRY);
                if (manifest.isFile()) {
                    JSONObject data = readJson(manifest);
                    library = data.optString("library");
                    label = data.optString("label");
                } else if (current.startsWith(prefix)) {
                    library = current.substring(prefix.length());
                } else if (new File(dir, "meta.json").isFile()) {
                    JSONObject meta = readJson(new File(dir, "meta.json"));
                    library = meta.optString("libraryName");
                } else {
                    File[] libs = dir.listFiles(f -> f.isFile() && safeLibrary(f.getName()));
                    if (libs == null) continue;
                    for (File lib : libs) {
                        String name = lib.getName().toLowerCase(Locale.ROOT);
                        if (name.contains("vulkan") || name.contains("radv")) {
                            if (library != null) { library = null; break; }
                            library = lib.getName();
                        }
                    }
                    if (library == null && libs.length == 1) library = libs[0].getName();
                }
                if (!safeLibrary(library)) continue;
                File file = new File(dir, library);
                if (!file.isFile() || !file.canRead() || file.length() < 64) continue;
                if (label == null || label.trim().isEmpty()) label = library;
                File metadata = new File(dir, "meta.json");
                if (metadata.isFile()) {
                    JSONObject meta = readJson(metadata);
                    String name = metadataText(meta, "name");
                    String version = metadataText(meta, "driverVersion");
                    if (version.isEmpty()) version = metadataText(meta, "version");
                    String vulkan = metadataText(meta, "vulkanVersion");
                    if (!name.isEmpty()) label = name;
                    if (!version.isEmpty()) label += " " + version;
                    if (!vulkan.isEmpty()) label += " · Vulkan " + vulkan;
                }
                // Short directory ID disambiguates packages with the same name.
                entries.add(new DriverEntry(prefix + library, label + " · " + id.substring(0, 8)));
            } catch (Exception e) { Log.w("nx2a-driver", "Skipping invalid driver entry " + id, e); }
        }
        Collections.sort(entries, (a, b) -> a.label.compareToIgnoreCase(b.label));
        return entries;
    }

    private static String metadataText(JSONObject meta, String key) {
        String value = meta.optString(key, "").trim();
        return value.substring(0, Math.min(80, value.length()));
    }

    void choose() {
        if (busy || (chooser != null && chooser.isShowing()) ||
                activity.isFinishing() || activity.isDestroyed()) return;
        busy = true;
        new Thread(() -> {
            try {
                DriverSelection state = DriverSelection.read(activity, false);
                String current = state.choice == null ? "" : state.choice;
                List<DriverEntry> entries = installed(current);
                entries.add(0, new DriverEntry(DriverSelection.SYSTEM, "System Vulkan"));
                entries.add(1, new DriverEntry(DriverSelection.DEFAULT, "Original APK driver"));
                activity.runOnUiThread(() -> {
                    busy = false;
                    if (!activity.isFinishing() && !activity.isDestroyed()) showChoices(entries, current);
                });
            } catch (Exception error) {
                complete("Cannot read Vulkan drivers", error);
            }
        }, "nx2a-driver-list").start();
    }

    private void showChoices(List<DriverEntry> entries, String current) {
        GameUi ui = new GameUi(activity);
        String active = prelaunch ? "" : "Active: " + GameActivity.activeVulkanDriver() + "\n";
        LinearLayout panel = ui.page("Vulkan driver", active + (prelaunch
                ? "Choose the driver to use for this game."
                : "Changes apply after you fully close and reopen the game."));
        Dialog dialog = ui.dialog(panel, true);
        chooser = dialog;
        dialog.setOnDismissListener(ignored -> chooser = null);
        RadioGroup options = new RadioGroup(activity);
        options.setOrientation(LinearLayout.VERTICAL);
        ColorStateList tint = new ColorStateList(new int[][] {
                new int[]{android.R.attr.state_checked}, new int[]{}
        }, new int[]{ui.accent, ui.muted});
        String[] selected = {current};
        for (DriverEntry entry : entries) {
            RadioButton row = new RadioButton(activity);
            row.setId(View.generateViewId());
            row.setText(entry.label);
            row.setTextColor(ui.foreground);
            row.setButtonTintList(tint);
            row.setTextSize(15);
            row.setMinHeight(ui.dp(48));
            options.addView(row);
            if (entry.path.equals(current)) options.check(row.getId());
            row.setOnClickListener(view -> selected[0] = entry.path);
        }
        panel.addView(options);
        ui.action(panel, "Use selected driver", true, () -> {
            if (selected[0].isEmpty()) {
                new GameUi(activity).message("Select a driver", "Choose System Vulkan or another driver.",
                        "OK", () -> {});
                return;
            }
            dialog.dismiss();
            select(selected[0]);
        });
        ui.action(panel, "Import ZIP or SO", false, () -> {
            dialog.dismiss();
            pick();
        });
        if (!prelaunch) ui.action(panel, "Reset driver setup", false, () -> {
            dialog.dismiss();
            confirmReset();
        });
        ui.action(panel, "Cancel", false, dialog::dismiss);
        ui.show(dialog);
    }

    private void confirmReset() {
        GameUi ui = new GameUi(activity);
        LinearLayout panel = ui.page("Reset Vulkan driver setup?",
                "Choose a driver again when you reopen the game. Your game data and imported drivers are kept.");
        Dialog dialog = ui.dialog(panel, true);
        ui.action(panel, "Reset", true, () -> {
            dialog.dismiss();
            updateSelection(() -> DriverSelection.reset(activity), "Driver setup will reopen on the next launch.");
        });
        ui.action(panel, "Cancel", false, dialog::dismiss);
        ui.show(dialog);
    }

    private void select(String choice) {
        updateSelection(() -> commit(choice), "Driver selected for the next launch.");
    }

    private interface SelectionUpdate { void run() throws IOException; }

    private void updateSelection(SelectionUpdate update, String message) {
        if (busy) return;
        busy = true;
        new Thread(() -> {
            try {
                update.run();
                complete(prelaunch ? null : message, null);
            } catch (IOException error) {
                complete("Cannot save driver selection", error);
            }
        }, "nx2a-driver-selection").start();
    }

    private void pick() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*"); // providers often report driver ZIPs as application/octet-stream
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try { activity.startActivityForResult(i, REQUEST); }
        catch (Exception error) { complete("Cannot open the driver picker", error); }
    }
    boolean onResult(int request, int result, Intent data) {
        if (request != REQUEST) return false;
        if (result != Activity.RESULT_OK || data == null || data.getData() == null || busy) return true;
        busy = true;
        Uri uri = data.getData();
        new Thread(() -> {
            File stage = null;
            boolean committed = false;
            try {
                File root = new File(activity.getFilesDir(), "drivers");
                if (!root.isDirectory() && !root.mkdirs()) throw new IOException("Cannot create driver directory");
                String id = UUID.randomUUID().toString().replace("-", "");
                stage = new File(root, ".partial-" + id);
                if (!stage.mkdir()) throw new IOException("Cannot stage driver");
                String display = null;
                try (Cursor c = activity.getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
                    if (c != null && c.moveToFirst()) display = c.getString(0);
                }
                String library;
                try (InputStream in = activity.getContentResolver().openInputStream(uri)) {
                    if (in == null) throw new IOException("Cannot read selected document");
                    library = unpack(in, display, stage);
                }
                writeEntry(stage, library, display);
                File target = new File(root, id);
                if (!stage.renameTo(target)) throw new IOException("Cannot publish driver");
                committed = true; // keep the saved import even if selecting it fails
                commit("drivers/" + id + "/" + library);
                complete(prelaunch ? null : "Driver imported and selected for the next launch.", null);
            } catch (Exception error) {
                Log.e("nx2a-driver", "Driver import failed", error);
                complete("Driver import failed", error);
            } finally {
                if (!committed && stage != null) GameActivity.deleteTree(stage);
            }
        }, "nx2a-driver-import").start();
        return true;
    }

    private void complete(String message, Exception error) {
        activity.runOnUiThread(() -> {
            busy = false;
            if (activity.isFinishing() || activity.isDestroyed()) return;
            if (message != null) {
                new GameUi(activity).message(error == null ? "Vulkan driver" : message,
                        error == null ? message : error.getMessage(), "OK",
                        error == null ? changed : () -> {});
            } else {
                changed.run();
            }
        });
    }

    private void commit(String value) throws IOException {
        if (!DriverSelection.DEFAULT.equals(value) && !DriverSelection.SYSTEM.equals(value))
            checkElf(new File(activity.getFilesDir(), value));
        DriverSelection.save(activity, value);
        DriverSelection.clearStartupFailure(activity);
    }

    private static boolean safeLibrary(String s) {
        return s != null && s.matches("[A-Za-z0-9][A-Za-z0-9._-]{0,119}\\.so") &&
            !s.equals("libdmhost.so") && !s.equals("libadrenotools.so") && !s.startsWith("libhook_") &&
            !s.equals("libmain_hook.so") && !s.equals("libfile_redirect_hook.so") && !s.equals("libgsl_alloc_hook.so");
    }
    private static String unpack(InputStream in, String display, File stage) throws Exception {
        BufferedInputStream src = new BufferedInputStream(in);
        src.mark(4);
        int first = src.read(), second = src.read();
        src.reset();
        if (first == 0x7f && second == 'E') {
            if (!safeLibrary(display)) throw new IOException("Select an ARM64 Vulkan .so library or driver ZIP");
            copy(src, new File(stage, display), LIMIT);
            validateElf(new File(stage, display));
            return display;
        }
        if (first != 'P' || second != 'K') throw new IOException("Select a Vulkan driver ZIP or ARM64 .so");
        long remaining = LIMIT;
        int count = 0;
        Set<String> libraries = new HashSet<>();
        byte[] skip = new byte[32768];
        String meta = null;
        try (ZipInputStream zip = new ZipInputStream(src)) {
            ZipEntry entry;
            while ((entry = zip.getNextEntry()) != null) {
                if (++count > 128) throw new IOException("Too many driver archive entries");
                String path = entry.getName();
                if (path.startsWith("/") || path.contains("\\") || path.contains(":") ||
                    Arrays.asList(path.split("/")).contains("..")) throw new IOException("Unsafe driver archive path");
                String name = path.substring(path.lastIndexOf('/') + 1);
                if (!entry.isDirectory() && "meta.json".equals(name)) {
                    if (meta != null) throw new IOException("Duplicate driver metadata");
                    File f = new File(stage, "meta.json");
                    remaining -= copy(zip, f, Math.min(remaining, 65536));
                    try (InputStream m = new FileInputStream(f)) {
                        byte[] bytes = new byte[(int) f.length()];
                        new DataInputStream(m).readFully(bytes);
                        meta = new String(bytes, StandardCharsets.UTF_8);
                    }
                } else if (!entry.isDirectory() && safeLibrary(name)) {
                    if (!libraries.add(name)) throw new IOException("Duplicate driver library: " + name);
                    File f = new File(stage, name);
                    remaining -= copy(zip, f, remaining);
                    validateElf(f);
                } else {
                    // Bound even unneeded files: ZipInputStream.closeEntry otherwise inflates them without a limit.
                    int n;
                    while ((n = zip.read(skip)) != -1) {
                        remaining -= n;
                        if (remaining < 0) throw new IOException("Driver archive exceeds 512 MiB");
                    }
                }
                zip.closeEntry();
            }
        }
        String chosen = null;
        if (meta != null) {
            chosen = new JSONObject(meta).optString("libraryName", "");
            if (!safeLibrary(chosen) || !libraries.contains(chosen))
                throw new IOException("Driver metadata does not name an included library");
        } else {
            for (String name : libraries) {
                if (name.toLowerCase(Locale.ROOT).contains("vulkan") || name.toLowerCase(Locale.ROOT).contains("radv")) {
                    if (chosen != null) throw new IOException("Multiple Vulkan libraries; meta.json is required");
                    chosen = name;
                }
            }
            if (chosen == null && libraries.size() == 1) chosen = libraries.iterator().next();
        }
        if (chosen == null) throw new IOException("No Vulkan driver library found");
        return chosen;
    }
    private static long copy(InputStream in, File file, long max) throws IOException {
        long total = 0;
        try (FileOutputStream out = new FileOutputStream(file)) {
            byte[] buffer = new byte[65536];
            int n;
            while ((n = in.read(buffer)) != -1) {
                total += n;
                if (total > max) throw new IOException("Driver archive exceeds size limit");
                out.write(buffer, 0, n);
            }
            out.getFD().sync();
        }
        return total;
    }
    private static void validateElf(File file) throws IOException {
        checkElf(file);
        if (!file.setReadOnly()) throw new IOException("Cannot protect driver library");
    }

    static void checkElf(File file) throws IOException {
        byte[] h = new byte[64];
        try (DataInputStream in = new DataInputStream(new FileInputStream(file))) { in.readFully(h); }
        if (h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' ||
            h[4] != 2 || h[5] != 1 || h[16] != 3 || h[17] != 0 || (h[18] & 255) != 183 || h[19] != 0)
            throw new IOException("Not an ARM64 shared library: " + file.getName());
    }
}
