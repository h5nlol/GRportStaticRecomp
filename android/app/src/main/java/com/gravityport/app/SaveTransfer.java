package com.gravityport.app;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;

/**
 * Save import / export. The game's save lives in <files>/save/: data0000.bin, data0020.bin (game-written, identical on the Vita and Vita3K),
 * sce_sys/slot<N>.bin (our per-slot params) and/or sce_sys/sdslot.dat (Vita / Vita3K: all slot params in one file; the runtime reads it directly).
 * Import accepts a Vita3K / Vita savedata folder (ux0:user/00/savedata/PCSA00011, or any parent / the "save" folder of this port) or a .zip of it.
 * Only files matching the whitelist below are copied (no path traversal possible); the old save folder is moved to save_backup_<time>/ first.
 */
final class SaveTransfer {
    private static final Pattern DATA = Pattern.compile("data\\d{4}\\.bin", Pattern.CASE_INSENSITIVE);
    private static final Pattern SLOTBIN = Pattern.compile("slot\\d+\\.bin", Pattern.CASE_INSENSITIVE);

    private SaveTransfer() {
    }

    interface Entry {
        String path();

        InputStream open() throws IOException;
    }

    // ------------------------------------------------------------------ sources
    static List<Entry> listTree(final ContentResolver cr, final Uri tree) {
        List<Entry> out = new ArrayList<>();
        walk(cr, tree, DocumentsContract.getTreeDocumentId(tree), "", 0, out);
        return out;
    }

    private static void walk(final ContentResolver cr, final Uri tree, String docId, String prefix, int depth, List<Entry> out) {
        if (depth > 8 || out.size() > 5000) {
            return;
        }
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, docId);
        List<String[]> rows = new ArrayList<>();
        try (Cursor c = cr.query(children, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null)) {
            while (c != null && c.moveToNext()) {
                rows.add(new String[] {c.getString(0), c.getString(1), c.getString(2)});
            }
        } catch (Exception e) {
            return;
        }
        for (String[] r : rows) {
            if (DocumentsContract.Document.MIME_TYPE_DIR.equals(r[2])) {
                walk(cr, tree, r[0], prefix + r[1] + "/", depth + 1, out);
            } else {
                final Uri doc = DocumentsContract.buildDocumentUriUsingTree(tree, r[0]);
                final String p = prefix + r[1];
                out.add(new Entry() {
                    public String path() {
                        return p;
                    }

                    public InputStream open() throws IOException {
                        return cr.openInputStream(doc);
                    }
                });
            }
        }
    }

    static List<Entry> listZip(final ZipFile zf) {
        List<Entry> out = new ArrayList<>();
        for (Enumeration<? extends ZipEntry> en = zf.entries(); en.hasMoreElements(); ) {
            final ZipEntry ze = en.nextElement();
            if (ze.isDirectory()) {
                continue;
            }
            out.add(new Entry() {
                public String path() {
                    return ze.getName().replace('\\', '/');
                }

                public InputStream open() throws IOException {
                    return zf.getInputStream(ze);
                }
            });
        }
        return out;
    }

    // ------------------------------------------------------------------ import
    private static String dirName(String p) {
        int i = p.lastIndexOf('/');
        return i < 0 ? "" : p.substring(0, i + 1);   // keeps the trailing slash, "" = root
    }

    private static String baseName(String p) {
        return p.substring(p.lastIndexOf('/') + 1);
    }

    /** Relative path inside the save folder ("data0000.bin", "sce_sys/sdslot.dat"), or null if the entry is not a save file under base. */
    private static String rel(String path, String base) {
        if (!path.regionMatches(true, 0, base, 0, base.length())) {
            return null;
        }
        String r = path.substring(base.length());
        String n = baseName(r);
        if (r.equals(n) && DATA.matcher(n).matches()) {
            return n.toLowerCase(Locale.US);
        }
        if (r.length() == "sce_sys/".length() + n.length() && r.regionMatches(true, 0, "sce_sys/", 0, 8)
                && (n.equalsIgnoreCase("sdslot.dat") || SLOTBIN.matcher(n).matches())) {
            return "sce_sys/" + n.toLowerCase(Locale.US);
        }
        return null;
    }

    /** Returns a user-visible result message; throws IOException on failure. */
    static String importSave(List<Entry> all, File filesDir) throws IOException {
        // find the folder that holds the save: the one with the most recognisable files (tie: the shallowest)
        Map<String, Integer> score = new HashMap<>();
        for (Entry e : all) {
            String p = e.path().replace('\\', '/');
            String n = baseName(p);
            String base = null;
            if (DATA.matcher(n).matches()) {
                base = dirName(p);
            } else if (n.equalsIgnoreCase("sdslot.dat") || SLOTBIN.matcher(n).matches()) {
                String d = dirName(p);
                if (d.toLowerCase(Locale.US).endsWith("sce_sys/")) {
                    base = d.substring(0, d.length() - 8);
                }
            }
            if (base != null) {
                Integer s = score.get(base);
                score.put(base, (s == null ? 0 : s) + 1);
            }
        }
        if (score.isEmpty()) {
            throw new IOException("No Gravity Rush save found there (expected data0000.bin and sce_sys/sdslot.dat, "
                    + "usually in ux0/user/00/savedata/PCSA00011).");
        }
        String best = null;
        for (Map.Entry<String, Integer> s : score.entrySet()) {
            if (best == null || s.getValue() > score.get(best) || (s.getValue().equals(score.get(best)) && s.getKey().length() < best.length())) {
                best = s.getKey();
            }
        }
        List<Entry> use = new ArrayList<>();
        List<String> rels = new ArrayList<>();
        for (Entry e : all) {
            String r = rel(e.path().replace('\\', '/'), best);
            if (r != null) {
                use.add(e);
                rels.add(r);
            }
        }
        // stage into a temp folder first so a failed read never destroys the existing save
        File stage = new File(filesDir, "save_import_tmp");
        deleteRec(stage);
        int n = 0, bytes = 0;
        boolean haveData = false, haveSlots = false;
        for (int i = 0; i < use.size(); i++) {
            File dst = new File(stage, rels.get(i));
            dst.getParentFile().mkdirs();
            long len = 0;
            try (InputStream in = use.get(i).open(); OutputStream o = new FileOutputStream(dst)) {
                if (in == null) {
                    continue;
                }
                byte[] buf = new byte[65536];
                int k;
                while ((k = in.read(buf)) > 0) {
                    o.write(buf, 0, k);
                    len += k;
                    if (len > 64L * 1024 * 1024) {
                        throw new IOException("File too large: " + rels.get(i));
                    }
                }
            }
            if (len == 0) {
                dst.delete();   // empty files (e.g. a broken export) are never a real save
                continue;
            }
            n++;
            bytes += (int) Math.min(len, Integer.MAX_VALUE / 4);
            if (rels.get(i).startsWith("data")) {
                haveData = true;
            } else {
                haveSlots = true;
            }
        }
        if (!haveData) {
            deleteRec(stage);
            throw new IOException("The folder contains no save data (data0000.bin missing or empty).");
        }
        File save = new File(filesDir, "save");
        String backupNote = "no previous save";
        if (save.isDirectory() && hasFiles(save)) {
            String ts = new java.text.SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new java.util.Date());
            File bak = new File(filesDir, "save_backup_" + ts);
            if (!save.renameTo(bak)) {
                deleteRec(stage);
                throw new IOException("Could not back up the current save.");
            }
            backupNote = "previous save kept in " + bak.getName();
            pruneBackups(filesDir, 5);
        } else {
            deleteRec(save);
        }
        if (!stage.renameTo(save)) {
            throw new IOException("Could not move the imported save into place.");
        }
        return "Imported " + n + " files (" + (bytes / 1024) + " KiB)" + (haveSlots ? "" : ", no slot info (the game will find the data anyway)")
                + "; " + backupNote + ". Use Continue in the game.";
    }

    private static boolean hasFiles(File d) {
        File[] l = d.listFiles();
        if (l == null) {
            return false;
        }
        for (File f : l) {
            if (f.isFile() || hasFiles(f)) {
                return true;
            }
        }
        return false;
    }

    private static void pruneBackups(File filesDir, int keep) {
        File[] l = filesDir.listFiles((d, name) -> name.startsWith("save_backup_"));
        if (l == null || l.length <= keep) {
            return;
        }
        java.util.Arrays.sort(l);
        for (int i = 0; i < l.length - keep; i++) {
            deleteRec(l[i]);
        }
    }

    static void deleteRec(File f) {
        File[] l = f.listFiles();
        if (l != null) {
            for (File c : l) {
                deleteRec(c);
            }
        }
        f.delete();
    }

    /** Copies a picked .zip (content uri) to the cache and lists it. Caller closes the returned ZipFile and deletes the temp file. */
    static File copyToCache(ContentResolver cr, Uri u, File cacheDir) throws IOException {
        File tmp = new File(cacheDir, "save_import.zip");
        try (InputStream in = cr.openInputStream(u); OutputStream o = new FileOutputStream(tmp)) {
            if (in == null) {
                throw new IOException("Cannot open the file.");
            }
            byte[] buf = new byte[65536];
            int k;
            long total = 0;
            while ((k = in.read(buf)) > 0) {
                o.write(buf, 0, k);
                total += k;
                if (total > 256L * 1024 * 1024) {
                    throw new IOException("The zip is too large to be a save.");
                }
            }
        }
        return tmp;
    }

    // ------------------------------------------------------------------ export
    /** Zips <files>/save (save/data0000.bin, save/sce_sys/...) to the picked document. Returns a message. */
    static String exportSave(ContentResolver cr, File filesDir, Uri out) throws IOException {
        File save = new File(filesDir, "save");
        List<File> files = new ArrayList<>();
        collect(save, files);
        if (files.isEmpty()) {
            throw new IOException("There is no save to export yet.");
        }
        Collections.sort(files);
        int n = 0;
        try (OutputStream os = cr.openOutputStream(out, "wt"); ZipOutputStream z = new ZipOutputStream(os)) {
            if (os == null) {
                throw new IOException("Cannot write the chosen file.");
            }
            for (File f : files) {
                if (f.length() == 0) {
                    continue;
                }
                String name = "save/" + save.toURI().relativize(f.toURI()).getPath();
                z.putNextEntry(new ZipEntry(name));
                try (InputStream in = new FileInputStream(f)) {
                    byte[] buf = new byte[65536];
                    int k;
                    while ((k = in.read(buf)) > 0) {
                        z.write(buf, 0, k);
                    }
                }
                z.closeEntry();
                n++;
            }
        }
        return "Exported " + n + " files.";
    }

    private static void collect(File d, List<File> out) {
        File[] l = d.listFiles();
        if (l == null) {
            return;
        }
        for (File f : l) {
            if (f.isDirectory()) {
                collect(f, out);
            } else {
                out.add(f);
            }
        }
    }
}
