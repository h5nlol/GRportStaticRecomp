package com.gravityport.app;

/** JNI bridge to libgrimport.so (PKG -> game data importer, see cpp/import/gr_import.c). */
public final class GameImporter {
    public static final int PH_PREPARE = 0, PH_EXTRACT = 1, PH_DECRYPT = 2, PH_FINISH = 3;
    public static final int OK = 0, ERR_CANCELLED = 10;

    public interface Listener {
        /** return true to cancel the import */
        boolean onProgress(int phase, long done, long total, String item);
    }

    private static boolean loaded;

    private GameImporter() {
    }

    public static synchronized boolean load() {
        if (!loaded) {
            try {
                System.loadLibrary("grimport");
                loaded = true;
            } catch (UnsatisfiedLinkError e) {
                android.util.Log.e("GravityPort", "libgrimport missing: " + e);
            }
        }
        return loaded;
    }

    public static boolean isComplete(String filesDir) {
        return load() && nativeIsComplete(filesDir);
    }

    public static void deleteGame(String filesDir) {
        if (load()) {
            nativeDelete(filesDir);
        }
    }

    /** blocking; returns the native error code, message via {@link #message()} */
    public static int run(int pkgFd, long pkgSize, String zrif, byte[] rif, String filesDir, Listener l) {
        if (!load()) {
            return 99;
        }
        return nativeImport(pkgFd, pkgSize, zrif, rif, filesDir, l);
    }

    public static String message() {
        return loaded ? nativeMessage() : "The importer library is missing from this build.";
    }

    private static native int nativeImport(int fd, long size, String zrif, byte[] rif, String dest, Listener l);

    private static native String nativeMessage();

    private static native boolean nativeIsComplete(String dest);

    private static native int nativeDelete(String dest);
}
