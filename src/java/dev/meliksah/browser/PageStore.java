package dev.meliksah.browser;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.Comparator;
import java.util.zip.CRC32;

// The last pages the user saw, on disk, so a restored tab or a back/forward step can show
// a page before the network answers. One file per page, named by a hash of the URL; the
// directory listing is the index, so there is no index file to get out of step with the
// data. Chosen over one append-only data file + index by measurement
// (tests/measure/PageStoreBench.java, logs/171407-measure-pagestore.log, store full at 30
// pages / 22 MB): the append layout restored one page 0.27 ms faster (2.13 vs 2.40 ms) but
// saved 6x slower at steady state (81.8 vs 13.8 ms), because every eviction rewrites the
// live data. A cold start loads one page (the active tab's), so 0.27 ms is all it gains.
//
// Page file, big-endian: int magic 'BPAG', int version, long fetched-at ms, int CRC-32 of
// the rest, then strings (int byte length + UTF-8): url, final url, title, html. A file
// that fails any check is deleted and reads as missing.
//
// Called from the network threads (load while navigating, save after a fetch): every
// method is synchronized, the store is small and the work is I/O anyway.
final class PageStore {
    static final int MAGIC = 0x42504147;  // "BPAG"
    static final int VERSION = 1;
    static final int DEFAULT_MAXIMUM_PAGES = 30;
    static final long DEFAULT_MAXIMUM_BYTES = 25L << 20;
    private static final String SUFFIX = ".page";

    static final class Stored {
        final String url;
        final String finalUrl;
        final String title;
        final long fetchedAt;
        final String html;

        Stored(String url, String finalUrl, String title, long fetchedAt, String html) {
            this.url = url;
            this.finalUrl = finalUrl;
            this.title = title;
            this.fetchedAt = fetchedAt;
            this.html = html;
        }
    }

    private final File directory;
    private final int maximumPages;
    private final long maximumBytes;

    PageStore(File directory, int maximumPages, long maximumBytes) {
        this.directory = directory;
        this.maximumPages = maximumPages;
        this.maximumBytes = maximumBytes;
        directory.mkdirs();
    }

    // 64-bit FNV-1a of the URL's UTF-8: a file name with no characters a filesystem could
    // object to. A collision is caught by the URL stored inside the file.
    static String fileName(String url) {
        long hash = 0xcbf29ce484222325L;
        for (byte value : url.getBytes(StandardCharsets.UTF_8)) {
            hash ^= value & 0xFF;
            hash *= 0x100000001b3L;
        }
        return String.format("%016x", hash) + SUFFIX;
    }

    synchronized Stored load(String url) {
        File file = new File(directory, fileName(url));
        if (!file.exists()) {
            return null;
        }
        try {
            if (file.length() > maximumBytes + 4096) {
                throw new IOException("larger than the whole store");
            }
            Stored stored = decode(Files.readAllBytes(file.toPath()));
            if (!stored.url.equals(url)) {
                return null;  // another URL with the same hash owns this file
            }
            return stored;
        } catch (IOException | RuntimeException bad) {
            file.delete();
            return null;
        }
    }

    // Writes the page (atomically), then evicts the oldest pages past either cap. A page
    // bigger than the whole byte cap is not kept at all.
    synchronized void save(String url, String finalUrl, String title, long fetchedAt, String html) throws IOException {
        byte[] bytes = encode(new Stored(url, finalUrl, title == null ? "" : title, fetchedAt, html));
        if (bytes.length > maximumBytes) {
            return;
        }
        String name = fileName(url);
        Session.writeAtomically(directory, name, bytes);
        File written = new File(directory, name);
        // The mtime is the age eviction goes by; set it explicitly so it is the fetch time,
        // not whenever the write happened to land.
        written.setLastModified(fetchedAt);
        evict(written);
    }

    private void evict(File keep) {
        File[] files = directory.listFiles((parent, name) -> name.endsWith(SUFFIX));
        if (files == null) {
            return;
        }
        Arrays.sort(files, Comparator.comparingLong(File::lastModified));
        long total = 0;
        for (File file : files) {
            total += file.length();
        }
        int count = files.length;
        for (int index = 0; index < files.length && (count > maximumPages || total > maximumBytes); index++) {
            if (files[index].equals(keep)) {
                continue;
            }
            long length = files[index].length();
            if (files[index].delete()) {
                count--;
                total -= length;
            }
        }
    }

    // Pages and bytes on disk now, for tests and the measurement.
    synchronized long[] usage() {
        File[] files = directory.listFiles((parent, name) -> name.endsWith(SUFFIX));
        long total = 0;
        int count = files == null ? 0 : files.length;
        for (int index = 0; index < count; index++) {
            total += files[index].length();
        }
        return new long[] {count, total};
    }

    static byte[] encode(Stored stored) {
        ByteArrayOutputStream bodyBytes = new ByteArrayOutputStream(stored.html.length() + 512);
        try (DataOutputStream body = new DataOutputStream(bodyBytes)) {
            writeString(body, stored.url);
            writeString(body, stored.finalUrl);
            writeString(body, stored.title);
            writeString(body, stored.html);
        } catch (IOException impossible) {
            throw new IllegalStateException(impossible);
        }
        byte[] rest = bodyBytes.toByteArray();
        CRC32 crc = new CRC32();
        crc.update(rest);
        ByteArrayOutputStream fileBytes = new ByteArrayOutputStream(rest.length + 20);
        try (DataOutputStream file = new DataOutputStream(fileBytes)) {
            file.writeInt(MAGIC);
            file.writeInt(VERSION);
            file.writeLong(stored.fetchedAt);
            file.writeInt((int) crc.getValue());
            file.write(rest);
        } catch (IOException impossible) {
            throw new IllegalStateException(impossible);
        }
        return fileBytes.toByteArray();
    }

    static Stored decode(byte[] bytes) throws IOException {
        if (bytes.length < 20) {
            throw new IOException("shorter than the header");
        }
        DataInputStream file = new DataInputStream(new ByteArrayInputStream(bytes));
        if (file.readInt() != MAGIC || file.readInt() != VERSION) {
            throw new IOException("not a version 1 page file");
        }
        long fetchedAt = file.readLong();
        int expectedCrc = file.readInt();
        CRC32 crc = new CRC32();
        crc.update(bytes, 20, bytes.length - 20);
        if ((int) crc.getValue() != expectedCrc) {
            throw new IOException("checksum mismatch");
        }
        String url = readString(file);
        String finalUrl = readString(file);
        String title = readString(file);
        String html = readString(file);
        if (file.available() != 0) {
            throw new IOException("trailing bytes");
        }
        return new Stored(url, finalUrl, title, fetchedAt, html);
    }

    private static void writeString(DataOutputStream output, String text) throws IOException {
        byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
        output.writeInt(bytes.length);
        output.write(bytes);
    }

    private static String readString(DataInputStream input) throws IOException {
        int length = input.readInt();
        if (length < 0 || length > input.available()) {
            throw new IOException("string length " + length);
        }
        byte[] bytes = new byte[length];
        input.readFully(bytes);
        return new String(bytes, StandardCharsets.UTF_8);
    }
}
