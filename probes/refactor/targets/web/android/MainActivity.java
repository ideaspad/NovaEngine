package org.novaengine.rfport04;

import android.app.Activity;
import android.content.pm.PackageInfo;
import android.graphics.Bitmap;
import android.graphics.Rect;
import android.net.Uri;
import android.os.Bundle;
import android.os.Message;
import android.os.Process;
import android.os.SystemClock;
import android.view.View;
import android.view.WindowManager;
import android.webkit.GeolocationPermissions;
import android.webkit.PermissionRequest;
import android.webkit.ServiceWorkerClient;
import android.webkit.ServiceWorkerController;
import android.webkit.ServiceWorkerWebSettings;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.LinearLayout;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayInputStream;
import java.io.FileDescriptor;
import java.io.PrintWriter;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Collections;
import java.util.concurrent.atomic.AtomicInteger;

/** Single-use RFPORT-04 probe. The site supplies all JS, including window.open. */
public final class MainActivity extends Activity {
    private static final String AUTHORITY = "127.0.0.1:48628";
    private static final String PAGE = "http://" + AUTHORITY + "/index.html";
    private static final String SITE =
            "63bbda474e19fb2228548aa9318af2b87ad3a6edfbcefc7b6582d9eaf686e326";

    private final AtomicInteger blocked = new AtomicInteger();
    private String address;
    private LinearLayout windows;
    private WebView main;
    private WebView rival;
    private boolean resumed, started, sawBoth;
    private int interruptions, opened, closed;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        String token = getIntent().getStringExtra("token");
        if (state != null || token == null || !token.matches("[0-9a-f]{32}")) {
            finish();
            return;
        }
        address = PAGE + "#" + token + "." + SITE;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WebView.setWebContentsDebuggingEnabled(false);
        ServiceWorkerController workers = ServiceWorkerController.getInstance();
        ServiceWorkerWebSettings settings = workers.getServiceWorkerWebSettings();
        settings.setAllowContentAccess(false);
        settings.setAllowFileAccess(false);
        workers.setServiceWorkerClient(new ServiceWorkerClient() {
            @Override
            public WebResourceResponse shouldInterceptRequest(WebResourceRequest request) {
                return filter(request);
            }
        });
        windows = new LinearLayout(this);
        windows.setOrientation(LinearLayout.VERTICAL);
        setContentView(windows);
        main = createWindow(address);
        main.getViewTreeObserver().addOnGlobalLayoutListener(this::observe);
    }

    // Also called off the UI thread, including requests from the service worker.
    private WebResourceResponse filter(WebResourceRequest request) {
        Uri uri = request.getUrl();
        if ("http".equals(uri.getScheme()) && AUTHORITY.equals(uri.getEncodedAuthority())
                && ("GET".equals(request.getMethod()) || "POST".equals(request.getMethod()))) {
            return null;
        }
        blocked.incrementAndGet();
        return new WebResourceResponse("text/plain", "UTF-8", 403, "Denied",
                Collections.emptyMap(), new ByteArrayInputStream(new byte[0]));
    }

    @SuppressWarnings("deprecation")
    private WebView createWindow(final String expected) {
        WebView view = new WebView(this);
        WebSettings settings = view.getSettings();
        settings.setAllowContentAccess(false);
        settings.setAllowFileAccess(false);
        settings.setAllowFileAccessFromFileURLs(false);
        settings.setAllowUniversalAccessFromFileURLs(false);
        settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        settings.setGeolocationEnabled(false);
        settings.setJavaScriptEnabled(true);
        settings.setDomStorageEnabled(true);
        settings.setSupportMultipleWindows(true);
        settings.setJavaScriptCanOpenWindowsAutomatically(expected.equals(address));
        view.setDownloadListener((url, agent, disposition, mime, size) -> blocked.incrementAndGet());
        view.setWebViewClient(new WebViewClient() {
            @Override
            public WebResourceResponse shouldInterceptRequest(WebView source, WebResourceRequest request) {
                return filter(request);
            }

            @Override
            public boolean shouldOverrideUrlLoading(WebView source, WebResourceRequest request) {
                if (request.isForMainFrame() && expected.equals(request.getUrl().toString())) {
                    return false;
                }
                blocked.incrementAndGet();
                return true;
            }

            @Override
            public void onPageStarted(WebView source, String url, Bitmap favicon) {
                // Some callback versions omit the fragment. Final identity uses getUrl().
                if (!expected.equals(url) && !PAGE.equals(url)) {
                    blocked.incrementAndGet();
                    source.stopLoading();
                }
            }

            @Override
            public void onPageFinished(WebView source, String url) {
                observe();
            }
        });
        view.setWebChromeClient(new Chrome());
        windows.addView(view, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1));
        return view;
    }

    private final class Chrome extends WebChromeClient {
        @Override
        public boolean onCreateWindow(WebView source, boolean dialog, boolean gesture, Message response) {
            if (source != main || opened != 0 || !visible(main) || !address.equals(main.getUrl())
                    || !(response.obj instanceof WebView.WebViewTransport)) {
                blocked.incrementAndGet();
                return false;
            }
            // Let Chromium navigate the real popup. Loading another URL manually
            // here would discard the opener relationship exercised by boot.js.
            ++opened;
            rival = createWindow(address + ".rival");
            ((WebView.WebViewTransport) response.obj).setWebView(rival);
            response.sendToTarget();
            return true;
        }

        @Override
        public void onProgressChanged(WebView source, int progress) {
            observe();
        }

        @Override
        public void onCloseWindow(WebView source) {
            if (source != rival || rival == null) {
                blocked.incrementAndGet();
                return;
            }
            observe();
            ++closed;
            rival = null;
            windows.removeView(source);
            source.destroy();
        }

        @Override
        public void onPermissionRequest(PermissionRequest request) {
            blocked.incrementAndGet();
            request.deny();
        }

        @Override
        public void onGeolocationPermissionsShowPrompt(String origin, GeolocationPermissions.Callback callback) {
            blocked.incrementAndGet();
            callback.invoke(origin, false, false);
        }

        @Override
        public boolean onShowFileChooser(WebView view, ValueCallback<Uri[]> result, FileChooserParams params) {
            blocked.incrementAndGet();
            result.onReceiveValue(null);
            return true;
        }
    }

    private boolean visible(WebView view) {
        return resumed && hasWindowFocus() && view != null && view.isShown()
                && view.getWindowVisibility() == View.VISIBLE && view.getGlobalVisibleRect(new Rect());
    }

    private void observe() {
        if (!visible(main)) return;
        if (!started) {
            started = true;
            main.loadUrl(address);
        }
        if (visible(rival) && address.equals(main.getUrl())
                && (address + ".rival").equals(rival.getUrl())) {
            sawBoth = true;
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        observe();
    }

    @Override
    protected void onPause() {
        if (started) ++interruptions;
        resumed = false;
        super.onPause();
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (started && !focused) ++interruptions;
        observe();
    }

    @Override
    protected void onDestroy() {
        if (windows != null) windows.removeAllViews();
        if (rival != null) rival.destroy();
        if (main != null) main.destroy();
        super.onDestroy();
    }

    private static String digest(String text) {
        try {
            byte[] bytes = MessageDigest.getInstance("SHA-256").digest(text.getBytes(StandardCharsets.UTF_8));
            StringBuilder result = new StringBuilder();
            for (byte b : bytes) {
                result.append(Character.forDigit((b & 255) >> 4, 16));
                result.append(Character.forDigit(b & 15, 16));
            }
            return result.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new AssertionError(e);
        }
    }

    // Scoped to this Activity. Never include the launch fragment, Intent or JS.
    @Override
    public void dump(String prefix, FileDescriptor fd, PrintWriter writer, String[] args) {
        PackageInfo provider = WebView.getCurrentWebViewPackage();
        if (provider == null || address == null || !started || main == null) return;
        try {
            JSONObject identity = new JSONObject().put("package", provider.packageName)
                    .put("version", provider.versionName).put("code", provider.getLongVersionCode());
            JSONObject status = new JSONObject().put("package", getPackageName())
                    .put("uid", Process.myUid()).put("pid", Process.myPid())
                    .put("elapsed", SystemClock.elapsedRealtime()).put("provider", identity)
                    .put("urlSha256", digest(address)).put("main", address.equals(main.getUrl()))
                    .put("visible", visible(main)).put("interruptions", interruptions)
                    .put("opened", opened).put("closed", closed).put("sawBoth", sawBoth)
                    .put("blocked", blocked.get());
            writer.println("NOVA_WEBVIEW_04 " + status.toString());
        } catch (JSONException e) {
            throw new AssertionError(e);
        }
    }
}
