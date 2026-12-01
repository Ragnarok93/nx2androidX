package org.nx2a;

import java.io.File;
import java.io.IOException;

/** Resolve only known emulator wrapper layouts; never search inside game payloads. */
final class SaveArchiveLayout {
    private static final String SLOT = "0000000000000000";
    private static final String DEVICE = "00000000000000000000000000000000";
    static final class Layout {
        final File primary, device;
        Layout(File primary, File device) { this.primary = primary; this.device = device; }
    }
    private SaveArchiveLayout() {}

    private static File[] children(File dir) throws IOException {
        File[] files = dir.listFiles();
        if (files == null) throw new IOException("Cannot read save directory");
        return files;
    }
    private static boolean named(File f, int digits) {
        return f.isDirectory() && f.getName().matches("[0-9a-fA-F]{" + digits + "}");
    }
    private static boolean hasNamed(File[] files, int digits) {
        for (File f : files) if (named(f, digits)) return true;
        return false;
    }
    private static File title(File dir, String id) throws IOException {
        File match = null;
        for (File f : children(dir)) {
            if (!named(f, 16)) throw new IOException("Unexpected entry in emulator title directory");
            if (f.getName().equalsIgnoreCase(id)) {
                if (match != null) throw new IOException("Duplicate game title in save ZIP");
                match = f;
            }
        }
        return match;
    }
    private static boolean hasFile(File dir) throws IOException {
        for (File f : children(dir)) {
            if (f.isFile() || (f.isDirectory() && hasFile(f))) return true;
        }
        return false;
    }
    private static Layout checked(File primary, File device) throws IOException {
        if (primary == null || !hasFile(primary)) throw new IOException("No account save for this game; export its save from Eden");
        if (device != null && !hasFile(device)) throw new IOException("Empty device save");
        return new Layout(primary, device);
    }
    private static Layout profiles(File dir, String id) throws IOException {
        File primary = null, device = null;
        for (File f : children(dir)) {
            if (!named(f, 32)) throw new IOException("Unexpected entry in emulator profile directory");
            File match = title(f, id);
            if (match == null) continue;
            if (f.getName().equals(DEVICE)) {
                if (device != null) throw new IOException("Duplicate device save");
                device = match;
            } else {
                if (primary != null) throw new IOException("Multiple profiles have this game's save; export one profile in Eden");
                primary = match;
            }
        }
        return checked(primary, device);
    }
    private static Layout emulator(File dir, String id, boolean wrapper) throws IOException {
        File[] files = children(dir);
        for (String path : new String[]{"nand/user/save/" + SLOT, "user/save/" + SLOT, "save/" + SLOT, SLOT}) {
            File slot = new File(dir, path);
            if (slot.isDirectory() && (path.contains("/") || hasNamed(children(slot), 32)))
                return profiles(slot, id);
        }
        if (hasNamed(files, 32)) return profiles(dir, id);
        if (hasNamed(files, 16)) return checked(title(dir, id), null);
        if (wrapper && files.length == 1 && files[0].isDirectory()) return emulator(files[0], id, false);
        return null;
    }
    static Layout resolve(File root, String id) throws IOException {
        if (id == null || !id.matches("[0-9a-fA-F]{16}")) throw new IOException("Game title ID unavailable");
        // Native snapshots have a timestamped root and optionally a paired device root.
        File[] top = children(root);
        File primary = null, device = null;
        for (File f : top) {
            if (f.isDirectory() && f.getName().endsWith(".device")) device = f;
            else if (f.isDirectory()) primary = f;
        }
        if (primary != null && top.length == 2 && device != null
                && device.getName().equals(primary.getName() + ".device")) {
            if (named(primary, 16) && !primary.getName().equalsIgnoreCase(id)) throw new IOException("Save belongs to another game");
            // Preserve native device-only snapshots, which may have an empty account root.
            return new Layout(primary, device);
        }
        if (top.length == 1 && primary != null && primary.getName().matches("[0-9]{8}-[0-9]{6}(?:-[A-Za-z0-9-]+)?"))
            return checked(primary, null);
        Layout found = emulator(root, id, true);
        if (found != null) return found;
        // Keep the legacy raw/console ZIP behavior when there is no emulator identity.
        return checked(top.length == 1 && primary != null ? primary : root, null);
    }
}
