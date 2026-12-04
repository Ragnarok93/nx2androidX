package org.nx2a;

import android.app.Activity;
import android.app.Dialog;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.view.Gravity;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

/** Shared Android-view styling for the standalone runtime's Java screens. */
final class GameUi {
    private static final int BUBBLE_WIDTH = 460;
    private static final int BUBBLE_RADIUS = 28;
    final Activity activity;
    final int surface, background, foreground, muted, accent, onAccent, accentContainer, onAccentContainer;

    GameUi(Activity activity) {
        this.activity = activity;
        boolean dark = (activity.getResources().getConfiguration().uiMode &
                Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
        surface = dark ? 0xff212124 : Color.WHITE;
        background = dark ? 0xff111113 : 0xfff3f3f5;
        foreground = dark ? 0xfff6f6f8 : 0xff161619;
        muted = dark ? 0xffbcbcc5 : 0xff565660;
        accent = dark ? 0xffa9caff : 0xff1763dd;
        onAccent = dark ? 0xff052858 : Color.WHITE;
        accentContainer = dark ? 0xff233552 : 0xffe5efff;
        onAccentContainer = dark ? 0xffa9caff : 0xff034dae;
    }

    int dp(float value) {
        return Math.round(value * activity.getResources().getDisplayMetrics().density);
    }

    GradientDrawable shape(int color, int radius) {
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(color);
        shape.setCornerRadius(dp(radius));
        return shape;
    }

    TextView text(String value, int size, int color) {
        TextView view = new TextView(activity);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        view.setLineSpacing(dp(3), 1);
        return view;
    }

    LinearLayout page(String title, String description) {
        LinearLayout column = new LinearLayout(activity);
        column.setOrientation(LinearLayout.VERTICAL);
        column.setPadding(dp(22), dp(20), dp(22), dp(18));
        TextView heading = text(title, 24, foreground);
        heading.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        heading.setAccessibilityHeading(true);
        column.addView(heading);
        if (description != null && !description.isEmpty()) {
            TextView message = text(description, 16, muted);
            message.setPadding(0, dp(8), 0, dp(12));
            column.addView(message);
        }
        return column;
    }

    private ScrollView bubble(LinearLayout content) {
        ScrollView scroll = new ScrollView(activity) {
            @Override protected void onMeasure(int widthSpec, int heightSpec) {
                int width = dp(BUBBLE_WIDTH);
                if (MeasureSpec.getMode(widthSpec) != MeasureSpec.UNSPECIFIED) {
                    width = Math.min(width, MeasureSpec.getSize(widthSpec));
                }
                super.onMeasure(MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY), heightSpec);
            }
        };
        scroll.setBackground(shape(surface, BUBBLE_RADIUS));
        scroll.setClipToOutline(true);
        scroll.addView(content, new ScrollView.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return scroll;
    }

    FrameLayout showBubble(LinearLayout content) {
        FrameLayout backdrop = new FrameLayout(activity);
        backdrop.setBackgroundColor(background);
        backdrop.setOnApplyWindowInsetsListener((view, insets) -> {
            // Reserve the same space on opposite edges: a landscape cutout or
            // navigation bar must not shift the bubble off the screen center.
            int horizontal = Math.max(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetRight());
            int vertical = Math.max(insets.getSystemWindowInsetTop(), insets.getSystemWindowInsetBottom());
            view.setPadding(horizontal, vertical, horizontal, vertical);
            return insets;
        });
        if (content != null) {
            FrameLayout.LayoutParams panel = new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER);
            panel.setMargins(dp(20), dp(16), dp(20), dp(16));
            backdrop.addView(bubble(content), panel);
        }
        activity.setContentView(backdrop, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        backdrop.requestApplyInsets();
        return backdrop;
    }

    Button action(LinearLayout column, String label, boolean primary, Runnable callback) {
        Button button = new Button(activity);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextSize(15);
        button.setMinHeight(dp(48));
        button.setMinimumHeight(dp(48));
        button.setTextColor(primary ? onAccent : onAccentContainer);
        button.setBackground(new RippleDrawable(ColorStateList.valueOf(0x20808080),
                shape(primary ? accent : accentContainer, 24), null));
        LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        layout.topMargin = dp(8);
        column.addView(button, layout);
        button.setOnClickListener(view -> callback.run());
        return button;
    }

    Dialog dialog(LinearLayout content, boolean cancelable) {
        Dialog dialog = new Dialog(activity, android.R.style.Theme_Material_Dialog_NoActionBar);
        dialog.setContentView(bubble(content));
        dialog.setCancelable(cancelable);
        return dialog;
    }

    void show(Dialog dialog) {
        dialog.show();
        Window window = dialog.getWindow();
        if (window != null) {
            window.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
            int availableWidth = activity.getResources().getDisplayMetrics().widthPixels;
            window.setLayout(Math.min(dp(BUBBLE_WIDTH), Math.max(1, availableWidth - dp(40))),
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            window.setGravity(Gravity.CENTER);
        }
    }

    void message(String title, String description, String actionLabel, Runnable callback) {
        if (activity.isFinishing() || activity.isDestroyed()) return;
        LinearLayout page = page(title, description);
        Dialog dialog = dialog(page, false);
        action(page, actionLabel, true, () -> {
            dialog.dismiss();
            callback.run();
        });
        show(dialog);
    }

    // Let Android place transient feedback without taking the game's window focus.
    void feedback(String description) {
        if (activity.isFinishing() || activity.isDestroyed()) return;
        TextView text = text(description, 15, foreground);
        text.setPadding(dp(18), dp(12), dp(18), dp(12));
        text.setBackground(shape(surface, 22));
        Toast toast = new Toast(activity);
        toast.setView(text);
        toast.setDuration(Toast.LENGTH_LONG);
        toast.show();
    }

    void legacyDataFolder(String initial) {
        if (activity.isFinishing() || activity.isDestroyed()) return;
        LinearLayout panel = page("Choose game data folder", "Enter the path to the exported folder on this device.");
        EditText path = new EditText(activity);
        path.setSingleLine(true);
        path.setText(initial);
        path.setHint("Folder path");
        path.setContentDescription("Game data folder path");
        path.setTextColor(foreground);
        path.setHintTextColor(muted);
        path.setBackgroundTintList(ColorStateList.valueOf(accent));
        panel.addView(path);
        Dialog dialog = dialog(panel, false);
        action(panel, "Use this folder", true, () -> {
            String selected = path.getText().toString().trim();
            if (!selected.startsWith("/") || !GameActivity.legacyFolderReady(selected)) {
                path.setError("The game could not open or save access to this folder.");
            } else {
                dialog.dismiss();
            }
        });
        action(panel, "Close", false, () -> {
            dialog.dismiss();
            activity.finish();
        });
        show(dialog);
    }

    ProgressBar progressBar() {
        ProgressBar bar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        bar.setIndeterminate(true);
        bar.setIndeterminateTintList(ColorStateList.valueOf(accent));
        bar.setProgressTintList(ColorStateList.valueOf(accent));
        return bar;
    }

    Progress progress(String title, String description) {
        return new Progress(title, description);
    }

    final class Progress {
        private final Dialog dialog;
        private final TextView detail;
        private final ProgressBar bar;

        Progress(String title, String description) {
            LinearLayout page = page(title, null);
            detail = text(description, 16, muted);
            detail.setAccessibilityLiveRegion(TextView.ACCESSIBILITY_LIVE_REGION_POLITE);
            page.addView(detail);
            bar = progressBar();
            page.addView(bar);
            dialog = dialog(page, false);
        }

        void show() { GameUi.this.show(dialog); }
        void dismiss() { dialog.dismiss(); }

        void update(String message, int percent) {
            detail.setText(message);
            if (percent >= 0) {
                bar.setIndeterminate(false);
                bar.setProgress(percent);
            }
        }
    }
}
