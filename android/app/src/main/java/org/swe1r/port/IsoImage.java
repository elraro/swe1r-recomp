package org.swe1r.port;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * Reads files out of a CD image: ISO 9660 with Joliet names when present, else the primary
 * names (the Racer CD has no Joliet tree, but long mixed-case names in the primary one). Takes
 * plain 2048-byte-sector images (.iso) and raw 2352-byte-sector ones (.bin/.img, mode 1 or
 * mode 2 form 1). Uses only java.nio, so it runs on a desktop JVM as well.
 */
public final class IsoImage {
    /** A file or directory of the image. */
    public static final class Entry {
        public final String name;
        public final boolean directory;
        final long extent;   // first logical block
        public final long size;

        Entry(String name, boolean directory, long extent, long size) {
            this.name = name;
            this.directory = directory;
            this.extent = extent;
            this.size = size;
        }
    }

    private static final int BLOCK = 2048;

    private final FileChannel channel;
    private final int sectorSize;   // 2048 or 2352
    private final int sectorOffset; // where the 2048 data bytes start in a sector
    private final boolean joliet;
    private final Entry root;

    public IsoImage(FileChannel channel) throws IOException {
        this.channel = channel;
        int[][] layouts = { { 2048, 0 }, { 2352, 16 }, { 2352, 24 } };
        int[] found = null;
        for (int[] layout : layouts) {
            byte[] vd = readRaw(layout[0], layout[1], 16, 6);
            if (vd != null && vd[1] == 'C' && vd[2] == 'D' && vd[3] == '0' && vd[4] == '0' && vd[5] == '1') {
                found = layout;
                break;
            }
        }
        if (found == null)
            throw new IOException("not an ISO 9660 CD image");
        sectorSize = found[0];
        sectorOffset = found[1];

        byte[] primaryRoot = null;
        byte[] jolietRoot = null;
        for (long sector = 16; sector < 16 + 64; sector++) {
            byte[] vd = readBlock(sector, 1);
            int type = vd[0] & 0xff;
            if (type == 255)
                break;
            if (type == 1 && primaryRoot == null)
                primaryRoot = slice(vd, 156, 34);
            // Joliet: a supplementary descriptor with escape sequence %/@, %/C or %/E
            if (type == 2 && vd[88] == '%' && vd[89] == '/' && (vd[90] == '@' || vd[90] == 'C' || vd[90] == 'E'))
                jolietRoot = slice(vd, 156, 34);
        }
        if (primaryRoot == null && jolietRoot == null)
            throw new IOException("no ISO 9660 volume descriptor");
        joliet = jolietRoot != null;
        byte[] r = joliet ? jolietRoot : primaryRoot;
        root = new Entry("", true, u32(r, 2), u32(r, 10));
    }

    public Entry root() {
        return root;
    }

    /** The entries of a directory, without "." and "..". */
    public List<Entry> list(Entry dir) throws IOException {
        List<Entry> out = new ArrayList<>();
        if (!dir.directory)
            return out;
        int blocks = (int) ((dir.size + BLOCK - 1) / BLOCK);
        byte[] data = readBlock(dir.extent, blocks);
        int end = (int) Math.min(dir.size, data.length);
        int i = 0;
        while (i < end) {
            int len = data[i] & 0xff;
            if (len == 0) { // records do not cross sectors: the rest of this one is padding
                i = (i / BLOCK + 1) * BLOCK;
                continue;
            }
            if (i + len > data.length || len < 34)
                break;
            int flags = data[i + 25] & 0xff;
            int nameLen = data[i + 32] & 0xff;
            if (33 + nameLen > len)
                break;
            boolean isDir = (flags & 2) != 0;
            if (!(nameLen == 1 && (data[i + 33] == 0 || data[i + 33] == 1))) {
                String name = joliet
                        ? new String(data, i + 33, nameLen & ~1, StandardCharsets.UTF_16BE)
                        : new String(data, i + 33, nameLen, StandardCharsets.ISO_8859_1);
                int semi = name.indexOf(';');
                if (semi >= 0)
                    name = name.substring(0, semi);
                if (!isDir && name.endsWith("."))
                    name = name.substring(0, name.length() - 1);
                if ((flags & 0x80) != 0)
                    throw new IOException("multi-extent file in the image: " + name);
                if (!name.isEmpty())
                    out.add(new Entry(name, isDir, u32(data, i + 2), u32(data, i + 10)));
            }
            i += len;
        }
        return out;
    }

    /** Reads `length` bytes of file `e` from `offset` into `dst`. */
    public int read(Entry e, long offset, byte[] dst, int length) throws IOException {
        long remaining = e.size - offset;
        if (remaining <= 0)
            return 0;
        int n = (int) Math.min(length, remaining);
        if (sectorSize == BLOCK) {
            readFully(e.extent * BLOCK + offset, dst, 0, n);
            return n;
        }
        int done = 0;
        while (done < n) {
            long pos = offset + done;
            long sector = e.extent + pos / BLOCK;
            int inSector = (int) (pos % BLOCK);
            int chunk = Math.min(n - done, BLOCK - inSector);
            readFully(sector * sectorSize + sectorOffset + inSector, dst, done, chunk);
            done += chunk;
        }
        return n;
    }

    private byte[] readBlock(long sector, int count) throws IOException {
        byte[] out = new byte[count * BLOCK];
        for (int k = 0; k < count; k++)
            readFully((sector + k) * sectorSize + sectorOffset, out, k * BLOCK, BLOCK);
        return out;
    }

    private byte[] readRaw(int size, int offset, long sector, int length) throws IOException {
        long pos = sector * size + offset;
        if (pos + length > channel.size())
            return null;
        byte[] out = new byte[length];
        readFully(pos, out, 0, length);
        return out;
    }

    private void readFully(long pos, byte[] dst, int off, int len) throws IOException {
        ByteBuffer buf = ByteBuffer.wrap(dst, off, len);
        while (buf.hasRemaining()) {
            int n = channel.read(buf, pos + (buf.position() - off));
            if (n < 0)
                throw new IOException("the image ends early");
        }
    }

    private static byte[] slice(byte[] b, int off, int len) {
        byte[] out = new byte[len];
        System.arraycopy(b, off, out, 0, len);
        return out;
    }

    private static long u32(byte[] b, int off) {
        return (b[off] & 0xffL) | (b[off + 1] & 0xffL) << 8 | (b[off + 2] & 0xffL) << 16 | (b[off + 3] & 0xffL) << 24;
    }
}
