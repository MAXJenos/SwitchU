package com.switchu.pcmanager;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.BitmapFactory;
import android.util.Base64;
import android.webkit.JavascriptInterface;
import android.webkit.WebView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.math.BigInteger;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

public class Bridge {
    private final WebView web;
    private FtpClient ftp;
    public Bridge(WebView web) { this.web = web; }
    private static final String BASE = "config/SwitchU/steamgriddb/";

    private static String[] fileFor(String kind) {
        if ("icon".equals(kind)) return new String[]{"icon.img", "icon", "selectedIconId"};
        if ("poster".equals(kind)) return new String[]{"poster.img", "poster", "selectedPosterId"};
        if ("gridWide".equals(kind)) return new String[]{"gridwide.img", "gridWide", "selectedGridWideId"};
        if ("hero".equals(kind)) return new String[]{"hero.img", "hero", "selectedHeroId"};
        if ("wideHero".equals(kind)) return new String[]{"widehero.img", "wideHero", "selectedWideHeroId"};
        if ("logo".equals(kind)) return new String[]{"logo.img", "logo", "selectedLogoId"};
        return null;
    }

    @JavascriptInterface
    public String ftpConnect(String host, String port) {
        try {
            int p = 5000;
            try { p = Integer.parseInt(port.trim()); } catch (Exception ignored) {}
            if (ftp != null) { try { ftp.close(); } catch (Exception ignored) {} }
            ftp = new FtpClient();
            ftp.connect(host.trim(), p);
            return "OK";
        } catch (Exception e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    @JavascriptInterface
    public String ftpDisconnect() {
        try { if (ftp != null) ftp.close(); } catch (Exception ignored) {}
        ftp = null;
        return "OK";
    }

    @JavascriptInterface
    public String ftpList(String path) {
        try {
            if (ftp == null) return "ERR:not connected";
            ArrayList<FtpClient.Entry> es = ftp.list(path);
            JSONArray arr = new JSONArray();
            for (FtpClient.Entry e : es) {
                JSONObject o = new JSONObject();
                o.put("name", e.name);
                o.put("dir", e.dir);
                o.put("size", e.size);
                arr.put(o);
            }
            return arr.toString();
        } catch (Exception e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    @JavascriptInterface
    public String ftpReadBase64(String path) {
        try {
            if (ftp == null) return "ERR:not connected";
            byte[] data = ftp.retr(path);
            return Base64.encodeToString(data, Base64.NO_WRAP);
        } catch (Exception e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    @JavascriptInterface
    public String ftpWriteBase64(String path, String b64) {
        try {
            if (ftp == null) return "ERR:not connected";
            byte[] data = Base64.decode(b64, Base64.DEFAULT);
            ftp.stor(path, data);
            return "OK";
        } catch (Exception e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    @JavascriptInterface
    public String ftpDelete(String path) {
        try {
            if (ftp == null) return "ERR:not connected";
            ftp.dele(path);
            return "OK";
        } catch (Exception e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    private static String readAll(InputStream is) throws Exception {
        if (is == null) return "";
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        int n;
        while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
        is.close();
        return new String(bos.toByteArray(), StandardCharsets.UTF_8);
    }

    private static String httpText(String url, String auth) throws Exception {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(15000);
        c.setReadTimeout(30000);
        c.setRequestProperty("Accept", "application/json");
        c.setRequestProperty("User-Agent", "SwitchU-Android/1");
        if (auth != null && !auth.isEmpty()) c.setRequestProperty("Authorization", "Bearer " + auth);
        int code = c.getResponseCode();
        String body = readAll(code >= 400 ? c.getErrorStream() : c.getInputStream());
        c.disconnect();
        if (code < 200 || code >= 300) throw new Exception("HTTP " + code);
        return body;
    }

    private static byte[] httpBytes(String url, String auth) throws Exception {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(15000);
        c.setReadTimeout(60000);
        c.setRequestProperty("User-Agent", "SwitchU-Android/1");
        if (auth != null && !auth.isEmpty()) c.setRequestProperty("Authorization", "Bearer " + auth);
        int code = c.getResponseCode();
        if (code < 200 || code >= 300) { c.disconnect(); throw new Exception("HTTP " + code); }
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        InputStream is = c.getInputStream();
        byte[] buf = new byte[32768];
        int n;
        while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
        is.close();
        c.disconnect();
        return bos.toByteArray();
    }

    @JavascriptInterface
    public String httpGet(String url, String auth) {
        try {
            return httpText(url, auth);
        } catch (Exception e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    @JavascriptInterface
    public String applyArt(String tid, String title, String kind, String url, String gid,
                           String gname, String cid, String query, String apiKey) {
        String[] fk = fileFor(kind);
        if (fk == null) return "ERR:unknown kind";
        try {
            if (ftp == null) return "ERR:not connected";
            IOException last = null;
            for (int attempt = 0; attempt < 3; attempt++) {
                HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
                c.setConnectTimeout(15000);
                c.setReadTimeout(120000);
                c.setRequestProperty("User-Agent", "SwitchU-Android/1");
                try {
                    int code = c.getResponseCode();
                    if (code < 200 || code >= 300) throw new IOException("HTTP " + code);
                    ftp.stor(BASE + tid + "/" + fk[0], c.getInputStream());
                    c.disconnect();
                    return writeMeta(tid, title, kind, fk, gid, gname, cid, query);
                } catch (IOException e) {
                    last = e;
                    try { c.disconnect(); } catch (Throwable ignored) {}
                    // FTP idle timeout / transient drop: reconnect and retry the transfer.
                    try { ftp.reconnect(); } catch (Throwable re) {
                        try { if (ftp != null) ftp.close(); } catch (Throwable ignored) {}
                        ftp = null;
                        return "ERR:" + (re.getMessage() == null ? re.toString() : re.getMessage());
                    }
                }
            }
            return "ERR:" + (last != null && last.getMessage() != null ? last.getMessage() : "transfer failed");
        } catch (Throwable e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    private static Bitmap coverCrop(Bitmap src, int tw, int th) {
        int iw = src.getWidth(), ih = src.getHeight();
        double srcA = (double) iw / Math.max(1, ih), dstA = (double) tw / th;
        int sw, sh, sx, sy;
        if (srcA > dstA) { sh = ih; sw = (int) Math.round(ih * dstA); sx = (iw - sw) / 2; sy = 0; }
        else { sw = iw; sh = (int) Math.round(iw / dstA); sx = 0; sy = (ih - sh) / 2; }
        Bitmap out = Bitmap.createBitmap(tw, th, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(out);
        Paint p = new Paint(Paint.FILTER_BITMAP_FLAG);
        c.drawBitmap(src, new Rect(sx, sy, sx + sw, sy + sh), new Rect(0, 0, tw, th), p);
        return out;
    }

    @JavascriptInterface
    public String applyGlobal(String kind, String url, String b64, String apiKey) {
        try {
            if (ftp == null) return "ERR:not connected";
            byte[] data;
            if (b64 != null && !b64.isEmpty()) {
                data = Base64.decode(b64, Base64.DEFAULT);
            } else {
                data = httpBytes(url, "");
            }
            if (data == null || data.length == 0) return "ERR:下载失败";
            Bitmap src = BitmapFactory.decodeByteArray(data, 0, data.length);
            if (src == null) return "ERR:图片无法解码";
            String[][] slots = "wallpaper".equals(kind)
                    ? new String[][]{{"home_land", "1280", "720"}, {"home_port", "720", "1280"}}
                    : new String[][]{{"lock_land", "1280", "720"}, {"lock_port", "720", "1280"}};
            String dir = "config/SwitchU/customize";
            String metaRaw = null;
            try { metaRaw = new String(ftp.retr(dir + "/wallpaper.json"), StandardCharsets.UTF_8); } catch (Throwable ignored) {}
            for (String[] sl : slots) {
                Bitmap out = coverCrop(src, Integer.parseInt(sl[1]), Integer.parseInt(sl[2]));
                java.io.ByteArrayOutputStream bos = new java.io.ByteArrayOutputStream();
                out.compress(Bitmap.CompressFormat.PNG, 100, bos);
                out.recycle();
                byte[] png = bos.toByteArray();
                ftp.stor(dir + "/" + sl[0] + ".png", png);
                ftp.stor(dir + "/" + sl[0] + ".orig.png", png);
            }
            if (src != null) src.recycle();
            try {
                JSONObject meta = metaRaw != null && !metaRaw.isEmpty() ? new JSONObject(metaRaw) : new JSONObject();
                JSONObject slotsJ = meta.optJSONObject("slots");
                if (slotsJ == null) slotsJ = new JSONObject();
                for (String[] sl : slots) {
                    JSONObject ent = new JSONObject();
                    ent.put("fill", true); ent.put("focusX", 0.5); ent.put("focusY", 0.5);
                    ent.put("zoomFill", 1.0); ent.put("zoomFit", 1.0);
                    slotsJ.put(sl[0], ent);
                }
                meta.put("slots", slotsJ);
                ftp.stor(dir + "/wallpaper.json", meta.toString().getBytes(StandardCharsets.UTF_8));
            } catch (Throwable ignored) {}
            return "OK";
        } catch (Throwable e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    @JavascriptInterface
    public String applyLocal(String tid, String title, String kind, String b64, String query) {
        try {
            if (ftp == null) return "ERR:not connected";
            String[] fk = fileFor(kind);
            if (fk == null) return "ERR:unknown kind";
            byte[] data = Base64.decode(b64, Base64.DEFAULT);
            if (data.length == 0) return "ERR:图片为空";
            ftp.stor(BASE + tid + "/" + fk[0], data);
            return writeMeta(tid, title, kind, fk, "", "", "", query);
        } catch (Throwable e) {
            try { if (ftp != null) { ftp.close(); } } catch (Throwable ignored) {}
            ftp = null;
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    private static boolean isDmca(byte[] b) {
        try {
            BitmapFactory.Options opt = new BitmapFactory.Options();
            opt.inSampleSize = 8;
            Bitmap bm = BitmapFactory.decodeByteArray(b, 0, b.length, opt);
            if (bm == null) return true;
            int w = Math.min(96, bm.getWidth());
            int h = Math.min(96, bm.getHeight());
            Bitmap sm = Bitmap.createScaledBitmap(bm, w, h, false);
            int[] px = new int[w * h];
            sm.getPixels(px, 0, w, 0, 0, w, h);
            int n = px.length, dark = 0, colored = 0, pink = 0;
            for (int p : px) {
                int r = (p >> 16) & 255, g = (p >> 8) & 255, bl = p & 255;
                int mx = Math.max(r, Math.max(g, bl));
                if (mx < 45) dark++;
                else { colored++; if (r > 90 && bl > 40 && g < r * 0.7) pink++; }
            }
            boolean dmca = n > 0 && dark * 100 / n > 75 && colored > 0
                    && colored * 100 / n < 35 && pink * 100 / Math.max(1, colored) > 55;
            bm.recycle();
            if (sm != bm) sm.recycle();
            return dmca;
        } catch (Throwable e) {
            return true;
        }
    }

    private void sendThumb(final String token, final String url, final String val) {
        try {
            web.post(new Runnable() {
                @Override public void run() {
                    String js = "window.onThumbResult&&window.onThumbResult("
                            + JSONObject.quote(token) + "," + JSONObject.quote(url) + ","
                            + JSONObject.quote(val) + ")";
                    web.evaluateJavascript(js, null);
                }
            });
        } catch (Throwable ignored) {}
    }

    private void sendThumbsDone(final String token) {
        try {
            web.post(new Runnable() {
                @Override public void run() {
                    web.evaluateJavascript("window.onThumbsDone&&window.onThumbsDone("
                            + JSONObject.quote(token) + ")", null);
                }
            });
        } catch (Throwable ignored) {}
    }

    @JavascriptInterface
    public void fetchThumbsAsync(final String urlsJson, final String token) {
        try {
            JSONArray arr = new JSONArray(urlsJson);
            final List<String> urls = new ArrayList<>();
            for (int i = 0; i < arr.length(); i++) {
                String u = arr.optString(i, "");
                if (!u.isEmpty()) urls.add(u);
            }
            if (urls.isEmpty()) { sendThumbsDone(token); return; }
            final ExecutorService pool = Executors.newFixedThreadPool(32);
            final AtomicInteger left = new AtomicInteger(urls.size());
            for (final String u : urls) {
                pool.submit(new Runnable() {
                    @Override public void run() {
                        String val = "";
                        try {
                            byte[] b = httpBytes(u, "");
                            if (b.length > 0 && !isDmca(b))
                                val = Base64.encodeToString(b, Base64.NO_WRAP);
                        } catch (Throwable ignored) {}
                        sendThumb(token, u, val);
                        if (left.decrementAndGet() == 0) sendThumbsDone(token);
                    }
                });
            }
            pool.shutdown();
        } catch (Throwable e) {
            sendThumbsDone(token);
        }
    }

    @JavascriptInterface
    public String fetchThumbs(String urlsJson) {
        try {
            JSONArray arr = new JSONArray(urlsJson);
            final Map<String, String> out = new ConcurrentHashMap<>();
            ExecutorService pool = Executors.newFixedThreadPool(24);
            for (int i = 0; i < arr.length(); i++) {
                final String u = arr.optString(i, "");
                if (u.isEmpty()) continue;
                pool.submit(new Runnable() {
                    @Override public void run() {
                        String val = "";
                        try {
                            byte[] b = httpBytes(u, "");
                            if (b.length > 0 && !isDmca(b))
                                val = Base64.encodeToString(b, Base64.NO_WRAP);
                        } catch (Throwable ignored) {
                        }
                        out.put(u, val);
                    }
                });
            }
            pool.shutdown();
            pool.awaitTermination(120, TimeUnit.SECONDS);
            JSONObject o = new JSONObject();
            for (Map.Entry<String, String> e : out.entrySet()) o.put(e.getKey(), e.getValue());
            return o.toString();
        } catch (Throwable e) {
            return "ERR:" + e;
        }
    }

    private String writeMeta(String tid, String title, String kind, String[] fk,
                             String gid, String gname, String cid, String query) throws Exception {
        String dir = BASE + tid;
        JSONObject meta = new JSONObject();
        try {
            byte[] prev = ftp.retr(dir + "/metadata.json");
            meta = new JSONObject(new String(prev, StandardCharsets.UTF_8));
        } catch (Exception ignored) {
        }
        meta.put("titleId", new BigInteger(tid, 16).longValue());
        meta.put("title", title);
        meta.put("matcherVersion", 4);
        meta.put("matchScore", 1.0);
        long idVal = 0;
        try { if (cid != null && !cid.isEmpty()) idVal = Long.parseLong(cid); } catch (Exception ignored) {}
        meta.put(fk[1], true);
        meta.put(fk[2], idVal);
        try { if (gid != null && !gid.isEmpty() && !"0".equals(gid)) { meta.put("steamGridDbGameId", Long.parseLong(gid)); meta.put("steamGridDbName", gname == null ? "" : gname); } } catch (Exception ignored) {}
        if (query != null && !query.isEmpty()) meta.put("searchQuery", query);
        if ("hero".equals(kind)) meta.remove("heroPresentation");
        if ("poster".equals(kind)) meta.remove("posterPresentation");
        if ("icon".equals(kind)) {
            try { ftp.dele(dir + "/gridsquare.img"); } catch (Exception ignored) {}
            meta.remove("gridSquare");
            meta.remove("selectedGridSquareId");
            meta.remove("selectedGridSquareIndex");
        }
        ftp.stor(dir + "/metadata.json", meta.toString().getBytes(StandardCharsets.UTF_8));
        return "OK";
    }
}
