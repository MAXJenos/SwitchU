package com.switchu.pcmanager;

import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.util.zip.CRC32;
import java.util.zip.Deflater;
import java.util.zip.DeflaterOutputStream;
import java.util.zip.Inflater;

// Preserve filtered scanlines, colour profiles, transparency and all metadata.
final class CompactPng {
    static byte[] pack(byte[] data) {
        if (data.length < 45 || data.length > 8*1024*1024) return data;
        ByteBuffer src = ByteBuffer.wrap(data);
        if (src.getLong() != 0x89504e470d0a1a0aL) return data;
        int first = -1, end = -1, kind = 0;
        Inflater decoder = new Inflater();
        Deflater encoder = new Deflater(9);
        try {
            CRC32 crc = new CRC32();
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            DeflaterOutputStream compressed = new DeflaterOutputStream(out, encoder, 16384);
            byte[] block = new byte[32768];
            int total = 0;
            while (src.remaining() >= 12) {
                int pos = src.position(), n = src.getInt();
                kind = src.getInt();
                if (n < 0 || n > src.remaining()-4 || kind == 0x6163544c) return data; // APNG
                src.position(pos+n+12);
                crc.reset(); crc.update(data, pos+4, n+4);
                if ((int)crc.getValue() != src.getInt(src.position()-4)) return data;
                if (kind != 0x49444154) continue;
                if (first < 0) first = pos;
                else if (end != pos || decoder.finished()) return data;
                end = src.position();
                decoder.setInput(data, pos+8, n);
                while (!decoder.finished()) {
                    int size = decoder.inflate(block);
                    if (size == 0) {
                        if (decoder.needsInput() || decoder.finished()) break;
                        return data;
                    }
                    total += size;
                    if (total > 36*1024*1024 || out.size() > data.length) return data;
                    compressed.write(block,0,size);
                }
                if (decoder.getRemaining() != 0) return data;
            }
            if (src.hasRemaining() || kind != 0x49454e44 || !decoder.finished()) return data;
            compressed.finish();
            if (out.size()+12 >= end-first) return data;
            ByteBuffer dst = ByteBuffer.allocate(data.length-(end-first)+out.size()+12);
            dst.put(data,0,first).putInt(out.size()).putInt(0x49444154).put(out.toByteArray());
            crc.reset(); crc.update(dst.array(), first+4, out.size()+4);
            dst.putInt((int)crc.getValue()).put(data,end,data.length-end);
            return dst.array();
        } catch (Exception | OutOfMemoryError e) { return data; }
        finally { decoder.end(); encoder.end(); }
    }
}
