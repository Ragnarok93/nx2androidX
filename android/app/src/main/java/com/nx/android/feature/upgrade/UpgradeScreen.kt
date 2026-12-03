package com.nx.android.feature.upgrade

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import com.nx.android.R
import com.nx.android.app.AppActions
import com.nx.android.appstate.PortState
import com.nx.android.appstate.RuntimeUpdatePhase
import com.nx.android.appstate.RuntimeUpdateState
import com.nx.android.core.ui.components.BuilderListRow
import com.nx.android.core.ui.components.BuilderPage
import com.nx.android.core.ui.components.Section
import com.nx.android.data.GameUpdateInputs
import com.nx.android.data.UpgradeApks
import com.nx.android.data.UpgradeTarget
import com.nx.android.domain.GAME_FILE_EXTENSIONS
import com.nx.android.feature.filepicker.PickerMode
import com.nx.android.feature.filepicker.PickerRequest
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File

/** The selection survives switching tabs and activity recreation. */
class UpgradeSelection(
    source: String = "",
    companion: String = "",
    gameUpdate: Boolean = false,
    patch: String = "",
    base: String = "",
    key: String = "",
    fps60: Boolean = false,
    dlc: List<String> = emptyList(),
) {
    var revision by mutableIntStateOf(0); private set
    var source by mutableStateOf(source)
    var companion by mutableStateOf(companion)
    var gameUpdate by mutableStateOf(gameUpdate)
    var patch by mutableStateOf(patch)
    // An empty choice uses the base that produced this exact port, if it is still available.
    var base by mutableStateOf(base)
    var signingKey by mutableStateOf(key)
    var fps60 by mutableStateOf(fps60)
    var dlc by mutableStateOf(dlc)

    fun select(file: File) {
        revision++
        source = file.absolutePath
        companion = ""
        gameUpdate = false
        patch = ""
        base = ""
        signingKey = ""
        fps60 = false
        dlc = emptyList()
    }

    companion object {
        val Saver = listSaver<UpgradeSelection, String>(
            save = { listOf(it.source, it.companion, it.gameUpdate.toString(), it.patch, it.base, it.signingKey, it.fps60.toString()) + it.dlc },
            restore = { UpgradeSelection(it[0], it[1], it.getOrNull(2).toBoolean(), it.getOrElse(3) { "" },
                it.getOrElse(4) { "" }, it.getOrElse(5) { "" }, it.getOrNull(6).toBoolean(), it.drop(7)) },
        )
    }
}

private fun String.pickedFile() = takeIf(String::isNotBlank)?.let(::File)

@Composable
fun UpgradeScreen(selection: UpgradeSelection, runtime: RuntimeUpdateState, busy: Boolean,
                  ready: Boolean, history: List<PortState.Record>, onRequest: (PickerRequest) -> Unit,
                  actions: AppActions) {
    val context = LocalContext.current.applicationContext
    val apks = remember(context) { UpgradeApks(context) }
    var installedOpen by remember { mutableStateOf(false) }
    LaunchedEffect(runtime.interrupted) {
        if (runtime.interrupted && runtime.apkUpgrade && selection.source.isBlank())
            selection.source = runtime.pack
    }
    val selectedPath = selection.source
    val inspection by key(selectedPath, selection.revision) {
        produceState<Result<UpgradeTarget>?>(null) {
            if (selectedPath.isNotEmpty()) value = withContext(Dispatchers.IO) {
                runCatching { apks.inspect(File(selectedPath)) }
            }
        }
    }
    val target = inspection?.getOrNull()
    val discoveredBase by key(target, history, selection.gameUpdate) {
        produceState<File?>(null) {
            if (target != null && selection.gameUpdate) {
                value = withContext(Dispatchers.IO) {
                    history.asSequence().filter { it.out.endsWith(".apk", ignoreCase = true) }
                        .mapNotNull { record ->
                            val base = File(record.game)
                            if (!base.canRead()) return@mapNotNull null
                            val output = File(record.out)
                            if (output == target.apk || runCatching {
                                    apks.archiveIdentity(output) == target.identity
                                }.getOrDefault(false)) base else null
                        }.firstOrNull()
                }
            }
        }
    }
    val companion = selection.companion.pickedFile() ?: target?.companion
    val base = selection.base.pickedFile() ?: discoveredBase
    val patch = selection.patch.pickedFile()
    val dlc = selection.dlc.map(::File)
    val pickApk = stringResource(R.string.upgrade_pick_apk)
    val pickData = stringResource(R.string.upgrade_pick_data)
    val pickPatch = stringResource(R.string.upgrade_pick_patch)
    val pickDlc = stringResource(R.string.upgrade_add_dlc)
    val pickBase = stringResource(R.string.upgrade_pick_base)
    val pickKey = stringResource(R.string.upgrade_restore_key)
    val signingKey = selection.signingKey.pickedFile()

    fun select(file: File) {
        if (runtime.apkUpgrade) runtime.dismiss()
        selection.select(file)
    }

    if (runtime.apkUpgrade && runtime.running) {
        BuilderPage { UpgradeStatus(runtime, actions) }
        return
    }

    BuilderPage {
        if (runtime.apkUpgrade && runtime.phase != RuntimeUpdatePhase.IDLE) {
            UpgradeStatus(runtime, actions)
        }
        Section(stringResource(R.string.builder_existing_port)) {
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(enabled = !busy, onClick = {
                    onRequest(PickerRequest(PickerMode.FILE, setOf("apk"),
                        selection.source.pickedFile(), pickApk, onPicked = ::select))
                }) { Text(pickApk) }
                OutlinedButton(enabled = !busy, onClick = { installedOpen = true }) {
                    Text(stringResource(R.string.upgrade_pick_installed))
                }
            }
            when {
                selectedPath.isBlank() -> Text(stringResource(R.string.upgrade_no_apk))
                inspection == null -> Text(stringResource(R.string.upgrade_reading))
                target != null -> {
                    Text(target.label, style = MaterialTheme.typography.titleMedium)
                    Text(listOf(target.identity.packageName, target.version)
                        .filter(String::isNotBlank).joinToString(" · "), style = MaterialTheme.typography.bodySmall)
                }
                else -> Text(inspection?.exceptionOrNull()?.message.orEmpty(), color = MaterialTheme.colorScheme.error)
            }
            if (target != null && !target.embedded) {
                HorizontalDivider()
                Text(companion?.absolutePath ?: stringResource(if (target.compatibilityEmbedded)
                    R.string.upgrade_companion_optional else R.string.upgrade_companion_required),
                    style = MaterialTheme.typography.bodyMedium)
                OutlinedButton(enabled = !busy, onClick = {
                    onRequest(PickerRequest(PickerMode.DIR, emptySet(), companion ?: target.apk.parentFile,
                        pickData, onPicked = { selection.companion = it.absolutePath }))
                }) { Text(pickData) }
                if (selection.companion.isNotBlank()) TextButton(enabled = !busy,
                    onClick = { selection.companion = "" }) { Text(stringResource(R.string.upgrade_clear_companion)) }
            }
        }
        if (target != null) {
            val canStart = !busy && ready && (target.embedded || target.compatibilityEmbedded || companion != null)
            Section(stringResource(R.string.upgrade_action)) {
                Text(stringResource(R.string.upgrade_key_explanation), style = MaterialTheme.typography.bodySmall)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton(enabled = !busy, onClick = {
                        onRequest(PickerRequest(PickerMode.FILE, setOf("json"), signingKey, pickKey,
                            onPicked = { selection.signingKey = it.absolutePath }))
                    }) { Text(pickKey) }
                    if (signingKey != null) TextButton(enabled = !busy, onClick = { selection.signingKey = "" }) {
                        Text(stringResource(R.string.upgrade_clear_key))
                    }
                }
                signingKey?.let { Text(it.name, style = MaterialTheme.typography.bodySmall) }
                if (!ready) Text(stringResource(R.string.upgrade_prepare_environment), color = MaterialTheme.colorScheme.error)
                Row {
                    Checkbox(checked = selection.fps60, enabled = !busy, onCheckedChange = { selection.fps60 = it })
                    Column(Modifier.padding(top = 10.dp)) {
                        Text(stringResource(R.string.upgrade_fps60))
                        Text(stringResource(R.string.upgrade_fps60_hint), style = MaterialTheme.typography.bodySmall)
                    }
                }
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Button(shapes = ButtonDefaults.shapes(), enabled = canStart, onClick = {
                        selection.gameUpdate = false
                        actions.onUpgradeApk(target, companion, null, signingKey, selection.fps60)
                    }) { Text(stringResource(R.string.upgrade_runtime)) }
                    OutlinedButton(enabled = !busy, onClick = { selection.gameUpdate = !selection.gameUpdate }) {
                        Text(stringResource(R.string.upgrade_game))
                    }
                }
                if (selection.gameUpdate) {
                    patch?.let { Text(it.name, style = MaterialTheme.typography.bodyMedium) }
                    base?.let { Text(stringResource(R.string.upgrade_using_base, it.name),
                        style = MaterialTheme.typography.bodyMedium) }
                    if (base == null) Text(stringResource(R.string.upgrade_base_required))
                    if (dlc.isNotEmpty()) Text(stringResource(R.string.upgrade_dlc_rebuild_hint), style = MaterialTheme.typography.bodySmall)
                    val keysReady = actions.keys().isNotBlank()
                    if (!keysReady) Text(stringResource(R.string.builds_need_keys), color = MaterialTheme.colorScheme.error)
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton(enabled = !busy, onClick = {
                            onRequest(PickerRequest(PickerMode.FILE, GAME_FILE_EXTENSIONS, patch ?: base, pickPatch,
                                onPicked = { selection.patch = it.absolutePath }))
                        }) { Text(pickPatch) }
                        if (patch != null) TextButton(enabled = !busy, onClick = { selection.patch = "" }) {
                            Text(stringResource(R.string.upgrade_clear_patch))
                        }
                        OutlinedButton(enabled = !busy, onClick = {
                            onRequest(PickerRequest(PickerMode.FILE, GAME_FILE_EXTENSIONS, dlc.lastOrNull() ?: base, pickDlc,
                                onPicked = { file -> selection.dlc = (selection.dlc + file.absolutePath).distinct() }))
                        }) { Text(pickDlc) }
                        OutlinedButton(enabled = !busy, onClick = {
                            onRequest(PickerRequest(PickerMode.FILE, GAME_FILE_EXTENSIONS, base ?: patch, pickBase,
                                onPicked = { selection.base = it.absolutePath }))
                        }) { Text(pickBase) }
                    }
                    dlc.forEach { file ->
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            Text(file.name, modifier = Modifier.weight(1f), style = MaterialTheme.typography.bodySmall)
                            TextButton(enabled = !busy, onClick = { selection.dlc = selection.dlc - file.absolutePath }) {
                                Text(stringResource(R.string.upgrade_remove_dlc))
                            }
                        }
                    }
                    Button(enabled = canStart && keysReady && (patch != null || dlc.isNotEmpty()) && base != null, onClick = {
                        if (base != null && (patch != null || dlc.isNotEmpty())) {
                            actions.onUpgradeApk(target, companion, GameUpdateInputs(patch, base, dlc), signingKey, selection.fps60)
                        }
                    }) { Text(stringResource(R.string.upgrade_build_game)) }
                }
            }
        }
    }
    if (installedOpen) {
        InstalledGamesDialog(apks, onDismiss = { installedOpen = false }, onSelect = {
            installedOpen = false
            select(it)
        })
    }
}

@OptIn(ExperimentalMaterial3ExpressiveApi::class)
@Composable
private fun UpgradeStatus(runtime: RuntimeUpdateState, actions: AppActions) {
    var logExpanded by rememberSaveable { mutableStateOf(false) }
    val colors = MaterialTheme.colorScheme
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = MaterialTheme.shapes.extraLarge,
        color = colors.surfaceContainerHigh,
    ) {
        Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Row(
                horizontalArrangement = Arrangement.spacedBy(12.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                if (runtime.running) {
                    ContainedLoadingIndicator(Modifier.size(44.dp))
                }
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(runtime.name, style = MaterialTheme.typography.titleLarge)
                    val message = when (runtime.phase) {
                        RuntimeUpdatePhase.RUNNING -> stringResource(if (runtime.apkRequest?.game != null)
                            R.string.upgrade_game_running else R.string.upgrade_running)
                        RuntimeUpdatePhase.SUCCEEDED -> stringResource(R.string.upgrade_success)
                        RuntimeUpdatePhase.FAILED -> runtime.reason.ifBlank {
                            stringResource(if (runtime.interrupted) R.string.upgrade_interrupted else R.string.upgrade_failed)
                        }
                        RuntimeUpdatePhase.IDLE -> ""
                    }
                    if (message.isNotBlank()) Text(message,
                        color = if (runtime.phase == RuntimeUpdatePhase.FAILED) colors.error else colors.onSurfaceVariant,
                        style = MaterialTheme.typography.bodyMedium)
                }
            }
            if (runtime.phase == RuntimeUpdatePhase.SUCCEEDED) {
                Text(runtime.apkOutput, style = MaterialTheme.typography.bodySmall)
                if (runtime.apkData.isNotBlank()) {
                    Text(stringResource(R.string.upgrade_companion_location, runtime.apkData),
                        style = MaterialTheme.typography.bodySmall)
                }
            }
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                when (runtime.phase) {
                    RuntimeUpdatePhase.RUNNING -> FilledTonalButton(
                        onClick = actions.onCancelUpgrade, shapes = ButtonDefaults.shapes(),
                    ) { Text(stringResource(R.string.common_cancel)) }
                    RuntimeUpdatePhase.SUCCEEDED -> {
                        Button(onClick = actions.onInstallUpgrade, shapes = ButtonDefaults.shapes()) {
                            Text(stringResource(R.string.upgrade_install))
                        }
                        OutlinedButton(onClick = actions.onExportUpgrade) { Text(stringResource(R.string.upgrade_export)) }
                    }
                    else -> Unit
                }
                if (runtime.apkLog.isNotEmpty()) {
                    TextButton(onClick = { logExpanded = !logExpanded }) {
                        Text(stringResource(if (logExpanded) R.string.upgrade_hide_log else R.string.upgrade_show_log))
                        Icon(if (logExpanded) Icons.Filled.KeyboardArrowUp else Icons.Filled.KeyboardArrowDown,
                            contentDescription = null)
                    }
                }
            }
            if (logExpanded && runtime.apkLog.isNotEmpty()) {
                HorizontalDivider()
                SelectionContainer {
                    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        runtime.apkLog.takeLast(if (runtime.running) 8 else 12).forEach {
                            Text(it, style = MaterialTheme.typography.bodySmall)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun InstalledGamesDialog(apks: UpgradeApks, onDismiss: () -> Unit, onSelect: (File) -> Unit) {
    val games by produceState<List<Pair<String, File>>?>(null, apks) {
        value = withContext(Dispatchers.IO) { apks.installedGames() }
    }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.upgrade_pick_installed)) },
        text = {
            val list = games
            when {
                list == null -> LinearProgressIndicator(Modifier.fillMaxWidth())
                list.isEmpty() -> Text(stringResource(R.string.upgrade_no_installed))
                else -> LazyColumn(Modifier.fillMaxWidth().heightIn(max = 420.dp)) {
                    items(list, key = { it.second.absolutePath }) { (label, apk) ->
                        BuilderListRow(label) { onSelect(apk) }
                    }
                }
            }
        },
        confirmButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.common_cancel)) } },
    )
}
