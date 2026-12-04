"""Execute the production setup store on the JVM using a file-backed Android test double."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[1] / "nxnative/dm/android/java/org/nx2a"

CONTEXT = """
package android.content;
import java.io.File;
public class Context {
    private final File files;
    public Context(File files) { this.files = files; }
    public File getFilesDir() { return files; }
}
"""

ATOMIC_FILE = """
package android.util;
import java.io.*;
import java.nio.file.*;
public class AtomicFile {
    private final File base, staged;
    public static boolean failPublish;
    public AtomicFile(File file) { base = file; staged = new File(file + ".new"); }
    public File getBaseFile() { return base; }
    public FileInputStream openRead() throws IOException { return new FileInputStream(base); }
    public FileOutputStream startWrite() throws IOException { return new FileOutputStream(staged); }
    public void finishWrite(FileOutputStream out) {
        try {
            out.close();
            if (!failPublish) Files.move(staged.toPath(), base.toPath(), StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) { throw new UncheckedIOException(e); }
    }
    public void failWrite(FileOutputStream out) {
        try { out.close(); } catch (IOException e) { throw new UncheckedIOException(e); }
        staged.delete();
    }
    public void delete() { staged.delete(); base.delete(); }
}
"""

DRIVER_DOCUMENTS = """
package org.nx2a;
import java.io.*;
final class DriverDocuments {
    static void checkElf(File file) throws IOException {
        if (file.length() != 64) throw new IOException("Invalid test driver");
    }
}
"""

HARNESS = """
package org.nx2a;
import android.content.Context;
import android.util.AtomicFile;
import java.io.*;
import java.nio.file.*;
import java.util.concurrent.*;
public class SetupHarness {
    public static void main(String[] args) throws Exception {
        Path root = Paths.get(args[0]);
        Path marker = root.resolve("driver-selection");
        Context activity = new Context(root.toFile());
        assert DriverSelection.read(activity, true).incomplete();
        Files.createDirectory(root.resolve("nx2a-data"));
        Files.writeString(root.resolve("driver-selection.new"), "v1\\nsystem\\n");
        assert DriverSelection.read(activity, true).incomplete(); // cancelled or interrupted setup
        AtomicFile.failPublish = true;
        try {
            DriverSelection.save(activity, DriverSelection.SYSTEM);
            throw new AssertionError("failed publish marked complete");
        } catch (IOException expected) {}
        AtomicFile.failPublish = false;
        assert DriverSelection.read(activity, true).incomplete();

        DriverSelection.save(activity, DriverSelection.SYSTEM);
        Files.delete(root.resolve("nx2a-data"));
        Files.createDirectory(root.resolve("nx2a-data"));
        assert "system".equals(DriverSelection.read(new Context(root.toFile()), true).choice);
        assert DriverSelection.read(activity, true).problem == null;

        String choice = "drivers/aa11aa11aa11aa11aa11aa11aa11aa11/libvulkan.so";
        Path library = root.resolve(choice);
        Files.createDirectories(library.getParent());
        Files.write(library, new byte[64]);
        Files.writeString(marker, choice + "\\n");
        assert choice.equals(DriverSelection.read(activity, true).choice);
        assert Files.readString(marker).equals("v1\\n" + choice + "\\n");
        Path error = root.resolve("driver-startup-error");
        Files.writeString(error, "system\\nPrevious error\\n");
        assert DriverSelection.read(activity, true).problem == null;
        Files.writeString(error, choice + "\\nInitialization failed\\n");
        assert "Initialization failed".equals(DriverSelection.read(activity, true).problem);
        DriverSelection.clearStartupFailure(activity);
        Files.delete(library);
        DriverSelection missing = DriverSelection.read(activity, true);
        assert !missing.incomplete() && missing.problem.contains("missing");
        Files.write(library, new byte[12]);
        assert DriverSelection.read(activity, true).problem.contains("ARM64");
        DriverSelection.save(activity, DriverSelection.SYSTEM);
        assert DriverSelection.read(activity, true).problem == null;

        Files.delete(marker);
        Files.createDirectory(root.resolve("save"));
        ExecutorService pool = Executors.newFixedThreadPool(2);
        try {
            Callable<String> read = () -> DriverSelection.read(activity, true).choice;
            for (Future<String> result : pool.invokeAll(java.util.Arrays.asList(read, read)))
                assert DriverSelection.DEFAULT.equals(result.get());
        } finally {
            pool.shutdownNow();
        }
        assert Files.readString(marker).equals("v1\\napk-default\\n");
        DriverSelection.reset(activity);
        assert DriverSelection.read(activity, true).incomplete();
    }
}
"""


class DriverSetupPersistence(unittest.TestCase):
    def test_restart_migration_recovery_and_interrupted_publication(self):
        java = shutil.which("java")
        if not java:
            self.skipTest("Java unavailable")
        javac = shutil.which("javac")
        compiler = [javac] if javac else [java, "-m", "jdk.compiler/com.sun.tools.javac.Main"]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            inputs = [SOURCE / "DriverSelection.java"]
            for name, source in (("Context", CONTEXT), ("AtomicFile", ATOMIC_FILE),
                                 ("DriverDocuments", DRIVER_DOCUMENTS), ("SetupHarness", HARNESS)):
                path = root / f"{name}.java"
                path.write_text(source, encoding="utf-8")
                inputs.append(path)
            subprocess.run([*compiler, "-d", str(root), *map(str, inputs)], check=True)
            files = root / "files"
            files.mkdir()
            subprocess.run([java, "-ea", "-cp", str(root), "org.nx2a.SetupHarness", str(files)], check=True)
