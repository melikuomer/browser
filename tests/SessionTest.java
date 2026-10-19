package dev.meliksah.browser;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.Random;

// Session format and page store, on the host JVM with the classes the APK ships:
// round trip, restore order, a fuzz of truncations and bit flips (no crash, fallback
// taken), the session.bad fallback on disk, page store round trip, eviction by count and
// by bytes, the over-cap page, and corrupt or colliding page files.
public final class SessionTest {
    private static int passed;
    private static int failed;

    private static void check(boolean condition, String name, Object detail) {
        if (condition) {
            passed++;
            System.out.println("PASS " + name);
        } else {
            failed++;
            System.out.println("FAIL " + name + ": " + detail);
        }
    }

    static Session sample(int tabCount, int entriesPerTab) {
        Session session = new Session();
        for (int tab = 0; tab < tabCount; tab++) {
            Session.TabState state = new Session.TabState();
            for (int entry = 0; entry < entriesPerTab; entry++) {
                state.history.add(new Session.Entry("https://site" + tab + ".example/page/" + entry + "?q=é😀", "Title " + tab + "." + entry + " ✓",
                    entry * 137));
            }
            state.index = entriesPerTab == 0 ? -1 : (tab * 7) % entriesPerTab;
            state.console = "> 1+1\n< 2\nfrom tab " + tab + "\n";
            session.tabs.add(state);
        }
        session.active = tabCount == 0 ? 0 : tabCount - 1;
        return session;
    }

    static boolean same(Session left, Session right) {
        if (left.tabs.size() != right.tabs.size() || left.active != right.active) {
            return false;
        }
        for (int tab = 0; tab < left.tabs.size(); tab++) {
            Session.TabState a = left.tabs.get(tab);
            Session.TabState b = right.tabs.get(tab);
            if (a.index != b.index || a.history.size() != b.history.size() || !a.console.equals(b.console)) {
                return false;
            }
            for (int entry = 0; entry < a.history.size(); entry++) {
                Session.Entry x = a.history.get(entry);
                Session.Entry y = b.history.get(entry);
                if (!x.url.equals(y.url) || !x.title.equals(y.title) || x.scrollY != y.scrollY) {
                    return false;
                }
            }
        }
        return true;
    }

    static void roundTrip() throws IOException {
        Session original = sample(10, 20);
        Session decoded = Session.decode(Session.encode(original));
        check(same(original, decoded), "round_trip_10_tabs_20_entries", null);
        check(decoded.tabs.get(3).history.get(5).url.equals("https://site3.example/page/5?q=é😀"), "restore_order_and_utf8",
            decoded.tabs.get(3).history.get(5).url);
        check(decoded.active == 9 && decoded.tabs.get(4).index == 8, "active_tab_and_history_index", decoded.active);
        Session empty = Session.decode(Session.encode(sample(0, 0)));
        check(empty.tabs.isEmpty() && empty.active == 0, "empty_session_round_trip", null);
        Session neverNavigated = Session.decode(Session.encode(sample(2, 0)));
        check(neverNavigated.tabs.size() == 2 && neverNavigated.tabs.get(0).index == -1, "tabs_without_history", null);
        Session bigConsole = sample(1, 1);
        StringBuilder console = new StringBuilder();
        for (int line = 0; line < 20000; line++) {
            console.append("line ").append(line).append('\n');
        }
        bigConsole.tabs.get(0).console = console.toString();
        Session capped = Session.decode(Session.encode(bigConsole));
        check(capped.tabs.get(0).console.length() == Session.CONSOLE_SAVE_CHARACTERS && capped.tabs.get(0).console.endsWith("line 19999\n"),
            "console_capped_keeps_newest", capped.tabs.get(0).console.length());
    }

    // Every truncation, then random bit flips and byte overwrites: decode either throws
    // IOException or returns a session; nothing else may escape.
    // Version 2 adds the search engine; a version 1 file (what milestone 4 wrote) loads
    // with Google; an engine out of range is a bad file.
    // Version 3 (m7.3, #40 (5)): a custom search engine, a URL template with %s, saved with
    // the session; versions 1 and 2 still load (no template).
    static void customEngine() throws IOException {
        Session custom = sample(1, 2);
        custom.searchEngine = Session.SEARCH_CUSTOM;
        custom.customSearchTemplate = "https://kagi.com/search?token=secret&q=%s";
        Session decoded = Session.decode(Session.encode(custom));
        check(decoded.searchEngine == Session.SEARCH_CUSTOM && custom.customSearchTemplate.equals(decoded.customSearchTemplate), "v3_custom_engine_round_trip",
                decoded.customSearchTemplate);
        Session noTemplate = sample(1, 1);
        noTemplate.searchEngine = Session.SEARCH_CUSTOM;
        boolean refused = false;
        try {
            Session.decode(Session.encode(noTemplate));
        } catch (IOException expected) {
            refused = true;
        }
        check(refused, "custom_engine_without_template_refused", null);
        check("https://kagi.com/search?token=secret&q=a+b%26c".equals(Page.searchUrl(Session.SEARCH_CUSTOM, "a b&c", custom.customSearchTemplate)),
                "custom_search_url", Page.searchUrl(Session.SEARCH_CUSTOM, "a b&c", custom.customSearchTemplate));
        check(Page.isSearchTemplate("https://kagi.com/search?token=x&q=%s") && !Page.isSearchTemplate("https://kagi.com/search")
                && !Page.isSearchTemplate("javascript:%s"), "search_template_validated", null);
        check(Page.redactCustomSearch("https://kagi.com/search?token=secret&q=hello", custom.customSearchTemplate).equals("[custom search]")
                && Page.redactCustomSearch("https://example.com/", custom.customSearchTemplate).equals("https://example.com/"),
                "custom_search_redacted_for_logs", null);
    }

    static void versions() throws IOException {
        Session withEngine = sample(2, 3);
        withEngine.searchEngine = Session.SEARCH_DUCKDUCKGO;
        Session decoded = Session.decode(Session.encode(withEngine));
        check(decoded.searchEngine == Session.SEARCH_DUCKDUCKGO && decoded.tabs.size() == 2, "v2_round_trip_search_engine", decoded.searchEngine);
        byte[] version1 = encodeVersion1(sample(3, 4));
        Session old = Session.decode(version1);
        check(old.searchEngine == Session.SEARCH_GOOGLE && old.tabs.size() == 3 && old.tabs.get(2).history.size() == 4, "v1_file_still_loads",
                old.tabs.size());
        byte[] bad = Session.encode(withEngine);
        // Engine field: payload offset 8, after tab count and active. Fix up the CRC so only
        // the range check can refuse it.
        java.nio.ByteBuffer.wrap(bad).putInt(16 + 8, 7);
        java.util.zip.CRC32 crc = new java.util.zip.CRC32();
        crc.update(bad, 16, bad.length - 16);
        java.nio.ByteBuffer.wrap(bad).putInt(12, (int) crc.getValue());
        boolean refused = false;
        try {
            Session.decode(bad);
        } catch (IOException expected) {
            refused = expected.getMessage().contains("search engine");
        }
        check(refused, "v2_bad_search_engine_refused", null);
        byte[] future = Session.encode(withEngine);
        java.nio.ByteBuffer.wrap(future).putInt(4, Session.VERSION + 1);
        boolean futureRefused = false;
        try {
            Session.decode(future);
        } catch (IOException expected) {
            futureRefused = true;
        }
        check(futureRefused, "future_version_refused", null);
    }

    // The milestone 4 writer, kept here byte for byte: version 1 has no engine field.
    static byte[] encodeVersion1(Session session) throws IOException {
        java.io.ByteArrayOutputStream payloadBytes = new java.io.ByteArrayOutputStream();
        java.io.DataOutputStream payload = new java.io.DataOutputStream(payloadBytes);
        payload.writeInt(session.tabs.size());
        payload.writeInt(session.active);
        for (Session.TabState tab : session.tabs) {
            payload.writeInt(tab.history.size());
            payload.writeInt(tab.index);
            for (Session.Entry entry : tab.history) {
                writeVersion1String(payload, entry.url);
                writeVersion1String(payload, entry.title);
                payload.writeInt(entry.scrollY);
            }
            writeVersion1String(payload, tab.console);
        }
        byte[] body = payloadBytes.toByteArray();
        java.util.zip.CRC32 crc = new java.util.zip.CRC32();
        crc.update(body);
        java.io.ByteArrayOutputStream fileBytes = new java.io.ByteArrayOutputStream();
        java.io.DataOutputStream file = new java.io.DataOutputStream(fileBytes);
        file.writeInt(Session.MAGIC);
        file.writeInt(1);
        file.writeInt(body.length);
        file.writeInt((int) crc.getValue());
        file.write(body);
        return fileBytes.toByteArray();
    }

    static void writeVersion1String(java.io.DataOutputStream output, String text) throws IOException {
        byte[] bytes = text.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        output.writeInt(bytes.length);
        output.write(bytes);
    }

    static void fuzz() {
        byte[] good = Session.encode(sample(4, 6));
        int crashes = 0;
        int accepted = 0;
        String firstCrash = null;
        for (int length = 0; length < good.length; length++) {
            try {
                Session.decode(java.util.Arrays.copyOf(good, length));
                accepted++;
            } catch (IOException expected) {
                // fallback path
            } catch (RuntimeException | Error crash) {
                crashes++;
                if (firstCrash == null) {
                    firstCrash = "truncate " + length + ": " + crash;
                }
            }
        }
        check(crashes == 0, "every_truncation_refused_cleanly", firstCrash);
        check(accepted == 0, "no_truncation_accepted", accepted);
        Random random = new Random(20261018);
        int iterations = 20000;
        accepted = 0;
        crashes = 0;
        for (int iteration = 0; iteration < iterations; iteration++) {
            byte[] bytes = good.clone();
            int flips = 1 + random.nextInt(8);
            for (int flip = 0; flip < flips; flip++) {
                int at = random.nextInt(bytes.length);
                if (random.nextBoolean()) {
                    bytes[at] ^= (byte) (1 << random.nextInt(8));
                } else {
                    bytes[at] = (byte) random.nextInt(256);
                }
            }
            // Half the time also fix up the CRC, so the structural checks behind it get
            // exercised and not only the checksum.
            if (random.nextBoolean() && bytes.length >= 16) {
                java.util.zip.CRC32 crc = new java.util.zip.CRC32();
                crc.update(bytes, 16, bytes.length - 16);
                int value = (int) crc.getValue();
                bytes[12] = (byte) (value >>> 24);
                bytes[13] = (byte) (value >>> 16);
                bytes[14] = (byte) (value >>> 8);
                bytes[15] = (byte) value;
            }
            try {
                Session.decode(bytes);
                accepted++;
            } catch (IOException expected) {
                // fallback path
            } catch (RuntimeException | Error crash) {
                crashes++;
                if (firstCrash == null) {
                    firstCrash = "iteration " + iteration + ": " + crash;
                }
            }
        }
        check(crashes == 0, "bit_flips_never_crash_" + iterations, firstCrash);
        System.out.println("  (bit-flip fuzz: " + iterations + " variants, " + accepted + " still decoded to a valid session, rest refused)");
    }

    static void fallbackOnDisk(File scratch) throws IOException {
        File directory = new File(scratch, "session");
        directory.mkdirs();
        check(Session.load(directory) == null, "missing_file_is_no_session", null);
        Session original = sample(3, 4);
        Session.writeAtomically(directory, Session.FILE_NAME, Session.encode(original));
        check(!new File(directory, Session.FILE_NAME + ".tmp").exists(), "atomic_write_leaves_no_temp", null);
        Session loaded = Session.load(directory);
        check(loaded != null && same(original, loaded), "load_from_disk", null);
        byte[] bytes = Files.readAllBytes(new File(directory, Session.FILE_NAME).toPath());
        Files.write(new File(directory, Session.FILE_NAME).toPath(), java.util.Arrays.copyOf(bytes, bytes.length / 2));
        check(Session.load(directory) == null, "truncated_file_falls_back", null);
        check(new File(directory, Session.BAD_FILE_NAME).exists() && !new File(directory, Session.FILE_NAME).exists(), "bad_file_kept_as_session_bad",
            null);
        Files.write(new File(directory, Session.FILE_NAME).toPath(), new byte[] {1, 2, 3});
        check(Session.load(directory) == null && new File(directory, Session.BAD_FILE_NAME).length() == 3, "garbage_replaces_older_bad_file", null);
    }

    static void pageStore(File scratch) throws IOException {
        File directory = new File(scratch, "pages");
        PageStore store = new PageStore(directory, 3, 10_000);
        store.save("https://a.example/", "https://a.example/home", "A 😀", 1000, "<p>a</p>");
        PageStore.Stored a = store.load("https://a.example/");
        check(a != null && a.finalUrl.equals("https://a.example/home") && a.title.equals("A 😀") && a.fetchedAt == 1000 && a.html.equals("<p>a</p>"),
            "page_round_trip", a == null ? null : a.title);
        check(store.load("https://missing.example/") == null, "missing_page_is_null", null);
        store.save("https://b.example/", "https://b.example/", "B", 2000, "<p>b</p>");
        store.save("https://c.example/", "https://c.example/", "C", 3000, "<p>c</p>");
        store.save("https://d.example/", "https://d.example/", "D", 4000, "<p>d</p>");
        check(store.load("https://a.example/") == null && store.load("https://d.example/") != null && store.usage()[0] == 3,
            "evicts_oldest_past_count", store.usage()[0]);
        store.save("https://b.example/", "https://b.example/", "B again", 5000, "<p>b2</p>");
        store.save("https://e.example/", "https://e.example/", "E", 6000, "<p>e</p>");
        check(store.load("https://c.example/") == null && store.load("https://b.example/").title.equals("B again"), "resave_refreshes_age", null);
        StringBuilder big = new StringBuilder();
        while (big.length() < 4000) {
            big.append("0123456789");
        }
        store.save("https://f.example/", "https://f.example/", "F", 7000, big.toString());
        store.save("https://g.example/", "https://g.example/", "G", 8000, big.toString());
        store.save("https://h.example/", "https://h.example/", "H", 9000, big.toString());
        long[] usage = store.usage();
        check(usage[1] <= 10_000 && store.load("https://h.example/") != null, "evicts_oldest_past_bytes", usage[0] + " pages " + usage[1] + " B");
        StringBuilder huge = new StringBuilder();
        while (huge.length() < 20_000) {
            huge.append("0123456789");
        }
        store.save("https://huge.example/", "https://huge.example/", "Huge", 10_000, huge.toString());
        check(store.load("https://huge.example/") == null && store.load("https://h.example/") != null, "over_cap_page_not_kept_nothing_evicted", null);
        File hFile = new File(directory, PageStore.fileName("https://h.example/"));
        byte[] bytes = Files.readAllBytes(hFile.toPath());
        bytes[bytes.length - 3] ^= 0x40;
        Files.write(hFile.toPath(), bytes);
        check(store.load("https://h.example/") == null && !hFile.exists(), "corrupt_page_deleted_reads_missing", null);
        // A file under one URL's name that holds another URL (a hash collision) is not served.
        Files.write(new File(directory, PageStore.fileName("https://x.example/")).toPath(),
            PageStore.encode(new PageStore.Stored("https://y.example/", "https://y.example/", "Y", 1, "<p>y</p>")));
        check(store.load("https://x.example/") == null, "collision_not_served", null);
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
        File scratch = Files.createTempDirectory("browser-session-test").toFile();
        try {
            roundTrip();
            versions();
            customEngine();
            fuzz();
            fallbackOnDisk(scratch);
            pageStore(scratch);
        } finally {
            deleteTree(scratch);
        }
        System.out.println("passed " + passed + " failed " + failed + " skipped 0");
        System.exit(failed == 0 ? 0 : 1);
    }
}
