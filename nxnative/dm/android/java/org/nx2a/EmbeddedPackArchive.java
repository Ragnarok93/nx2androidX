package org.nx2a;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.security.DigestInputStream;
import java.security.MessageDigest;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/** Streams a signed APK's embedded data into private staging while verifying its hash. */
final class EmbeddedPackArchive {
    private EmbeddedPackArchive() {}

    private static boolean safeEntry(String name) {
        if (name == null || name.isEmpty() || name.startsWith("/") || name.indexOf('\\') >= 0 || name.indexOf(':') >= 0)
            return false;
        String[] parts = name.split("/");
        for (String part : parts) if (part.equals("..") || part.equals(".")) return false;
        return true;
    }

    static String extractAndDigest(InputStream source, File partial, long available) throws Exception {
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        byte[] buffer = new byte[64 * 1024];
        String root = partial.getCanonicalPath() + File.separator;
        long written = 0;
        DigestInputStream measured = new DigestInputStream(new BufferedInputStream(source), digest);
        try (ZipInputStream zip = new ZipInputStream(measured)) {
            ZipEntry entry;
            while ((entry = zip.getNextEntry()) != null) {
                String name = entry.getName();
                if (!safeEntry(name)) throw new IOException("unsafe path in game data archive");
                File output = new File(partial, name);
                if (!output.getCanonicalPath().startsWith(root))
                    throw new IOException("game data path escapes its private directory");
                File directory = entry.isDirectory() ? output : output.getParentFile();
                if (!directory.isDirectory() && !directory.mkdirs())
                    throw new IOException("cannot create game data folder");
                if (!entry.isDirectory()) {
                    try (BufferedOutputStream out = new BufferedOutputStream(new FileOutputStream(output))) {
                        int n;
                        while ((n = zip.read(buffer)) != -1) {
                            if (n > available - written)
                                throw new IOException("not enough free storage for game data");
                            out.write(buffer, 0, n);
                            written += n;
                        }
                    }
                }
                zip.closeEntry();
            }
            // ZipInputStream stops at the central directory. Any bytes read
            // ahead already reached the digest, so drain the underlying stream.
            while (measured.read(buffer) != -1) { /* include the ZIP directory */ }
        }
        StringBuilder out = new StringBuilder(64);
        for (byte b : digest.digest()) out.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return out.toString();
    }

}
