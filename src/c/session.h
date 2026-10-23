// The saved session (#67, moved from Session.java byte for byte so a phone updating from m18
// keeps its tabs): every tab's history (URL, title, scroll per entry, the current index), the
// active tab and each tab's console text. Versions 2 and 3 also held the search engine and its
// custom template; since version 4 those live in config.txt (#86), and a file of an older
// version hands them over once (Session.has_settings).
//
// File format, version 4, big-endian:
//   u32 magic 'BRSS', u32 version, u32 payload length, u32 CRC-32 of the payload
//   payload: u32 tab count, i32 active tab,
//            [versions 2-3 only: i32 search engine; version 3 only: string custom template]
//            per tab: u32 entry count, i32 current index, entries, string console
//            per entry: string url, string title, i32 scroll y (CSS px)
//   string: u32 byte length + UTF-8 bytes
// The reader checks every count, index and length against hard limits before trusting it,
// and the CRC catches bit flips the limits cannot: a bad file is a fallback (session.bad,
// one empty tab), never a crash and never a half-restored session.
#ifndef BROWSER_SESSION_H
#define BROWSER_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

#define SESSION_MAGIC 0x42525353u  // "BRSS"
#define SESSION_VERSION 4
#define SESSION_OLDEST_READABLE_VERSION 1
#define SESSION_FILE_NAME "session.bin"
#define SESSION_BAD_FILE_NAME "session.bad"
#define SESSION_MAXIMUM_TABS 512
#define SESSION_MAXIMUM_ENTRIES 1000
#define SESSION_MAXIMUM_STRING_BYTES (1u << 20)
#define SESSION_MAXIMUM_PAYLOAD_BYTES (32u << 20)
// Per tab: the console is a convenience across restarts, not an archive.
#define SESSION_CONSOLE_SAVE_BYTES (32 * 1024)

typedef struct SessionText {
    const char *bytes;  // not NUL-terminated when it points into a tab; decode makes NUL-terminated copies
    uint32_t length;
} SessionText;

typedef struct SessionEntry {
    SessionText url;
    SessionText title;
    int32_t scroll_y;
} SessionEntry;

typedef struct SessionTab {
    SessionEntry *entries;
    uint32_t entry_count;
    int32_t index;  // -1 only for a tab that never navigated
    SessionText console;
} SessionTab;

typedef struct Session {
    SessionTab *tabs;
    uint32_t tab_count;
    int32_t active;
    // Read from versions 1-3 only (has_settings set); never written.
    uint8_t has_settings;
    int32_t search_engine;
    SessionText search_template;
} Session;

// The file's bytes (malloc'd; the caller frees or hands them to the writer). Strings past the
// reader's limit are cut at a UTF-8 boundary (never write what the reader would refuse); the
// console keeps its newest SESSION_CONSOLE_SAVE_BYTES.
uint8_t *session_encode(const Session *session, size_t *length);

// 0 and a session whose arrays and strings live in arena; -1 with *error naming the first
// check that failed.
int session_decode(Arena *arena, const uint8_t *bytes, size_t length, Session *session, const char **error);

// The saved session in directory: 0 when one loaded; -1 when there is none or it is bad, in
// which case a bad file is renamed to session.bad (replacing an older one) for inspection.
int session_load(Arena *arena, const char *directory, Session *session);

#endif
