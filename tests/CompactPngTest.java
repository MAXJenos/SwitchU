package com.switchu.pcmanager;

import java.awt.image.BufferedImage;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.util.Arrays;
import javax.imageio.ImageIO;

public class CompactPngTest {
    public static void main(String[] args) throws Exception {
        int w = 1280, h = 720;
        BufferedImage img = new BufferedImage(w,h,BufferedImage.TYPE_INT_ARGB);
        for (int y=0; y<h; y++) for (int x=0; x<w; x++)
            img.setRGB(x,y, (x<<24) | ((x%61)<<12) | (y%29));
        ByteArrayOutputStream buf = new ByteArrayOutputStream();
        ImageIO.write(img, "png", buf);
        byte[] raw = buf.toByteArray(), packed = CompactPng.pack(raw);
        BufferedImage out = ImageIO.read(new ByteArrayInputStream(packed));
        assert packed.length < raw.length / 2;
        assert CompactPng.pack(packed) == packed;
        byte[] quick = CompactPng.forUpload(raw);
        BufferedImage uploaded = ImageIO.read(new ByteArrayInputStream(quick));
        assert quick.length < raw.length && Arrays.equals(img.getRGB(0,0,w,h,null,0,w),
            uploaded.getRGB(0,0,w,h,null,0,w));
        assert CompactPng.pack(quick).length <= quick.length;
        assert Arrays.equals(img.getRGB(0,0,w,h,null,0,w),out.getRGB(0,0,w,h,null,0,w));
        System.out.println("ARGB matched: "+raw.length+" to "+packed.length);
        byte[] truncated = Arrays.copyOf(raw, raw.length-5);
        assert CompactPng.pack(truncated) == truncated;
        raw[50] ^= 1;
        assert CompactPng.pack(raw) == raw;
    }
}
