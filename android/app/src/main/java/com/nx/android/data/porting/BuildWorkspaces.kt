package com.nx.android.data.porting

import com.nx.android.core.storage.AppPaths
import com.nx.android.data.LogBundle
import java.io.File
import java.io.RandomAccessFile
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.Path
import java.nio.file.NoSuchFileException
import java.nio.file.SimpleFileVisitor
import java.nio.file.FileVisitResult
import java.nio.file.attribute.BasicFileAttributes
import java.security.MessageDigest
import javax.inject.Inject
import javax.inject.Singleton

/** Owns private standalone build products. The porter publishes its APK and companion data outside this tree. */
@Singleton
class BuildWorkspaces(private val root: File) {
    @Inject constructor(paths: AppPaths) : this(File(paths.work, "standalone"))

    @Synchronized
    fun prepare(source: String, namespace: String = ""): File {
        check(!Files.isSymbolicLink(root.toPath())) { "Invalid standalone workspace root" }
        val workspace = workspaceFor(source, namespace)
        check(!Files.isSymbolicLink(workspace.toPath())) { "Invalid standalone workspace" }
        val marker = File(workspace, DISCARD)
        if (Files.exists(marker.toPath(), NOFOLLOW_LINKS)) deleteWorkspace(workspace, marker)
        check(workspace.isDirectory || workspace.mkdirs()) { "Cannot create standalone workspace" }
        return workspace
    }

    /** Save bounded diagnostics without reclaiming resumable build products. */
    @Synchronized
    fun retain(workspace: File, diagnostics: File, onWarning: (String) -> Unit) {
        runCatching { preserveStageLogs(workspace, diagnostics) }
            .onFailure { onWarning("Could not preserve stage logs: ${it.message}") }
    }

    /** Record the intent before removing anything, so a later launch can retry a partial cleanup. */
    @Synchronized
    fun discard(workspace: File, diagnostics: File?, onWarning: (String) -> Unit) {
        if (!workspace.isDirectory || Files.isSymbolicLink(workspace.toPath())) return
        val marker = File(workspace, DISCARD)
        // At ENOSPC even creating the cleanup marker or copying a short log
        // can fail. First reclaim the private products, retaining only logs
        // and the marker. Retry recording the cleanup after space is freed.
        val recorded = runCatching { marker.createNewFile(); marker.isFile }.getOrDefault(false)
        if (diagnostics != null || !recorded) {
            runCatching { deleteWorkspace(workspace, marker, keepLogs = true) }
                .onFailure { onWarning("Could not reclaim all intermediate build products: ${it.message}") }
        }
        if (!recorded && workspace.isDirectory) {
            runCatching { marker.createNewFile() }
                .onFailure { onWarning("Could not record workspace cleanup: ${it.message}") }
        }
        if (diagnostics != null) {
            runCatching { preserveStageLogs(workspace, diagnostics) }
                .onFailure { onWarning("Could not preserve stage logs: ${it.message}") }
        }
        runCatching { deleteWorkspace(workspace, marker) }
            .onFailure { onWarning("Could not completely free the build workspace: ${it.message}") }
    }

    @Synchronized
    fun reconcile(onWarning: (String) -> Unit) {
        if (Files.isSymbolicLink(root.toPath())) return
        for (workspace in root.listFiles().orEmpty()) {
            if (!WORKSPACE_NAME.matches(workspace.name) ||
                !Files.isDirectory(workspace.toPath(), NOFOLLOW_LINKS)) continue
            val marker = File(workspace, DISCARD)
            if (!marker.isFile) continue
            runCatching { deleteWorkspace(workspace, marker) }
                .onFailure { onWarning("Could not retry workspace cleanup: ${it.message}") }
        }
    }

    fun stageLogs(source: String): List<Pair<String, File>> =
        workspaceLogs(workspaceFor(source))

    private fun workspaceFor(source: String, namespace: String = ""): File {
        val file = File(source)
        val path = runCatching { file.canonicalPath }.getOrElse { file.absolutePath }
        val identity = if (namespace.isEmpty()) path else "$namespace\u0000$path"
        val key = MessageDigest.getInstance("SHA-256").digest(identity.toByteArray()).joinToString("") { "%02x".format(it) }
        return File(root, key)
    }

    private fun deleteWorkspace(workspace: File, marker: File, keepLogs: Boolean = false) {
        val root = workspace.toPath()
        if (!Files.exists(root, NOFOLLOW_LINKS)) return
        // The walker does not follow symlinks. In particular, the published
        // companion RomFS must never be traversed from a private workspace.
        Files.walkFileTree(root, object : SimpleFileVisitor<Path>() {
            override fun preVisitDirectory(dir: Path, attrs: BasicFileAttributes): FileVisitResult {
                val rel = root.relativize(dir)
                if (keepLogs && rel.nameCount == 2 && rel.fileName.toString() == "logs")
                    return FileVisitResult.SKIP_SUBTREE
                return FileVisitResult.CONTINUE
            }

            override fun visitFile(file: Path, attrs: BasicFileAttributes): FileVisitResult {
                if (file != marker.toPath()) Files.deleteIfExists(file)
                return FileVisitResult.CONTINUE
            }

            override fun visitFileFailed(file: Path, error: java.io.IOException): FileVisitResult {
                // The subprocess may already have removed its temporary file.
                if (error is NoSuchFileException) return FileVisitResult.CONTINUE
                throw error
            }

            override fun postVisitDirectory(dir: Path, error: java.io.IOException?): FileVisitResult {
                if (error != null && error !is NoSuchFileException) throw error
                if (keepLogs && (dir == root || Files.isDirectory(dir.resolve("logs"), NOFOLLOW_LINKS)))
                    return FileVisitResult.CONTINUE
                if (dir == root) Files.deleteIfExists(marker.toPath())
                Files.deleteIfExists(dir)
                return FileVisitResult.CONTINUE
            }
        })
    }

    private fun workspaceLogs(workspace: File): List<Pair<String, File>> {
        if (!Files.isDirectory(workspace.toPath(), NOFOLLOW_LINKS)) return emptyList()
        return workspace.listFiles().orEmpty().flatMap { build ->
            val logs = File(build, "logs")
            if (!Files.isDirectory(build.toPath(), NOFOLLOW_LINKS) ||
                !Files.isDirectory(logs.toPath(), NOFOLLOW_LINKS)) return@flatMap emptyList()
            logs.listFiles().orEmpty()
                .filter { Files.isRegularFile(it.toPath(), NOFOLLOW_LINKS) && it.length() > 0L }
                .map { "${build.name}/${it.name}" to it }
        }
    }

    private fun preserveStageLogs(workspace: File, diagnostics: File) {
        val buffer = ByteArray(64 * 1024)
        for ((name, log) in workspaceLogs(workspace)) {
            val target = File(diagnostics, name)
            target.parentFile?.mkdirs()
            RandomAccessFile(log, "r").use { input ->
                val length = input.length()
                val start = (length - LogBundle.STAGE_LIMIT).coerceAtLeast(0)
                input.seek(start)
                target.outputStream().use { output ->
                    var remaining = length - start
                    while (remaining > 0) {
                        val count = minOf(remaining, buffer.size.toLong()).toInt()
                        input.readFully(buffer, 0, count)
                        output.write(buffer, 0, count)
                        remaining -= count
                    }
                }
            }
        }
    }

    private companion object {
        const val DISCARD = ".discard"
        val WORKSPACE_NAME = Regex("[0-9a-f]{64}")
    }
}
