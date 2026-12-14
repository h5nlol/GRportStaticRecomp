package com.gravityport.app;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.os.Build;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/** Crash diagnostics: records why the previous process died (ApplicationExitInfo, API 30+) and Java uncaught exceptions.
 *  Call {@link #onAppStart} BEFORE the native thread starts: native rotates gravityport.log -> gravityport_prev.log
 *  later, so what is appended here ends up in the "previous log". */
final class CrashDiag {
    private static final String TAG = "GravityPort";
    private static final String JAVA_CRASH = "crash_java.txt";
    private static final String MARK = "exitreason_last.txt";
    private static boolean installed;

    interface NativeLog { void log(String s); }

    private CrashDiag() { }

    static File dir(Context c) {
        File d = c.getExternalFilesDir(null);
        return d != null ? d : c.getFilesDir();
    }

    static void onAppStart(Context c) {
        try { reportPrevious(c); } catch (Throwable t) { Log.w(TAG, "exit-reason capture failed", t); }
    }

    static void installHandler(Context c, NativeLog nlog) {
        if (installed) return;
        installed = true;
        final File f = new File(dir(c), JAVA_CRASH);
        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((th, ex) -> {
            try {
                StringWriter sw = new StringWriter();
                ex.printStackTrace(new PrintWriter(sw));
                String s = "UNCAUGHT JAVA EXCEPTION " + stamp(System.currentTimeMillis()) + " pid " + android.os.Process.myPid()
                        + " thread '" + th.getName() + "'\n" + sw;
                Log.e(TAG, s);
                try (FileOutputStream o = new FileOutputStream(f, false)) {   // survives even if the native log is lost
                    o.write(s.getBytes(StandardCharsets.UTF_8));
                    o.getFD().sync();
                } catch (Throwable ignored) { }
                if (nlog != null) { try { nlog.log(s); } catch (Throwable ignored) { } }
            } catch (Throwable ignored) { }
            if (prev != null) prev.uncaughtException(th, ex);
        });
    }

    private static String stamp(long ms) {
        return new SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.US).format(new Date(ms));
    }

    private static String reasonName(int r) {
        switch (r) {
            case 0: return "UNKNOWN";
            case 1: return "EXIT_SELF";
            case 2: return "SIGNALED";
            case 3: return "LOW_MEMORY";
            case 4: return "CRASH";
            case 5: return "CRASH_NATIVE";
            case 6: return "ANR";
            case 7: return "INITIALIZATION_FAILURE";
            case 8: return "PERMISSION_CHANGE";
            case 9: return "EXCESSIVE_RESOURCE_USAGE";
            case 10: return "USER_REQUESTED";
            case 11: return "USER_STOPPED";
            case 12: return "DEPENDENCY_DIED";
            case 13: return "OTHER";
            case 14: return "FREEZER";
            case 15: return "PACKAGE_STATE_CHANGE";
            case 16: return "PACKAGE_UPDATED";
            default: return "REASON_" + r;
        }
    }

    private static void reportPrevious(Context c) throws Exception {
        File d = dir(c);
        StringBuilder sb = new StringBuilder();
        File jc = new File(d, JAVA_CRASH);
        if (jc.exists()) {
            sb.append("==== previous run: Java crash record (crash_java.txt) ====\n");
            sb.append(new String(readCapped(new java.io.FileInputStream(jc), 32 * 1024), StandardCharsets.UTF_8)).append('\n');
            jc.delete();
        }
        if (Build.VERSION.SDK_INT >= 30) {
            File mark = new File(d, MARK);
            long last = 0;
            try { last = Long.parseLong(new String(readCapped(new java.io.FileInputStream(mark), 64), StandardCharsets.UTF_8).trim()); }
            catch (Throwable ignored) { }
            ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
            List<ApplicationExitInfo> l = am.getHistoricalProcessExitReasons(c.getPackageName(), 0, 5);
            long newest = last;
            for (ApplicationExitInfo e : l) {
                if (e.getTimestamp() <= last) continue;
                newest = Math.max(newest, e.getTimestamp());
                int r = e.getReason();
                sb.append("==== exit reason: ").append(stamp(e.getTimestamp())).append(" process '").append(e.getProcessName())
                  .append("' pid ").append(e.getPid()).append(" reason ").append(reasonName(r)).append('(').append(r)
                  .append(") status ").append(e.getStatus()).append(" importance ").append(e.getImportance())
                  .append(" pss ").append(e.getPss()).append("KB rss ").append(e.getRss()).append("KB desc '")
                  .append(e.getDescription()).append("' ====\n");
                if (r == ApplicationExitInfo.REASON_ANR || r == ApplicationExitInfo.REASON_CRASH_NATIVE) {
                    try (InputStream in = e.getTraceInputStream()) {
                        if (in != null) {
                            byte[] b = readCapped(in, 64 * 1024);
                            StringBuilder t = new StringBuilder();
                            int lines = 0;
                            for (byte x : b) {   // tombstones may be protobuf: keep printable text only
                                char ch = (char) (x & 0xff);
                                if (ch == '\n') { if (++lines >= 300) break; t.append('\n'); }
                                else if (ch == '\t' || (ch >= 32 && ch < 127)) t.append(ch);
                                else t.append('.');
                            }
                            sb.append("---- trace (first 300 lines / 64KB) ----\n").append(t).append("\n---- end trace ----\n");
                        } else sb.append("(no trace stream)\n");
                    } catch (Throwable t) { sb.append("(trace read failed: ").append(t).append(")\n"); }
                }
            }
            if (newest > last) {
                try (FileOutputStream o = new FileOutputStream(mark, false)) { o.write(Long.toString(newest).getBytes()); }
            }
        }
        if (sb.length() == 0) return;
        Log.w(TAG, sb.toString());
        try (FileOutputStream o = new FileOutputStream(new File(d, "gravityport.log"), true)) {   // becomes gravityport_prev.log
            o.write(("\n" + sb).getBytes(StandardCharsets.UTF_8));
            o.getFD().sync();
        }
    }

    private static byte[] readCapped(InputStream in, int cap) throws Exception {
        try (InputStream i = in) {
            java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while (bo.size() < cap && (n = i.read(buf, 0, Math.min(buf.length, cap - bo.size()))) > 0) bo.write(buf, 0, n);
            return bo.toByteArray();
        }
    }
}
