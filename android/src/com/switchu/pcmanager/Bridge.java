package com.switchu.pcmanager;

import android.util.Base64;
import android.webkit.JavascriptInterface;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.math.BigInteger;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;

public class Bridge {
    private FtpClient ftp;
    private static final String BASE = "config/SwitchU/steamgriddb/";

    private static String[] fileFor(String kind) {
        if ("icon".equals(kind)) return new String[]{"icon.img", "icon", "selectedIconId"};
        if ("poster".equals(kind)) return new String[]{"poster.img", "poster", "selectedPosterId"};
        if ("gridWide".equals(kind)) return new String[]{"gridwide.img", "gridWide", "selectedGridWideId"};
        if ("hero".equals(kind)) return new String[]{"hero.img", "hero", "selectedHeroId"};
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
        try {
            if (ftp == null) return "ERR:not connected";
            String[] fk = fileFor(kind);
            if (fk == null) return "ERR:unknown kind";
            byte[] data = httpBytes(url, apiKey);
            if (data.length == 0) return "ERR:下载失败";
            return writeArt(tid, title, kind, fk, data, gid, gname, cid, query);
        } catch (Exception e) {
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
            return writeArt(tid, title, kind, fk, data, "", "", "", query);
        } catch (Exception e) {
            return "ERR:" + (e.getMessage() == null ? e.toString() : e.getMessage());
        }
    }

    private String writeArt(String tid, String title, String kind, String[] fk, byte[] data,
                            String gid, String gname, String cid, String query) throws Exception {
        String dir = BASE + tid;
        ftp.stor(dir + "/" + fk[0], data);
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
