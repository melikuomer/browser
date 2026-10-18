package dev.meliksah.browser;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

// Page store layout, measured before choosing (the brief: "pick by measuring cold-start
// restore time"). Two layouts over the same workload, a store kept full at 30 pages and
// ~25 MB:
//   files    PageStore as shipped: one file per page, the directory listing is the index
//   append   one append-only data file + a small index file; eviction compacts (rewrites
//            the data file without the evicted records)
// Reported: cold restore (new store object + read 1 page, and 10 pages: a 10-tab restore
// that loaded every tab), and save-with-eviction at steady state. Medians of 31 runs.
// The OS page cache is warm (dropping it needs root): this measures the code paths, not
// the flash.
//   java -cp <classes> dev.meliksah.browser.PageStoreBench <scratch dir>
public final class PageStoreBench {
    // The alternative, bench-only: just enough to time its restore and its eviction.
    static final class AppendStore {
        final File data;
        final File index;
        final Map<String, long[]> entries = new LinkedHashMap<>();  // url -> offset, length, fetched-at; oldest first

        AppendStore(File directory) throws IOException {
            directory.mkdirs();
            data = new File(directory, "pages.data");
            index = new File(directory, "pages.index");
            if (index.exists()) {
                try (DataInputStream input = new DataInputStream(new FileInputStream(index))) {
                    int count = input.readInt();
                    for (int entry = 0; entry < count; entry++) {
                        String url = input.readUTF();
                        entries.put(url, new long[] {input.readLong(), input.readLong(), input.readLong()});
                    }
                }
            }
        }

        String load(String url) throws IOException {
            long[] entry = entries.get(url);
            if (entry == null) {
                return null;
            }
            byte[] bytes = new byte[(int) entry[1]];
            try (RandomAccessFile file = new RandomAccessFile(data, "r")) {
                file.seek(entry[0]);
                file.readFully(bytes);
            }
            return PageStore.decode(bytes).html;
        }

        void save(String url, byte[] record, long fetchedAt, int maximumPages, long maximumBytes) throws IOException {
            long offset = data.length();
            try (FileOutputStream output = new FileOutputStream(data, true)) {
                output.write(record);
                output.getFD().sync();
            }
            entries.remove(url);
            entries.put(url, new long[] {offset, record.length, fetchedAt});
            long live = 0;
            for (long[] value : entries.values()) {
                live += value[1];
            }
            boolean evicted = false;
            while (entries.size() > maximumPages || live > maximumBytes) {
                String oldest = entries.keySet().iterator().next();
                live -= entries.remove(oldest)[1];
                evicted = true;
            }
            // Without compaction the data file grows forever; with it, every eviction
            // rewrites everything that is still live.
            if (evicted || data.length() > 2 * maximumBytes) {
                File compacted = new File(data.getParentFile(), "pages.data.tmp");
                try (RandomAccessFile source = new RandomAccessFile(data, "r"); FileOutputStream output = new FileOutputStream(compacted)) {
                    long position = 0;
                    for (long[] value : entries.values()) {
                        byte[] bytes = new byte[(int) value[1]];
                        source.seek(value[0]);
                        source.readFully(bytes);
                        output.write(bytes);
                        value[0] = position;
                        position += bytes.length;
                    }
                    output.getFD().sync();
                }
                if (!compacted.renameTo(data)) {
                    throw new IOException("rename failed");
                }
            }
            ByteArrayOutputStream indexBytes = new ByteArrayOutputStream();
            try (DataOutputStream output = new DataOutputStream(indexBytes)) {
                output.writeInt(entries.size());
                for (Map.Entry<String, long[]> entry : entries.entrySet()) {
                    output.writeUTF(entry.getKey());
                    output.writeLong(entry.getValue()[0]);
                    output.writeLong(entry.getValue()[1]);
                    output.writeLong(entry.getValue()[2]);
                }
            }
            Session.writeAtomically(index.getParentFile(), index.getName(), indexBytes.toByteArray());
        }
    }

    static double median(List<Double> values) {
        Double[] sorted = values.toArray(new Double[0]);
        Arrays.sort(sorted);
        return sorted[sorted.length / 2];
    }

    static void deleteTree(File file) {
        File[] children = file.listFiles();
        if (children != null) {
            for (File child : children) {
                deleteTree(child);
            }
        }
        file.delete();
    }

    public static void main(String[] arguments) throws IOException {
        File scratch = new File(arguments.length > 0 ? arguments[0] : "out/measure/pagestore");
        deleteTree(scratch);
        // Pages of 80 KB .. 1.4 MB (deterministic sizes): 30 of them overflow 25 MB, so
        // eviction runs by bytes as well as by count.
        String unit = "<p>Lorem ipsum dolor sit amet, <a href=/x>link</a> consectetur adipiscing elit. 😀</p>\n";
        List<String> pages = new ArrayList<>();
        long seed = 12345;
        for (int page = 0; page < 60; page++) {
            seed = seed * 6364136223846793005L + 1442695040888963407L;
            int size = 80 * 1024 + (int) ((seed >>> 33) % (1300 * 1024));
            StringBuilder html = new StringBuilder(size + unit.length());
            while (html.length() < size) {
                html.append(unit);
            }
            pages.add(html.toString());
        }
        int runs = 31;
        File filesDirectory = new File(scratch, "files");
        File appendDirectory = new File(scratch, "append");
        PageStore files = new PageStore(filesDirectory, PageStore.DEFAULT_MAXIMUM_PAGES, PageStore.DEFAULT_MAXIMUM_BYTES);
        AppendStore append = new AppendStore(appendDirectory);
        List<Double> filesSave = new ArrayList<>();
        List<Double> appendSave = new ArrayList<>();
        long now = 1_700_000_000_000L;
        for (int page = 0; page < pages.size(); page++) {
            String url = "https://bench.example/" + page;
            now += 1000;
            long started = System.nanoTime();
            files.save(url, url, "Page " + page, now, pages.get(page));
            double filesMs = (System.nanoTime() - started) / 1e6;
            byte[] record = PageStore.encode(new PageStore.Stored(url, url, "Page " + page, now, pages.get(page)));
            started = System.nanoTime();
            append.save(url, record, now, PageStore.DEFAULT_MAXIMUM_PAGES, PageStore.DEFAULT_MAXIMUM_BYTES);
            double appendMs = (System.nanoTime() - started) / 1e6;
            if (page >= 30) {  // steady state: every save evicts
                filesSave.add(filesMs);
                appendSave.add(appendMs);
            }
        }
        long[] usage = files.usage();
        System.out.printf("store at steady state: files %d pages %d bytes; append data file %d bytes, %d entries%n", usage[0], usage[1],
            append.data.length(), append.entries.size());

        List<String> recent = new ArrayList<>();
        for (int page = pages.size() - 10; page < pages.size(); page++) {
            recent.add("https://bench.example/" + page);
        }
        List<Double> filesOne = new ArrayList<>();
        List<Double> appendOne = new ArrayList<>();
        List<Double> filesTen = new ArrayList<>();
        List<Double> appendTen = new ArrayList<>();
        long checksum = 0;
        for (int run = 0; run < runs; run++) {
            long started = System.nanoTime();
            PageStore restored = new PageStore(filesDirectory, PageStore.DEFAULT_MAXIMUM_PAGES, PageStore.DEFAULT_MAXIMUM_BYTES);
            checksum += restored.load(recent.get(9)).html.length();
            filesOne.add((System.nanoTime() - started) / 1e6);
            started = System.nanoTime();
            AppendStore reopened = new AppendStore(appendDirectory);
            checksum += reopened.load(recent.get(9)).length();
            appendOne.add((System.nanoTime() - started) / 1e6);
            started = System.nanoTime();
            restored = new PageStore(filesDirectory, PageStore.DEFAULT_MAXIMUM_PAGES, PageStore.DEFAULT_MAXIMUM_BYTES);
            for (String url : recent) {
                checksum += restored.load(url).html.length();
            }
            filesTen.add((System.nanoTime() - started) / 1e6);
            started = System.nanoTime();
            reopened = new AppendStore(appendDirectory);
            for (String url : recent) {
                checksum += reopened.load(url).length();
            }
            appendTen.add((System.nanoTime() - started) / 1e6);
        }
        System.out.printf("(java %s, %d runs, medians, warm page cache; checksum %d)%n", System.getProperty("java.version"), runs, checksum);
        System.out.printf("cold restore, 1 page:   files %.2f ms   append %.2f ms%n", median(filesOne), median(appendOne));
        System.out.printf("cold restore, 10 pages: files %.2f ms   append %.2f ms%n", median(filesTen), median(appendTen));
        System.out.printf("save with eviction (steady state, %d saves): files %.2f ms   append %.2f ms%n", filesSave.size(), median(filesSave),
            median(appendSave));
        deleteTree(scratch);
    }
}
