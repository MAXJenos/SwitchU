package com.switchu.pcmanager;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.Locale;

// Run on the manager's I/O worker. Only one image or cache is processed at a time.
final class ArtworkOptimizer {
    interface Progress {
        boolean stopped();
        void update(int done, int total, int changed, long saved);
    }
    static final String ROOT="config/SwitchU/";
    private final FtpClient ftp;
    private final Progress ui;
    private final HashMap<String,long[]> sizes=new HashMap<>();
    private long saved;
    private int changed;
    ArtworkOptimizer(FtpClient ftp, Progress ui) { this.ftp=ftp; this.ui=ui; }

    static byte[] cache(byte[] input, long before, long after) {
        if (input.length<40) return input;
        ByteBuffer h=ByteBuffer.wrap(input).order(ByteOrder.LITTLE_ENDIAN);
        int version=h.getInt(4), w=h.getInt(8), height=h.getInt(12);
        long n=(long)w*height;
        if (h.getInt(0)!=0x43415553 || (version!=1 && version!=2) || w<=0 || height<=0
                || n>3840L*2160 || h.getLong(16)!=before || h.getLong(32)!=input.length-40
                || n*(5-version)!=input.length-40) return input;
        boolean opaque=version==1;
        for (int i=43; opaque && i<input.length; i+=4) opaque=input[i]==(byte)255;
        if (!opaque && before==after) return input;
        byte[] result=Arrays.copyOf(input,opaque ? 40+3*(int)n : input.length);
        ByteBuffer out=ByteBuffer.wrap(result).order(ByteOrder.LITTLE_ENDIAN);
        out.putLong(16,after);
        if (opaque) {
            out.putInt(4,2); out.putLong(32,n*3);
            for(int src=40,dst=40;src<input.length;src+=4) {
                result[dst++]=input[src]; result[dst++]=input[src+1]; result[dst++]=input[src+2];
            }
        }
        return result;
    }
    private static void collect(Set<String> images, Set<String> caches, String dir, FtpClient.Entry e, boolean theme) throws IOException {
        if(e.dir || e.name.contains("..")) return;
        String name=e.name.endsWith(".su-bak") ? e.name.substring(0,e.name.length()-7) : e.name;
        String pattern=theme ? "(?:home|lock)_(?:land|port)(?:\\.orig)?\\.png" :
                "[a-fA-F0-9]{16}/[A-Za-z0-9_-][A-Za-z0-9_.-]*\\.(?:img|png|img\\.[A-Za-z0-9_.-]+\\.rgba-cache)";
        if (!name.matches(pattern)) return;
        if (!(name.endsWith(".rgba-cache") ? caches : images).add(dir+name))
            throw new IOException("原文件和备份同时存在，请先核对 "+name);
    }
    private void process(String path) throws IOException {
        boolean isCache=path.endsWith(".rgba-cache");
        FtpClient.Header head=ftp.artHead(path);
        if (!isCache) sizes.put(path,new long[]{head.size,head.size});
        if (head.size<40 || head.size>(isCache?16:8)*1024*1024) return;
        ByteBuffer b=ByteBuffer.wrap(head.prefix);
        long[] stamp=null;
        if (isCache) {
            stamp=sizes.get(path.substring(0,path.lastIndexOf(".img.")+4));
            if (stamp==null || b.order(ByteOrder.LITTLE_ENDIAN).getInt()!=0x43415553 || b.getLong(16)!=stamp[0]
                    || (b.getInt(4)==2 && stamp[0]==stamp[1])) return;
        } else if (b.getLong()!=0x89504e470d0a1a0aL) return;
        byte[] raw=ftp.readExact(path,(int)head.size);
        if (!Arrays.equals(head.prefix,Arrays.copyOf(raw,40))) throw new IOException("图片已变更，请重新扫描");
        byte[] next=isCache ? cache(raw,stamp[0],stamp[1]) : CompactPng.pack(raw);
        if (next==raw || next.length>raw.length || ui.stopped()) return;
        ftp.replaceArt(path,raw,next);
        if (!isCache) sizes.get(path)[1]=next.length;
        if (next.length<raw.length) { ++changed; saved+=raw.length-next.length; }
    }
    String run() throws IOException {
        ftp.verifySupport();
        Set<String> files=new LinkedHashSet<>(), caches=new LinkedHashSet<>();
        for (FtpClient.Entry e:ftp.listRecursive(ROOT+"steamgriddb")) collect(files,caches,ROOT+"steamgriddb/",e,false);
        for (FtpClient.Entry e:ftp.list(ROOT+"customize")) collect(files,caches,ROOT+"customize/",e,true);
        files.addAll(caches);
        int done=0;
        ui.update(0,files.size(),0,0);
        for (String path:files) {
            if (ui.stopped()) break;
            process(path);
            ui.update(++done,files.size(),changed,saved);
        }
        return String.format(Locale.ROOT,"%s · 已检查 %d 个文件\n已压缩 %d 个，节省 %.2f MiB",
                ui.stopped()?"已停止":"优化完成",done,changed,saved/1048576.0);
    }
}
