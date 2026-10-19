package dev.meliksah.browser;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.CRC32;

// The saved session: every tab's history (URL, title, scroll per entry, the current index),
// the active tab, and each tab's console text. Plain JDK code so the host tests round-trip
// and fuzz the exact format the app writes.
//
// File format, version 3, big-endian (DataOutputStream):
//   int magic 'BRSS', int version, int payload length, int CRC-32 of the payload
//   payload: int tab count, int active tab, int search engine (SEARCH_*; version 2+),
//            string custom search template (version 3+; "" unless the engine is custom)
//            per tab: int entry count, int current index, entries, string console
//            per entry: string url, string title, int scroll y (CSS px)
//   string: int byte length + UTF-8 bytes
// The reader checks every count, index and length against hard limits before trusting
// it, and the CRC catches bit flips the limits cannot: a bad file is a fallback, never a
// crash and never a half-restored session.
final class Session {
    static final int MAGIC = 0x42525353;  // "BRSS"
    static final int VERSION = 3;
    // Version 1 files (milestone 4) still load: they have no search engine, so Google.
    static final int OLDEST_READABLE_VERSION = 1;

    static final int SEARCH_GOOGLE = 0;
    static final int SEARCH_DUCKDUCKGO = 1;
    // A URL template with %s for the query (owner's Kagi URL with its token). It may hold a
    // secret: it is kept here and nowhere else (never in the error log or its export).
    static final int SEARCH_CUSTOM = 2;
    static final int SEARCH_ENGINE_COUNT = 3;
    static final String FILE_NAME = "session.bin";
    static final String BAD_FILE_NAME = "session.bad";

    static final int MAXIMUM_TABS = 512;
    static final int MAXIMUM_ENTRIES = 1000;
    static final int MAXIMUM_STRING_BYTES = 1 << 20;
    static final int MAXIMUM_PAYLOAD_BYTES = 32 << 20;
    // Per tab. The console is a convenience across restarts, not an archive.
    static final int CONSOLE_SAVE_CHARACTERS = 32 * 1024;

    // One history entry. scrollY is in CSS px, so a restore on a rotated or different
    // density screen lands on the same content.
    static final class Entry {
        String url;
        String title;
        int scrollY;

        Entry(String url, String title, int scrollY) {
            this.url = url;
            this.title = title;
            this.scrollY = scrollY;
        }
    }

    static final class TabState {
        final List<Entry> history = new ArrayList<>();
        int index = -1;  // -1 only for a tab that never navigated
        String console = "";
    }

    final List<TabState> tabs = new ArrayList<>();
    int active;
    int searchEngine = SEARCH_GOOGLE;
    String customSearchTemplate = "";

    static byte[] encode(Session session) {
        ByteArrayOutputStream payloadBytes = new ByteArrayOutputStream(4096);
        try (DataOutputStream payload = new DataOutputStream(payloadBytes)) {
            payload.writeInt(session.tabs.size());
            payload.writeInt(session.active);
            payload.writeInt(session.searchEngine);
            writeString(payload, session.customSearchTemplate);
            for (TabState tab : session.tabs) {
                payload.writeInt(tab.history.size());
                payload.writeInt(tab.index);
                for (Entry entry : tab.history) {
                    writeString(payload, entry.url);
                    writeString(payload, entry.title);
                    payload.writeInt(entry.scrollY);
                }
                String console = tab.console;
                if (console.length() > CONSOLE_SAVE_CHARACTERS) {
                    console = console.substring(console.length() - CONSOLE_SAVE_CHARACTERS);
                }
                writeString(payload, console);
            }
        } catch (IOException impossible) {
            throw new IllegalStateException(impossible);
        }
        byte[] body = payloadBytes.toByteArray();
        CRC32 crc = new CRC32();
        crc.update(body);
        ByteArrayOutputStream fileBytes = new ByteArrayOutputStream(body.length + 16);
        try (DataOutputStream file = new DataOutputStream(fileBytes)) {
            file.writeInt(MAGIC);
            file.writeInt(VERSION);
            file.writeInt(body.length);
            file.writeInt((int) crc.getValue());
            file.write(body);
        } catch (IOException impossible) {
            throw new IllegalStateException(impossible);
        }
        return fileBytes.toByteArray();
    }

    // Throws IOException for anything that is not a complete, valid version 1 or 2 file.
    static Session decode(byte[] bytes) throws IOException {
        if (bytes.length < 16) {
            throw new IOException("shorter than the header");
        }
        DataInputStream file = new DataInputStream(new ByteArrayInputStream(bytes));
        if (file.readInt() != MAGIC) {
            throw new IOException("not a session file");
        }
        int version = file.readInt();
        if (version < OLDEST_READABLE_VERSION || version > VERSION) {
            throw new IOException("version " + version);
        }
        int length = file.readInt();
        int expectedCrc = file.readInt();
        if (length < 0 || length > MAXIMUM_PAYLOAD_BYTES || length != bytes.length - 16) {
            throw new IOException("payload length " + length + " for a " + bytes.length + " byte file");
        }
        CRC32 crc = new CRC32();
        crc.update(bytes, 16, length);
        if ((int) crc.getValue() != expectedCrc) {
            throw new IOException("checksum mismatch");
        }
        DataInputStream payload = new DataInputStream(new ByteArrayInputStream(bytes, 16, length));
        Session session = new Session();
        int tabCount = payload.readInt();
        session.active = payload.readInt();
        if (version >= 2) {
            session.searchEngine = payload.readInt();
            if (session.searchEngine < 0 || session.searchEngine >= SEARCH_ENGINE_COUNT) {
                throw new IOException("search engine " + session.searchEngine);
            }
        }
        if (version >= 3) {
            session.customSearchTemplate = readString(payload);
        }
        if (session.searchEngine == SEARCH_CUSTOM && !Page.isSearchTemplate(session.customSearchTemplate)) {
            throw new IOException("custom search engine without a template");
        }
        if (tabCount < 0 || tabCount > MAXIMUM_TABS) {
            throw new IOException("tab count " + tabCount);
        }
        if (tabCount > 0 ? session.active < 0 || session.active >= tabCount : session.active != 0) {
            throw new IOException("active tab " + session.active + " of " + tabCount);
        }
        for (int tabIndex = 0; tabIndex < tabCount; tabIndex++) {
            TabState tab = new TabState();
            int entryCount = payload.readInt();
            tab.index = payload.readInt();
            if (entryCount < 0 || entryCount > MAXIMUM_ENTRIES) {
                throw new IOException("entry count " + entryCount);
            }
            if (entryCount > 0 ? tab.index < 0 || tab.index >= entryCount : tab.index != -1) {
                throw new IOException("history index " + tab.index + " of " + entryCount);
            }
            for (int entryIndex = 0; entryIndex < entryCount; entryIndex++) {
                String url = readString(payload);
                String title = readString(payload);
                int scrollY = payload.readInt();
                if (scrollY < 0) {
                    throw new IOException("negative scroll");
                }
                tab.history.add(new Entry(url, title, scrollY));
            }
            tab.console = readString(payload);
            session.tabs.add(tab);
        }
        if (payload.available() != 0) {
            throw new IOException("trailing bytes");
        }
        return session;
    }

    private static void writeString(DataOutputStream output, String text) throws IOException {
        byte[] bytes = (text == null ? "" : text).getBytes(StandardCharsets.UTF_8);
        if (bytes.length > MAXIMUM_STRING_BYTES) {
            // Never write what the reader would refuse: a huge title would lose the session.
            bytes = new String(bytes, 0, MAXIMUM_STRING_BYTES, StandardCharsets.UTF_8).getBytes(StandardCharsets.UTF_8);
            if (bytes.length > MAXIMUM_STRING_BYTES) {
                bytes = new byte[0];
            }
        }
        output.writeInt(bytes.length);
        output.write(bytes);
    }

    private static String readString(DataInputStream input) throws IOException {
        int length = input.readInt();
        if (length < 0 || length > MAXIMUM_STRING_BYTES || length > input.available()) {
            throw new IOException("string length " + length);
        }
        byte[] bytes = new byte[length];
        input.readFully(bytes);
        return new String(bytes, StandardCharsets.UTF_8);
    }

    // Temp file, fsync, rename: a crash or power cut leaves either the old file or the
    // new one, never half of one. The directory is fsync'd too where the platform allows
    // it, so the rename itself survives.
    static void writeAtomically(File directory, String name, byte[] bytes) throws IOException {
        File temporary = new File(directory, name + ".tmp");
        try (FileOutputStream output = new FileOutputStream(temporary)) {
            output.write(bytes);
            output.getFD().sync();
        }
        File target = new File(directory, name);
        if (!temporary.renameTo(target)) {
            throw new IOException("rename to " + target + " failed");
        }
        try (java.nio.channels.FileChannel channel = java.nio.channels.FileChannel.open(directory.toPath(),
                java.nio.file.StandardOpenOption.READ)) {
            channel.force(true);
        } catch (IOException | RuntimeException unsupported) {
            // Some filesystems refuse to open a directory; the rename is still atomic.
        }
    }

    // The saved session, or null when there is none or it is unreadable. An unreadable file
    // is kept as session.bad (replacing an older one) so it can be inspected; the caller
    // starts with one empty tab.
    static Session load(File directory) {
        File file = new File(directory, FILE_NAME);
        if (!file.exists()) {
            return null;
        }
        try {
            if (file.length() > MAXIMUM_PAYLOAD_BYTES + 16) {
                throw new IOException("file is " + file.length() + " bytes");
            }
            return decode(Files.readAllBytes(file.toPath()));
        } catch (IOException | RuntimeException bad) {
            File kept = new File(directory, BAD_FILE_NAME);
            kept.delete();
            if (!file.renameTo(kept)) {
                file.delete();
            }
            return null;
        }
    }
}
