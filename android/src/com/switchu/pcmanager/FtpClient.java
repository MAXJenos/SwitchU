package com.switchu.pcmanager;

import java.io.ByteArrayOutputStream;
import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.InputStreamReader;
import java.io.BufferedReader;
import java.io.OutputStreamWriter;
import java.io.BufferedWriter;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.util.ArrayList;

public class FtpClient implements Closeable {
    public static class Entry {
        public String name;
        public boolean dir;
        public long size;
        Entry(String n, boolean d, long s) { name = n; dir = d; size = s; }
    }

    private Socket ctrl;
    private BufferedReader in;
    private BufferedWriter out;
    private String root = "";
    private String host = "";
    private int port = 5000;
    private boolean thumbOk = true;

    private String readLine() throws IOException {
        StringBuilder sb = new StringBuilder();
        int c;
        boolean any = false;
        while ((c = in.read()) != -1) {
            any = true;
            if (c == '\n') break;
            if (c != '\r') sb.append((char) c);
            if (sb.length() > 8192) break;
        }
        if (!any && sb.length() == 0) return null;
        return sb.toString();
    }

    private String resp() throws IOException {
        String l = readLine();
        if (l == null) throw new IOException("connection closed");
        return l;
    }

    private String cmd(String c) throws IOException {
        out.write(c + "\r\n");
        out.flush();
        return resp();
    }

    public synchronized void connect(String host, int port) throws IOException {
        closeQuiet();
        root = "";
        this.host = host;
        this.port = port;
        ctrl = new Socket();
        ctrl.connect(new InetSocketAddress(host, port), 4000);
        ctrl.setSoTimeout(60000);
        try { ctrl.setKeepAlive(true); ctrl.setTcpNoDelay(true); } catch (Exception ignored) {}
        in = new BufferedReader(new InputStreamReader(ctrl.getInputStream(), "UTF-8"));
        out = new BufferedWriter(new OutputStreamWriter(ctrl.getOutputStream(), "UTF-8"));
        String g = resp();
        if (!g.startsWith("220")) throw new IOException(g);
        String r = cmd("USER anonymous");
        if (r.startsWith("331")) r = cmd("PASS anonymous@");
        if (!r.startsWith("2")) throw new IOException(r);
        cmd("TYPE I");
        for (String cand : new String[]{"", "/sdmc:", "/sdmc"}) {
            try {
                ArrayList<Entry> es = listRaw(cand.isEmpty() ? "." : cand);
                boolean ok = false;
                for (Entry e : es) {
                    if (e.name.equals("config") || e.name.equals("switch")) { ok = true; break; }
                }
                if (ok) { root = cand; break; }
            } catch (Exception ignored) {
            }
        }
    }

    public synchronized void reconnect() throws IOException {
        String h = host;
        int p = port;
        IOException last = null;
        for (int i = 0; i < 2; i++) {
            closeQuiet();
            try {
                connect(h, p);
                return;
            } catch (IOException e) {
                last = e;
                try { Thread.sleep(250L * (i + 1)); } catch (InterruptedException ignored) {}
            }
        }
        throw last != null ? last : new IOException("reconnect failed");
    }

    /** Cheap liveliness probe used by the UI connection chip. */
    public synchronized boolean isAlive() {
        if (ctrl == null || ctrl.isClosed() || !ctrl.isConnected() || out == null)
            return false;
        try {
            int oldTimeout = ctrl.getSoTimeout();
            ctrl.setSoTimeout(1500);
            String r = cmd("NOOP");
            try { ctrl.setSoTimeout(oldTimeout); } catch (Exception ignored) {}
            return r != null && r.startsWith("2");
        } catch (Exception e) {
            return false;
        }
    }

    private String pFor(String path) {
        String p = path;
        while (p.startsWith("/")) p = p.substring(1);
        if (root.isEmpty()) return "/" + p;
        return root + "/" + p;
    }

    private Socket openData() throws IOException {
        String r = cmd("PASV");
        if (!r.startsWith("227")) throw new IOException(r);
        int p1 = r.indexOf('(');
        int p2 = r.lastIndexOf(')');
        if (p1 < 0 || p2 < 0 || p2 <= p1) throw new IOException(r);
        String[] parts = r.substring(p1 + 1, p2).split(",");
        if (parts.length < 6) throw new IOException(r);
        int port = (Integer.parseInt(parts[4].trim()) << 8) + Integer.parseInt(parts[5].trim());
        // Always dial the control host: firmware / NAT / DBI may echo 127.0.0.1
        // or another interface in the PASV reply (Python ftplib does the same
        // by default). This is the reliable route for LAN / portable hotspots.
        Socket d = new Socket();
        d.connect(new InetSocketAddress(host, port), 4000);
        d.setSoTimeout(60000);
        try { d.setKeepAlive(true); d.setTcpNoDelay(true); } catch (Exception ignored) {}
        return d;
    }

    public synchronized ArrayList<Entry> listRaw(String arg) throws IOException {
        try { cmd("TYPE A"); } catch (Exception ignored) {}
        Socket d = openData();
        String r = cmd("LIST " + arg);
        if (!r.startsWith("150") && !r.startsWith("125")) {
            try { d.close(); } catch (Exception ignored) {}
            throw new IOException(r);
        }
        ArrayList<Entry> res = new ArrayList<>();
        BufferedReader dr = new BufferedReader(new InputStreamReader(d.getInputStream(), "UTF-8"));
        String line;
        while ((line = dr.readLine()) != null) {
            if (line.length() < 10) continue;
            String[] t = line.split("\\s+", 9);
            if (t.length < 9) continue;
            String name = t[8];
            if (name.equals(".") || name.equals("..")) continue;
            boolean dir = t[0].startsWith("d");
            long sz = 0;
            try { sz = Long.parseLong(t[4]); } catch (Exception ignored) {}
            res.add(new Entry(name, dir, sz));
        }
        try { dr.close(); } catch (Exception ignored) {}
        try { d.close(); } catch (Exception ignored) {}
        String fin = resp();
        try { cmd("TYPE I"); } catch (Exception ignored) {}
        if (!fin.startsWith("226") && !fin.startsWith("250")) throw new IOException(fin);
        return res;
    }

    public synchronized ArrayList<Entry> list(String path) throws IOException {
        try {
            return listRaw(pFor(path));
        } catch (IOException e) {
            reconnect();
            return listRaw(pFor(path));
        }
    }

    public synchronized ArrayList<Entry> listRecursive(String path) throws IOException {
        try {
            return listRaw("-R " + pFor(path));
        } catch (IOException e) {
            reconnect();
            return listRaw("-R " + pFor(path));
        }
    }

    public synchronized byte[] retr(String path) throws IOException {
        try {
            return retrOnce(path);
        } catch (IOException e) {
            String m = e.getMessage();
            if (m != null && m.startsWith("550")) throw e;
            reconnect();
            return retrOnce(path);
        }
    }

    private byte[] retrOnce(String path) throws IOException {
        return retrCommandOnce("RETR " + pFor(path));
    }

    private byte[] retrCommandOnce(String command) throws IOException {
        Socket d = openData();
        String r = cmd(command);
        if (!r.startsWith("150") && !r.startsWith("125")) {
            try { d.close(); } catch (Exception ignored) {}
            throw new IOException(r);
        }
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        InputStream is = d.getInputStream();
        byte[] buf = new byte[16384];
        int n;
        while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
        try { is.close(); } catch (Exception ignored) {}
        try { d.close(); } catch (Exception ignored) {}
        String fin = resp();
        if (!fin.startsWith("226") && !fin.startsWith("250")) throw new IOException(fin);
        return bos.toByteArray();
    }

    public synchronized byte[] retrThumb(String path, int size) throws IOException {
        if (thumbOk) {
            try {
                return retrCommandOnce("THUMB " + Math.max(32, Math.min(512, size)) + " " + pFor(path));
            } catch (IOException e) {
                String m = e.getMessage();
                if (m != null && (m.startsWith("500") || m.startsWith("502") || m.startsWith("504"))) {
                    thumbOk = false;
                } else if (m != null && m.startsWith("550")) {
                    throw e;
                } else {
                    try { reconnect(); } catch (Exception ignored) {}
                }
            }
        }
        return retr(path);
    }

    static final class Header {
        final long size;
        final byte[] prefix;
        Header(long size,byte[] prefix) { this.size=size; this.prefix=prefix; }
    }
    synchronized void verifySupport() throws IOException {
        if (!"200 SUFILE 1".equals(cmd("SUFILE")))
            throw new IOException("请先更新 SwitchU，使用内置 FTP 连接后再优化");
    }
    synchronized Header artHead(String path) throws IOException {
        String[] fields=cmd("SUHEAD "+pFor(path)).split(" ");
        if (fields.length!=3 || !fields[0].equals("213")) throw new IOException("无法读取文件头，请检查备份或连接 "+path);
        long size=Long.parseLong(fields[1]);
        if (size<=0 || fields[2].length()!=Math.min(40L,size)*2) throw new IOException("文件头不完整");
        byte[] prefix=new byte[fields[2].length()/2];
        for (int i=0;i<prefix.length;i++) prefix[i]=(byte)Integer.parseInt(fields[2].substring(i*2,i*2+2),16);
        return new Header(size,prefix);
    }
    synchronized byte[] readExact(String path,int length) throws IOException {
        byte[] data=new byte[length];
        try (Socket d=openData()) {
            String r=cmd("RETR "+pFor(path));
            if (!r.startsWith("150")) throw new IOException(r);
            java.io.DataInputStream input=new java.io.DataInputStream(d.getInputStream());
            input.readFully(data);
            if (input.read()!=-1) throw new IOException("文件已变更，请重新扫描");
        } catch(IOException e) { closeQuiet(); throw e; }
        if (!resp().startsWith("226")) throw new IOException("读取中断");
        return data;
    }
    private static long checksum(byte[] data) {
        java.util.zip.CRC32 crc=new java.util.zip.CRC32(); crc.update(data); return crc.getValue();
    }
    synchronized void replaceArt(String path,byte[] old,byte[] next) throws IOException {
        String request="SUPUT "+old.length+" "+checksum(old)+" "+next.length+" "+checksum(next)+" "+pFor(path);
        try (Socket d=openData()) {
            String r=cmd(request);
            if (!r.startsWith("150")) throw new IOException(r);
            d.getOutputStream().write(next);
            d.shutdownOutput();
        } catch(IOException e) { closeQuiet(); throw e; }
        if (!resp().startsWith("226")) throw new IOException("传输未确认，请检查剩余空间和原文件");
    }

    public synchronized void ensureDirs(String dir) {
        String cur = "";
        String[] parts = dir.split("/");
        for (String part : parts) {
            if (part.isEmpty()) continue;
            cur = cur.isEmpty() ? part : cur + "/" + part;
            try { cmd("MKD " + pFor(cur)); } catch (Exception ignored) {}
        }
    }

    public synchronized void stor(String path, byte[] data) throws IOException {
        try {
            storBytesOnce(path, data);
        } catch (IOException e) {
            reconnect();
            storBytesOnce(path, data);
        }
    }

    private void storBytesOnce(String path, byte[] data) throws IOException {
        int idx = path.lastIndexOf('/');
        if (idx > 0) ensureDirs(path.substring(0, idx));
        Socket d = openData();
        String r = cmd("STOR " + pFor(path));
        if (!r.startsWith("150") && !r.startsWith("125")) {
            try { d.close(); } catch (Exception ignored) {}
            throw new IOException(r);
        }
        OutputStream os = d.getOutputStream();
        os.write(data);
        os.flush();
        try { os.close(); } catch (Exception ignored) {}
        try { d.close(); } catch (Exception ignored) {}
        String fin = resp();
        if (!fin.startsWith("226") && !fin.startsWith("250")) throw new IOException(fin);
    }

    public synchronized void stor(String path, InputStream in) throws IOException {
        int idx = path.lastIndexOf('/');
        if (idx > 0) ensureDirs(path.substring(0, idx));
        Socket d = openData();
        String r = cmd("STOR " + pFor(path));
        if (!r.startsWith("150") && !r.startsWith("125")) {
            try { d.close(); } catch (Exception ignored) {}
            throw new IOException(r);
        }
        try {
            OutputStream os = d.getOutputStream();
            byte[] buf = new byte[32768];
            int n;
            while ((n = in.read(buf)) > 0) os.write(buf, 0, n);
            os.flush();
            try { os.close(); } catch (Exception ignored) {}
        } finally {
            try { d.close(); } catch (Exception ignored) {}
        }
        String fin = resp();
        if (!fin.startsWith("226") && !fin.startsWith("250")) throw new IOException(fin);
    }

    public synchronized void dele(String path) throws IOException {
        try {
            deleOnce(path);
        } catch (IOException e) {
            reconnect();
            deleOnce(path);
        }
    }

    private void deleOnce(String path) throws IOException {
        String r = cmd("DELE " + pFor(path));
        if (!r.startsWith("250") && !r.startsWith("200")) throw new IOException(r);
    }

    private void closeQuiet() {
        try { if (ctrl != null) ctrl.close(); } catch (Exception ignored) {}
        ctrl = null;
        in = null;
        out = null;
    }

    @Override
    public synchronized void close() {
        try { if (out != null) { out.write("QUIT\r\n"); out.flush(); } } catch (Exception ignored) {}
        closeQuiet();
    }
}
