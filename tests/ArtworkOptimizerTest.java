package com.switchu.pcmanager;

import java.io.*;
import java.awt.image.BufferedImage;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.*;
import javax.imageio.ImageIO;

public class ArtworkOptimizerTest extends FtpClient implements ArtworkOptimizer.Progress {
    private static final String TID="0123456789ABCDEF/", DIR="config/SwitchU/steamgriddb/";
    private final Map<String,byte[]> files=new LinkedHashMap<>();
    int writes,reads,done,changed;
    long saved;
    boolean cancel;
    public boolean stopped(){return cancel;}
    public void update(int d,int t,int c,long s){done=d; changed=c; saved=s;}
    void verifySupport() {}
    public ArrayList<Entry> listRecursive(String path){
        ArrayList<Entry> list=new ArrayList<>();
        for (String file:files.keySet())list.add(new Entry(file.substring(DIR.length()),false,files.get(file).length));
        return list;
    }
    public ArrayList<Entry> list(String path){return new ArrayList<>();}
    Header artHead(String path){byte[] b=files.get(path);return new Header(b.length,Arrays.copyOf(b,40));}
    byte[] readExact(String path,int size){++reads; return files.get(path).clone();}
    void replaceArt(String path,byte[] old,byte[] next){
        assert Arrays.equals(old,files.get(path));assert next.length<=old.length;
        files.put(path,next);++writes;
    }
    public static void main(String[] args) throws Exception {
        ArtworkOptimizerTest ftp=new ArtworkOptimizerTest();
        String hero=DIR+TID+"hero.img", cache=hero+".fit320x480.rgba-cache";
        BufferedImage image=new BufferedImage(512,256,BufferedImage.TYPE_INT_ARGB);
        for(int y=0;y<256;y++)for(int x=0;x<512;x++)image.setRGB(x,y,(x<<24)|y);
        ByteArrayOutputStream out=new ByteArrayOutputStream(); ImageIO.write(image,"png",out);
        byte[] png=out.toByteArray();
        ByteBuffer header=ByteBuffer.allocate(48).order(ByteOrder.LITTLE_ENDIAN);
        header.putInt(0x43415553).putInt(1).putInt(2).putInt(1).putLong(png.length).putLong(113).putLong(8);
        header.put(new byte[]{1,2,3,-1,4,5,6,-1});
        ftp.files.put(cache,header.array());ftp.files.put(hero,png);
        ftp.files.put(DIR+TID+"logo.img",new byte[90]);ftp.files.put(DIR+TID+"metadata.json",new byte[88]);
        System.out.println(new ArtworkOptimizer(ftp,ftp).run());
        byte[] smaller=ftp.files.get(hero);BufferedImage result=ImageIO.read(new ByteArrayInputStream(smaller));
        assert Arrays.equals(image.getRGB(0,0,512,256,null,0,512),result.getRGB(0,0,512,256,null,0,512));
        ByteBuffer packed=ByteBuffer.wrap(ftp.files.get(cache)).order(ByteOrder.LITTLE_ENDIAN);
        assert packed.getInt(4)==2 && packed.getLong(16)==smaller.length && packed.getLong(24)==113;
        assert Arrays.equals(Arrays.copyOfRange(packed.array(),40,46),new byte[]{1,2,3,4,5,6});
        assert ftp.reads==2 && ftp.done==3 && ftp.saved==png.length-smaller.length+2;
        new ArtworkOptimizer(ftp,ftp).run();assert ftp.changed==0 && ftp.reads==3;
        ftp.cancel=true;new ArtworkOptimizer(ftp,ftp).run();assert ftp.reads==3;
        byte[] transparent=header.array().clone();transparent[43]=(byte)254;
        byte[] next=ArtworkOptimizer.cache(transparent,png.length,42);
        assert next[43]==(byte)254 && next.length==48 && next[16]==42 && next[4]==1;
        assert ArtworkOptimizer.cache(transparent,5,2)==transparent;
    }
}
