/* SPDX-License-Identifier: GPL-2.0-only */
package com.nextsu.manager;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.content.pm.SigningInfo;
import android.content.res.ColorStateList;
import android.database.Cursor;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.media.MediaScannerConnection;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.text.InputType;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.TextUtils;
import android.text.style.ForegroundColorSpan;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.inputmethod.EditorInfo;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * NextSU Manager main screen: kernel status, UID allowlist editor and
 * in-kernel audit log viewer.  All kernel operations run on a background
 * executor; the UI thread only renders results.
 */
public final class MainActivity extends Activity {
    private static final int COLOR_BG = 0xFF0A0F14;
    private static final int COLOR_BG_BOTTOM = 0xFF0E1620;
    private static final int COLOR_SURFACE = 0xFF141C26;
    private static final int COLOR_SURFACE_ALT = 0xFF1B2634;
    private static final int COLOR_FIELD = 0xFF0C121A;
    private static final int COLOR_BORDER = 0xFF243141;
    private static final int COLOR_ACCENT = 0xFF6EE7A8;
    private static final int COLOR_ACCENT_ON = 0xFF06130C;
    private static final int COLOR_TEXT = 0xFFE8EEF4;
    private static final int COLOR_MUTED = 0xFF91A2B5;
    private static final int COLOR_DANGER = 0xFFFF8080;
    private static final int COLOR_ALLOW = 0xFF7DD3FC;
    private static final int COLOR_MANAGER = 0xFFF5C26B;

    private static final int LOG_DISPLAY_LIMIT = 64;
    private static final long PER_USER_RANGE = 100000L;
    private static final int REQUEST_PICK_BOOT_IMAGE = 4201;
    private static final int REQUEST_STORAGE_PERMISSION = 4202;
    private static final long MAX_INSTALL_IMAGE_BYTES = 1024L * 1024L * 1024L;

    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final ExecutorService installExecutor = Executors.newSingleThreadExecutor();
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final List<Button> removeButtons = new ArrayList<>();

    private boolean busy;
    private boolean kernelAvailable;

    // Boot image installer state.
    private boolean installBusy;
    private boolean installPatchable;
    private File installInputFile;
    private String installInputName = "";
    private String installHintRelease = "";
    private String installDetectedKmi = "";
    private String installSelectedTarget = "";
    private JSONObject installInspect;
    private List<TargetInfo> installTargets;
    private TextView installFileView;
    private TextView installInfoView;
    private TextView installWarningView;
    private TextView installStatusView;
    private Button installPickButton;
    private Button installTargetButton;
    private Button installPatchButton;

    private TextView statusView;
    private TextView statusErrorView;
    private Button helpButton;
    private Button refreshButton;
    private EditText uidInput;
    private Button addButton;
    private TextView allowCountView;
    private LinearLayout allowListContainer;
    private TextView emptyAllowView;
    private Button logsReloadButton;
    private Button logsClearButton;
    private TextView logsView;

    private interface Task<T> {
        T run() throws Exception;
    }

    private interface Success<T> {
        void onSuccess(T result);
    }

    private interface Failure {
        void onFailure(Exception error);
    }

    private interface ErrorCallback {
        void onError(Exception error);
    }

    private static final class TargetInfo {
        final String name;
        final String series;
        final String note;

        TargetInfo(String name, String series, String note) {
            this.name = name;
            this.series = series;
            this.note = note;
        }
    }

    private static final class Snapshot {
        final NextSuClient.Info info;
        final List<NextSuClient.AllowEntry> allowlist;
        final IOException allowError;
        final List<NextSuClient.LogEntry> logs;
        final IOException logsError;

        Snapshot(NextSuClient.Info info, List<NextSuClient.AllowEntry> allowlist,
                 IOException allowError, List<NextSuClient.LogEntry> logs,
                 IOException logsError) {
            this.info = info;
            this.allowlist = allowlist;
            this.allowError = allowError;
            this.logs = logs;
            this.logsError = logsError;
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
        }
        getWindow().setStatusBarColor(COLOR_BG);
        getWindow().setNavigationBarColor(COLOR_BG);
        setContentView(buildContentView());
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_PICK_BOOT_IMAGE || resultCode != RESULT_OK) {
            return;
        }
        if (data == null || data.getData() == null) {
            setInstallStatus(getString(R.string.install_open_failed,
                    getString(R.string.unknown)), true);
            return;
        }
        handlePickedBootImage(data.getData());
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions,
                                           int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode != REQUEST_STORAGE_PERMISSION) {
            return;
        }
        if (grantResults != null && grantResults.length > 0 &&
                grantResults[0] == PackageManager.PERMISSION_GRANTED) {
            startInstallPatch();
        } else {
            setInstallStatus(getString(R.string.install_permission_denied), true);
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (!busy) {
            refreshAll();
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        executor.shutdownNow();
        installExecutor.shutdownNow();
    }

    // ------------------------------------------------------------------
    // UI construction
    // ------------------------------------------------------------------

    private int dp(int value) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP,
                value, getResources().getDisplayMetrics()));
    }

    private TextView makeText(CharSequence text, float sizeSp, int color, boolean bold) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, sizeSp);
        tv.setTextColor(color);
        if (bold) {
            tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        }
        tv.setLineSpacing(dp(3), 1f);
        return tv;
    }

    private LinearLayout newCard() {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(16), dp(16), dp(16), dp(16));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(COLOR_SURFACE);
        bg.setCornerRadius(dp(18));
        bg.setStroke(dp(1), COLOR_BORDER);
        card.setBackground(bg);
        return card;
    }

    private void addCard(LinearLayout parent, LinearLayout card) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(16);
        parent.addView(card, lp);
    }

    private Button makeButton(int textRes, boolean primary, int textColor, boolean danger) {
        Button b = new Button(this);
        b.setText(textRes);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        b.setTextColor(textColor);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setMinHeight(0);
        b.setMinimumHeight(0);
        b.setPadding(dp(14), dp(8), dp(14), dp(8));
        b.setStateListAnimator(null);

        GradientDrawable bg = new GradientDrawable();
        bg.setCornerRadius(dp(12));
        if (primary) {
            bg.setColor(COLOR_ACCENT);
        } else {
            bg.setColor(COLOR_SURFACE_ALT);
            bg.setStroke(dp(1), COLOR_BORDER);
        }
        int ripple = danger ? 0x40FF8080 : (primary ? 0x5507130C : 0x336EE7A8);
        b.setBackgroundTintList(null);
        b.setBackground(new RippleDrawable(ColorStateList.valueOf(ripple), bg, null));
        return b;
    }

    private Button primaryButton(int textRes) {
        return makeButton(textRes, true, COLOR_ACCENT_ON, false);
    }

    private Button secondaryButton(int textRes) {
        return makeButton(textRes, false, COLOR_ACCENT, false);
    }

    private Button dangerButton(int textRes) {
        return makeButton(textRes, false, COLOR_DANGER, true);
    }

    private View buildContentView() {
        FrameLayout root = new FrameLayout(this);
        GradientDrawable rootBg = new GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                new int[] { COLOR_BG, COLOR_BG_BOTTOM });
        root.setBackground(rootBg);
        root.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override
            public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                int left;
                int top;
                int right;
                int bottom;
                if (Build.VERSION.SDK_INT >= 30) {
                    Insets bars = insets.getInsets(
                            WindowInsets.Type.systemBars() |
                            WindowInsets.Type.displayCutout());
                    left = bars.left;
                    top = bars.top;
                    right = bars.right;
                    bottom = bars.bottom;
                } else {
                    left = insets.getSystemWindowInsetLeft();
                    top = insets.getSystemWindowInsetTop();
                    right = insets.getSystemWindowInsetRight();
                    bottom = insets.getSystemWindowInsetBottom();
                }
                v.setPadding(left, top, right, bottom);
                return insets;
            }
        });

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setClipToPadding(false);
        root.addView(scroll, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));

        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(dp(20), dp(24), dp(20), dp(36));
        scroll.addView(content, new ScrollView.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));

        // Header.
        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);

        LinearLayout titles = new LinearLayout(this);
        titles.setOrientation(LinearLayout.VERTICAL);
        titles.addView(makeText(getString(R.string.app_name), 30, COLOR_ACCENT, true));
        titles.addView(makeText(getString(R.string.subtitle), 13, COLOR_MUTED, false));
        header.addView(titles, new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        refreshButton = secondaryButton(R.string.refresh);
        refreshButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                refreshAll();
            }
        });
        header.addView(refreshButton);
        content.addView(header);

        // Status card.
        LinearLayout statusCard = newCard();
        statusCard.addView(makeText(getString(R.string.status_title), 16,
                COLOR_TEXT, true));
        statusView = makeText(getString(R.string.checking_kernel), 14,
                COLOR_TEXT, false);
        LinearLayout.LayoutParams statusLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        statusLp.topMargin = dp(10);
        statusCard.addView(statusView, statusLp);

        statusErrorView = makeText("", 13, COLOR_DANGER, false);
        LinearLayout.LayoutParams errorLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        errorLp.topMargin = dp(8);
        statusCard.addView(statusErrorView, errorLp);

        helpButton = secondaryButton(R.string.help_button);
        helpButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                showSetupDialog();
            }
        });
        LinearLayout.LayoutParams helpLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        helpLp.topMargin = dp(12);
        statusCard.addView(helpButton, helpLp);
        addCard(content, statusCard);

        // Boot image installer card.
        addCard(content, buildInstallCard());

        // Allowlist card.
        LinearLayout allowCard = newCard();
        LinearLayout allowHeader = new LinearLayout(this);
        allowHeader.setOrientation(LinearLayout.HORIZONTAL);
        allowHeader.setGravity(Gravity.CENTER_VERTICAL);
        allowHeader.addView(makeText(getString(R.string.allowlist_title), 16,
                COLOR_TEXT, true), new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        allowCountView = makeText("", 12, COLOR_MUTED, false);
        allowHeader.addView(allowCountView);
        allowCard.addView(allowHeader);

        TextView allowDesc = makeText(getString(R.string.allowlist_desc), 12,
                COLOR_MUTED, false);
        LinearLayout.LayoutParams descLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        descLp.topMargin = dp(8);
        allowCard.addView(allowDesc, descLp);

        LinearLayout inputRow = new LinearLayout(this);
        inputRow.setOrientation(LinearLayout.HORIZONTAL);
        inputRow.setGravity(Gravity.CENTER_VERTICAL);

        uidInput = new EditText(this);
        uidInput.setHint(R.string.allowlist_input_hint);
        uidInput.setHintTextColor(COLOR_MUTED);
        uidInput.setTextColor(COLOR_TEXT);
        uidInput.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        uidInput.setSingleLine(true);
        uidInput.setInputType(InputType.TYPE_CLASS_NUMBER);
        uidInput.setImeOptions(EditorInfo.IME_ACTION_DONE);
        uidInput.setPadding(dp(12), dp(10), dp(12), dp(10));
        GradientDrawable fieldBg = new GradientDrawable();
        fieldBg.setColor(COLOR_FIELD);
        fieldBg.setCornerRadius(dp(12));
        fieldBg.setStroke(dp(1), COLOR_BORDER);
        uidInput.setBackgroundTintList(null);
        uidInput.setBackground(fieldBg);
        uidInput.setOnEditorActionListener(new TextView.OnEditorActionListener() {
            @Override
            public boolean onEditorAction(TextView v, int actionId, KeyEvent event) {
                boolean enter = event != null &&
                        event.getKeyCode() == KeyEvent.KEYCODE_ENTER &&
                        event.getAction() == KeyEvent.ACTION_DOWN;
                if (actionId == EditorInfo.IME_ACTION_DONE || enter) {
                    onAddClicked();
                    return true;
                }
                return false;
            }
        });
        inputRow.addView(uidInput, new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        addButton = primaryButton(R.string.add);
        addButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                onAddClicked();
            }
        });
        LinearLayout.LayoutParams addLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        addLp.leftMargin = dp(8);
        inputRow.addView(addButton, addLp);

        LinearLayout.LayoutParams inputLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        inputLp.topMargin = dp(12);
        allowCard.addView(inputRow, inputLp);

        emptyAllowView = makeText(getString(R.string.allowlist_empty), 13,
                COLOR_MUTED, false);
        LinearLayout.LayoutParams emptyLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        emptyLp.topMargin = dp(10);
        allowCard.addView(emptyAllowView, emptyLp);

        allowListContainer = new LinearLayout(this);
        allowListContainer.setOrientation(LinearLayout.VERTICAL);
        LinearLayout.LayoutParams listLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        listLp.topMargin = dp(4);
        allowCard.addView(allowListContainer, listLp);
        addCard(content, allowCard);

        // Logs card.
        LinearLayout logsCard = newCard();
        LinearLayout logsHeader = new LinearLayout(this);
        logsHeader.setOrientation(LinearLayout.HORIZONTAL);
        logsHeader.setGravity(Gravity.CENTER_VERTICAL);
        logsHeader.addView(makeText(getString(R.string.logs_title), 16,
                COLOR_TEXT, true), new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        logsReloadButton = secondaryButton(R.string.logs_reload);
        logsReloadButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                refreshAll();
            }
        });
        LinearLayout.LayoutParams reloadLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        reloadLp.leftMargin = dp(6);
        logsHeader.addView(logsReloadButton, reloadLp);

        logsClearButton = dangerButton(R.string.logs_clear);
        logsClearButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                confirmClearLogs();
            }
        });
        LinearLayout.LayoutParams clearLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        clearLp.leftMargin = dp(6);
        logsHeader.addView(logsClearButton, clearLp);
        logsCard.addView(logsHeader);

        TextView logsSubtitle = makeText(getString(R.string.logs_subtitle), 12,
                COLOR_MUTED, false);
        LinearLayout.LayoutParams logsSubLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        logsSubLp.topMargin = dp(8);
        logsCard.addView(logsSubtitle, logsSubLp);

        logsView = makeText("", 11, COLOR_TEXT, false);
        logsView.setTypeface(Typeface.MONOSPACE);
        logsView.setTextIsSelectable(true);
        LinearLayout.LayoutParams logsLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        logsLp.topMargin = dp(8);
        logsCard.addView(logsView, logsLp);
        addCard(content, logsCard);

        // Footer.
        TextView footer = makeText(getString(R.string.footer_note), 11,
                COLOR_MUTED, false);
        footer.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams footerLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        footerLp.topMargin = dp(20);
        content.addView(footer, footerLp);

        return root;
    }

    private LinearLayout buildInstallCard() {
        LinearLayout card = newCard();
        card.addView(makeText(getString(R.string.install_title), 16,
                COLOR_TEXT, true));

        TextView desc = makeText(getString(R.string.install_desc), 12,
                COLOR_MUTED, false);
        LinearLayout.LayoutParams descLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        descLp.topMargin = dp(8);
        card.addView(desc, descLp);

        TextView disclaimer = makeText(getString(R.string.install_disclaimer), 12,
                COLOR_DANGER, false);
        LinearLayout.LayoutParams disclaimerLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        disclaimerLp.topMargin = dp(6);
        card.addView(disclaimer, disclaimerLp);

        installFileView = makeText(getString(R.string.install_no_file), 13,
                COLOR_TEXT, false);
        LinearLayout.LayoutParams fileLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        fileLp.topMargin = dp(12);
        card.addView(installFileView, fileLp);

        installPickButton = secondaryButton(R.string.install_pick);
        installPickButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                pickBootImage();
            }
        });
        LinearLayout.LayoutParams pickLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        pickLp.topMargin = dp(10);
        card.addView(installPickButton, pickLp);

        installInfoView = makeText("", 12, COLOR_TEXT, false);
        installInfoView.setTextIsSelectable(true);
        LinearLayout.LayoutParams infoLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        infoLp.topMargin = dp(10);
        card.addView(installInfoView, infoLp);

        installWarningView = makeText("", 12, COLOR_DANGER, false);
        installWarningView.setVisibility(View.GONE);
        LinearLayout.LayoutParams warnLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        warnLp.topMargin = dp(8);
        card.addView(installWarningView, warnLp);

        installTargetButton = secondaryButton(R.string.install_target_none);
        installTargetButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                chooseInstallTarget();
            }
        });
        LinearLayout.LayoutParams targetLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        targetLp.topMargin = dp(10);
        card.addView(installTargetButton, targetLp);

        installPatchButton = primaryButton(R.string.install_patch);
        installPatchButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                onInstallPatchClicked();
            }
        });
        LinearLayout.LayoutParams patchLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        patchLp.topMargin = dp(10);
        card.addView(installPatchButton, patchLp);

        installStatusView = makeText("", 12, COLOR_ACCENT, false);
        installStatusView.setTextIsSelectable(true);
        installStatusView.setVisibility(View.GONE);
        LinearLayout.LayoutParams statusLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        statusLp.topMargin = dp(10);
        card.addView(installStatusView, statusLp);

        updateInstallBusyUi();
        return card;
    }

    // ------------------------------------------------------------------
    // Background task plumbing
    // ------------------------------------------------------------------

    private <T> void runTask(final Task<T> task, final Success<T> onSuccess,
                             final Failure onFailure) {
        if (busy) {
            return;
        }
        busy = true;
        updateBusyUi();
        executor.execute(new Runnable() {
            @Override
            public void run() {
                try {
                    final T result = task.run();
                    mainHandler.post(new Runnable() {
                        @Override
                        public void run() {
                            if (isFinishing() || isDestroyed()) {
                                return;
                            }
                            busy = false;
                            updateBusyUi();
                            onSuccess.onSuccess(result);
                        }
                    });
                } catch (final Exception e) {
                    mainHandler.post(new Runnable() {
                        @Override
                        public void run() {
                            if (isFinishing() || isDestroyed()) {
                                return;
                            }
                            busy = false;
                            updateBusyUi();
                            onFailure.onFailure(e);
                        }
                    });
                }
            }
        });
    }

    private void updateBusyUi() {
        boolean refreshEnabled = !busy;
        boolean kernelEnabled = !busy && kernelAvailable;

        refreshButton.setEnabled(refreshEnabled);
        refreshButton.setAlpha(refreshEnabled ? 1f : 0.45f);
        uidInput.setEnabled(kernelEnabled);
        addButton.setEnabled(kernelEnabled);
        logsReloadButton.setEnabled(kernelEnabled);
        logsClearButton.setEnabled(kernelEnabled);
        uidInput.setAlpha(kernelEnabled ? 1f : 0.5f);
        addButton.setAlpha(kernelEnabled ? 1f : 0.45f);
        logsReloadButton.setAlpha(kernelEnabled ? 1f : 0.45f);
        logsClearButton.setAlpha(kernelEnabled ? 1f : 0.45f);
        for (Button remove : removeButtons) {
            remove.setEnabled(kernelEnabled);
            remove.setAlpha(kernelEnabled ? 1f : 0.45f);
        }
    }

    // ------------------------------------------------------------------
    // Loading and rendering
    // ------------------------------------------------------------------

    private Snapshot loadSnapshot() throws Exception {
        try (NextSuClient client = NextSuClient.open()) {
            NextSuClient.Info info = client.getInfo();

            List<NextSuClient.AllowEntry> allowlist = null;
            IOException allowError = null;
            try {
                allowlist = client.getAllowlist();
            } catch (IOException e) {
                allowError = e;
            }

            List<NextSuClient.LogEntry> logs = null;
            IOException logsError = null;
            try {
                logs = client.getLogs(LOG_DISPLAY_LIMIT);
            } catch (IOException e) {
                logsError = e;
            }
            return new Snapshot(info, allowlist, allowError, logs, logsError);
        }
    }

    private void refreshAll() {
        if (!kernelAvailable) {
            statusView.setText(R.string.checking_kernel);
            statusErrorView.setVisibility(View.GONE);
        }
        runTask(new Task<Snapshot>() {
            @Override
            public Snapshot run() throws Exception {
                return loadSnapshot();
            }
        }, new Success<Snapshot>() {
            @Override
            public void onSuccess(Snapshot snapshot) {
                renderSnapshot(snapshot);
            }
        }, new Failure() {
            @Override
            public void onFailure(Exception error) {
                renderUnavailable(error);
            }
        });
    }

    private void renderSnapshot(Snapshot snapshot) {
        kernelAvailable = true;
        statusView.setText(buildStatusText(snapshot.info));
        statusErrorView.setVisibility(View.GONE);

        if (snapshot.allowError != null) {
            renderAllowlistError(snapshot.allowError);
        } else {
            renderAllowlist(snapshot.allowlist == null
                    ? new ArrayList<NextSuClient.AllowEntry>() : snapshot.allowlist);
        }

        if (snapshot.logsError != null) {
            logsView.setTextColor(COLOR_DANGER);
            logsView.setText(friendlyError(snapshot.logsError));
        } else {
            renderLogs(snapshot.logs == null
                    ? new ArrayList<NextSuClient.LogEntry>() : snapshot.logs);
        }
        updateBusyUi();
    }

    private void renderUnavailable(Exception error) {
        kernelAvailable = false;
        statusView.setText(R.string.kernel_unavailable);
        statusErrorView.setText(friendlyError(error));
        statusErrorView.setVisibility(View.VISIBLE);

        removeButtons.clear();
        allowListContainer.removeAllViews();
        allowCountView.setText("");
        emptyAllowView.setTextColor(COLOR_MUTED);
        emptyAllowView.setText(R.string.allowlist_unavailable);
        emptyAllowView.setVisibility(View.VISIBLE);

        logsView.setTextColor(COLOR_MUTED);
        logsView.setText(R.string.logs_unavailable);
        updateBusyUi();
    }

    private void renderAllowlistError(IOException error) {
        removeButtons.clear();
        allowListContainer.removeAllViews();
        allowCountView.setText("");
        emptyAllowView.setTextColor(COLOR_DANGER);
        emptyAllowView.setText(friendlyError(error));
        emptyAllowView.setVisibility(View.VISIBLE);
    }

    private void renderAllowlist(List<NextSuClient.AllowEntry> entries) {
        removeButtons.clear();
        allowListContainer.removeAllViews();
        emptyAllowView.setTextColor(COLOR_MUTED);
        allowCountView.setText(getResources().getQuantityString(
                R.plurals.allow_count, entries.size(), entries.size()));

        if (entries.isEmpty()) {
            emptyAllowView.setText(R.string.allowlist_empty);
            emptyAllowView.setVisibility(View.VISIBLE);
            updateBusyUi();
            return;
        }
        emptyAllowView.setVisibility(View.GONE);

        boolean kernelEnabled = !busy && kernelAvailable;
        for (final NextSuClient.AllowEntry entry : entries) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(0, dp(8), 0, dp(8));

            LinearLayout labels = new LinearLayout(this);
            labels.setOrientation(LinearLayout.VERTICAL);
            labels.addView(makeText(getString(R.string.allow_entry_title, entry.uid),
                    14, COLOR_TEXT, true));
            labels.addView(makeText(getString(R.string.allow_entry_flags,
                    entry.flags, formatFlags(entry.flags)), 12, COLOR_MUTED, false));
            row.addView(labels, new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

            Button remove = dangerButton(R.string.remove);
            remove.setEnabled(kernelEnabled);
            remove.setAlpha(kernelEnabled ? 1f : 0.45f);
            final int appId = entry.uid;
            remove.setOnClickListener(new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    confirmRemove(appId);
                }
            });
            removeButtons.add(remove);
            LinearLayout.LayoutParams removeLp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            removeLp.leftMargin = dp(8);
            row.addView(remove, removeLp);
            allowListContainer.addView(row);
        }
    }

    private void renderLogs(List<NextSuClient.LogEntry> logs) {
        if (logs.isEmpty()) {
            logsView.setTextColor(COLOR_MUTED);
            logsView.setText(R.string.logs_empty);
            return;
        }
        logsView.setTextColor(COLOR_TEXT);
        SimpleDateFormat format = new SimpleDateFormat("MM-dd HH:mm:ss", Locale.US);
        SpannableStringBuilder sb = new SpannableStringBuilder();
        // Show newest first so the latest events are visible without scrolling.
        for (int i = logs.size() - 1; i >= 0; i--) {
            NextSuClient.LogEntry entry = logs.get(i);
            sb.append(format.format(new Date(entry.tsMs))).append("  ");
            String type = logTypeName(entry.type);
            int start = sb.length();
            sb.append(padRight(type, 7));
            sb.setSpan(new ForegroundColorSpan(logTypeColor(entry.type)), start,
                    sb.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
            sb.append("  uid=").append(String.valueOf(entry.uid));
            sb.append("  pid=").append(String.valueOf(entry.pid));
            sb.append("  comm=").append(entry.comm).append('\n');
            sb.append("              ").append(entry.msg).append('\n');
            if (i > 0) {
                sb.append('\n');
            }
        }
        logsView.setText(sb);
    }

    private String buildStatusText(NextSuClient.Info info) {
        StringBuilder sb = new StringBuilder();
        sb.append(getString(R.string.status_kernel_line, info.version,
                info.abiVersion)).append('\n');
        String release = TextUtils.isEmpty(info.kernelRelease)
                ? getString(R.string.unknown) : info.kernelRelease;
        String arch = TextUtils.isEmpty(info.arch)
                ? getString(R.string.unknown) : info.arch;
        sb.append(getString(R.string.status_release_line, release, arch))
                .append('\n');
        if (info.managerPresent) {
            sb.append(getString(R.string.status_manager_registered,
                    info.managerAppid));
        } else {
            sb.append(getString(R.string.status_manager_not_detected));
        }
        sb.append(" · ").append(getString(
                info.hasFeature(NextSuClient.FEATURE_MANAGER_AUTH)
                        ? R.string.status_auth_on : R.string.status_auth_off))
                .append('\n');
        sb.append(getString(R.string.status_features, formatFeatures(info.features)))
                .append('\n');
        sb.append(getString(R.string.status_allow_count, info.allowCount));
        return sb.toString();
    }

    private String formatFeatures(long features) {
        List<String> names = new ArrayList<>();
        if ((features & NextSuClient.FEATURE_SUCOMPAT) != 0) {
            names.add("sucompat");
        }
        if ((features & NextSuClient.FEATURE_MANAGER_AUTH) != 0) {
            names.add("manager_auth");
        }
        if ((features & NextSuClient.FEATURE_LOGS) != 0) {
            names.add("logs");
        }
        if ((features & NextSuClient.FEATURE_ALLOWLIST_PERSIST) != 0) {
            names.add("allowlist_persist");
        }
        if ((features & NextSuClient.FEATURE_SELINUX_DOMAIN) != 0) {
            names.add("selinux_domain");
        }
        return names.isEmpty() ? getString(R.string.none)
                : TextUtils.join(" · ", names);
    }

    private String formatFlags(int flags) {
        List<String> names = new ArrayList<>();
        if ((flags & NextSuClient.ALLOW_ROOT) != 0) {
            names.add(getString(R.string.allow_flag_root));
        }
        return names.isEmpty() ? getString(R.string.unknown)
                : TextUtils.join(", ", names);
    }

    private static String logTypeName(int type) {
        switch (type) {
            case 0:
                return "info";
            case 1:
                return "su";
            case 2:
                return "allow";
            case 3:
                return "manager";
            case 4:
                return "denied";
            default:
                return "t" + type;
        }
    }

    private static int logTypeColor(int type) {
        switch (type) {
            case 1:
                return COLOR_ACCENT;
            case 2:
                return COLOR_ALLOW;
            case 3:
                return COLOR_MANAGER;
            case 4:
                return COLOR_DANGER;
            case 0:
            default:
                return COLOR_MUTED;
        }
    }

    private static String padRight(String value, int width) {
        if (value.length() >= width) {
            return value;
        }
        StringBuilder sb = new StringBuilder(value);
        while (sb.length() < width) {
            sb.append(' ');
        }
        return sb.toString();
    }

    private String friendlyError(Throwable error) {
        if (error instanceof NextSuClient.NextSuException) {
            int code = ((NextSuClient.NextSuException) error).errorCode;
            if (code == -1 || code == -13) {
                return getString(R.string.error_eacces);
            }
            if (code == -2) {
                return getString(R.string.error_enoent);
            }
            if (code == -22) {
                return getString(R.string.error_einval);
            }
            if (code == -38) {
                return getString(R.string.error_enosys);
            }
        }
        String msg = error.getMessage();
        return msg != null ? msg : error.toString();
    }

    // ------------------------------------------------------------------
    // Boot image installer
    // ------------------------------------------------------------------

    private void setInstallStatus(String text, boolean error) {
        if (installStatusView == null) {
            return;
        }
        if (text == null || text.isEmpty()) {
            installStatusView.setText("");
            installStatusView.setVisibility(View.GONE);
            return;
        }
        installStatusView.setTextColor(error ? COLOR_DANGER : COLOR_ACCENT);
        installStatusView.setText(text);
        installStatusView.setVisibility(View.VISIBLE);
    }

    private void updateInstallBusyUi() {
        if (installPickButton == null) {
            return;
        }
        boolean pickEnabled = !installBusy;
        installPickButton.setEnabled(pickEnabled);
        installPickButton.setAlpha(pickEnabled ? 1f : 0.45f);

        boolean targetEnabled = !installBusy && installInspect != null;
        installTargetButton.setEnabled(targetEnabled);
        installTargetButton.setAlpha(targetEnabled ? 1f : 0.45f);
        if (installInspect != null) {
            installTargetButton.setText(installSelectedTarget.isEmpty()
                    ? getString(R.string.install_target_none)
                    : getString(R.string.install_target_selected,
                    installSelectedTarget));
        } else {
            installTargetButton.setText(R.string.install_target_none);
        }

        String mismatch = installTargetMismatch();
        boolean canPatch = !installBusy && installInspect != null &&
                installPatchable && installInputFile != null &&
                !installSelectedTarget.isEmpty() &&
                findInstallTarget(installSelectedTarget) != null &&
                mismatch == null;
        installPatchButton.setEnabled(canPatch);
        installPatchButton.setAlpha(canPatch ? 1f : 0.45f);
    }

    private boolean ensureTargetsLoaded() {
        if (installTargets != null) {
            return true;
        }
        try {
            JSONObject obj = new JSONObject(NextSuNative.nativeGetTargetsJson());
            if (!obj.optBoolean("ok", false)) {
                return false;
            }
            JSONArray array = obj.optJSONArray("targets");
            if (array == null) {
                return false;
            }
            List<TargetInfo> list = new ArrayList<>();
            for (int i = 0; i < array.length(); i++) {
                JSONObject item = array.optJSONObject(i);
                if (item == null) {
                    continue;
                }
                String name = item.optString("name", "");
                if (name.isEmpty()) {
                    continue;
                }
                list.add(new TargetInfo(name, item.optString("series", ""),
                        item.optString("note", "")));
            }
            if (list.isEmpty()) {
                return false;
            }
            installTargets = list;
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    private TargetInfo findInstallTarget(String name) {
        if (name == null || name.isEmpty() || installTargets == null) {
            return null;
        }
        for (TargetInfo target : installTargets) {
            if (target.name.equals(name)) {
                return target;
            }
        }
        return null;
    }

    private String installTargetMismatch() {
        if (installInspect == null || installSelectedTarget.isEmpty()) {
            return null;
        }
        String series = installInspect.optString("kernelSeries", "");
        if (series.isEmpty()) {
            return null;
        }
        ensureTargetsLoaded();
        TargetInfo target = findInstallTarget(installSelectedTarget);
        if (target == null || target.series.isEmpty() ||
                target.series.equals(series)) {
            return null;
        }
        return getString(R.string.install_mismatch, target.name,
                target.series, series);
    }

    private void pickBootImage() {
        if (installBusy) {
            return;
        }
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        try {
            startActivityForResult(intent, REQUEST_PICK_BOOT_IMAGE);
        } catch (Exception e) {
            setInstallStatus(getString(R.string.install_open_failed,
                    exceptionMessage(e)), true);
        }
    }

    private void handlePickedBootImage(final Uri uri) {
        if (installBusy) {
            return;
        }
        installBusy = true;
        installInspect = null;
        installPatchable = false;
        installSelectedTarget = "";
        installDetectedKmi = "";
        installInputFile = null;
        installInputName = "";
        installHintRelease = "";
        installFileView.setText(R.string.install_copying);
        installInfoView.setText(R.string.install_inspecting);
        installWarningView.setVisibility(View.GONE);
        installTargetButton.setText(R.string.install_target_none);
        setInstallStatus("", false);
        updateInstallBusyUi();

        installExecutor.execute(new Runnable() {
            @Override
            public void run() {
                String error = null;
                String displayName = "boot.img";
                String hint = "";
                JSONObject inspect = null;
                final File input = new File(getCacheDir(),
                        "nextsu-install-input.img");
                try {
                    String queried = queryDisplayName(uri);
                    if (queried != null && !queried.trim().isEmpty()) {
                        displayName = queried;
                    }
                    copyUriToFile(uri, input);
                    hint = readProcVersion();
                    String json = NextSuNative.nativeInspectBoot(
                            input.getAbsolutePath(), hint);
                    inspect = new JSONObject(json);
                    if (!inspect.optBoolean("ok", false)) {
                        error = jsonError(inspect, getString(
                                R.string.install_patch_failed));
                        inspect = null;
                    }
                } catch (Exception e) {
                    error = exceptionMessage(e);
                    inspect = null;
                }
                final String fError = error;
                final String fDisplayName = displayName;
                final String fHint = hint;
                final JSONObject fInspect = inspect;
                mainHandler.post(new Runnable() {
                    @Override
                    public void run() {
                        if (isFinishing() || isDestroyed()) {
                            return;
                        }
                        installBusy = false;
                        if (fError != null) {
                            installInputFile = null;
                            installInspect = null;
                            installPatchable = false;
                            installFileView.setText(R.string.install_no_file);
                            installInfoView.setText("");
                            installWarningView.setVisibility(View.GONE);
                            installTargetButton.setText(
                                    R.string.install_target_none);
                            setInstallStatus(fError, true);
                            updateInstallBusyUi();
                            return;
                        }
                        installInputFile = input;
                        installInputName = fDisplayName;
                        installHintRelease = fHint;
                        installInspect = fInspect;
                        installDetectedKmi = fInspect.optString(
                                "detectedKmi", "");
                        installSelectedTarget = installDetectedKmi;
                        installPatchable = fInspect.optBoolean(
                                "patchable", false);
                        renderInstallInspection();
                        updateInstallBusyUi();
                    }
                });
            }
        });
    }

    private void renderInstallInspection() {
        JSONObject info = installInspect;
        if (info == null) {
            return;
        }
        ensureTargetsLoaded();
        StringBuilder sb = new StringBuilder();
        long inputSize = installInputFile != null
                ? installInputFile.length() : info.optLong("inputSize", 0);
        String format = info.optString("ramdiskFormat", "");
        String formatLabel = format.isEmpty() || "none".equals(format)
                ? getString(R.string.none) : format;
        sb.append(getString(R.string.install_image_line,
                info.optInt("headerVersion", 0), info.optInt("pageSize", 0),
                info.optBoolean("hasKernel", false)
                        ? formatBytes(info.optLong("kernelSize", 0))
                        : getString(R.string.install_no_kernel),
                info.optBoolean("hasRamdisk", false)
                        ? formatBytes(info.optLong("ramdiskSize", 0))
                        : getString(R.string.none),
                formatLabel));
        if (info.optBoolean("hasRamdisk", false)) {
            sb.append('\n').append(getString(R.string.install_ramdisk_line,
                    info.optInt("cpioEntries", 0),
                    info.optBoolean("alreadyPatched", false)
                            ? getString(R.string.install_already_patched_note)
                            : ""));
        }
        if (info.optBoolean("hasKernel", false) == false &&
                info.optBoolean("hasRamdisk", false)) {
            sb.append('\n').append(getString(R.string.install_init_boot_note));
        }

        String detected = info.optString("detectedKmi", "");
        String series = info.optString("kernelSeries", "");
        String release = info.optString("kernelRelease", "");
        String source = info.optString("kmiSource", "");
        if (!detected.isEmpty()) {
            sb.append('\n').append(getString(R.string.install_kmi_detected,
                    detected, series, source));
        } else if (!series.isEmpty()) {
            sb.append('\n').append(getString(R.string.install_kmi_unsupported,
                    series));
        } else {
            sb.append('\n').append(getString(R.string.install_kmi_none));
        }
        if (!release.isEmpty()) {
            sb.append('\n').append(getString(R.string.install_kernel_release,
                    release));
        }
        installFileView.setText(getString(R.string.install_file_line,
                installInputName, formatBytes(inputSize)));
        installInfoView.setText(sb.toString());

        StringBuilder warnings = new StringBuilder();
        String warning = info.optString("warning", "");
        if (!warning.isEmpty()) {
            warnings.append(warning.replace("; ", "\n"));
        }
        if (!installPatchable) {
            if (warnings.length() > 0) {
                warnings.append('\n');
            }
            warnings.append(getString(R.string.install_patchable_no));
        }
        String mismatch = installTargetMismatch();
        if (mismatch != null) {
            if (warnings.length() > 0) {
                warnings.append('\n');
            }
            warnings.append(mismatch);
        }
        if (warnings.length() > 0) {
            installWarningView.setText(warnings.toString());
            installWarningView.setVisibility(View.VISIBLE);
        } else {
            installWarningView.setVisibility(View.GONE);
        }
    }

    private void chooseInstallTarget() {
        if (installBusy || installInspect == null) {
            return;
        }
        if (!ensureTargetsLoaded()) {
            setInstallStatus(getString(R.string.install_targets_failed), true);
            return;
        }
        final List<TargetInfo> targets = installTargets;
        String[] labels = new String[targets.size()];
        int checked = -1;
        for (int i = 0; i < targets.size(); i++) {
            TargetInfo target = targets.get(i);
            labels[i] = target.name + " \u2014 " + target.note;
            if (target.name.equals(installSelectedTarget)) {
                checked = i;
            }
        }
        new AlertDialog.Builder(this)
                .setTitle(R.string.install_target_dialog_title)
                .setSingleChoiceItems(labels, checked,
                        new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface dialog,
                                                int which) {
                                installSelectedTarget =
                                        targets.get(which).name;
                                if (dialog instanceof AlertDialog) {
                                    ((AlertDialog) dialog).dismiss();
                                }
                                renderInstallInspection();
                                updateInstallBusyUi();
                            }
                        })
                .setNegativeButton(R.string.cancel, null)
                .show();
    }

    private void onInstallPatchClicked() {
        if (installBusy) {
            return;
        }
        if (installInspect == null || installInputFile == null) {
            setInstallStatus(getString(R.string.install_open_failed,
                    getString(R.string.install_no_file)), true);
            return;
        }
        if (!installPatchable) {
            setInstallStatus(getString(R.string.install_patchable_no), true);
            return;
        }
        if (installSelectedTarget.isEmpty() ||
                findInstallTarget(installSelectedTarget) == null) {
            setInstallStatus(getString(R.string.install_no_target), true);
            return;
        }
        String mismatch = installTargetMismatch();
        if (mismatch != null) {
            setInstallStatus(mismatch, true);
            return;
        }
        if (Build.VERSION.SDK_INT < 29 &&
                checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) !=
                        PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {
                    Manifest.permission.WRITE_EXTERNAL_STORAGE
            }, REQUEST_STORAGE_PERMISSION);
            return;
        }
        startInstallPatch();
    }

    private void startInstallPatch() {
        if (installBusy || installInputFile == null ||
                installInspect == null || !installPatchable) {
            return;
        }
        final File input = installInputFile;
        final String target = installSelectedTarget;
        final String hint = installHintRelease;
        final String displayName = installInputName;
        if (target == null || target.isEmpty() ||
                findInstallTarget(target) == null) {
            setInstallStatus(getString(R.string.install_no_target), true);
            return;
        }
        installBusy = true;
        setInstallStatus(getString(R.string.install_patching), false);
        updateInstallBusyUi();

        installExecutor.execute(new Runnable() {
            @Override
            public void run() {
                String error = null;
                JSONObject result = null;
                String savedPath = null;
                try {
                    File loader = copyAsset("loader/nextsu-init",
                            new File(getCacheDir(), "nextsu-loader-init"));
                    String moduleAsset = "kernels/nextsu-" + target + ".ko";
                    File module;
                    try {
                        module = copyAsset(moduleAsset,
                                new File(getCacheDir(), "nextsu-module.ko"));
                    } catch (IOException e) {
                        throw new IOException(getString(
                                R.string.install_asset_missing, moduleAsset));
                    }
                    File output = new File(getCacheDir(),
                            "nextsu-install-output.img");
                    if (output.exists() && !output.delete()) {
                        throw new IOException("cannot remove old output file");
                    }
                    String json = NextSuNative.nativePatchBoot(
                            input.getAbsolutePath(), output.getAbsolutePath(),
                            loader.getAbsolutePath(), module.getAbsolutePath(),
                            target, hint);
                    result = new JSONObject(json);
                    if (!result.optBoolean("ok", false)) {
                        error = jsonError(result, getString(
                                R.string.install_patch_failed));
                        result = null;
                    } else {
                        String fileName = outputFileName(displayName);
                        savedPath = savePatchedToDownloads(output, fileName);
                    }
                } catch (Exception e) {
                    error = exceptionMessage(e);
                }
                final String fError = error;
                final JSONObject fResult = result;
                final String fSavedPath = savedPath;
                mainHandler.post(new Runnable() {
                    @Override
                    public void run() {
                        if (isFinishing() || isDestroyed()) {
                            return;
                        }
                        installBusy = false;
                        if (fError != null) {
                            setInstallStatus(fError, true);
                            updateInstallBusyUi();
                            return;
                        }
                        String outTarget = fResult.optString("target", target);
                        StringBuilder sb = new StringBuilder();
                        sb.append(getString(R.string.install_patched_ok,
                                displayName, outTarget));
                        sb.append('\n').append(getString(
                                R.string.install_saved_line, fSavedPath));
                        String warning = fResult.optString("warning", "");
                        if (!warning.isEmpty()) {
                            sb.append('\n').append(
                                    warning.replace("; ", "\n"));
                        }
                        setInstallStatus(sb.toString(), false);
                        Toast.makeText(MainActivity.this,
                                getString(R.string.install_patch_success_toast,
                                        fSavedPath),
                                Toast.LENGTH_LONG).show();
                        updateInstallBusyUi();
                    }
                });
            }
        });
    }

    private String outputFileName(String displayName) {
        String name = displayName == null ? "boot.img" : displayName;
        int slash = Math.max(name.lastIndexOf('/'), name.lastIndexOf('\\'));
        if (slash >= 0) {
            name = name.substring(slash + 1);
        }
        int dot = name.lastIndexOf('.');
        if (dot > 0) {
            name = name.substring(0, dot);
        }
        StringBuilder clean = new StringBuilder();
        for (int i = 0; i < name.length() && clean.length() < 48; i++) {
            char c = name.charAt(i);
            boolean allowed = (c >= 'a' && c <= 'z') ||
                    (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '.' || c == '_' || c == '-';
            clean.append(allowed ? c : '_');
        }
        String base = clean.length() == 0 ? "boot" : clean.toString();
        return "nextsu-" + base + "-patched.img";
    }

    private String savePatchedToDownloads(File source, String fileName)
            throws IOException {
        if (Build.VERSION.SDK_INT >= 29) {
            ContentResolver resolver = getContentResolver();
            ContentValues values = new ContentValues();
            values.put(MediaStore.MediaColumns.DISPLAY_NAME, fileName);
            values.put(MediaStore.MediaColumns.MIME_TYPE,
                    "application/octet-stream");
            values.put(MediaStore.MediaColumns.RELATIVE_PATH,
                    Environment.DIRECTORY_DOWNLOADS + "/NextSU");
            values.put(MediaStore.MediaColumns.IS_PENDING, 1);
            Uri uri = resolver.insert(
                    MediaStore.Downloads.EXTERNAL_CONTENT_URI, values);
            if (uri == null) {
                throw new IOException("MediaStore could not create output");
            }
            boolean published = false;
            try {
                try (InputStream in = new FileInputStream(source);
                     OutputStream out = resolver.openOutputStream(uri)) {
                    if (out == null) {
                        throw new IOException("cannot open Download output");
                    }
                    copyAll(in, out, 0);
                }
                ContentValues done = new ContentValues();
                done.put(MediaStore.MediaColumns.IS_PENDING, 0);
                resolver.update(uri, done, null, null);
                published = true;
            } finally {
                if (!published) {
                    try {
                        resolver.delete(uri, null, null);
                    } catch (Exception ignored) {
                    }
                }
            }
            String actualName = fileName;
            Cursor cursor = null;
            try {
                cursor = resolver.query(uri,
                        new String[] { MediaStore.MediaColumns.DISPLAY_NAME },
                        null, null, null);
                if (cursor != null && cursor.moveToFirst()) {
                    String queried = cursor.getString(0);
                    if (queried != null && !queried.isEmpty()) {
                        actualName = queried;
                    }
                }
            } catch (Exception ignored) {
            } finally {
                if (cursor != null) {
                    cursor.close();
                }
            }
            return "Download/NextSU/" + actualName;
        }

        File downloads = Environment.getExternalStoragePublicDirectory(
                Environment.DIRECTORY_DOWNLOADS);
        File dir = new File(downloads, "NextSU");
        if (!dir.isDirectory() && !dir.mkdirs()) {
            throw new IOException("cannot create " + dir.getAbsolutePath());
        }
        File target = uniqueFile(dir, fileName);
        try (InputStream in = new FileInputStream(source);
             OutputStream out = new FileOutputStream(target)) {
            copyAll(in, out, 0);
        }
        MediaScannerConnection.scanFile(getApplicationContext(),
                new String[] { target.getAbsolutePath() },
                new String[] { "application/octet-stream" }, null);
        return "Download/NextSU/" + target.getName();
    }

    private static File uniqueFile(File dir, String name) throws IOException {
        File candidate = new File(dir, name);
        if (!candidate.exists()) {
            return candidate;
        }
        int dot = name.lastIndexOf('.');
        String base = dot > 0 ? name.substring(0, dot) : name;
        String ext = dot > 0 ? name.substring(dot) : "";
        for (int i = 1; i < 10000; i++) {
            candidate = new File(dir, base + "-" + i + ext);
            if (!candidate.exists()) {
                return candidate;
            }
        }
        throw new IOException("cannot choose a unique output file name");
    }

    private String queryDisplayName(Uri uri) {
        Cursor cursor = null;
        try {
            cursor = getContentResolver().query(uri,
                    new String[] { OpenableColumns.DISPLAY_NAME },
                    null, null, null);
            if (cursor != null && cursor.moveToFirst()) {
                return cursor.getString(0);
            }
        } catch (Exception ignored) {
        } finally {
            if (cursor != null) {
                cursor.close();
            }
        }
        return null;
    }

    private void copyUriToFile(Uri uri, File dest) throws IOException {
        InputStream in = getContentResolver().openInputStream(uri);
        if (in == null) {
            throw new IOException(getString(R.string.install_open_failed,
                    uri.toString()));
        }
        boolean ok = false;
        try (InputStream input = in;
             OutputStream output = new FileOutputStream(dest)) {
            long total;
            try {
                total = copyAll(input, output, MAX_INSTALL_IMAGE_BYTES);
            } catch (IOException e) {
                if ("size_limit".equals(e.getMessage())) {
                    throw new IOException(getString(
                            R.string.install_file_too_large));
                }
                throw e;
            }
            if (total <= 0) {
                throw new IOException("selected image is empty");
            }
            ok = true;
        } finally {
            if (!ok) {
                dest.delete();
            }
        }
    }

    private File copyAsset(String assetPath, File dest) throws IOException {
        try (InputStream in = getAssets().open(assetPath);
             OutputStream out = new FileOutputStream(dest)) {
            copyAll(in, out, 0);
        }
        return dest;
    }

    private static long copyAll(InputStream in, OutputStream out, long limit)
            throws IOException {
        byte[] buffer = new byte[64 * 1024];
        long total = 0;
        int n;
        while ((n = in.read(buffer)) != -1) {
            if (n == 0) {
                continue;
            }
            total += n;
            if (limit > 0 && total > limit) {
                throw new IOException("size_limit");
            }
            out.write(buffer, 0, n);
        }
        return total;
    }

    private static String readProcVersion() {
        try (FileInputStream in = new FileInputStream("/proc/version")) {
            byte[] buffer = new byte[4096];
            int n = in.read(buffer);
            if (n <= 0) {
                return "";
            }
            return new String(buffer, 0, n, StandardCharsets.UTF_8).trim();
        } catch (Exception e) {
            return "";
        }
    }

    private static String jsonError(JSONObject obj, String fallback) {
        if (obj == null) {
            return fallback;
        }
        Object error = obj.opt("error");
        if (error instanceof String && !((String) error).isEmpty()) {
            return (String) error;
        }
        String message = obj.optString("message", "");
        if (!message.isEmpty()) {
            if (error != null && !(error instanceof String)) {
                return message + " (" + error + ")";
            }
            return message;
        }
        return fallback;
    }

    private static String exceptionMessage(Exception e) {
        String message = e.getMessage();
        return message != null && !message.isEmpty() ? message : e.toString();
    }

    private static String formatBytes(long bytes) {
        if (bytes < 0) {
            return "?";
        }
        if (bytes < 1024) {
            return bytes + " B";
        }
        double value = bytes / 1024.0;
        if (value < 1024.0) {
            return String.format(Locale.US, "%.1f KiB", value);
        }
        value /= 1024.0;
        return String.format(Locale.US, "%.1f MiB", value);
    }

    // ------------------------------------------------------------------
    // User actions
    // ------------------------------------------------------------------

    private void onAddClicked() {
        if (busy || !kernelAvailable) {
            return;
        }
        String raw = uidInput.getText().toString().trim();
        if (raw.isEmpty()) {
            uidInput.setError(getString(R.string.invalid_uid));
            return;
        }
        long uid;
        try {
            uid = Long.parseLong(raw);
        } catch (NumberFormatException e) {
            uidInput.setError(getString(R.string.invalid_uid_number));
            return;
        }
        if (uid <= 0 || uid > 0xFFFFFFFFL) {
            uidInput.setError(getString(R.string.invalid_uid_range));
            return;
        }
        final int appId = (int) (uid % PER_USER_RANGE);
        if (appId == 0) {
            uidInput.setError(getString(R.string.invalid_appid_zero));
            return;
        }
        uidInput.setError(null);

        runTask(new Task<Void>() {
            @Override
            public Void run() throws Exception {
                try (NextSuClient client = NextSuClient.open()) {
                    client.allowUid(appId, NextSuClient.ALLOW_ROOT);
                }
                return null;
            }
        }, new Success<Void>() {
            @Override
            public void onSuccess(Void ignored) {
                uidInput.setText("");
                Toast.makeText(MainActivity.this,
                        getString(R.string.add_success, appId),
                        Toast.LENGTH_SHORT).show();
                refreshAll();
            }
        }, new Failure() {
            @Override
            public void onFailure(Exception error) {
                showErrorDialog(getString(R.string.add_error_title), error);
            }
        });
    }

    private void confirmRemove(final int appId) {
        if (busy) {
            return;
        }
        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(R.string.remove_confirm_title)
                .setMessage(getString(R.string.remove_confirm_message, appId))
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.remove, new DialogInterface.OnClickListener() {
                    @Override
                    public void onClick(DialogInterface d, int which) {
                        removeAppId(appId);
                    }
                })
                .show();
        Button positive = dialog.getButton(DialogInterface.BUTTON_POSITIVE);
        if (positive != null) {
            positive.setTextColor(COLOR_DANGER);
        }
    }

    private void removeAppId(final int appId) {
        runTask(new Task<Void>() {
            @Override
            public Void run() throws Exception {
                try (NextSuClient client = NextSuClient.open()) {
                    client.revokeUid(appId);
                }
                return null;
            }
        }, new Success<Void>() {
            @Override
            public void onSuccess(Void ignored) {
                Toast.makeText(MainActivity.this,
                        getString(R.string.remove_success, appId),
                        Toast.LENGTH_SHORT).show();
                refreshAll();
            }
        }, new Failure() {
            @Override
            public void onFailure(Exception error) {
                showErrorDialog(getString(R.string.remove_error_title), error);
            }
        });
    }

    private void confirmClearLogs() {
        if (busy || !kernelAvailable) {
            return;
        }
        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(R.string.clear_confirm_title)
                .setMessage(R.string.clear_confirm_message)
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.logs_clear,
                        new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface d, int which) {
                                clearLogs();
                            }
                        })
                .show();
        Button positive = dialog.getButton(DialogInterface.BUTTON_POSITIVE);
        if (positive != null) {
            positive.setTextColor(COLOR_DANGER);
        }
    }

    private void clearLogs() {
        runTask(new Task<Void>() {
            @Override
            public Void run() throws Exception {
                try (NextSuClient client = NextSuClient.open()) {
                    client.clearLogs();
                }
                return null;
            }
        }, new Success<Void>() {
            @Override
            public void onSuccess(Void ignored) {
                Toast.makeText(MainActivity.this, R.string.clear_success,
                        Toast.LENGTH_SHORT).show();
                refreshAll();
            }
        }, new Failure() {
            @Override
            public void onFailure(Exception error) {
                showErrorDialog(getString(R.string.clear_error_title), error);
            }
        });
    }

    private void showErrorDialog(String title, Exception error) {
        new AlertDialog.Builder(this)
                .setTitle(title)
                .setMessage(friendlyError(error))
                .setPositiveButton(R.string.ok, null)
                .show();
    }

    private void showSetupDialog() {
        String pin = apkCertSha256();
        if (pin == null) {
            pin = getString(R.string.cert_unavailable);
        }
        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(R.string.setup_title)
                .setMessage(getString(R.string.setup_message, pin))
                .setPositiveButton(R.string.ok, null)
                .show();
        TextView message = dialog.findViewById(android.R.id.message);
        if (message != null) {
            message.setTextIsSelectable(true);
        }
    }

    /** SHA-256 of this APK's first signing certificate DER bytes. */
    private String apkCertSha256() {
        try {
            PackageInfo info = getPackageManager().getPackageInfo(
                    getPackageName(), PackageManager.GET_SIGNING_CERTIFICATES);
            SigningInfo signingInfo = info.signingInfo;
            if (signingInfo == null) {
                return null;
            }
            Signature[] signatures = signingInfo.hasMultipleSigners()
                    ? signingInfo.getApkContentsSigners()
                    : signingInfo.getSigningCertificateHistory();
            if (signatures == null || signatures.length == 0) {
                return null;
            }
            byte[] digest = MessageDigest.getInstance("SHA-256")
                    .digest(signatures[0].toByteArray());
            StringBuilder hex = new StringBuilder(digest.length * 2);
            for (byte b : digest) {
                int v = b & 0xFF;
                if (v < 16) {
                    hex.append('0');
                }
                hex.append(Integer.toHexString(v));
            }
            return hex.toString();
        } catch (Exception e) {
            return null;
        }
    }
}
