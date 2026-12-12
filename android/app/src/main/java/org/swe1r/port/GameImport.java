package org.swe1r.port;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.ArrayDeque;
import java.util.List;

/**
 * Copies the game out of its CD image into a folder the port can run from: SWEP1RCR.EXE and
 * the data/ folder next to it (on the Racer CD, /gnome). The files are written to a staging
 * folder first and moved into place at the end, the EXE last, so an interrupted import never
 * looks like a complete game (see port_android_has_game in src/Port/port_android.c).
 * No Android classes, so it can be tested on a desktop JVM.
 */
public final class GameImport {
    public interface Progress {
        /** Bytes copied so far, of total; the file being copied. */
        void update(long done, long total, String file);
        boolean cancelled();
    }

    public static final String EXE = "SWEP1RCR.EXE";
    public static final String DATA = "data";
    private static final String STAGING = "import.tmp";

    private GameImport() {}

    /** True when dir holds data/ and the EXE (any case), as the native side checks. */
    public static boolean hasGame(File dir) {
        if (dir == null)
            return false;
        String[] names = dir.list();
        if (names == null)
            return false;
        boolean data = false;
        boolean exe = false;
        for (String n : names) {
            if (n.equalsIgnoreCase(DATA) && new File(dir, n).isDirectory())
                data = true;
            if (n.equalsIgnoreCase(EXE) && new File(dir, n).isFile())
                exe = true;
        }
        return data && exe;
    }

    /** The image's directory holding the EXE and a data/ folder, or null. */
    public static IsoImage.Entry findGameDir(IsoImage iso) throws IOException {
        ArrayDeque<IsoImage.Entry> queue = new ArrayDeque<>();
        queue.add(iso.root());
        int visited = 0;
        while (!queue.isEmpty() && visited++ < 2000) {
            IsoImage.Entry dir = queue.poll();
            boolean exe = false;
            boolean data = false;
            List<IsoImage.Entry> children = iso.list(dir);
            for (IsoImage.Entry e : children) {
                if (!e.directory && e.name.equalsIgnoreCase(EXE))
                    exe = true;
                if (e.directory && e.name.equalsIgnoreCase(DATA))
                    data = true;
            }
            if (exe && data)
                return dir;
            for (IsoImage.Entry e : children)
                if (e.directory)
                    queue.add(e);
        }
        return null;
    }

    /** Bytes the import writes: the EXE and everything under data/. */
    public static long sizeOf(IsoImage iso, IsoImage.Entry gameDir) throws IOException {
        long total = 0;
        for (IsoImage.Entry e : iso.list(gameDir)) {
            if (!e.directory && e.name.equalsIgnoreCase(EXE))
                total += e.size;
            if (e.directory && e.name.equalsIgnoreCase(DATA))
                total += treeSize(iso, e);
        }
        return total;
    }

    /**
     * Copies the game from gameDir of the image into dest (which then holds data/ and the EXE).
     * Saves already in dest/data/player and dest/data/config are kept.
     */
    public static void run(IsoImage iso, IsoImage.Entry gameDir, File dest, Progress progress) throws IOException {
        File staging = new File(dest, STAGING);
        deleteTree(staging);
        if (!staging.mkdirs())
            throw new IOException("cannot create " + staging);

        long total = sizeOf(iso, gameDir);
        long[] done = { 0 };
        IsoImage.Entry exe = null;
        IsoImage.Entry data = null;
        for (IsoImage.Entry e : iso.list(gameDir)) {
            if (!e.directory && e.name.equalsIgnoreCase(EXE))
                exe = e;
            if (e.directory && e.name.equalsIgnoreCase(DATA))
                data = e;
        }
        if (exe == null || data == null)
            throw new IOException("the image has no " + EXE + " with a data folder");

        byte[] buf = new byte[256 * 1024];
        copyTree(iso, data, new File(staging, DATA), buf, done, total, progress, DATA);
        copyFile(iso, exe, new File(staging, EXE), buf, done, total, progress, EXE);

        // Into place: keep saves the player already has, then data/, then the EXE last.
        File oldData = findChild(dest, DATA);
        File newData = new File(staging, DATA);
        if (oldData != null) {
            for (String keep : new String[] { "player", "config" }) {
                File from = findChild(oldData, keep);
                if (from == null)
                    continue;
                File to = findChild(newData, keep);
                if (to == null)
                    to = new File(newData, keep);
                copyLocalTree(from, to);
            }
            deleteTree(oldData);
        }
        File oldExe = findChild(dest, EXE);
        if (oldExe != null && !oldExe.delete())
            throw new IOException("cannot replace " + oldExe);
        if (!newData.renameTo(new File(dest, DATA)))
            throw new IOException("cannot move the data folder into place");
        if (!new File(staging, EXE).renameTo(new File(dest, EXE)))
            throw new IOException("cannot move " + EXE + " into place");
        deleteTree(staging);
    }

    /** Removes what an interrupted import left behind. */
    public static void cleanUp(File dest) {
        deleteTree(new File(dest, STAGING));
    }

    private static long treeSize(IsoImage iso, IsoImage.Entry dir) throws IOException {
        long total = 0;
        for (IsoImage.Entry e : iso.list(dir))
            total += e.directory ? treeSize(iso, e) : e.size;
        return total;
    }

    private static void copyTree(IsoImage iso, IsoImage.Entry dir, File to, byte[] buf, long[] done, long total,
                                 Progress progress, String path) throws IOException {
        if (!to.isDirectory() && !to.mkdirs())
            throw new IOException("cannot create " + to);
        for (IsoImage.Entry e : iso.list(dir)) {
            String p = path + "/" + e.name;
            if (e.directory)
                copyTree(iso, e, new File(to, e.name), buf, done, total, progress, p);
            else
                copyFile(iso, e, new File(to, e.name), buf, done, total, progress, p);
        }
    }

    private static void copyFile(IsoImage iso, IsoImage.Entry e, File to, byte[] buf, long[] done, long total,
                                 Progress progress, String path) throws IOException {
        try (FileOutputStream out = new FileOutputStream(to)) {
            long offset = 0;
            while (offset < e.size) {
                if (progress.cancelled())
                    throw new IOException("cancelled");
                int n = iso.read(e, offset, buf, buf.length);
                if (n <= 0)
                    throw new IOException("short read in " + path);
                out.write(buf, 0, n);
                offset += n;
                done[0] += n;
                progress.update(done[0], total, path);
            }
        }
    }

    private static File findChild(File dir, String name) {
        String[] names = dir.list();
        if (names == null)
            return null;
        for (String n : names)
            if (n.equalsIgnoreCase(name))
                return new File(dir, n);
        return null;
    }

    private static void copyLocalTree(File from, File to) throws IOException {
        if (from.isDirectory()) {
            if (!to.isDirectory() && !to.mkdirs())
                throw new IOException("cannot create " + to);
            String[] names = from.list();
            if (names != null)
                for (String n : names)
                    copyLocalTree(new File(from, n), new File(to, n));
            return;
        }
        try (java.io.FileInputStream in = new java.io.FileInputStream(from);
             FileOutputStream out = new FileOutputStream(to)) {
            byte[] buf = new byte[64 * 1024];
            int n;
            while ((n = in.read(buf)) > 0)
                out.write(buf, 0, n);
        }
    }

    static void deleteTree(File f) {
        File[] children = f.listFiles();
        if (children != null)
            for (File c : children)
                deleteTree(c);
        f.delete();
    }

    /** Desktop test: java GameImport.java image.iso destdir */
    public static void main(String[] args) throws IOException {
        try (java.io.RandomAccessFile raf = new java.io.RandomAccessFile(args[0], "r")) {
            IsoImage iso = new IsoImage(raf.getChannel());
            IsoImage.Entry dir = findGameDir(iso);
            if (dir == null)
                throw new IOException("no game in the image");
            File dest = new File(args[1]);
            dest.mkdirs();
            final long[] last = { -1 };
            run(iso, dir, dest, new Progress() {
                public void update(long done, long total, String file) {
                    long pct = done * 100 / Math.max(1, total);
                    if (pct != last[0]) { last[0] = pct; System.out.println(pct + "% " + file); }
                }
                public boolean cancelled() { return false; }
            });
            System.out.println("game in " + dir.name + ", hasGame=" + hasGame(dest));
        }
    }
}
