package org.arkmodloader.bridge;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.Application;
import android.app.ApplicationExitInfo;
import android.app.Fragment;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetManager;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.text.InputType;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextPaint;
import android.util.Base64;
import android.util.Base64OutputStream;
import android.util.Log;
import android.view.DisplayCutout;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.OutputStreamWriter;
import java.io.PrintWriter;
import java.lang.ref.WeakReference;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.UUID;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/**
 * ArkModLoader M5.7 Optional Android Platform Bridge (packaged into an extra classesN.dex
 * by tools/patcher/ark_patcher.py — requires zero AndroidManifest.xml changes).
 *
 * Provides capability-gated native AlertDialogs, SAF directory/file/ZIP pickers via headless
 * Fragment, and background streaming ZIP extraction rejecting path traversal, symlinks, and
 * native executable payloads with no artificial file-size cap.
 */
public final class ArkPlatformBridge {
    private static final String TAG = "ArkPlatformBridge";
    private static final String FRAG_TAG = "ark_platform_saf_picker";
    private static final int REQ_PICK_TREE = 7101;
    private static final int REQ_PICK_FILE = 7102;
    private static final int REQ_EXPORT_TO_TREE = 7103;
    private static final int REQ_CREATE_DOC = 7104;
    private static final int REQ_STORAGE_PERM = 7109;
    private static final String PERM_MANAGE_STORAGE = "android.permission.MANAGE_EXTERNAL_STORAGE";
    private static final String PERM_READ_STORAGE = "android.permission.READ_EXTERNAL_STORAGE";
    private static final String PERM_WRITE_STORAGE = "android.permission.WRITE_EXTERNAL_STORAGE";
    private static final int MAX_ENTRIES = 4096;
    private static final int MAX_DEPTH = 10;

    private interface ExportCallback {
        void onComplete(boolean ok, String exportedLocation, String error);
    }

    private static final ExecutorService IO = Executors.newSingleThreadExecutor();
    private static final AtomicBoolean PICKER_BUSY = new AtomicBoolean(false);
    private static volatile ExportCallback sActiveExportCallback;
    private static volatile WeakReference<Activity> sActivity = new WeakReference<>(null);
    private static volatile File sStagingRoot;
    private static volatile File sBaseFilesDir;
    private static volatile boolean sInitialized;
    private static volatile Toast sActiveToast;
    private static volatile boolean sBlockTouch;
    private static volatile boolean sBlockBackKey;
    private static volatile boolean sBlockKeyboard;
    private static volatile boolean sKeyForwarding;
    private static volatile long sEscapeHatchArmedUntilMs;
    private static volatile boolean sEscapeHatchShowing;
    private static volatile boolean sStoragePermPrompted;
    private static volatile boolean sLegacyStorageRequested;
    private static volatile boolean sStorageWatcherInstalled;
    private static int sEscapeTapCount;
    private static long sEscapeLastTapMs;
    private static final Handler MAIN_HANDLER = new Handler(Looper.getMainLooper());
    private static final Runnable sThreeFingerRunnable = () -> {
        if (SystemClock.uptimeMillis() <= sEscapeHatchArmedUntilMs && !sEscapeHatchShowing) {
            showEscapeHatchDialog();
        }
    };
    // Read and written on the UI thread, with weak references to the Activity's Window.
    private static WeakReference<Window> sProxyWindow = new WeakReference<>(null);
    private static WeakReference<Window.Callback> sProxyCallback = new WeakReference<>(null);
    private static WeakReference<Window.Callback> sOriginalCallback = new WeakReference<>(null);

    private static native void nativeOnDialogResult(long reqId, int accepted, String text);
    private static native void nativeOnPickerResult(long reqId, int ok, String stagedPath, String error);
    private static native void nativeOnImageResult(long reqId, int ok, int width, int height, long bytes, String error);
    private static native boolean nativeOnKeyEvent(int keyCode, String keyName, int action, int metaState);
    private static native void nativeOnUpdateProgress(long reqId, int percent, String stage);
    private static native void nativeOnUpdateResult(long reqId, int ok, String outputPath, String message);
    private static native String nativeOnEscapeHatchAction(int action);
    private static native void nativeOnExternalFileImported(String stagedPath);
    private static native void nativeOnStoragePermissionGranted();

    private ArkPlatformBridge() {}

    public static void initialize(Activity owner, String stagingDirPath) {
        sActivity = new WeakReference<>(owner);
        if (stagingDirPath != null && !stagingDirPath.isEmpty()) {
            sStagingRoot = new File(stagingDirPath);
            File parent = sStagingRoot.getParentFile();
            if (parent != null) {
                sBaseFilesDir = parent;
            }
        } else if (owner != null) {
            sStagingRoot = new File(owner.getFilesDir(), "ark_platform_staging");
        }
        if (sBaseFilesDir == null && owner != null) {
            sBaseFilesDir = new File(owner.getFilesDir(), "ArkModLoader");
        }
        if (owner != null) {
            consumeIncomingIntent(owner);
            maybePromptExternalStoragePermission(owner);
        }
        if (!sInitialized) {
            sEscapeHatchArmedUntilMs = SystemClock.uptimeMillis() + 3000L;
            ensureWindowCallbackProxy();
        } else if (sKeyForwarding || sBlockTouch || sBlockBackKey || sBlockKeyboard) {
            ensureWindowCallbackProxy();
        }
        if (sInitialized) return;
        synchronized (ArkPlatformBridge.class) {
            if (sInitialized) return;
            sInitialized = true;
            IO.execute(() -> {
                try {
                    File root = sStagingRoot;
                    if (root != null) {
                        if (!root.isDirectory()) root.mkdirs();
                        File[] stale = root.listFiles();
                        if (stale != null) {
                            for (File child : stale) {
                                try {
                                    if (child.isDirectory() && child.getName().startsWith("tmp_")) {
                                        deleteTreeSafe(child, root);
                                    }
                                } catch (Exception e) {
                                    Log.w(TAG, "Kept stale staging dir: " + child.getName(), e);
                                }
                            }
                        }
                    }
                } catch (Exception e) {
                    Log.w(TAG, "Staging init warning", e);
                }
            });
        }
    }

    private static Activity owner() {
        Activity a = sActivity.get();
        return (a != null && !a.isFinishing() && !a.isDestroyed()) ? a : null;
    }

    static Activity currentActivity() {
        return owner();
    }

    public static void showAlert(final long reqId, final String title, final String message, final String okLabel) {
        Activity a = owner();
        if (a == null) {
            safeDialogCallback(reqId, 0, "");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                safeDialogCallback(reqId, 0, "");
                return;
            }
            new AlertDialog.Builder(a)
                .setTitle(title == null ? "" : title)
                .setMessage(message == null ? "" : message)
                .setCancelable(false)
                .setPositiveButton(okLabel == null || okLabel.isEmpty() ? "OK" : okLabel,
                    (d, w) -> safeDialogCallback(reqId, 1, ""))
                .show();
        });
    }

    public static void showConfirm(final long reqId, final String title, final String message,
                                   final String okLabel, final String cancelLabel) {
        Activity a = owner();
        if (a == null) {
            safeDialogCallback(reqId, 0, "");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                safeDialogCallback(reqId, 0, "");
                return;
            }
            new AlertDialog.Builder(a)
                .setTitle(title == null ? "" : title)
                .setMessage(message == null ? "" : message)
                .setCancelable(true)
                .setOnCancelListener(d -> safeDialogCallback(reqId, 0, ""))
                .setNegativeButton(cancelLabel == null || cancelLabel.isEmpty() ? "Cancel" : cancelLabel,
                    (d, w) -> safeDialogCallback(reqId, 0, ""))
                .setPositiveButton(okLabel == null || okLabel.isEmpty() ? "OK" : okLabel,
                    (d, w) -> safeDialogCallback(reqId, 1, ""))
                .show();
        });
    }

    public static void showTextInput(final long reqId, final String title, final String hint,
                                     final String initialText, final String okLabel, final String cancelLabel) {
        Activity a = owner();
        if (a == null) {
            safeDialogCallback(reqId, 0, "");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                safeDialogCallback(reqId, 0, "");
                return;
            }
            final EditText input = new EditText(a);
            input.setSingleLine(true);
            input.setSelectAllOnFocus(true);
            if (hint != null) input.setHint(hint);
            if (initialText != null) input.setText(initialText);

            final float density = a.getResources().getDisplayMetrics().density;
            final int padH = Math.round(20f * density);
            final int padV = Math.round(8f * density);
            final FrameLayout container = new FrameLayout(a);
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.setMargins(padH, padV, padH, padV);
            container.addView(input, lp);

            AlertDialog.Builder builder = new AlertDialog.Builder(a)
                .setTitle(title == null ? "" : title)
                .setView(container)
                .setCancelable(true)
                .setOnCancelListener(d -> safeDialogCallback(reqId, 0, ""))
                .setNegativeButton(cancelLabel == null || cancelLabel.isEmpty() ? "Cancel" : cancelLabel,
                    (d, w) -> safeDialogCallback(reqId, 0, ""))
                .setPositiveButton(okLabel == null || okLabel.isEmpty() ? "OK" : okLabel,
                    (d, w) -> safeDialogCallback(reqId, 1, input.getText().toString()));
            if (hint != null && !hint.isEmpty()) {
                builder.setMessage(hint);
            }
            builder.show();
        });
    }

    public static void showForm(final long reqId, final String title, final String message,
                                final String fieldsJson, final String okLabel, final String cancelLabel) {
        Activity a = owner();
        if (a == null) {
            safeDialogCallback(reqId, 0, "");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                safeDialogCallback(reqId, 0, "");
                return;
            }
            try {
                final JSONArray arr = new JSONArray(fieldsJson == null || fieldsJson.isEmpty() ? "[]" : fieldsJson);
                final float density = a.getResources().getDisplayMetrics().density;
                final int padH = Math.round(20f * density);
                final int padV = Math.round(8f * density);
                final int labelTop = Math.round(10f * density);

                final ScrollView scroll = new ScrollView(a);
                final LinearLayout layout = new LinearLayout(a);
                layout.setOrientation(LinearLayout.VERTICAL);
                layout.setPadding(padH, padV, padH, padV);
                scroll.addView(layout, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT));

                final List<String> keys = new ArrayList<>();
                final List<EditText> edits = new ArrayList<>();
                final int count = Math.min(arr.length(), 16);
                for (int i = 0; i < count; i++) {
                    JSONObject item = arr.optJSONObject(i);
                    if (item == null) continue;
                    String key = item.optString("key", "");
                    if (key.isEmpty()) continue;
                    String label = item.optString("label", key);
                    String hint = item.optString("hint", "");
                    String initial = item.optString("initial", "");
                    boolean isPassword = item.optBoolean("password", false);

                    TextView tv = new TextView(a);
                    tv.setText(label);
                    LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                    if (i > 0) tlp.topMargin = labelTop;
                    layout.addView(tv, tlp);

                    EditText et = new EditText(a);
                    et.setSingleLine(true);
                    if (!hint.isEmpty()) et.setHint(hint);
                    if (!initial.isEmpty()) et.setText(initial);
                    if (isPassword) {
                        et.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
                    }
                    layout.addView(et, new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT));

                    keys.add(key);
                    edits.add(et);
                }

                AlertDialog.Builder builder = new AlertDialog.Builder(a)
                    .setTitle(title == null ? "" : title)
                    .setView(scroll)
                    .setCancelable(true)
                    .setOnCancelListener(d -> safeDialogCallback(reqId, 0, ""))
                    .setNegativeButton(cancelLabel == null || cancelLabel.isEmpty() ? "Cancel" : cancelLabel,
                        (d, w) -> safeDialogCallback(reqId, 0, ""))
                    .setPositiveButton(okLabel == null || okLabel.isEmpty() ? "OK" : okLabel,
                        (d, w) -> {
                            try {
                                JSONObject out = new JSONObject();
                                for (int i = 0; i < keys.size(); i++) {
                                    out.put(keys.get(i), edits.get(i).getText().toString());
                                }
                                safeDialogCallback(reqId, 1, out.toString());
                            } catch (Exception e) {
                                safeDialogCallback(reqId, 0, "");
                            }
                        });
                if (message != null && !message.isEmpty()) {
                    builder.setMessage(message);
                }
                builder.show();
            } catch (Exception e) {
                Log.e(TAG, "showForm failed", e);
                safeDialogCallback(reqId, 0, "");
            }
        });
    }

    public static void openSafDirectoryPicker(final long reqId) {
        launchPicker(reqId, true, "*/*");
    }

    public static void openSafFilePicker(final long reqId, final String mimeType) {
        launchPicker(reqId, false, (mimeType == null || mimeType.isEmpty()) ? "*/*" : mimeType);
    }

    public static void exportFileToDirectoryAsync(final long reqId, final String srcPath,
                                                  final String suggestedName, final String mimeType) {
        launchExportToDirectory(srcPath, suggestedName, mimeType,
            (ok, exportedLocation, error) -> safePickerCallback(reqId, ok ? 1 : 0, exportedLocation, error));
    }

    private static String sanitizeExportFileName(String raw, File srcFile) {
        String name = (raw == null || raw.isEmpty()) ? srcFile.getName() : raw;
        if (name == null || name.isEmpty()) name = "ark_export.dat";
        StringBuilder sb = new StringBuilder(name.length());
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            if (c == '/' || c == '\\' || c == ':' || c == '\r' || c == '\n' || c == '\t' || c == '\0') {
                sb.append('_');
            } else {
                sb.append(c);
            }
        }
        String clean = sb.toString();
        if (clean.isEmpty() || ".".equals(clean) || "..".equals(clean)) clean = "ark_export.dat";
        if (clean.length() > 160) clean = clean.substring(clean.length() - 160);
        return clean;
    }

    private static void launchExportToDirectory(final String srcPath, final String suggestedName,
                                                final String mimeType, final ExportCallback callback) {
        if (srcPath == null || srcPath.isEmpty()) {
            if (callback != null) callback.onComplete(false, "", "Source file path is empty");
            return;
        }
        final File srcFile = new File(srcPath);
        if (!srcFile.isFile()) {
            if (callback != null) callback.onComplete(false, "", "Source file does not exist");
            return;
        }
        final String fileName = sanitizeExportFileName(suggestedName, srcFile);
        final String mime = (mimeType == null || mimeType.isEmpty()) ? "application/octet-stream" : mimeType;
        Activity a = owner();
        if (a == null) {
            if (callback != null) callback.onComplete(false, "", "Activity unavailable");
            return;
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                if (callback != null) callback.onComplete(false, "", "Activity unavailable");
                return;
            }
            if (!PICKER_BUSY.compareAndSet(false, true)) {
                if (callback != null) callback.onComplete(false, "", "Another file picker is already active");
                return;
            }
            if (a.getFragmentManager().findFragmentByTag(FRAG_TAG) != null) {
                PICKER_BUSY.set(false);
                if (callback != null) callback.onComplete(false, "", "Picker fragment already attached");
                return;
            }
            sActiveExportCallback = callback;
            PickerFragment frag = new PickerFragment();
            Bundle args = new Bundle();
            args.putString("mode", "export_tree");
            args.putString("srcPath", srcPath);
            args.putString("fileName", fileName);
            args.putString("mime", mime);
            frag.setArguments(args);
            try {
                a.getFragmentManager().beginTransaction().add(frag, FRAG_TAG).commitAllowingStateLoss();
            } catch (Throwable t) {
                sActiveExportCallback = null;
                PICKER_BUSY.set(false);
                if (callback != null) {
                    callback.onComplete(false, "", t.getMessage() == null ? "Failed to open picker" : t.getMessage());
                }
            }
        });
    }

    private static void launchPicker(final long reqId, final boolean isDirectory, final String mimeType) {
        Activity a = owner();
        if (a == null) {
            safePickerCallback(reqId, 0, "", "Activity unavailable");
            return;
        }
        a.runOnUiThread(() -> {
            if (!PICKER_BUSY.compareAndSet(false, true)) {
                safePickerCallback(reqId, 0, "", "Another file import picker is already active");
                return;
            }
            if (a.getFragmentManager().findFragmentByTag(FRAG_TAG) != null) {
                PICKER_BUSY.set(false);
                safePickerCallback(reqId, 0, "", "Picker fragment already attached");
                return;
            }
            PickerFragment frag = new PickerFragment();
            Bundle args = new Bundle();
            args.putLong("reqId", reqId);
            args.putBoolean("isDir", isDirectory);
            args.putString("mime", mimeType);
            frag.setArguments(args);
            a.getFragmentManager().beginTransaction().add(frag, FRAG_TAG).commitAllowingStateLoss();
        });
    }

    public static void extractZipAsync(final long reqId, final String zipPath, final String destDir) {
        IO.execute(() -> {
            try {
                File src = new File(zipPath);
                File dst = new File(destDir);
                if (!dst.isDirectory() && !dst.mkdirs()) {
                    throw new Exception("Failed to create extraction directory");
                }
                extractZipSafe(src, dst);
                safePickerCallback(reqId, 1, dst.getAbsolutePath(), "");
            } catch (Exception e) {
                safePickerCallback(reqId, 0, "", e.getMessage() == null ? "ZIP extraction failed" : e.getMessage());
            }
        });
    }

    private static void safeDialogCallback(long reqId, int accepted, String text) {
        try {
            nativeOnDialogResult(reqId, accepted, text == null ? "" : text);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "nativeOnDialogResult not bound", e);
        }
    }

    private static void safePickerCallback(long reqId, int ok, String stagedPath, String error) {
        try {
            nativeOnPickerResult(reqId, ok, stagedPath == null ? "" : stagedPath, error == null ? "" : error);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "nativeOnPickerResult not bound", e);
        }
    }

    private static void safeImageCallback(long reqId, int ok, int width, int height, long bytes, String error) {
        try {
            nativeOnImageResult(reqId, ok, width, height, bytes, error == null ? "" : error);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "nativeOnImageResult not bound", e);
        }
    }

    private static void safeUpdateProgress(long reqId, int percent, String stage) {
        try {
            nativeOnUpdateProgress(reqId, percent, stage == null ? "" : stage);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "nativeOnUpdateProgress not bound", e);
        }
    }

    private static void safeUpdateResult(long reqId, int ok, String outputPath, String message) {
        try {
            nativeOnUpdateResult(reqId, ok, outputPath == null ? "" : outputPath, message == null ? "" : message);
        } catch (UnsatisfiedLinkError e) {
            Log.e(TAG, "nativeOnUpdateResult not bound", e);
        }
    }

    private static Context resolveApplicationContext() {
        Activity a = owner();
        if (a != null) {
            Context app = a.getApplicationContext();
            if (app != null) return app;
        }
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            Object app = at.getMethod("currentApplication").invoke(null);
            if (app instanceof Context) return (Context) app;
        } catch (Throwable ignored) {}
        return null;
    }

    public static String getHostAppInfoJson() {
        Context app = resolveApplicationContext();
        if (app == null) return "{}";
        try {
            JSONObject obj = new JSONObject();
            String pkg = app.getPackageName();
            obj.put("package_id", pkg == null ? "" : pkg);
            obj.put("original_bundle_id", pkg == null ? "" : pkg);
            obj.put("source_path", app.getApplicationInfo() != null && app.getApplicationInfo().sourceDir != null
                ? app.getApplicationInfo().sourceDir : "");
            try {
                PackageInfo pi = app.getPackageManager().getPackageInfo(pkg, 0);
                obj.put("app_version", pi.versionName == null ? "" : pi.versionName);
                long vc = Build.VERSION.SDK_INT >= 28 ? pi.getLongVersionCode() : pi.versionCode;
                obj.put("app_build", Long.toString(vc));
            } catch (Throwable ignored) {
                obj.put("app_version", "");
                obj.put("app_build", "");
            }
            String certFp = "";
            boolean canInstall = false;
            try {
                Class<?> updCls = Class.forName("org.arkmodloader.bridge.ArkApkUpdater");
                Object fp = updCls.getMethod("getInstalledSigningCertSha256", Context.class).invoke(null, app);
                if (fp instanceof String) certFp = (String) fp;
                Object ci = updCls.getMethod("canRequestPackageInstalls", Context.class).invoke(null, app);
                if (ci instanceof Boolean) canInstall = (Boolean) ci;
            } catch (Throwable ignored) {
                // ArkApkUpdater is optional and omitted when libark_updater_ext.so is not bundled.
            }
            obj.put("signing_cert_sha256", certFp);
            obj.put("can_request_package_installs", canInstall);
            return obj.toString();
        } catch (Throwable t) {
            Log.w(TAG, "getHostAppInfoJson failed", t);
            return "{}";
        }
    }

    public static String copyToClipboard(final String text) {
        final Activity a = owner();
        if (a == null) return "Activity unavailable";
        if (text == null) return "Empty text";
        if (text.length() > 160 * 1024) {
            return "Text exceeds Android clipboard Binder limit (160 KiB); use exported file";
        }
        FutureTask<String> task = new FutureTask<>(() -> {
            ClipboardManager cm = (ClipboardManager) a.getApplicationContext().getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm == null) return "Clipboard service unavailable";
            cm.setPrimaryClip(ClipData.newPlainText("ArkModLoader", text));
            return "";
        });
        if (Looper.myLooper() == Looper.getMainLooper()) {
            task.run();
        } else if (!MAIN_HANDLER.post(task)) {
            return "Clipboard service unavailable";
        }
        try {
            return task.get(6, TimeUnit.SECONDS);
        } catch (Throwable t) {
            task.cancel(false);
            return "Clipboard write failed: " + t.getMessage();
        }
    }

    public static String openUrl(final String url) {
        final Activity a = owner();
        if (a == null) return "Activity unavailable";
        if (url == null || url.isEmpty()) return "Empty URL";
        if ("android-settings://unknown-sources".equals(url)) {
            try {
                Class<?> updCls = Class.forName("org.arkmodloader.bridge.ArkApkUpdater");
                Object ok = updCls.getMethod("openUnknownSourcesSettings", Activity.class).invoke(null, a);
                return Boolean.TRUE.equals(ok) ? "" : "Unable to open unknown sources settings";
            } catch (Throwable t) {
                return "On-device APK updater bridge is not bundled in this build";
            }
        }
        if ("android-settings://external-storage".equals(url)) {
            installStoragePermissionWatcher(a);
            return openExternalStoragePermissionSettings(a)
                ? ""
                : "Unable to open external storage permission settings";
        }
        try {
            Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            a.startActivity(intent);
            return "";
        } catch (Throwable t) {
            return "Failed opening URL: " + t.getMessage();
        }
    }

    public static boolean collectExitInfo(String directory, int pid, long sinceMs, long beforeMs) {
        Activity a = owner();
        if (a == null || directory == null || directory.isEmpty()) return false;
        Context app = a.getApplicationContext();
        File file = new File(directory, "android-exit.log");
        try (PrintWriter out = new PrintWriter(new OutputStreamWriter(new FileOutputStream(file), "UTF-8"))) {
            if (Build.VERSION.SDK_INT < 30) {
                out.println("ApplicationExitInfo requires Android 11+");
                return false;
            }
            return Api30ExitInfo.write(app, out, directory, pid, sinceMs, beforeMs);
        } catch (Throwable t) {
            Log.w(TAG, "collectExitInfo failed", t);
            return false;
        }
    }

    private static final class Api30ExitInfo {
        static boolean write(Context app, PrintWriter out, String directory, int pid, long since, long before) {
            ActivityManager manager = (ActivityManager) app.getSystemService(Context.ACTIVITY_SERVICE);
            if (manager == null) {
                out.println("ActivityManager unavailable");
                return false;
            }
            List<ApplicationExitInfo> exits = manager.getHistoricalProcessExitReasons(app.getPackageName(), pid, 16);
            String procName = Application.getProcessName();
            for (ApplicationExitInfo e : exits) {
                if ((pid != 0 && e.getPid() != pid) || !procName.equals(e.getProcessName()) ||
                    e.getTimestamp() < since || e.getTimestamp() > before) {
                    continue;
                }
                out.println("process=" + e.getProcessName() + " pid=" + e.getPid() + " unix_ms=" + e.getTimestamp());
                out.println("reason=" + e.getReason() + " status=" + e.getStatus() + " description=" + e.getDescription());
                out.println("importance=" + e.getImportance() + " pss_kb=" + e.getPss() + " rss_kb=" + e.getRss());
                boolean crash = e.getReason() == ApplicationExitInfo.REASON_CRASH ||
                                e.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE ||
                                e.getReason() == ApplicationExitInfo.REASON_ANR;
                if (crash) {
                    try (InputStream in = e.getTraceInputStream()) {
                        if (in == null) {
                            out.println("system trace unavailable");
                        } else {
                            File trace = new File(directory, "android-trace-base64.log");
                            try (OutputStream dest = new Base64OutputStream(new FileOutputStream(trace), Base64.NO_WRAP)) {
                                byte[] buf = new byte[32768];
                                int n;
                                while ((n = in.read(buf)) != -1) dest.write(buf, 0, n);
                            }
                            out.println("trace: base64 of original system bytes (native tombstone protobuf on API 31+)");
                        }
                    } catch (Throwable ex) {
                        out.println("system trace unavailable: " + ex);
                    }
                }
                return crash;
            }
            out.println("no matching historical exit for this process and launch");
            return false;
        }
    }

    public static void repackageAndInstallApkAsync(final long reqId, final String specJson) {
        IO.execute(() -> {
            String outPath = "";
            try {
                JSONObject spec = new JSONObject(specJson == null ? "{}" : specJson);
                outPath = spec.optString("output_path", "");
                Class<?> updCls;
                try {
                    updCls = Class.forName("org.arkmodloader.bridge.ArkApkUpdater");
                } catch (ClassNotFoundException cnf) {
                    safeUpdateResult(reqId, 0, outPath,
                                     "ArkApkUpdater is not bundled (package libark_updater_ext.so to enable self-update)");
                    return;
                }
                java.util.function.BiConsumer<Integer, String> progressCb =
                    (pct, stage) -> safeUpdateProgress(reqId, pct == null ? 0 : pct, stage == null ? "" : stage);
                Object resObj = updCls.getMethod(
                        "repackAndMaybeInstallReflect",
                        Activity.class, String.class, java.util.function.BiConsumer.class)
                    .invoke(null, owner(), specJson, progressCb);
                String msg = resObj instanceof String ? (String) resObj : "APK update ready";
                safeUpdateResult(reqId, 1, outPath, msg);
            } catch (Throwable t) {
                safeUpdateResult(reqId, 0, outPath, t.getMessage() == null ? "APK repackage failed" : t.getMessage());
            }
        });
    }

    public static void showToast(final String message, final boolean longDuration) {
        Activity a = owner();
        if (a == null || message == null || message.isEmpty()) return;
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) return;
            try {
                if (sActiveToast != null) sActiveToast.cancel();
                sActiveToast = Toast.makeText(
                    a.getApplicationContext(),
                    message,
                    longDuration ? Toast.LENGTH_LONG : Toast.LENGTH_SHORT);
                sActiveToast.show();
            } catch (Exception e) {
                Log.w(TAG, "showToast failed", e);
            }
        });
    }

    private static int parseColorSafe(String hex, int fallback) {
        if (hex == null || hex.isEmpty()) return fallback;
        try {
            String s = hex.startsWith("#") ? hex.substring(1) : hex;
            if (s.length() == 6) {
                return 0xFF000000 | Integer.parseInt(s, 16);
            } else if (s.length() == 8) {
                // Convert #RRGGBBAA to Android ARGB
                int r = Integer.parseInt(s.substring(0, 2), 16);
                int g = Integer.parseInt(s.substring(2, 4), 16);
                int b = Integer.parseInt(s.substring(4, 6), 16);
                int a = Integer.parseInt(s.substring(6, 8), 16);
                return Color.argb(a, r, g, b);
            }
        } catch (Exception ignored) {}
        return fallback;
    }

    private static long writeBitmapAtomic(Bitmap bmp, File dst, Bitmap.CompressFormat fmt, int quality) throws Exception {
        File parent = dst.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new Exception("Failed to create output directory");
        }
        File tmp = new File(dst.getAbsolutePath() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            if (!bmp.compress(fmt, quality, out)) {
                throw new Exception("Bitmap compression failed");
            }
            out.getFD().sync();
        } catch (Exception e) {
            tmp.delete();
            throw e;
        }
        if (dst.exists()) dst.delete();
        if (!tmp.renameTo(dst)) {
            tmp.delete();
            throw new Exception("Failed to finalize output image");
        }
        return dst.length();
    }

    public static void processImageAsync(final long reqId, final String specJson) {
        IO.execute(() -> {
            Bitmap srcBmp = null;
            Bitmap outBmp = null;
            try {
                JSONObject spec = new JSONObject(specJson == null ? "{}" : specJson);
                String srcPath = spec.optString("src_path", "");
                String dstPath = spec.optString("dst_path", "");
                int targetW = Math.max(16, Math.min(4096, spec.optInt("width", 512)));
                int targetH = Math.max(16, Math.min(4096, spec.optInt("height", 512)));
                String fit = spec.optString("fit", "cover_crop");
                String format = spec.optString("format", "").toLowerCase(Locale.ROOT);
                int quality = Math.max(1, Math.min(100, spec.optInt("quality", 92)));
                int bgColor = parseColorSafe(spec.optString("bg_color", "#000000FF"), Color.BLACK);
                long maxPixels = Math.max(256L, Math.min(67108864L, spec.optLong("max_input_pixels", 33554432L)));

                if (srcPath.isEmpty() || dstPath.isEmpty()) {
                    throw new Exception("src_path and dst_path are required");
                }
                BitmapFactory.Options bounds = new BitmapFactory.Options();
                bounds.inJustDecodeBounds = true;
                BitmapFactory.decodeFile(srcPath, bounds);
                if (bounds.outWidth <= 0 || bounds.outHeight <= 0) {
                    throw new Exception("Failed to decode source image bounds");
                }
                long srcPixels = (long) bounds.outWidth * (long) bounds.outHeight;
                if (srcPixels > maxPixels) {
                    throw new Exception("Source image exceeds max_input_pixels safety limit");
                }

                BitmapFactory.Options decodeOpts = new BitmapFactory.Options();
                int sample = 1;
                while ((bounds.outWidth / (sample * 2)) >= targetW &&
                       (bounds.outHeight / (sample * 2)) >= targetH) {
                    sample *= 2;
                }
                decodeOpts.inSampleSize = sample;
                decodeOpts.inPreferredConfig = Bitmap.Config.ARGB_8888;
                srcBmp = BitmapFactory.decodeFile(srcPath, decodeOpts);
                if (srcBmp == null) throw new Exception("Failed to decode source bitmap");

                outBmp = Bitmap.createBitmap(targetW, targetH, Bitmap.Config.ARGB_8888);
                Canvas canvas = new Canvas(outBmp);
                Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);

                int sw = srcBmp.getWidth();
                int sh = srcBmp.getHeight();
                if ("contain".equals(fit)) {
                    canvas.drawColor(bgColor);
                    float scale = Math.min((float) targetW / sw, (float) targetH / sh);
                    float dw = sw * scale;
                    float dh = sh * scale;
                    float left = (targetW - dw) * 0.5f;
                    float top = (targetH - dh) * 0.5f;
                    canvas.drawBitmap(srcBmp, new Rect(0, 0, sw, sh), new RectF(left, top, left + dw, top + dh), paint);
                } else if ("stretch".equals(fit)) {
                    canvas.drawBitmap(srcBmp, new Rect(0, 0, sw, sh), new RectF(0, 0, targetW, targetH), paint);
                } else {
                    float scale = Math.max((float) targetW / sw, (float) targetH / sh);
                    int cropW = Math.max(1, Math.min(sw, Math.round(targetW / scale)));
                    int cropH = Math.max(1, Math.min(sh, Math.round(targetH / scale)));
                    int sx = Math.max(0, (sw - cropW) / 2);
                    int sy = Math.max(0, (sh - cropH) / 2);
                    canvas.drawBitmap(srcBmp, new Rect(sx, sy, sx + cropW, sy + cropH),
                                      new RectF(0, 0, targetW, targetH), paint);
                }

                boolean useJpeg = "jpeg".equals(format) || "jpg".equals(format) ||
                                  (format.isEmpty() && (dstPath.toLowerCase(Locale.ROOT).endsWith(".jpg") ||
                                                        dstPath.toLowerCase(Locale.ROOT).endsWith(".jpeg")));
                Bitmap.CompressFormat compressFmt = useJpeg ? Bitmap.CompressFormat.JPEG : Bitmap.CompressFormat.PNG;
                long bytes = writeBitmapAtomic(outBmp, new File(dstPath), compressFmt, quality);
                safeImageCallback(reqId, 1, targetW, targetH, bytes, "");
            } catch (Exception e) {
                safeImageCallback(reqId, 0, 0, 0, 0,
                                  e.getMessage() == null ? "Image processing failed" : e.getMessage());
            } finally {
                if (srcBmp != null && !srcBmp.isRecycled()) srcBmp.recycle();
                if (outBmp != null && !outBmp.isRecycled()) outBmp.recycle();
            }
        });
    }

    @SuppressWarnings("deprecation")
    public static void renderPlaceholderCoverAsync(final long reqId, final String specJson) {
        IO.execute(() -> {
            Bitmap bmp = null;
            try {
                JSONObject spec = new JSONObject(specJson == null ? "{}" : specJson);
                String dstPath = spec.optString("dst_path", "");
                String title = spec.optString("title", "");
                String subtitle = spec.optString("subtitle", "");
                int w = Math.max(16, Math.min(4096, spec.optInt("width", 272)));
                int h = Math.max(16, Math.min(4096, spec.optInt("height", 360)));
                int topColor = parseColorSafe(spec.optString("bg_top_color", "#2A2440"), 0xFF2A2440);
                int botColor = parseColorSafe(spec.optString("bg_bottom_color", "#141124"), 0xFF141124);
                int accColor = parseColorSafe(spec.optString("accent_color", "#9A7CFF"), 0xFF9A7CFF);

                if (dstPath.isEmpty()) throw new Exception("dst_path is required");

                bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
                Canvas canvas = new Canvas(bmp);

                Paint bgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
                bgPaint.setShader(new LinearGradient(0, 0, 0, h, topColor, botColor, Shader.TileMode.CLAMP));
                canvas.drawRect(0, 0, w, h, bgPaint);

                float inset = Math.max(6f, Math.min(w, h) * 0.05f);
                Paint borderPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
                borderPaint.setStyle(Paint.Style.STROKE);
                borderPaint.setStrokeWidth(Math.max(2f, Math.min(w, h) * 0.012f));
                borderPaint.setColor(accColor);
                canvas.drawRoundRect(new RectF(inset, inset, w - inset, h - inset), inset * 0.5f, inset * 0.5f, borderPaint);

                int textWidth = Math.max(16, Math.round(w - inset * 3f));
                if (!title.isEmpty()) {
                    TextPaint tp = new TextPaint(Paint.ANTI_ALIAS_FLAG);
                    tp.setColor(Color.WHITE);
                    tp.setTextSize(Math.max(14f, Math.min(w, h) * 0.11f));
                    tp.setFakeBoldText(true);
                    StaticLayout layout = new StaticLayout(
                        title, tp, textWidth, Layout.Alignment.ALIGN_CENTER, 1.15f, 0f, false);
                    canvas.save();
                    float ty = Math.max(inset * 1.5f, (h - layout.getHeight()) * 0.45f);
                    canvas.translate((w - textWidth) * 0.5f, ty);
                    layout.draw(canvas);
                    canvas.restore();
                }
                if (!subtitle.isEmpty()) {
                    TextPaint sp = new TextPaint(Paint.ANTI_ALIAS_FLAG);
                    sp.setColor(accColor);
                    sp.setTextSize(Math.max(11f, Math.min(w, h) * 0.065f));
                    StaticLayout subLayout = new StaticLayout(
                        subtitle, sp, textWidth, Layout.Alignment.ALIGN_CENTER, 1.1f, 0f, false);
                    canvas.save();
                    canvas.translate((w - textWidth) * 0.5f, Math.max(inset * 2f, h - inset * 2.2f - subLayout.getHeight()));
                    subLayout.draw(canvas);
                    canvas.restore();
                }

                long bytes = writeBitmapAtomic(bmp, new File(dstPath), Bitmap.CompressFormat.PNG, 100);
                safeImageCallback(reqId, 1, w, h, bytes, "");
            } catch (Exception e) {
                safeImageCallback(reqId, 0, 0, 0, 0,
                                  e.getMessage() == null ? "Placeholder cover render failed" : e.getMessage());
            } finally {
                if (bmp != null && !bmp.isRecycled()) bmp.recycle();
            }
        });
    }

    public static String[] listApkAssets(String prefix, boolean recursive, int limit) {
        Activity a = owner();
        if (a == null) return new String[0];
        int cap = Math.max(1, Math.min(8192, limit <= 0 ? 2048 : limit));
        String cleanPrefix = prefix == null ? "" : prefix.replace('\\', '/');
        while (cleanPrefix.startsWith("/")) cleanPrefix = cleanPrefix.substring(1);
        while (cleanPrefix.endsWith("/")) cleanPrefix = cleanPrefix.substring(0, cleanPrefix.length() - 1);
        List<String> out = new ArrayList<>();
        try {
            AssetManager am = a.getAssets();
            collectAssetsRecursive(am, cleanPrefix, recursive, cap, 0, out);
        } catch (Exception e) {
            Log.w(TAG, "listApkAssets failed for prefix=" + cleanPrefix, e);
        }
        return out.toArray(new String[0]);
    }

    private static void collectAssetsRecursive(AssetManager am, String dir, boolean recursive,
                                               int limit, int depth, List<String> out) throws Exception {
        if (out.size() >= limit || depth > MAX_DEPTH) return;
        String[] entries = am.list(dir);
        if (entries == null || entries.length == 0) return;
        for (String name : entries) {
            if (out.size() >= limit) return;
            String child = dir.isEmpty() ? name : (dir + "/" + name);
            String[] sub = am.list(child);
            boolean isDir = (sub != null && sub.length > 0);
            if (isDir) {
                if (recursive) {
                    collectAssetsRecursive(am, child, true, limit, depth + 1, out);
                }
            } else {
                out.add(child);
            }
        }
    }

    private static boolean isProtectedSystemKey(int keyCode) {
        return keyCode == KeyEvent.KEYCODE_VOLUME_UP ||
               keyCode == KeyEvent.KEYCODE_VOLUME_DOWN ||
               keyCode == KeyEvent.KEYCODE_VOLUME_MUTE ||
               keyCode == KeyEvent.KEYCODE_POWER ||
               keyCode == KeyEvent.KEYCODE_CAMERA ||
               keyCode == KeyEvent.KEYCODE_HEADSETHOOK;
    }

    private static String normalizeKeyName(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BACK: return "back";
            case KeyEvent.KEYCODE_ESCAPE: return "escape";
            case KeyEvent.KEYCODE_SPACE: return "space";
            case KeyEvent.KEYCODE_ENTER: return "enter";
            case KeyEvent.KEYCODE_DEL: return "backspace";
            case KeyEvent.KEYCODE_TAB: return "tab";
            case KeyEvent.KEYCODE_DPAD_UP: return "up";
            case KeyEvent.KEYCODE_DPAD_DOWN: return "down";
            case KeyEvent.KEYCODE_DPAD_LEFT: return "left";
            case KeyEvent.KEYCODE_DPAD_RIGHT: return "right";
            default:
                String raw = KeyEvent.keyCodeToString(keyCode);
                if (raw != null && raw.startsWith("KEYCODE_")) {
                    return raw.substring(8).toLowerCase(Locale.ROOT);
                }
                return "key_" + keyCode;
        }
    }

    public static void setWindowInputBlock(boolean blockTouch, boolean blockBackKey, boolean blockKeyboard) {
        sBlockTouch = blockTouch;
        sBlockBackKey = blockBackKey;
        sBlockKeyboard = blockKeyboard;
        if (blockTouch || blockBackKey || blockKeyboard) {
            ensureWindowCallbackProxy();
        }
    }

    public static void setKeyForwardingEnabled(boolean enabled) {
        sKeyForwarding = enabled;
        if (enabled) {
            ensureWindowCallbackProxy();
        }
    }

    public static float[] getSafeAreaInsetsNormalized() {
        float[] out = new float[]{0f, 0f, 0f, 0f};
        Activity a = owner();
        if (a == null || Build.VERSION.SDK_INT < 28) return out;
        try {
            Window w = a.getWindow();
            View decor = (w != null) ? w.getDecorView() : null;
            if (decor == null) return out;
            int vw = decor.getWidth();
            int vh = decor.getHeight();
            if (vw <= 1 || vh <= 1) {
                vw = a.getResources().getDisplayMetrics().widthPixels;
                vh = a.getResources().getDisplayMetrics().heightPixels;
            }
            if (vw <= 1 || vh <= 1) return out;
            WindowInsets insets = decor.getRootWindowInsets();
            if (insets == null) return out;
            DisplayCutout cutout = insets.getDisplayCutout();
            if (cutout == null) return out;
            out[0] = Math.max(0f, Math.min(0.45f, cutout.getSafeInsetTop() / (float) vh));
            out[1] = Math.max(0f, Math.min(0.45f, cutout.getSafeInsetBottom() / (float) vh));
            out[2] = Math.max(0f, Math.min(0.45f, cutout.getSafeInsetLeft() / (float) vw));
            out[3] = Math.max(0f, Math.min(0.45f, cutout.getSafeInsetRight() / (float) vw));
        } catch (Throwable ignored) {}
        return out;
    }

    private static void observeEscapeHatchTouch(Activity a, MotionEvent ev) {
        int action = ev.getActionMasked();
        int ptrs = ev.getPointerCount();
        if ((action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) && ptrs >= 3) {
            MAIN_HANDLER.removeCallbacks(sThreeFingerRunnable);
            MAIN_HANDLER.postDelayed(sThreeFingerRunnable, 1200L);
            return;
        }
        if (action == MotionEvent.ACTION_POINTER_UP && (ptrs - 1) < 3) {
            MAIN_HANDLER.removeCallbacks(sThreeFingerRunnable);
        } else if (action == MotionEvent.ACTION_CANCEL) {
            MAIN_HANDLER.removeCallbacks(sThreeFingerRunnable);
            return;
        } else if (action == MotionEvent.ACTION_UP) {
            MAIN_HANDLER.removeCallbacks(sThreeFingerRunnable);
            if (ptrs == 1) {
                float density = a.getResources().getDisplayMetrics().density;
                float zone = 120f * Math.max(1f, density);
                float leftInset = 0f;
                float topInset = 0f;
                if (Build.VERSION.SDK_INT >= 28) {
                    try {
                        Window w = a.getWindow();
                        View d = w != null ? w.getDecorView() : null;
                        WindowInsets wi = d != null ? d.getRootWindowInsets() : null;
                        DisplayCutout dc = wi != null ? wi.getDisplayCutout() : null;
                        if (dc != null) {
                            leftInset = dc.getSafeInsetLeft();
                            topInset = dc.getSafeInsetTop();
                        }
                    } catch (Throwable ignored) {}
                }
                float x = ev.getRawX();
                float y = ev.getRawY();
                if (x >= leftInset && x <= leftInset + zone && y >= topInset && y <= topInset + zone) {
                    long now = SystemClock.uptimeMillis();
                    if (sEscapeLastTapMs > 0 && (now - sEscapeLastTapMs) > 1800L) {
                        sEscapeTapCount = 0;
                    }
                    sEscapeLastTapMs = now;
                    sEscapeTapCount++;
                    if (sEscapeTapCount >= 5) {
                        sEscapeTapCount = 0;
                        showEscapeHatchDialog();
                    }
                } else {
                    sEscapeTapCount = 0;
                }
            }
        }
    }

    private static void writeFallbackRecoveryFlag(String fileName, String reason) {
        try {
            File base = sBaseFilesDir;
            if (base == null) return;
            File cacheDir = new File(base, "cache");
            if (!cacheDir.isDirectory()) cacheDir.mkdirs();
            File flag = new File(cacheDir, fileName);
            try (FileOutputStream fos = new FileOutputStream(flag, false);
                 OutputStreamWriter w = new OutputStreamWriter(fos, "UTF-8")) {
                w.write(reason == null ? "escape_hatch\n" : (reason + "\n"));
                w.flush();
                fos.getFD().sync();
            }
        } catch (Throwable e) {
            Log.e(TAG, "Failed writing fallback recovery flag " + fileName, e);
        }
    }

    private static String exportFallbackDiagnosticsZip() {
        try {
            File base = sBaseFilesDir;
            if (base == null) return "";
            File logsDir = new File(base, "logs");
            if (!logsDir.isDirectory()) logsDir.mkdirs();
            File outZip = new File(logsDir, "ark_diagnostics_fallback_" + System.currentTimeMillis() + ".zip");
            try (ZipOutputStream zos = new ZipOutputStream(new FileOutputStream(outZip))) {
                byte[] buf = new byte[32768];
                File[] candidates = new File[]{
                    new File(logsDir, "arkloader.log"),
                    new File(logsDir, "arkloader.prev.log"),
                    new File(base, "cache/boot_sentinel.dat"),
                    new File(base, "cache/quarantine.dat"),
                    new File(base, "cache/last_crash.dat"),
                    new File(base, "mods_state.dat"),
                };
                for (File f : candidates) {
                    if (!f.isFile()) continue;
                    String entryName = f.getParentFile() != null
                        ? (f.getParentFile().getName() + "/" + f.getName())
                        : f.getName();
                    zos.putNextEntry(new ZipEntry(entryName));
                    try (FileInputStream fis = new FileInputStream(f)) {
                        int n;
                        while ((n = fis.read(buf)) > 0) zos.write(buf, 0, n);
                    }
                    zos.closeEntry();
                }
            }
            return outZip.getAbsolutePath();
        } catch (Throwable e) {
            Log.e(TAG, "Fallback diagnostics export failed", e);
            return "";
        }
    }

    private static void relaunchAndExit(Activity a) {
        try {
            Intent launch = a.getPackageManager().getLaunchIntentForPackage(a.getPackageName());
            if (launch != null) {
                launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
                a.startActivity(launch);
            }
        } catch (Throwable e) {
            Log.w(TAG, "Relaunch intent warning", e);
        }
        MAIN_HANDLER.postDelayed(() -> {
            Process.killProcess(Process.myPid());
            System.exit(0);
        }, 120L);
    }

    private static void showEscapeHatchDialog() {
        Activity a = owner();
        if (a == null || sEscapeHatchShowing) return;
        sEscapeHatchShowing = true;
        sEscapeHatchArmedUntilMs = 0L;
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                sEscapeHatchShowing = false;
                return;
            }
            final CharSequence[] items = new CharSequence[]{
                "本次以安全模式重启",
                "禁用最近安装/修改的 Mod 并重启",
                "导出崩溃与启动日志"
            };
            new AlertDialog.Builder(a)
                .setTitle("ArkModLoader 安全恢复面板")
                .setItems(items, (dialog, which) -> {
                    if (which == 0) {
                        String detail = "";
                        try { detail = nativeOnEscapeHatchAction(0); } catch (Throwable ignored) {}
                        if (detail == null || !detail.startsWith("OK:")) {
                            writeFallbackRecoveryFlag("force_safe_mode.flag", "Android escape hatch");
                        }
                        showToast("已预约一次性安全模式，正在重启...", false);
                        relaunchAndExit(a);
                    } else if (which == 1) {
                        String detail = "";
                        try { detail = nativeOnEscapeHatchAction(1); } catch (Throwable ignored) {}
                        if (detail == null || !detail.startsWith("OK:")) {
                            writeFallbackRecoveryFlag("disable_recent_mod.flag", "Android escape hatch");
                        }
                        showToast("已禁用最近修改的 Mod，正在重启...", false);
                        relaunchAndExit(a);
                    } else if (which == 2) {
                        sEscapeHatchShowing = false;
                        IO.execute(() -> {
                            String res = "";
                            try { res = nativeOnEscapeHatchAction(2); } catch (Throwable ignored) {}
                            String path = (res != null && res.startsWith("OK:")) ? res.substring(3) : "";
                            if (path.isEmpty()) {
                                path = exportFallbackDiagnosticsZip();
                            }
                            final String finalPath = path;
                            a.runOnUiThread(() -> {
                                if (!finalPath.isEmpty()) {
                                    exportEscapeHatchLogWithPicker(a, finalPath);
                                } else {
                                    showToast("日志导出失败", true);
                                }
                            });
                        });
                    }
                })
                .setNegativeButton("取消", (d, w) -> sEscapeHatchShowing = false)
                .setOnCancelListener(d -> sEscapeHatchShowing = false)
                .show();
        });
    }

    private static void exportEscapeHatchLogWithPicker(final Activity a, final String localZipPath) {
        if (a == null || a.isFinishing() || a.isDestroyed()) return;
        final File srcFile = new File(localZipPath);
        final String fileName = srcFile.getName();
        showToast("请选择日志导出目录（避开受限 data 目录）", false);
        launchExportToDirectory(localZipPath, fileName, "application/zip", (ok, exportedLocation, error) ->
            a.runOnUiThread(() -> {
                if (a.isFinishing() || a.isDestroyed()) return;
                if (ok) {
                    new AlertDialog.Builder(a)
                        .setTitle("诊断日志已导出")
                        .setMessage("已导出至自选目录:\n" + exportedLocation + "\n\n应用内备份路径:\n" + localZipPath)
                        .setPositiveButton("确定", null)
                        .setNeutralButton("导出到其他目录", (d, w) -> exportEscapeHatchLogWithPicker(a, localZipPath))
                        .show();
                } else {
                    final boolean cancelled = "Cancelled".equals(error);
                    final String header = cancelled
                        ? "已取消选择导出目录。"
                        : ("无法写入所选目录: " + (error == null ? "未知错误" : error));
                    new AlertDialog.Builder(a)
                        .setTitle(cancelled ? "未选择导出目录" : "自选目录导出失败")
                        .setMessage(header + "\n\n日志包已暂存至应用内路径:\n" + localZipPath
                            + "\n\n如系统限制访问 data 目录，可重新选择目录或手动输入可访问目录路径。")
                        .setPositiveButton("重新选择目录", (d, w) -> exportEscapeHatchLogWithPicker(a, localZipPath))
                        .setNeutralButton("手动输入目录", (d, w) -> promptManualExportDirectoryDialog(a, localZipPath))
                        .setNegativeButton("关闭", null)
                        .show();
                }
            })
        );
    }

    @SuppressWarnings("deprecation")
    private static void promptManualExportDirectoryDialog(final Activity a, final String localZipPath) {
        if (a == null || a.isFinishing() || a.isDestroyed()) return;
        final EditText input = new EditText(a);
        input.setSingleLine(true);
        input.setSelectAllOnFocus(true);
        String defaultDir = "/storage/emulated/0/Download";
        try {
            File dl = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
            if (dl != null && dl.getAbsolutePath() != null && !dl.getAbsolutePath().isEmpty()) {
                defaultDir = dl.getAbsolutePath();
            }
        } catch (Throwable ignored) {}
        input.setHint("输入可写目录绝对路径");
        input.setText(defaultDir);

        final float density = a.getResources().getDisplayMetrics().density;
        final int padH = Math.round(20f * density);
        final int padV = Math.round(8f * density);
        final FrameLayout container = new FrameLayout(a);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.setMargins(padH, padV, padH, padV);
        container.addView(input, lp);

        new AlertDialog.Builder(a)
            .setTitle("手动指定日志导出目录")
            .setMessage("请输入可写目录路径（如 /storage/emulated/0/Download）：")
            .setView(container)
            .setPositiveButton("导出", (d, w) -> {
                final String dirStr = input.getText().toString().trim();
                IO.execute(() -> {
                    try {
                        if (dirStr.isEmpty()) throw new Exception("目录路径不能为空");
                        File dir = new File(dirStr);
                        if (!dir.isDirectory() && !dir.mkdirs()) {
                            throw new Exception("无法创建或访问该目录（系统可能拒绝直接访问，请改用系统目录选择器）");
                        }
                        File src = new File(localZipPath);
                        File dst = new File(dir, src.getName());
                        try (FileInputStream in = new FileInputStream(src);
                             FileOutputStream out = new FileOutputStream(dst)) {
                            byte[] buf = new byte[65536];
                            int n;
                            while ((n = in.read(buf)) != -1) out.write(buf, 0, n);
                            out.getFD().sync();
                        }
                        final String outAbs = dst.getAbsolutePath();
                        a.runOnUiThread(() -> {
                            if (a.isFinishing() || a.isDestroyed()) return;
                            new AlertDialog.Builder(a)
                                .setTitle("诊断日志已导出")
                                .setMessage("已保存至指定目录:\n" + outAbs)
                                .setPositiveButton("确定", null)
                                .show();
                        });
                    } catch (Throwable t) {
                        final String msg = t.getMessage() == null ? "写入失败" : t.getMessage();
                        a.runOnUiThread(() -> {
                            if (a.isFinishing() || a.isDestroyed()) return;
                            new AlertDialog.Builder(a)
                                .setTitle("手动目录导出失败")
                                .setMessage(msg + "\n\n应用内备份路径:\n" + localZipPath)
                                .setPositiveButton("使用系统目录选择器", (dd, ww) -> exportEscapeHatchLogWithPicker(a, localZipPath))
                                .setNegativeButton("关闭", null)
                                .show();
                        });
                    }
                });
            })
            .setNegativeButton("取消", null)
            .show();
    }

    public static boolean declaresExternalStoragePermission(Context ctx) {
        if (ctx == null) return false;
        try {
            PackageInfo pi = ctx.getPackageManager().getPackageInfo(
                ctx.getPackageName(), PackageManager.GET_PERMISSIONS);
            if (pi == null || pi.requestedPermissions == null) return false;
            for (String p : pi.requestedPermissions) {
                if (PERM_MANAGE_STORAGE.equals(p)) return true;
            }
        } catch (Throwable t) {
            Log.w(TAG, "Failed checking declared storage permissions", t);
        }
        return false;
    }

    public static boolean hasExternalStoragePermission(Context ctx) {
        if (ctx == null) return false;
        if (Build.VERSION.SDK_INT >= 30) {
            return Environment.isExternalStorageManager();
        }
        if (Build.VERSION.SDK_INT >= 23) {
            return ctx.checkSelfPermission(PERM_READ_STORAGE) == PackageManager.PERMISSION_GRANTED;
        }
        return true;
    }

    public static boolean openExternalStoragePermissionSettings(final Activity a) {
        if (a == null || a.isFinishing() || a.isDestroyed()) return false;
        final String pkg = a.getPackageName();
        if (Build.VERSION.SDK_INT >= 30) {
            Intent[] intents = new Intent[]{
                new Intent("android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION", Uri.parse("package:" + pkg)),
                new Intent("android.settings.MANAGE_ALL_FILES_ACCESS_PERMISSION"),
                new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + pkg)),
            };
            for (Intent intent : intents) {
                try {
                    a.startActivity(intent);
                    return true;
                } catch (Throwable ignored) {}
            }
            return false;
        }
        if (Build.VERSION.SDK_INT >= 23) {
            if (!sLegacyStorageRequested || a.shouldShowRequestPermissionRationale(PERM_READ_STORAGE)) {
                sLegacyStorageRequested = true;
                try {
                    a.runOnUiThread(() -> {
                        if (!a.isFinishing() && !a.isDestroyed()) {
                            a.requestPermissions(new String[]{PERM_READ_STORAGE, PERM_WRITE_STORAGE}, REQ_STORAGE_PERM);
                        }
                    });
                    return true;
                } catch (Throwable ignored) {}
            }
            try {
                a.startActivity(new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + pkg)));
                return true;
            } catch (Throwable ignored) {}
            return false;
        }
        return true;
    }

    public static void onStoragePermissionGrantedFromBootstrap() {
        notifyStoragePermissionGranted();
    }

    private static void notifyStoragePermissionGranted() {
        try {
            nativeOnStoragePermissionGranted();
        } catch (UnsatisfiedLinkError ignored) {}
    }

    private static void installStoragePermissionWatcher(Activity a) {
        if (a == null || sStorageWatcherInstalled) return;
        Context appCtx = a.getApplicationContext();
        if (!(appCtx instanceof Application)) return;
        final Application app = (Application) appCtx;
        synchronized (ArkPlatformBridge.class) {
            if (sStorageWatcherInstalled) return;
            sStorageWatcherInstalled = true;
        }
        app.registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
            @Override
            public void onActivityResumed(Activity act) {
                if (hasExternalStoragePermission(act)) {
                    app.unregisterActivityLifecycleCallbacks(this);
                    sStorageWatcherInstalled = false;
                    notifyStoragePermissionGranted();
                }
            }

            @Override public void onActivityCreated(Activity act, Bundle b) {}
            @Override public void onActivityStarted(Activity act) {}
            @Override public void onActivityPaused(Activity act) {}
            @Override public void onActivityStopped(Activity act) {}
            @Override public void onActivitySaveInstanceState(Activity act, Bundle b) {}
            @Override public void onActivityDestroyed(Activity act) {}
        });
    }

    private static void maybePromptExternalStoragePermission(final Activity a) {
        if (a == null || !declaresExternalStoragePermission(a) || hasExternalStoragePermission(a)) return;
        installStoragePermissionWatcher(a);
        if (sStoragePermPrompted || "1".equals(System.getProperty("ark.storage_perm_prompted"))) return;
        sStoragePermPrompted = true;
        final boolean zh = Locale.getDefault().getLanguage().toLowerCase(Locale.ROOT).startsWith("zh");
        final String title = zh ? "需要文件读取权限" : "File Access Permission Required";
        final String message;
        if (Build.VERSION.SDK_INT >= 30) {
            message = zh
                ? "当前安装包需要「所有文件访问权限」才能读取外部存储目录。\n\n如 Android 13+ 提示受限制，请在应用信息右上角允许受限制的设置。"
                : "This package requires All files access to read external storage assets.";
        } else {
            message = zh
                ? "当前安装包需要「存储」读取权限才能读取外部存储目录。"
                : "This package requires Storage read permission to access external storage assets.";
        }
        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed() || hasExternalStoragePermission(a)) return;
            try {
                new AlertDialog.Builder(a)
                    .setTitle(title)
                    .setMessage(message)
                    .setCancelable(true)
                    .setPositiveButton(zh ? "前往授权" : "Grant Access", (d, w) ->
                        openExternalStoragePermissionSettings(a))
                    .setNegativeButton(zh ? "暂不" : "Later", null)
                    .show();
            } catch (Throwable t) {
                Log.w(TAG, "Failed showing storage permission prompt", t);
            }
        });
    }

    public static void consumeIncomingIntent(final Activity a) {
        if (a == null) return;
        try {
            Intent intent = a.getIntent();
            if (intent == null) return;
            String action = intent.getAction();
            if (!Intent.ACTION_VIEW.equals(action) && !Intent.ACTION_SEND.equals(action)) return;
            if (intent.getBooleanExtra("ark_intent_consumed", false)) return;

            Uri uri = null;
            if (Intent.ACTION_VIEW.equals(action)) {
                uri = intent.getData();
            } else if (Intent.ACTION_SEND.equals(action)) {
                uri = intent.getParcelableExtra(Intent.EXTRA_STREAM);
            }
            if (uri == null) return;
            intent.putExtra("ark_intent_consumed", true);

            final Uri finalUri = uri;
            IO.execute(() -> {
                try {
                    String name = queryDisplayName(a, finalUri);
                    if (name == null || name.isEmpty() || "picked_file.bin".equals(name)) {
                        String last = finalUri.getLastPathSegment();
                        if (last != null && !last.isEmpty()) name = new File(last).getName();
                    }
                    if (name == null) return;
                    String lower = name.toLowerCase(Locale.ROOT);
                    if (!lower.endsWith(".amod") && !lower.endsWith(".zip")) return;
                    validateSegment(name);
                    if (isBlockedExecutableName(name)) return;

                    File base = sBaseFilesDir != null ? sBaseFilesDir : new File(a.getFilesDir(), "ArkModLoader");
                    File importDir = new File(base, "import");
                    if (!importDir.isDirectory() && !importDir.mkdirs()) return;

                    File outFile = new File(importDir, name);
                    if (outFile.exists()) {
                        int dot = name.lastIndexOf('.');
                        String stem = dot > 0 ? name.substring(0, dot) : name;
                        String ext = dot > 0 ? name.substring(dot) : "";
                        outFile = new File(importDir, stem + "_" + System.currentTimeMillis() + ext);
                    }
                    streamUriToFile(a, finalUri, outFile);
                    try {
                        nativeOnExternalFileImported(outFile.getAbsolutePath());
                    } catch (UnsatisfiedLinkError ignored) {}
                    showToast("已接收 Mod 包到 import/: " + outFile.getName(), true);
                } catch (Throwable e) {
                    Log.w(TAG, "Failed importing incoming Intent archive", e);
                }
            });
        } catch (Throwable e) {
            Log.w(TAG, "consumeIncomingIntent error", e);
        }
    }

    private static void ensureWindowCallbackProxy() {
        Activity a = owner();
        if (a == null) return;
        a.runOnUiThread(() -> {
            if (a != owner() || a.isFinishing() || a.isDestroyed()) return;
            try {
                Window window = a.getWindow();
                if (window == null) return;
                final Window.Callback orig = window.getCallback();
                if (orig == null) return;
                Window priorWindow = sProxyWindow.get();
                Window.Callback priorProxy = sProxyCallback.get();
                if (priorWindow == window && orig == priorProxy) return;
                if (priorWindow != null && priorWindow != window && priorProxy != null &&
                    priorWindow.getCallback() == priorProxy) {
                    Window.Callback priorOriginal = sOriginalCallback.get();
                    if (priorOriginal != null) priorWindow.setCallback(priorOriginal);
                }
                Window.Callback proxy = (Window.Callback) Proxy.newProxyInstance(
                    Window.Callback.class.getClassLoader(),
                    new Class<?>[]{Window.Callback.class},
                    new InvocationHandler() {
                        @Override
                        public Object invoke(Object p, Method method, Object[] args) throws Throwable {
                            if (p != sProxyCallback.get() || a != owner()) {
                                return method.invoke(orig, args);
                            }
                            String name = method.getName();
                            if ("dispatchKeyEvent".equals(name) && args != null && args.length == 1 && args[0] instanceof KeyEvent) {
                                KeyEvent ev = (KeyEvent) args[0];
                                int code = ev.getKeyCode();
                                // Hardware volume/power keys ALWAYS bypass mod interception.
                                if (isProtectedSystemKey(code)) {
                                    return method.invoke(orig, args);
                                }
                                if (code == KeyEvent.KEYCODE_BACK && ArkWebViewBridge.hasOpenViews()) {
                                    if (ev.getAction() == KeyEvent.ACTION_UP) {
                                        ArkWebViewBridge.handleBackKey();
                                    }
                                    return Boolean.TRUE;
                                }
                                if (sKeyForwarding && !ArkWebViewBridge.hasOpenViews()) {
                                    int action = ev.getAction() == KeyEvent.ACTION_UP ? 1 :
                                                 (ev.getRepeatCount() > 0 ? 2 : 0);
                                    try {
                                        if (nativeOnKeyEvent(code, normalizeKeyName(code), action, ev.getMetaState())) {
                                            return Boolean.TRUE;
                                        }
                                    } catch (UnsatisfiedLinkError ignored) {}
                                }
                                if (code == KeyEvent.KEYCODE_BACK && sBlockBackKey && !ArkWebViewBridge.hasOpenViews()) {
                                    return Boolean.TRUE;
                                }
                                if (code != KeyEvent.KEYCODE_BACK && sBlockKeyboard && !ArkWebViewBridge.hasOpenViews()) {
                                    return Boolean.TRUE;
                                }
                            } else if ("dispatchTouchEvent".equals(name) &&
                                       args != null && args.length == 1 && args[0] instanceof MotionEvent) {
                                MotionEvent mev = (MotionEvent) args[0];
                                if (SystemClock.uptimeMillis() <= sEscapeHatchArmedUntilMs && !sEscapeHatchShowing) {
                                    observeEscapeHatchTouch(a, mev);
                                }
                                if (sBlockTouch && !ArkWebViewBridge.hasOpenViews()) {
                                    return Boolean.TRUE;
                                }
                            }
                            return method.invoke(orig, args);
                        }
                    });
                window.setCallback(proxy);
                sProxyWindow = new WeakReference<>(window);
                sProxyCallback = new WeakReference<>(proxy);
                sOriginalCallback = new WeakReference<>(orig);
            } catch (Exception e) {
                Log.w(TAG, "Failed to install Window.Callback proxy", e);
            }
        });
    }

    private static void validateSegment(String name) throws Exception {
        if (name == null || name.isEmpty() || name.length() > 180 || name.equals(".") || name.equals("..")) {
            throw new Exception("Unsafe path segment");
        }
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            if (c == '/' || c == '\\' || c == ':' || c == '\r' || c == '\n' || c == '\t' || c == '\0') {
                throw new Exception("Unsafe character in filename");
            }
        }
    }

    private static boolean isBlockedExecutableName(String name) {
        String lower = name.toLowerCase(Locale.ROOT);
        return lower.endsWith(".so") || lower.endsWith(".dex") || lower.endsWith(".apk") ||
               lower.endsWith(".jar") || lower.endsWith(".elf") || lower.endsWith(".sh") ||
               lower.endsWith(".exe") || lower.endsWith(".dll") || lower.endsWith(".oat");
    }

    private static boolean hasBlockedBinaryMagic(byte[] buf, int len) {
        if (len >= 4 && buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F') return true;
        if (len >= 4 && buf[0] == 'd' && buf[1] == 'e' && buf[2] == 'x' && buf[3] == '\n') return true;
        return false;
    }

    private static void extractZipSafe(File archive, File destination) throws Exception {
        String root = destination.getCanonicalPath() + File.separator;
        try (ZipInputStream in = new ZipInputStream(new BufferedInputStream(new FileInputStream(archive)))) {
            ZipEntry entry;
            byte[] buffer = new byte[65536];
            int entries = 0;
            while ((entry = in.getNextEntry()) != null) {
                if (++entries > MAX_ENTRIES) throw new Exception("Too many ZIP entries");
                String entryName = entry.getName();
                if (entryName == null || entryName.isEmpty()) continue;
                if (entryName.indexOf('\\') >= 0 || entryName.indexOf(':') >= 0 ||
                    entryName.indexOf('\0') >= 0 || entryName.startsWith("/")) {
                    throw new Exception("Unsafe ZIP entry path");
                }
                String trimmed = entryName.endsWith("/") ? entryName.substring(0, entryName.length() - 1) : entryName;
                String[] parts = trimmed.split("/", -1);
                if (parts.length > MAX_DEPTH) throw new Exception("ZIP directory depth exceeds limit");
                for (String p : parts) validateSegment(p);
                if (!entry.isDirectory() && isBlockedExecutableName(parts[parts.length - 1])) {
                    throw new Exception("Blocked executable payload in ZIP: " + entryName);
                }
                File target = new File(destination, entryName);
                if (!target.getCanonicalPath().startsWith(root)) {
                    throw new Exception("ZIP path escapes destination root");
                }
                if (entry.isDirectory()) {
                    if (!target.isDirectory() && !target.mkdirs()) throw new Exception("Failed to mkdir");
                    continue;
                }
                File parent = target.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
                    throw new Exception("Failed to mkdir parent");
                }
                if (target.exists()) throw new Exception("Duplicate ZIP entry: " + entryName);
                try (FileOutputStream out = new FileOutputStream(target)) {
                    int read;
                    boolean firstChunk = true;
                    while ((read = in.read(buffer)) != -1) {
                        if (firstChunk && read > 0) {
                            firstChunk = false;
                            if (hasBlockedBinaryMagic(buffer, read)) {
                                throw new Exception("Blocked ELF/DEX binary payload: " + entryName);
                            }
                        }
                        out.write(buffer, 0, read);
                    }
                    out.getFD().sync();
                } catch (Exception e) {
                    target.delete();
                    throw e;
                }
            }
        }
    }

    private static void copyDocumentTree(Activity a, Uri tree, String docId, File dst, int[] count, int depth)
            throws Exception {
        if (depth > MAX_DEPTH) throw new Exception("Directory depth exceeds limit");
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, docId);
        String[] cols = {
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE
        };
        try (Cursor c = a.getContentResolver().query(children, cols, null, null, null)) {
            if (c == null) throw new Exception("Failed to query document tree");
            while (c.moveToNext()) {
                if (++count[0] > MAX_ENTRIES) throw new Exception("Document tree entry limit exceeded");
                String name = c.getString(1);
                validateSegment(name);
                File target = new File(dst, name);
                if (target.exists() || !target.getCanonicalFile().getParentFile().equals(dst.getCanonicalFile())) {
                    throw new Exception("Duplicate or escaping document entry");
                }
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))) {
                    if (!target.mkdir()) throw new Exception("Failed to create staged subdir");
                    copyDocumentTree(a, tree, c.getString(0), target, count, depth + 1);
                    continue;
                }
                if (isBlockedExecutableName(name)) {
                    throw new Exception("Blocked executable file: " + name);
                }
                Uri fileUri = DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0));
                streamUriToFile(a, fileUri, target);
            }
        }
    }

    private static void streamUriToFile(Activity a, Uri uri, File target) throws Exception {
        try (InputStream in = a.getContentResolver().openInputStream(uri);
             FileOutputStream out = new FileOutputStream(target)) {
            if (in == null) throw new Exception("Cannot open input stream");
            byte[] buf = new byte[65536];
            int read;
            boolean firstChunk = true;
            while ((read = in.read(buf)) != -1) {
                if (firstChunk && read > 0) {
                    firstChunk = false;
                    if (hasBlockedBinaryMagic(buf, read)) {
                        throw new Exception("Blocked ELF/DEX binary payload");
                    }
                }
                out.write(buf, 0, read);
            }
            out.getFD().sync();
        } catch (Exception e) {
            target.delete();
            throw e;
        }
    }

    private static void streamFileToUri(Activity a, File src, Uri dstUri) throws Exception {
        try (FileInputStream in = new FileInputStream(src);
             OutputStream out = a.getContentResolver().openOutputStream(dstUri, "w")) {
            if (out == null) throw new Exception("Cannot open output stream for selected directory");
            byte[] buf = new byte[65536];
            int read;
            while ((read = in.read(buf)) != -1) {
                out.write(buf, 0, read);
            }
            out.flush();
        }
    }

    private static String formatExportedTreeLocation(String treeDocId, String displayName, Uri docUri) {
        if (treeDocId != null && !treeDocId.isEmpty()) {
            String rel = treeDocId;
            int colon = rel.indexOf(':');
            if (colon >= 0) {
                String vol = rel.substring(0, colon);
                String path = rel.substring(colon + 1);
                if ("primary".equalsIgnoreCase(vol)) {
                    rel = path.isEmpty() ? "/storage/emulated/0" : ("/storage/emulated/0/" + path);
                } else {
                    rel = path.isEmpty() ? vol : (vol + "/" + path);
                }
            }
            if (!rel.endsWith("/")) rel = rel + "/";
            return rel + displayName;
        }
        return docUri != null ? docUri.toString() : displayName;
    }

    private static String queryDisplayName(Activity a, Uri uri) {
        try (Cursor c = a.getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                String name = c.getString(0);
                if (name != null && !name.isEmpty()) return name;
            }
        } catch (Exception ignored) {}
        return "picked_file.bin";
    }

    private static boolean isSymlink(File f) {
        try {
            File abs = f.getAbsoluteFile();
            File parent = abs.getParentFile();
            File norm = parent == null ? abs : new File(parent.getCanonicalFile(), abs.getName());
            return !norm.getCanonicalFile().equals(norm);
        } catch (Exception e) {
            return true;
        }
    }

    private static void deleteTreeSafe(File file, File root) throws Exception {
        String rootPrefix = root.getCanonicalPath() + File.separator;
        if (file.isDirectory() && !isSymlink(file)) {
            File[] kids = file.listFiles();
            if (kids != null) {
                for (File child : kids) {
                    File canon = child.getCanonicalFile();
                    if (!canon.getPath().startsWith(rootPrefix)) {
                        throw new Exception("Unsafe staging path");
                    }
                    deleteTreeSafe(canon, root);
                }
            }
        }
        file.delete();
    }

    public static final class PickerFragment extends Fragment {
        public PickerFragment() {}

        @Override
        public void onCreate(Bundle savedInstanceState) {
            super.onCreate(savedInstanceState);
            if (savedInstanceState == null) {
                Bundle args = getArguments();
                String mode = args != null ? args.getString("mode", "") : "";
                if ("export_tree".equals(mode)) {
                    String mime = args.getString("mime", "application/octet-stream");
                    String fileName = args.getString("fileName", "ark_export.dat");
                    Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
                    intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                        | Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                        | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
                    try {
                        startActivityForResult(intent, REQ_EXPORT_TO_TREE);
                        return;
                    } catch (Exception treeErr) {
                        Intent createIntent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
                        createIntent.addCategory(Intent.CATEGORY_OPENABLE);
                        createIntent.setType(mime == null || mime.isEmpty() ? "*/*" : mime);
                        createIntent.putExtra(Intent.EXTRA_TITLE, fileName);
                        createIntent.addFlags(Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
                        try {
                            startActivityForResult(createIntent, REQ_CREATE_DOC);
                            return;
                        } catch (Exception createErr) {
                            ExportCallback cb = sActiveExportCallback;
                            sActiveExportCallback = null;
                            PICKER_BUSY.set(false);
                            if (cb != null) {
                                cb.onComplete(false, "", "Failed to launch SAF export picker: " + createErr.getMessage());
                            }
                            getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
                            return;
                        }
                    }
                }
                boolean isDir = args != null && args.getBoolean("isDir", true);
                String mime = args != null ? args.getString("mime", "*/*") : "*/*";
                Intent intent = new Intent(isDir ? Intent.ACTION_OPEN_DOCUMENT_TREE : Intent.ACTION_OPEN_DOCUMENT);
                intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                if (!isDir) {
                    intent.addCategory(Intent.CATEGORY_OPENABLE);
                    intent.setType(mime == null ? "*/*" : mime);
                }
                try {
                    startActivityForResult(intent, isDir ? REQ_PICK_TREE : REQ_PICK_FILE);
                } catch (Exception e) {
                    long reqId = args != null ? args.getLong("reqId", 0) : 0;
                    PICKER_BUSY.set(false);
                    safePickerCallback(reqId, 0, "", "Failed to launch SAF picker: " + e.getMessage());
                    getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
                }
            }
        }

        @Override
        public void onActivityResult(int requestCode, int resultCode, Intent data) {
            super.onActivityResult(requestCode, resultCode, data);
            if (requestCode == REQ_EXPORT_TO_TREE || requestCode == REQ_CREATE_DOC) {
                Bundle args = getArguments();
                final String srcPath = args != null ? args.getString("srcPath", "") : "";
                final String fileName = args != null ? args.getString("fileName", "ark_export.dat") : "ark_export.dat";
                final String mime = args != null ? args.getString("mime", "application/octet-stream") : "application/octet-stream";
                final ExportCallback cb = sActiveExportCallback;
                sActiveExportCallback = null;

                if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) {
                    PICKER_BUSY.set(false);
                    if (cb != null) cb.onComplete(false, "", "Cancelled");
                    getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
                    return;
                }

                final Uri uri = data.getData();
                final Activity act = getActivity();
                final boolean isTree = (requestCode == REQ_EXPORT_TO_TREE);
                IO.execute(() -> {
                    try {
                        if (act == null) throw new Exception("Activity unavailable");
                        File srcFile = new File(srcPath);
                        if (!srcFile.isFile()) throw new Exception("Source file disappeared before export");
                        if (isTree) {
                            try {
                                act.getContentResolver().takePersistableUriPermission(
                                    uri, Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
                            } catch (Throwable ignored) {}
                            String treeDocId = DocumentsContract.getTreeDocumentId(uri);
                            Uri parentDocUri = DocumentsContract.buildDocumentUriUsingTree(uri, treeDocId);
                            Uri created = DocumentsContract.createDocument(
                                act.getContentResolver(), parentDocUri, mime, fileName);
                            if (created == null) {
                                throw new Exception("Failed to create file in selected directory");
                            }
                            streamFileToUri(act, srcFile, created);
                            String actualName = queryDisplayName(act, created);
                            if (actualName == null || actualName.isEmpty() || "picked_file.bin".equals(actualName)) {
                                actualName = fileName;
                            }
                            String loc = formatExportedTreeLocation(treeDocId, actualName, created);
                            if (cb != null) cb.onComplete(true, loc, "");
                        } else {
                            streamFileToUri(act, srcFile, uri);
                            String actualName = queryDisplayName(act, uri);
                            String loc = (actualName != null && !actualName.isEmpty() && !"picked_file.bin".equals(actualName))
                                ? actualName : uri.toString();
                            if (cb != null) cb.onComplete(true, loc, "");
                        }
                    } catch (Throwable e) {
                        if (cb != null) {
                            cb.onComplete(false, "", e.getMessage() == null ? "Export failed" : e.getMessage());
                        }
                    } finally {
                        PICKER_BUSY.set(false);
                    }
                });
                getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
                return;
            }
            if (requestCode != REQ_PICK_TREE && requestCode != REQ_PICK_FILE) return;
            Bundle args = getArguments();
            final long reqId = args != null ? args.getLong("reqId", 0) : 0;
            final boolean isDir = (requestCode == REQ_PICK_TREE);

            if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) {
                PICKER_BUSY.set(false);
                safePickerCallback(reqId, 0, "", "Cancelled");
                getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
                return;
            }

            final Uri uri = data.getData();
            final Activity act = getActivity();
            IO.execute(() -> {
                File stage = null;
                try {
                    if (act == null || sStagingRoot == null) throw new Exception("Platform bridge not initialized");
                    if (!sStagingRoot.isDirectory() && !sStagingRoot.mkdirs()) {
                        throw new Exception("Failed to create staging root");
                    }
                    stage = new File(sStagingRoot, "tmp_" + UUID.randomUUID());
                    if (!stage.mkdir()) throw new Exception("Failed to create staging folder");
                    if (isDir) {
                        copyDocumentTree(act, uri, DocumentsContract.getTreeDocumentId(uri), stage, new int[1], 0);
                        safePickerCallback(reqId, 1, stage.getAbsolutePath(), "");
                    } else {
                        String name = queryDisplayName(act, uri);
                        validateSegment(name);
                        if (isBlockedExecutableName(name)) throw new Exception("Blocked executable file: " + name);
                        File outFile = new File(stage, name);
                        streamUriToFile(act, uri, outFile);
                        safePickerCallback(reqId, 1, outFile.getAbsolutePath(), "");
                    }
                } catch (Exception e) {
                    if (stage != null && sStagingRoot != null) {
                        try { deleteTreeSafe(stage, sStagingRoot); } catch (Exception ignored) {}
                    }
                    safePickerCallback(reqId, 0, "", e.getMessage() == null ? "Import failed" : e.getMessage());
                } finally {
                    PICKER_BUSY.set(false);
                }
            });
            getFragmentManager().beginTransaction().remove(this).commitAllowingStateLoss();
        }
    }
}
