"""Exercise the APK data reader without Android or a game dump."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1] / "nxnative/dm/android/java/org/nx2a/EmbeddedPackArchive.java"
HARNESS = """
package org.nx2a;
import java.io.*;
import java.nio.file.*;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.zip.*;
public class PackHarness {
    public static void main(String[] args) throws Exception {
        Path output = Paths.get(args[0]);
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        byte[] data = new byte[8192];
        new java.util.Random(13).nextBytes(data);
        try (ZipOutputStream zip = new ZipOutputStream(bytes)) {
            zip.putNextEntry(new ZipEntry("dir/"));
            zip.closeEntry();
            zip.putNextEntry(new ZipEntry("dir/asset"));
            zip.write(data);
            zip.closeEntry();
            zip.setComment("unread directory contents must contribute to the hash");
        }
        byte[] archive = bytes.toByteArray();
        ByteArrayInputStream source = new ByteArrayInputStream(archive);
        String digest = EmbeddedPackArchive.extractAndDigest(source, output.toFile(), data.length);
        assert Arrays.equals(MessageDigest.getInstance("SHA-256").digest(archive),
                java.util.HexFormat.of().parseHex(digest));
        assert source.available() == 0;
        assert Arrays.equals(Files.readAllBytes(output.resolve("dir/asset")), data);
        try {
            EmbeddedPackArchive.extractAndDigest(new ByteArrayInputStream(archive), output.toFile(), data.length - 1);
            throw new AssertionError("insufficient storage was accepted");
        } catch (IOException expected) {
            assert expected.getMessage().contains("storage");
        }
    }
}
"""


class EmbeddedPackStreaming(unittest.TestCase):
    def test_single_pass_checks_full_archive_and_storage_bound(self):
        java = shutil.which("java")
        if not java:
            self.skipTest("Java unavailable")
        javac = shutil.which("javac")
        compiler = [javac] if javac else [java, "-m", "jdk.compiler/com.sun.tools.javac.Main"]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            harness = root / "PackHarness.java"
            harness.write_text(HARNESS, encoding="utf-8")
            subprocess.run([*compiler, "-d", tmp, str(SOURCE), str(harness)], check=True)
            out = root / "data"
            out.mkdir()
            subprocess.run([java, "-ea", "-cp", tmp, "org.nx2a.PackHarness", str(out)], check=True)
