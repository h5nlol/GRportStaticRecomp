package com.gravityport.app;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * Reads the save slots the runtime keeps in <files>/save/sce_sys (slot&lt;N&gt;.bin, or the Vita/Vita3K sdslot.dat as fallback;
 * same logic as runtime/core/stubs.c). Layout of a SceAppUtilSlotParam (0x34C bytes): status u32 @0, title[64] @4 (slot name,
 * e.g. "Auto-Save"), subtitle[128] @0x44 (episode), detail[512] @0xC4 (play time, reputation, gems), iconPath[64] @0x2C4,
 * userParam @0x304, sizeKiB @0x308, SceDateTime @0x30C (year, month, day, hour, minute, second: u16 each).
 */
final class SaveSlots {
    static final int PARAM_SIZE = 0x34C;

    static final class Slot {
        int id;
        String title = "", episode = "", detail = "";
        int year, month, day, hour, minute, second;

        long key() {
            return ((((((long) year * 13 + month) * 32 + day) * 24 + hour) * 60 + minute) * 60 + second);
        }

        String date() {
            if (year == 0) return "";
            return String.format(Locale.US, "%02d/%02d/%04d %02d:%02d", month, day, year, hour, minute);
        }

        String name() {
            return title.isEmpty() ? "Slot " + id : title;
        }
    }

    private SaveSlots() {
    }

    private static String cstr(byte[] b, int off, int len) {
        int n = 0;
        while (n < len && b[off + n] != 0) n++;
        return new String(b, off, n, StandardCharsets.UTF_8).trim();
    }

    private static Slot parse(int id, byte[] b) {
        Slot s = new Slot();
        s.id = id;
        s.title = cstr(b, 4, 64);
        s.episode = cstr(b, 0x44, 128);
        s.detail = cstr(b, 0xC4, 512);
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        s.year = bb.getShort(0x30C) & 0xFFFF;
        s.month = bb.getShort(0x30E) & 0xFFFF;
        s.day = bb.getShort(0x310) & 0xFFFF;
        s.hour = bb.getShort(0x312) & 0xFFFF;
        s.minute = bb.getShort(0x314) & 0xFFFF;
        s.second = bb.getShort(0x316) & 0xFFFF;
        return s;
    }

    /** all existing slots, newest first */
    static List<Slot> list(String filesDir) {
        List<Slot> out = new ArrayList<>();
        File sys = new File(filesDir, "save/sce_sys");
        RandomAccessFile sd = null;
        try {
            File sdf = new File(sys, "sdslot.dat");
            if (sdf.isFile()) {
                RandomAccessFile f = new RandomAccessFile(sdf, "r");
                byte[] h = new byte[4];
                if (f.read(h) == 4 && h[0] == 'S' && h[1] == 'D' && h[2] == 'S' && h[3] == 'L') sd = f;
                else f.close();
            }
        } catch (IOException ignored) {
        }
        for (int id = 0; id < 256; id++) {
            byte[] b = new byte[PARAM_SIZE];
            boolean ok = false;
            File f = new File(sys, "slot" + id + ".bin");
            if (f.isFile()) {
                try (FileInputStream in = new FileInputStream(f)) {
                    int n = 0, k;
                    while (n < b.length && (k = in.read(b, n, b.length - n)) > 0) n += k;
                    ok = n > 0x30C;
                } catch (IOException ignored) {
                }
            } else if (sd != null) {
                try {
                    sd.seek(0x400L + id * 0x400L);
                    sd.readFully(b);
                    boolean any = false;
                    for (byte x : b) if (x != 0) { any = true; break; }
                    int year = (b[0x30C] & 0xFF) | ((b[0x30D] & 0xFF) << 8);
                    ok = any && !(b[4] == 0 && year == 0);   // empty title and no date = unused
                } catch (IOException ignored) {
                }
            }
            if (ok) out.add(parse(id, b));
        }
        if (sd != null) {
            try { sd.close(); } catch (IOException ignored) { }
        }
        Collections.sort(out, (a, c) -> Long.compare(c.key(), a.key()));
        return out;
    }
}
