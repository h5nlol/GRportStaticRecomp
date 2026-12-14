package com.gravityport.app;

import android.content.Context;

import java.io.File;

/** Copies assets/shaders/* (+ meta/functions.json) to &lt;files&gt;/shaders when the APK changed (stamp = package lastUpdateTime). */
final class ShaderStore {
    interface Progress {
        void on(int done, int total);
    }

    private ShaderStore() {
    }

    private static String stamp(Context c) throws Exception {
        return String.valueOf(c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime);
    }

    private static File stampFile(Context c) {
        File dir = c.getExternalFilesDir(null);
        return dir == null ? null : new File(new File(dir, "shaders"), ".apkstamp");
    }

    /** true if the shaders for this APK are already extracted */
    static boolean upToDate(Context c) {
        try {
            File sf = stampFile(c);
            if (sf == null) return true;
            try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(sf))) {
                return stamp(c).equals(r.readLine());
            }
        } catch (Exception e) {
            return false;
        }
    }

    /** blocking; p may be null. No-op when up to date. */
    static void ensure(Context c, Progress p) {
        try {
            File dir = c.getExternalFilesDir(null);
            if (dir == null || upToDate(c)) return;
            File out = new File(dir, "shaders");
            out.mkdirs();
            String[] names = c.getAssets().list("shaders");
            if (names == null || names.length == 0) return;
            byte[] buf = new byte[65536];
            int i = 0;
            for (String n : names) {
                try (java.io.InputStream in = c.getAssets().open("shaders/" + n);
                     java.io.OutputStream os = new java.io.FileOutputStream(new File(out, n))) {
                    int k;
                    while ((k = in.read(buf)) > 0) os.write(buf, 0, k);
                }
                if (p != null && (++i % 8 == 0 || i == names.length)) p.on(i, names.length);
            }
            File meta = new File(dir, "meta");
            meta.mkdirs();
            try (java.io.InputStream in = c.getAssets().open("meta/functions.json");
                 java.io.OutputStream os = new java.io.FileOutputStream(new File(meta, "functions.json"))) {
                int k;
                while ((k = in.read(buf)) > 0) os.write(buf, 0, k);
            } catch (java.io.IOException ignored) {   // symbol names are optional (crash reports only)
            }
            try (java.io.FileWriter w = new java.io.FileWriter(stampFile(c))) {
                w.write(stamp(c));
            }
        } catch (Exception e) {
            android.util.Log.e("GravityPort", "shader extract failed: " + e);
        }
    }
}
