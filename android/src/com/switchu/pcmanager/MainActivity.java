package com.switchu.pcmanager;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.util.Base64;
import android.view.View;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;

public class MainActivity extends Activity {
    private WebView web;
    private Bridge bridge;
    @Override protected void onDestroy() {
        if (bridge != null) bridge.shutdown();
        if (web != null) { web.removeJavascriptInterface("SU"); web.destroy(); }
        super.onDestroy();
    }
    private ValueCallback<Uri[]> filePathCallback;
    private static final int REQ_FILE = 1001;
    private static final int REQ_SYSTEM_GALLERY = 3003;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        web = new WebView(this);
        web.setBackgroundColor(Color.parseColor("#0c101b"));
        web.setFitsSystemWindows(true);
        WebSettings s = web.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        s.setAllowFileAccess(true);
        s.setAllowContentAccess(true);
        s.setMediaPlaybackRequiresUserGesture(false);
        s.setLoadWithOverviewMode(false);
        s.setUseWideViewPort(false);
        s.setTextZoom(100);
        bridge = new Bridge(this, web);
        web.addJavascriptInterface(bridge, "SU");
        web.setWebViewClient(new WebViewClient());
        web.setWebChromeClient(new WebChromeClient() {
            @Override
            public boolean onShowFileChooser(WebView view, ValueCallback<Uri[]> callback,
                                             FileChooserParams params) {
                if (filePathCallback != null) filePathCallback.onReceiveValue(null);
                filePathCallback = callback;
                try {
                    Intent i = new Intent(Intent.ACTION_GET_CONTENT);
                    i.addCategory(Intent.CATEGORY_OPENABLE);
                    i.setType("image/*");
                    startActivityForResult(Intent.createChooser(i, "选择图片"), REQ_FILE);
                } catch (Exception e) {
                    filePathCallback = null;
                    return false;
                }
                return true;
            }
        });
        setContentView(web);
        web.loadUrl("file:///android_asset/index.html");
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (web != null) {
            web.post(new Runnable() {
                @Override public void run() {
                    web.evaluateJavascript(
                        "window.checkFtpStatus && window.checkFtpStatus()", null);
                }
            });
        }
    }

    @Override
    public void onBackPressed() {
        web.evaluateJavascript("(window.androidBack && window.androidBack()) ? '1' : '0'",
                new ValueCallback<String>() {
                    @Override
                    public void onReceiveValue(String value) {
                        if (!"\"1\"".equals(value)) finish();
                    }
                });
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == 2002) {
            boolean ok = false;
            if (grantResults != null) {
                for (int r : grantResults) {
                    if (r == android.content.pm.PackageManager.PERMISSION_GRANTED) {
                        ok = true;
                        break;
                    }
                }
            }
            if (web != null) {
                web.evaluateJavascript(
                    "window.onGalleryPermission && window.onGalleryPermission(" + (ok ? "true" : "false") + ")",
                    null);
            }
        }
    }

    /** Open the system/official photo gallery picker (no storage permission needed). */
    public void launchSystemImagePicker() {
        try {
            Intent i;
            if (android.os.Build.VERSION.SDK_INT >= 33) {
                i = new Intent("android.provider.action.PICK_IMAGES");
                i.setType("image/*");
            } else {
                i = new Intent(Intent.ACTION_GET_CONTENT);
                i.addCategory(Intent.CATEGORY_OPENABLE);
                i.setType("image/*");
            }
            startActivityForResult(Intent.createChooser(i, "选择图片"), REQ_SYSTEM_GALLERY);
        } catch (Exception e) {
            try {
                Intent fb = new Intent(Intent.ACTION_GET_CONTENT);
                fb.addCategory(Intent.CATEGORY_OPENABLE);
                fb.setType("image/*");
                startActivityForResult(Intent.createChooser(fb, "选择图片"), REQ_SYSTEM_GALLERY);
            } catch (Exception e2) {
                deliverSystemImage("ERR:无法打开系统相册");
            }
        }
    }

    private void deliverSystemImage(final String payload) {
        if (web == null) return;
        web.post(new Runnable() {
            @Override public void run() {
                web.evaluateJavascript(
                    "window.onSystemImageResult&&window.onSystemImageResult("
                        + JSONObject.quote(payload) + ")", null);
            }
        });
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == REQ_SYSTEM_GALLERY) {
            final Uri uri = (resultCode == RESULT_OK && data != null) ? data.getData() : null;
            if (uri == null) {
                deliverSystemImage("");
                return;
            }
            Thread t = new Thread(new Runnable() {
                @Override public void run() {
                    String out;
                    try {
                        InputStream in = getContentResolver().openInputStream(uri);
                        if (in == null) {
                            out = "ERR:无法打开图片";
                        } else {
                            ByteArrayOutputStream bos = new ByteArrayOutputStream();
                            byte[] buf = new byte[32768];
                            int n;
                            while ((n = in.read(buf)) > 0) bos.write(buf, 0, n);
                            in.close();
                            byte[] bytes = bos.toByteArray();
                            out = bytes.length == 0
                                ? "ERR:图片为空"
                                : Base64.encodeToString(bytes, Base64.NO_WRAP);
                        }
                    } catch (Throwable e) {
                        out = "ERR:" + e;
                    }
                    deliverSystemImage(out);
                }
            });
            t.start();
            return;
        }
        if (requestCode == REQ_FILE) {
            if (filePathCallback != null) {
                Uri[] res = null;
                if (resultCode == RESULT_OK && data != null && data.getData() != null) {
                    res = new Uri[]{data.getData()};
                }
                filePathCallback.onReceiveValue(res);
                filePathCallback = null;
            }
            return;
        }
        super.onActivityResult(requestCode, resultCode, data);
    }
}
