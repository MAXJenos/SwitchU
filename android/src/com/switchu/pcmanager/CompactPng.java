package com.switchu.pcmanager;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.zip.CRC32;
import java.util.zip.Deflater;
import java.util.zip.DeflaterOutputStream;
import java.util.zip.Inflater;

// Work on PNG samples directly. Android Bitmap premultiplies alpha, losing RGB
// values under transparent pixels, and can also transform colour profiles.
final class CompactPng {
    private static final int LIMIT = 36 * 1024 * 1024;

    private static final class Candidate implements AutoCloseable {
        final Deflater encoder;
        final ByteArrayOutputStream buffer = new ByteArrayOutputStream();
        final DeflaterOutputStream stream;
        final int limit;
        Candidate(int limit, int level, boolean filtered) {
            encoder = new Deflater(level);
            this.limit = limit;
            if (filtered) encoder.setStrategy(Deflater.FILTERED);
            stream = new DeflaterOutputStream(buffer, encoder, 16384);
        }
        void write(byte[] block, int count) throws IOException {
            if (buffer.size() < limit) stream.write(block, 0, count);
        }
        Candidate best(Candidate previous) throws IOException {
            int max = previous == null ? limit : previous.buffer.size();
            if (buffer.size() >= max) return previous;
            stream.finish();
            return buffer.size() < max ? this : previous;
        }
        public void close() { encoder.end(); }
    }

    private static int paeth(int a, int b, int c) {
        int da = Math.abs(b-c), db = Math.abs(a-c), dc = Math.abs(a+b-2*c);
        return da <= db && da <= dc ? a : db <= dc ? b : c;
    }

    // A constant number of rows, even for a tall or highly compressed image.
    private static final class Rows {
        final int step;
        final byte[][] filters;
        final int[] scores = new int[5];
        byte[] above;
        int used;
        Rows(int length, int channels) {
            step = channels;
            above = new byte[length];
            filters = new byte[5][length];
            for (int f=0; f<5; f++) filters[f][0] = (byte)f;
        }
        byte[] adapt() throws IOException {
            byte[] row = filters[0];
            int type = row[0] & 255;
            if (type > 4) throw new IOException("PNG filter");
            row[0] = 0;
            java.util.Arrays.fill(scores, 0);
            for (int i=1; i<row.length; i++) {
                int left = i > step ? row[i-step] & 255 : 0;
                int up = above[i] & 255;
                int corner = i > step ? above[i-step] & 255 : 0;
                int avg = (left+up) >>> 1, p = paeth(left,up,corner);
                int prediction = type == 0 ? 0 : type == 1 ? left : type == 2 ? up : type == 3 ? avg : p;
                int sample = (row[i] + prediction) & 255;
                row[i] = (byte)sample;
                filters[1][i] = (byte)(sample-left);
                filters[2][i] = (byte)(sample-up);
                filters[3][i] = (byte)(sample-avg);
                filters[4][i] = (byte)(sample-p);
                for (int f=0; f<5; f++) scores[f] += Math.abs((int)filters[f][i]);
            }
            int best = 0;
            for (int f=1; f<5; f++) if (scores[f] < scores[best]) best = f;
            byte[] selected = filters[best];
            filters[0] = above;
            above = row;
            return selected;
        }
        void feed(byte[] block, int n, Candidate normal, Candidate filtered) throws IOException {
            int pos = 0;
            while (pos < n) {
                int count = Math.min(filters[0].length-used, n-pos);
                System.arraycopy(block,pos,filters[0],used,count);
                pos += count;
                used += count;
                if (used == filters[0].length) {
                    byte[] row = adapt();
                    if (normal != null) normal.write(row,used);
                    filtered.write(row,used);
                    used = 0;
                }
            }
        }
    }

    // Keep automatic uploads responsive. Manual optimization compares all strategies.
    static byte[] forUpload(byte[] data) { return pack(data, false); }
    static byte[] pack(byte[] data) { return pack(data, true); }

    private static byte[] pack(byte[] data, boolean thorough) {
        if (data.length < 45 || data.length > 8*1024*1024) return data;
        ByteBuffer src = ByteBuffer.wrap(data);
        if (src.getLong() != 0x89504e470d0a1a0aL || src.getInt(8) != 13 || src.getInt(12) != 0x49484452) return data;
        int width = src.getInt(16), height = src.getInt(20), color = data[25];
        int channels = color == 0 ? 1 : color == 2 ? 3 : color == 4 ? 2 : color == 6 ? 4 : 0;
        boolean adapt = channels > 0 && data[24] == 8 && data[26] == 0 && data[27] == 0 && data[28] == 0;
        if (width <= 0 || height <= 0 || width > 16384 || height > 16384) return data;
        int expected = (1 + width * channels) * height;
        if (adapt && expected > LIMIT) return data;
        int first = -1, end = -1, kind = 0;
        Inflater decoder = new Inflater();
        try (Candidate original = new Candidate(data.length,9,false);
             Candidate normal = adapt && thorough ? new Candidate(data.length,9,false) : null;
             Candidate filtered = adapt ? new Candidate(data.length,thorough ? 9 : 7,true) : null) {
            Rows rows = adapt ? new Rows(1 + width*channels, channels) : null;
            CRC32 crc = new CRC32();
            byte[] block = new byte[32768];
            int total = 0;
            while (src.remaining() >= 12) {
                int pos = src.position(), n = src.getInt();
                kind = src.getInt();
                if (n < 0 || n > src.remaining()-4 || kind == 0x6163544c) return data; // APNG
                src.position(pos+n+12);
                crc.reset(); crc.update(data, pos+4, n+4);
                if ((int)crc.getValue() != src.getInt(src.position()-4)) return data;
                if (kind == 0x49454e44 && (n != 0 || src.hasRemaining())) return data;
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
                    if (total > (adapt ? expected : LIMIT)) return data;
                    original.write(block,size);
                    if (adapt) rows.feed(block,size,normal,filtered);
                }
                if (decoder.getRemaining() != 0) return data;
            }
            if (src.hasRemaining() || kind != 0x49454e44 || !decoder.finished() || (adapt && total != expected)) return data;
            Candidate best = original.best(null);
            if (normal != null) best = normal.best(best);
            if (filtered != null) best = filtered.best(best);
            if (best == null || best.buffer.size()+12 >= end-first) return data;
            ByteArrayOutputStream out = best.buffer;
            ByteBuffer dst = ByteBuffer.allocate(data.length-(end-first)+out.size()+12);
            dst.put(data,0,first).putInt(out.size()).putInt(0x49444154).put(out.toByteArray());
            crc.reset(); crc.update(dst.array(), first+4, out.size()+4);
            dst.putInt((int)crc.getValue()).put(data,end,data.length-end);
            return dst.array();
        } catch (Exception | OutOfMemoryError e) { return data; }
        finally { decoder.end(); }
    }
}
