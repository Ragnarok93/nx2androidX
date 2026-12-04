package org.nx2a;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.util.Log;
import android.view.ViewTreeObserver;
import android.widget.LinearLayout;
import android.widget.FrameLayout;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.os.Build;
import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;

/** Prepares game data and the Vulkan driver before handing off to the NativeActivity. */
public final class BootstrapActivity extends Activity {
    static final String VERIFIED_DATA_PATH = "org.nx2a.VERIFIED_DATA_PATH";
    private boolean launching;
    private boolean resumed;
    private boolean folderPickerPending;
    private boolean firstFrameDrawn;
    private boolean dataReady;
    private String dataPath;
    private boolean checkingDriver;
    private boolean setupPromptShown;
    private GameUi ui;
    private final DriverDocuments driverDocuments = new DriverDocuments(this, true, this::checkDriver);

    static boolean isInstalled(Context context) {
        try {
            return context.getPackageManager().getActivityInfo(
                    new ComponentName(context, BootstrapActivity.class), 0).enabled;
        } catch (PackageManager.NameNotFoundException legacyManifest) {
            return false;
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        ui = new GameUi(this);
        setupPromptShown = state != null && state.getBoolean("setupPromptShown");
        folderPickerPending = state != null && state.getBoolean("folderPickerPending");
        boolean restoringFolderPicker = folderPickerPending;
        // Keep ordinary launches quiet. Existing installations can migrate
        // from the same evidence used by the driver-selection store.
        LinearLayout status = null;
        if (StartupPreparation.shouldShow(getNoBackupFilesDir(), DriverSelection.hasRun(getFilesDir()))) {
            status = ui.page("Preparing game environment", "Checking the files required to start the game.");
            status.addView(ui.progressBar());
        }
        FrameLayout root = ui.showBubble(status);
        enterImmersiveMode();
        // Give the Android launch splash a real frame before transferring to the
        // native surface, which may need extra time before it can draw.
        root.getViewTreeObserver().addOnPreDrawListener(new ViewTreeObserver.OnPreDrawListener() {
            @Override public boolean onPreDraw() {
                root.getViewTreeObserver().removeOnPreDrawListener(this);
                firstFrameDrawn = true;
                if (dataReady) root.post(BootstrapActivity.this::checkDriver);
                return true;
            }
        });
        new Thread(() -> {
            if (restoringFolderPicker || CompanionImporter.prepare(this)) return;
            try {
                if (GameActivity.hasEmbeddedPack(this)) GameActivity.extractEmbeddedPack(this);
                runOnUiThread(() -> launchGame(null));
            } catch (Exception error) {
                Log.e("nx2a-bootstrap", "Bundled game data could not be prepared", error);
                runOnUiThread(() -> ui.message("Cannot prepare game", error.getMessage(), "Close", this::finish));
            }
        }, "nx2a-bootstrap-data").start();
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        state.putBoolean("setupPromptShown", setupPromptShown);
        state.putBoolean("folderPickerPending", folderPickerPending);
        super.onSaveInstanceState(state);
    }

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        enterImmersiveMode();
        checkDriver();
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) enterImmersiveMode();
    }

    @SuppressWarnings("deprecation")
    private void enterImmersiveMode() {
        // getDecorView installs the decor if needed; the view controller is
        // nullable until attachment. Window.getInsetsController may dereference
        // an uninstalled decor on Android 17.
        View decor = getWindow().getDecorView();
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController controller = decor.getWindowInsetsController();
            if (controller != null) {
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                controller.hide(WindowInsets.Type.systemBars());
            }
        } else {
            decor.setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN |
                View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_FULLSCREEN |
                View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }

    @Override protected void onPause() {
        resumed = false;
        super.onPause();
    }

    @Override public void startActivityForResult(Intent intent, int requestCode) {
        super.startActivityForResult(intent, requestCode);
        if (requestCode == CompanionImporter.REQUEST_FOLDER) folderPickerPending = true;
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == CompanionImporter.REQUEST_FOLDER) folderPickerPending = false;
        if (driverDocuments.onResult(requestCode, resultCode, data)) return;
        CompanionImporter.onActivityResult(this, requestCode, resultCode, data);
    }

    void launchGame(String verifiedDataPath) {
        if (dataReady || launching || isFinishing() || isDestroyed()) return;
        dataReady = true;
        dataPath = verifiedDataPath;
        checkDriver();
    }

    private void checkDriver() {
        if (!dataReady || !firstFrameDrawn || !resumed || launching || checkingDriver ||
                driverDocuments.isBusy() || isFinishing() || isDestroyed()) return;
        checkingDriver = true;
        new Thread(() -> {
            try {
                DriverSelection state = DriverSelection.read(this, true);
                String problem = state.problem == null && state.choice != null
                        ? DriverStartupHistory.failure(this, state.choice) : state.problem;
                runOnUiThread(() -> {
                    checkingDriver = false;
                    if (!resumed || isFinishing() || isDestroyed()) return;
                    if (state.incomplete()) showSetup();
                    else if (problem != null) showRecovery(problem);
                    else startGame(dataPath);
                });
            } catch (IOException error) {
                runOnUiThread(() -> {
                    checkingDriver = false;
                    if (!isFinishing() && !isDestroyed()) showRecovery(error.getMessage());
                });
            }
        }, "nx2a-bootstrap-driver").start();
    }

    private void showSetup() {
        LinearLayout page = ui.page("Set up Vulkan driver",
                "Choose System Vulkan or a compatible custom driver to start the game.");
        ui.action(page, "Choose driver", true, driverDocuments::choose);
        ui.action(page, "Close", false, this::finish);
        ui.showBubble(page);
        if (!setupPromptShown) {
            setupPromptShown = true;
            driverDocuments.choose();
        }
    }

    private void showRecovery(String reason) {
        LinearLayout page = ui.page("Vulkan driver recovery", reason);
        ui.action(page, "Choose another driver", true, driverDocuments::choose);
        ui.action(page, "Retry", false, this::retryDriver);
        ui.action(page, "Close", false, this::finish);
        ui.showBubble(page);
    }

    private void retryDriver() {
        if (checkingDriver || driverDocuments.isBusy()) return;
        checkingDriver = true;
        new Thread(() -> {
            IOException failure = null;
            try { DriverSelection.clearStartupFailure(this); }
            catch (IOException error) { failure = error; }
            IOException error = failure;
            runOnUiThread(() -> {
                checkingDriver = false;
                if (isFinishing() || isDestroyed()) return;
                if (error == null) checkDriver();
                else showRecovery(error.getMessage());
            });
        }, "nx2a-driver-retry").start();
    }

    private void startGame(String verifiedDataPath) {
        if (launching || driverDocuments.isBusy() || isFinishing() || isDestroyed()) return;
        launching = true;
        try {
            String activityName = "org.nx2a.GameActivity";
            try (InputStream in = getAssets().open("nx2a-player-activity");
                 BufferedReader reader = new BufferedReader(new InputStreamReader(in, StandardCharsets.UTF_8))) {
                String supplied = reader.readLine();
                if (supplied != null && supplied.startsWith("org.nx2a.") &&
                        supplied.matches("[A-Za-z0-9._]+")) activityName = supplied;
            } catch (IOException missing) {
                Log.w("nx2a-bootstrap", "Player Activity metadata absent; using default", missing);
            }
            Intent intent = new Intent();
            intent.setClassName(getPackageName(), activityName);
            if (verifiedDataPath != null) intent.putExtra(VERIFIED_DATA_PATH, verifiedDataPath);
            startActivity(intent);
            // Only a successful data/driver-checked handoff completes visual
            // setup. A cancelled picker or failed launch remains retryable.
            try { StartupPreparation.markComplete(getNoBackupFilesDir()); }
            catch (IOException error) {
                Log.w("nx2a-bootstrap", "Cannot record first-run presentation", error);
            }
            finish();
        } catch (Exception error) {
            launching = false;
            Log.e("nx2a-bootstrap", "Native Activity launch failed", error);
            ui.message("Cannot launch game", error.getMessage(), "Close", this::finish);
        }
    }
}
