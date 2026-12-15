package org.arkmodloader.bridge;

import android.app.Activity;
import android.content.Context;
import android.content.res.AssetManager;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.inputmethod.InputMethodManager;
import android.webkit.ConsoleMessage;
import android.webkit.JavascriptInterface;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CopyOnWriteArrayList;

/**
 * Sandboxed offline Android WebView host packaged alongside ArkPlatformBridge
 * into classesN.dex with zero AndroidManifest.xml modifications.
 */
public final class ArkWebViewBridge {
    private static final String TAG = "ArkWebViewBridge";
    private static final String VIRTUAL_HOST = "ark-mod.invalid";
    private static final int MODE_MODAL = 0;
    private static final int MODE_FULLSCREEN = 1;
    private static final int MODE_PANEL = 2;
    private static final int MODE_SCENE = 3;
    private static final int MODE_HYBRID_SCENE = 4;
    private static final int MAX_APK_MEDIA_BYTES = 16 * 1024 * 1024;

    private static final Handler MAIN_HANDLER = new Handler(Looper.getMainLooper());
    private static final ConcurrentHashMap<Long, ViewSlot> sViews = new ConcurrentHashMap<>();
    private static final CopyOnWriteArrayList<Long> sOrder = new CopyOnWriteArrayList<>();

    private static final class ViewSlot {
        final long handle;
        final String ownerModId;
        final String entryUrl;
        final String bootstrapJs;
        final boolean closeOnBack;
        final boolean transparent;
        FrameLayout scrim;
        WebView webView;
        boolean revealed;

        ViewSlot(long handle, String ownerModId, String entryUrl, String bootstrapJs,
                 boolean closeOnBack, boolean transparent) {
            this.handle = handle;
            this.ownerModId = ownerModId;
            this.entryUrl = entryUrl;
            this.bootstrapJs = bootstrapJs;
            this.closeOnBack = closeOnBack;
            this.transparent = transparent;
        }
    }

    private static native Object[] nativeResolveAsset(long handle, String url);
    private static native void nativeOnWebMessage(long handle, String rawJson);
    private static native void nativeOnClosed(long handle, String reason);
    private static native void nativeOnBackPressed(long handle);
    private static native void nativeOnRenderProcessGone(long handle, boolean didCrash);

    private ArkWebViewBridge() {}

    public static boolean hasOpenViews() {
        return !sOrder.isEmpty();
    }

    public static boolean handleBackKey() {
        int size = sOrder.size();
        if (size <= 0) return false;
        Long topHandle = sOrder.get(size - 1);
        if (topHandle == null) return false;
        try {
            nativeOnBackPressed(topHandle);
        } catch (UnsatisfiedLinkError ignored) {}
        return true;
    }

    public static boolean open(final long handle,
                               final String ownerModId,
                               final String rawEntryUrl,
                               final String title,
                               final String bootstrapJs,
                               final int mode,
                               final float widthRatio,
                               final float heightRatio,
                               final boolean transparent,
                               final boolean backdropDismiss,
                               final boolean closeOnBack) {
        final Activity a = ArkPlatformBridge.currentActivity();
        if (a == null || a.isFinishing() || a.isDestroyed()) {
            return false;
        }
        final String entryUrl = toAndroidVirtualUrl(rawEntryUrl, ownerModId);
        final ViewSlot slot = new ViewSlot(handle, ownerModId == null ? "" : ownerModId,
                entryUrl, bootstrapJs == null ? "" : bootstrapJs, closeOnBack, transparent);
        sViews.put(handle, slot);
        sOrder.remove(handle);
        sOrder.add(handle);

        a.runOnUiThread(() -> {
            if (a.isFinishing() || a.isDestroyed()) {
                cleanupSlot(handle, "activity_destroyed", false);
                return;
            }
            try {
                ViewGroup root = (ViewGroup) a.findViewById(android.R.id.content);
                if (root == null) {
                    cleanupSlot(handle, "missing_content_view", false);
                    return;
                }

                FrameLayout scrim = new FrameLayout(a);
                // Keep the previous page painted while this page loads. The scrim
                // still consumes touches, so the parent cannot open another page.
                scrim.setAlpha(0f);
                scrim.setLayoutParams(new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.MATCH_PARENT));

                final boolean isCard = (mode == MODE_MODAL || mode == MODE_PANEL);
                if (transparent && !isCard) {
                    scrim.setBackgroundColor(Color.TRANSPARENT);
                } else if (isCard) {
                    scrim.setBackgroundColor(Color.argb(156, 10, 8, 20));
                } else {
                    scrim.setBackgroundColor(Color.rgb(14, 12, 24));
                }

                // Consume background touches on modal/fullscreen/scene surfaces so underlying Cocos UI does not fire.
                // Only MODE_HYBRID_SCENE with transparent=true lets touches pass through to Cocos underneath.
                scrim.setClickable(isCard || mode == MODE_FULLSCREEN || mode == MODE_SCENE || !transparent);
                scrim.setFocusable(true);
                scrim.setFocusableInTouchMode(true);
                if (backdropDismiss && isCard) {
                    scrim.setOnClickListener(v -> closeInternal(handle, "backdrop_dismiss", true));
                }

                WebView webView = new WebView(a);
                configureWebViewSettings(webView.getSettings());
                webView.setOverScrollMode(View.OVER_SCROLL_NEVER);
                webView.setHorizontalScrollBarEnabled(false);
                webView.setVerticalScrollBarEnabled(true);
                final int solidBg = isCard ? Color.rgb(58, 41, 74) : Color.rgb(18, 16, 30);
                webView.setBackgroundColor(transparent ? Color.TRANSPARENT : solidBg);
                webView.setAlpha(0f);

                webView.addJavascriptInterface(new Object() {
                    @JavascriptInterface
                    public void postMessage(final String json) {
                        if (json == null || json.isEmpty()) return;
                        if (json.contains("\"type\":\"ready\"") || json.contains("\"type\": \"ready\"")) {
                            MAIN_HANDLER.post(() -> revealSlot(slot));
                        }
                        try {
                            nativeOnWebMessage(handle, json);
                        } catch (UnsatisfiedLinkError ignored) {}
                    }
                }, "_arkNativeBridge");

                webView.setWebChromeClient(new WebChromeClient() {
                    @Override
                    public boolean onConsoleMessage(ConsoleMessage cm) {
                        if (cm != null && cm.messageLevel() == ConsoleMessage.MessageLevel.ERROR) {
                            Log.w(TAG, "[" + slot.ownerModId + "] JS: " + cm.message());
                        }
                        return true;
                    }
                });

                webView.setWebViewClient(new WebViewClient() {
                    @Override
                    public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                        // Strict offline lock: reject all external navigations and custom schemes.
                        return true;
                    }

                    @Override
                    @SuppressWarnings("deprecation")
                    public boolean shouldOverrideUrlLoading(WebView view, String url) {
                        return true;
                    }

                    @Override
                    public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
                        Uri uri = request != null ? request.getUrl() : null;
                        String url = uri != null ? uri.toString() : "";
                        return interceptOfflineRequest(slot, url);
                    }

                    @Override
                    public void onPageStarted(WebView view, String url, android.graphics.Bitmap favicon) {
                        injectBootstrap(view, slot.bootstrapJs);
                    }

                    @Override
                    public void onPageFinished(WebView view, String url) {
                        injectBootstrap(view, slot.bootstrapJs);
                        MAIN_HANDLER.postDelayed(() -> revealSlot(slot), 350L);
                    }

                    @Override
                    public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
                        final boolean crashed = Build.VERSION.SDK_INT >= 26 && detail != null && detail.didCrash();
                        Log.w(TAG, "WebView render process gone for mod=" + slot.ownerModId + " crashed=" + crashed);
                        detachSlotUi(slot);
                        sViews.remove(handle);
                        sOrder.remove(handle);
                        restoreImmersiveIfEmpty(a);
                        try {
                            nativeOnRenderProcessGone(handle, crashed);
                        } catch (UnsatisfiedLinkError ignored) {}
                        return true; // Returning true keeps the host game process alive!
                    }
                });

                FrameLayout.LayoutParams lp;
                if (isCard) {
                    int rootW = root.getWidth();
                    int rootH = root.getHeight();
                    if (rootW <= 1 || rootH <= 1) {
                        rootW = a.getResources().getDisplayMetrics().widthPixels;
                        rootH = a.getResources().getDisplayMetrics().heightPixels;
                    }
                    int cardW = Math.max(240, Math.round(rootW * Math.max(0.25f, Math.min(1.0f, widthRatio))));
                    int cardH = Math.max(180, Math.round(rootH * Math.max(0.25f, Math.min(1.0f, heightRatio))));
                    lp = new FrameLayout.LayoutParams(cardW, cardH, Gravity.CENTER);

                    FrameLayout cardShell = new FrameLayout(a);
                    float density = a.getResources().getDisplayMetrics().density;
                    GradientDrawable bg = new GradientDrawable();
                    bg.setColor(transparent ? Color.TRANSPARENT : Color.rgb(58, 41, 74));
                    bg.setCornerRadius(12f * density);
                    if (!transparent) {
                        bg.setStroke(Math.max(1, Math.round(1f * density)), Color.argb(170, 112, 86, 138));
                    }
                    cardShell.setBackground(bg);
                    cardShell.setClipToOutline(!transparent);
                    cardShell.setElevation(transparent ? 0f : (16f * density));
                    cardShell.addView(webView, new FrameLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT,
                            ViewGroup.LayoutParams.MATCH_PARENT));
                    scrim.addView(cardShell, lp);
                } else {
                    lp = new FrameLayout.LayoutParams(
                            ViewGroup.LayoutParams.MATCH_PARENT,
                            ViewGroup.LayoutParams.MATCH_PARENT);
                    scrim.addView(webView, lp);
                }

                slot.scrim = scrim;
                slot.webView = webView;
                root.addView(scrim);
                webView.loadUrl(slot.entryUrl);
                // onPageFinished/ready reveal the whole surface together. Allow
                // slow devices enough time to avoid flashing an empty card.
                MAIN_HANDLER.postDelayed(() -> revealSlot(slot), 5000L);
            } catch (Throwable t) {
                Log.e(TAG, "Failed creating Android WebView", t);
                cleanupSlot(handle, "webview_init_failed", true);
            }
        });
        return true;
    }

    public static void close(final long handle) {
        closeInternal(handle, "closed", false);
    }

    public static void setVisible(final long handle, final boolean visible) {
        final ViewSlot slot = sViews.get(handle);
        if (slot == null) return;
        MAIN_HANDLER.post(() -> {
            if (slot.scrim != null) {
                slot.scrim.setVisibility(visible ? View.VISIBLE : View.GONE);
            }
            if (!visible) {
                Activity a = ArkPlatformBridge.currentActivity();
                if (a != null) {
                    hideSoftKeyboard(a, slot.webView);
                    restoreImmersive(a);
                }
            }
        });
    }

    public static void setPaused(final long handle, final boolean paused) {
        final ViewSlot slot = sViews.get(handle);
        if (slot == null) return;
        MAIN_HANDLER.post(() -> {
            if (slot.webView == null) return;
            try {
                if (paused) {
                    slot.webView.onPause();
                } else {
                    slot.webView.onResume();
                }
            } catch (Throwable ignored) {}
        });
    }

    public static void evalJs(final long handle, final String jsCode) {
        if (jsCode == null || jsCode.isEmpty()) return;
        final ViewSlot slot = sViews.get(handle);
        if (slot == null) return;
        MAIN_HANDLER.post(() -> {
            if (slot.webView != null) {
                try {
                    slot.webView.evaluateJavascript(jsCode, null);
                } catch (Throwable ignored) {}
            }
        });
    }

    public static void reload(final long handle) {
        final ViewSlot slot = sViews.get(handle);
        if (slot == null) return;
        MAIN_HANDLER.post(() -> {
            if (slot.webView != null) {
                try {
                    slot.webView.loadUrl(slot.entryUrl);
                } catch (Throwable ignored) {}
            }
        });
    }

    private static byte[] readConfinedFileBytes(final File root, final String cleanRel) {
        if (root == null) return null;
        try {
            File cand = new File(root, cleanRel);
            if (!cand.isFile() || !cand.canRead()) return null;
            String rootCanon = root.getCanonicalPath();
            String candCanon = cand.getCanonicalPath();
            String prefix = rootCanon.endsWith(File.separator) ? rootCanon : (rootCanon + File.separator);
            if (!candCanon.startsWith(prefix)) return null;
            long len = cand.length();
            if (len <= 0 || len > MAX_APK_MEDIA_BYTES) return null;
            try (InputStream in = new FileInputStream(cand);
                 ByteArrayOutputStream out = new ByteArrayOutputStream((int) Math.min(len, 65536L))) {
                byte[] buf = new byte[32768];
                int n;
                int total = 0;
                while ((n = in.read(buf)) != -1) {
                    total += n;
                    if (total > MAX_APK_MEDIA_BYTES) return null;
                    out.write(buf, 0, n);
                }
                return out.toByteArray();
            }
        } catch (Throwable ignored) {
            return null;
        }
    }

    public static byte[] readApkAssetBytes(final String relPath) {
        Activity a = ArkPlatformBridge.currentActivity();
        if (a == null || relPath == null || relPath.isEmpty()) return null;
        String clean = relPath.replace('\\', '/');
        while (clean.startsWith("/")) clean = clean.substring(1);
        if (clean.contains("..") || clean.indexOf('\0') >= 0) return null;

        // Probe Arcaea 7.x extracted content bundle roots (cb/active) before APK assets
        try {
            File filesDir = a.getFilesDir();
            if (filesDir != null) {
                byte[] b = readConfinedFileBytes(new File(filesDir, "cb/active"), clean);
                if (b != null) return b;
                b = readConfinedFileBytes(new File(filesDir, "cb"), clean);
                if (b != null) return b;
                b = readConfinedFileBytes(filesDir, clean);
                if (b != null) return b;
            }
            File extFilesDir = a.getExternalFilesDir(null);
            if (extFilesDir != null) {
                byte[] b = readConfinedFileBytes(new File(extFilesDir, "cb/active"), clean);
                if (b != null) return b;
                b = readConfinedFileBytes(extFilesDir, clean);
                if (b != null) return b;
            }
        } catch (Throwable ignored) {}

        try {
            AssetManager am = a.getAssets();
            try (InputStream in = am.open(clean);
                 ByteArrayOutputStream out = new ByteArrayOutputStream()) {
                byte[] buf = new byte[32768];
                int n;
                int total = 0;
                while ((n = in.read(buf)) != -1) {
                    total += n;
                    if (total > MAX_APK_MEDIA_BYTES) return null;
                    out.write(buf, 0, n);
                }
                return out.toByteArray();
            }
        } catch (Throwable ignored) {
            return null;
        }
    }

    private static void closeInternal(final long handle, final String reason, final boolean notifyNative) {
        MAIN_HANDLER.post(() -> cleanupSlot(handle, reason, notifyNative));
    }

    private static void cleanupSlot(final long handle, final String reason, final boolean notifyNative) {
        ViewSlot slot = sViews.remove(handle);
        sOrder.remove(handle);
        Activity a = ArkPlatformBridge.currentActivity();
        if (slot != null) {
            if (a != null) hideSoftKeyboard(a, slot.webView);
            detachSlotUi(slot);
        }
        if (a != null) restoreImmersiveIfEmpty(a);
        if (notifyNative) {
            try {
                nativeOnClosed(handle, reason == null ? "closed" : reason);
            } catch (UnsatisfiedLinkError ignored) {}
        }
    }

    private static void detachSlotUi(ViewSlot slot) {
        try {
            if (slot.webView != null) {
                slot.webView.stopLoading();
                slot.webView.removeJavascriptInterface("_arkNativeBridge");
                slot.webView.loadUrl("about:blank");
                slot.webView.clearHistory();
                slot.webView.removeAllViews();
                if (slot.webView.getParent() instanceof ViewGroup) {
                    ((ViewGroup) slot.webView.getParent()).removeView(slot.webView);
                }
                slot.webView.destroy();
                slot.webView = null;
            }
            if (slot.scrim != null) {
                if (slot.scrim.getParent() instanceof ViewGroup) {
                    ((ViewGroup) slot.scrim.getParent()).removeView(slot.scrim);
                }
                slot.scrim = null;
            }
        } catch (Throwable ignored) {}
    }

    private static void revealSlot(ViewSlot slot) {
        if (slot == null || sViews.get(slot.handle) != slot || slot.revealed || slot.webView == null) return;
        slot.revealed = true;
        final WebView wv = slot.webView;
        wv.setAlpha(1f);
        if (slot.scrim != null) slot.scrim.setAlpha(1f);
        wv.invalidate();
        // Notify JS only after Chromium commits the first visible frame AND Android's
        // HardwareRenderer has presented the revealed WebView layer on screen so CSS entry
        // curtains never animate invisibly on fast 2nd+ opens.
        final Runnable emitRevealed = () -> {
            if (sViews.get(slot.handle) != slot || slot.webView == null) return;
            try {
                slot.webView.evaluateJavascript(
                        "window.__arkWebReceive && window.__arkWebReceive({type:'event',event:'ark:revealed',payload:{}});",
                        null);
            } catch (Throwable ignored) {}
        };
        final Runnable scheduleRevealedAfterDisplay = () -> {
            if (sViews.get(slot.handle) != slot || slot.webView == null) return;
            wv.postOnAnimation(() -> MAIN_HANDLER.postDelayed(emitRevealed, 55L));
        };
        if (Build.VERSION.SDK_INT >= 23) {
            final java.util.concurrent.atomic.AtomicBoolean fired =
                    new java.util.concurrent.atomic.AtomicBoolean(false);
            try {
                wv.postVisualStateCallback(slot.handle, new WebView.VisualStateCallback() {
                    @Override
                    public void onComplete(long requestId) {
                        if (fired.compareAndSet(false, true)) {
                            MAIN_HANDLER.post(scheduleRevealedAfterDisplay);
                        }
                    }
                });
                MAIN_HANDLER.postDelayed(() -> {
                    if (fired.compareAndSet(false, true)) {
                        scheduleRevealedAfterDisplay.run();
                    }
                }, 180L);
            } catch (Throwable ignored) {
                MAIN_HANDLER.postDelayed(scheduleRevealedAfterDisplay, 40L);
            }
        } else {
            MAIN_HANDLER.postDelayed(scheduleRevealedAfterDisplay, 40L);
        }
    }

    private static void injectBootstrap(WebView view, String bootstrapJs) {
        if (view != null && bootstrapJs != null && !bootstrapJs.isEmpty()) {
            try {
                view.evaluateJavascript(bootstrapJs, null);
            } catch (Throwable ignored) {}
        }
    }

    @SuppressWarnings("deprecation")
    private static void configureWebViewSettings(WebSettings s) {
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(false);
        s.setDatabaseEnabled(false);
        s.setAllowFileAccess(false);
        s.setAllowContentAccess(false);
        s.setAllowFileAccessFromFileURLs(false);
        s.setAllowUniversalAccessFromFileURLs(false);
        s.setGeolocationEnabled(false);
        s.setSupportMultipleWindows(false);
        s.setJavaScriptCanOpenWindowsAutomatically(false);
        s.setCacheMode(WebSettings.LOAD_NO_CACHE);
        s.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        s.setUseWideViewPort(true);
        s.setLoadWithOverviewMode(true);
        s.setSupportZoom(false);
        s.setBuiltInZoomControls(false);
        s.setDisplayZoomControls(false);
        s.setMediaPlaybackRequiresUserGesture(false);
        if (Build.VERSION.SDK_INT >= 26) {
            s.setSafeBrowsingEnabled(false);
        }
    }

    private static String toAndroidVirtualUrl(String rawEntryUrl, String ownerModId) {
        if (rawEntryUrl != null && rawEntryUrl.startsWith("ark-mod://")) {
            return "https://" + VIRTUAL_HOST + "/" + rawEntryUrl.substring("ark-mod://".length());
        }
        String mod = (ownerModId == null || ownerModId.isEmpty()) ? "unknown" : ownerModId;
        return "https://" + VIRTUAL_HOST + "/" + mod + "/index.html";
    }

    private static WebResourceResponse interceptOfflineRequest(ViewSlot slot, String url) {
        if (url == null || url.isEmpty()) {
            return forbiddenResponse("Blocked empty URL");
        }
        Uri parsed = Uri.parse(url);
        String scheme = parsed.getScheme() == null ? "" : parsed.getScheme().toLowerCase();
        String host = parsed.getHost() == null ? "" : parsed.getHost().toLowerCase();
        final boolean allowedVirtual =
                ("https".equals(scheme) && VIRTUAL_HOST.equals(host)) || "ark-mod".equals(scheme);
        if (!allowedVirtual) {
            return forbiddenResponse("Offline sandbox blocked external URL");
        }

        try {
            Object[] res = nativeResolveAsset(slot.handle, url);
            if (res == null || res.length < 4) {
                return forbiddenResponse("Asset resolver unavailable");
            }
            int code = (res[0] instanceof Integer) ? (Integer) res[0] : 403;
            String mimeFull = (res[1] instanceof String) ? (String) res[1] : "text/plain; charset=utf-8";
            String csp = (res[2] instanceof String) ? (String) res[2] : "";
            byte[] body = (res[3] instanceof byte[]) ? (byte[]) res[3] : new byte[0];

            String mime = mimeFull;
            String encoding = "utf-8";
            int semi = mimeFull.indexOf(';');
            if (semi >= 0) {
                mime = mimeFull.substring(0, semi).trim();
            }
            if (mime.startsWith("image/") || mime.startsWith("font/") || mime.equals("application/octet-stream")) {
                encoding = null;
            }
            Map<String, String> headers = new HashMap<>();
            if (!csp.isEmpty()) headers.put("Content-Security-Policy", csp);
            headers.put("Cache-Control", "no-store");
            headers.put("X-Content-Type-Options", "nosniff");
            headers.put("X-Frame-Options", "DENY");
            String reason = code == 200 ? "OK" : (code == 404 ? "Not Found" : "Forbidden");
            return new WebResourceResponse(mime, encoding, code, reason, headers, new ByteArrayInputStream(body));
        } catch (Throwable t) {
            Log.w(TAG, "Asset intercept failure", t);
            return forbiddenResponse("Asset intercept failed");
        }
    }

    private static WebResourceResponse forbiddenResponse(String msg) {
        Map<String, String> headers = new HashMap<>();
        headers.put("Content-Security-Policy", "default-src 'none';");
        headers.put("Cache-Control", "no-store");
        byte[] bytes = msg.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        return new WebResourceResponse("text/plain", "utf-8", 403, "Forbidden", headers, new ByteArrayInputStream(bytes));
    }

    private static void hideSoftKeyboard(Activity a, View target) {
        try {
            InputMethodManager imm = (InputMethodManager) a.getSystemService(Context.INPUT_METHOD_SERVICE);
            View tokenView = target != null ? target : a.getCurrentFocus();
            if (tokenView == null && a.getWindow() != null) {
                tokenView = a.getWindow().getDecorView();
            }
            if (imm != null && tokenView != null) {
                imm.hideSoftInputFromWindow(tokenView.getWindowToken(), 0);
            }
        } catch (Throwable ignored) {}
    }

    private static void restoreImmersiveIfEmpty(Activity a) {
        if (sOrder.isEmpty()) {
            restoreImmersive(a);
        }
    }

    @SuppressWarnings("deprecation")
    private static void restoreImmersive(Activity a) {
        try {
            Window w = a.getWindow();
            if (w == null) return;
            View decor = w.getDecorView();
            if (decor == null) return;
            if (Build.VERSION.SDK_INT >= 30) {
                WindowInsetsController c = w.getInsetsController();
                if (c != null) {
                    c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                    c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                }
            } else {
                decor.setSystemUiVisibility(
                        View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_FULLSCREEN);
            }
        } catch (Throwable ignored) {}
    }
}
