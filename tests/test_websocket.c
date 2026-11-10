// The WebSocket framing module (src/c/websocket.c): frame encode and decode at the three length
// sizes, masking, fragmentation with control frames between, the closing handshake, and every
// way a peer can break the protocol (the close code the standard requires for each).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "websocket.h"

typedef struct Recorded {
    int kinds[16];
    int count;
    int binary[16];
    char text[16][256];
    size_t lengths[16];
    uint16_t code;
    int clean;
    char reason[128];
    char protocol[64];
    char headers[512];
} Recorded;

static void record(void *context, const WebSocketEvent *event)
{
    Recorded *recorded = context;
    if (recorded->count >= 16)
        return;
    int at = recorded->count++;
    recorded->kinds[at] = event->kind;
    if (event->kind == WEBSOCKET_EVENT_MESSAGE) {
        recorded->binary[at] = event->binary;
        recorded->lengths[at] = event->length;
        size_t copy = event->length < 255 ? event->length : 255;
        memcpy(recorded->text[at], event->bytes, copy);
        recorded->text[at][copy] = 0;
    }
    if (event->kind == WEBSOCKET_EVENT_CLOSED) {
        recorded->code = event->code;
        recorded->clean = event->clean;
        snprintf(recorded->reason, sizeof recorded->reason, "%.*s", (int)event->reason_length, event->reason);
    }
    if (event->kind == WEBSOCKET_EVENT_OPEN) {
        snprintf(recorded->protocol, sizeof recorded->protocol, "%.*s", (int)event->protocol_length, event->protocol);
        snprintf(recorded->headers, sizeof recorded->headers, "%.*s", (int)event->headers_length, event->headers);
    }
}

// Deterministic "random": a counter, so two frames' masks differ and a test can predict them.
static void counting_random(void *bytes, size_t length)
{
    static uint8_t next = 1;
    uint8_t *out = bytes;
    for (size_t index = 0; index < length; index++)
        out[index] = next++;
}

static WebSocketConnection connection;
static Recorded recorded;

static void begin(const char *protocols)
{
    websocket_free(&connection);
    memset(&recorded, 0, sizeof recorded);
    websocket_init(&connection, 1024 * 1024);
    connection.random = counting_random;
    websocket_request(&connection, "example.test:81", "/chat?x=1", protocols, "Origin: http://page.test\n", 25);
    websocket_output_taken(&connection, connection.output_length);
}

// The server's 101 for this connection's key, with extra header lines.
static int accept_for(const char *key, char *accept);

static int answer(const char *status, const char *extra, const char *accept_override)
{
    char accept[64];
    accept_for(connection.key, accept);
    char reply[1024];
    int length = snprintf(reply, sizeof reply, "%s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n%s\r\n", status,
                          accept_override ? accept_override : accept, extra);
    return websocket_feed(&connection, (const uint8_t *)reply, (size_t)length, record, &recorded);
}

static void open_ok(void)
{
    begin(NULL);
    answer("HTTP/1.1 101 Switching Protocols", "", NULL);
}

static int feed_frame(int fin, int opcode, const void *payload, size_t length, int rsv, int masked)
{
    uint8_t buffer[70000];
    uint8_t mask[4] = {9, 8, 7, 6};
    size_t size = websocket_encode_frame(buffer, sizeof buffer, fin, opcode, masked ? mask : NULL, payload, length);
    if (rsv)
        buffer[0] |= (uint8_t)(rsv << 4);
    return websocket_feed(&connection, buffer, size, record, &recorded);
}

static void clear_output(void)
{
    websocket_output_taken(&connection, connection.output_length);
}

// The close code in the first frame of the output (0: no frame, 1005: empty close).
static int output_close_code(void)
{
    size_t length;
    const uint8_t *out = websocket_output(&connection, &length);
    if (length < 2 || (out[0] & 0x0F) != 8)
        return 0;
    size_t payload_length = out[1] & 0x7F;
    if (payload_length < 2)
        return 1005;
    return (int)(((out[6] ^ out[2]) << 8) | (out[7] ^ out[3]));
}

static int last_kind(void)
{
    return recorded.count ? recorded.kinds[recorded.count - 1] : 0;
}

static int has_kinds(int first, int second)
{
    return recorded.count >= 2 && recorded.kinds[recorded.count - 2] == first && recorded.kinds[recorded.count - 1] == second;
}

// ---- helpers for the accept key: SHA-1 and base64 come from the module under test's own
// dependencies, so the expected value is computed independently here from the RFC's example.

#include "webcrypto.h"
static int accept_for(const char *key, char *accept)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char joined[128];
    int joined_length = snprintf(joined, sizeof joined, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    uint8_t digest[20];
    webcrypto_digest(WEBCRYPTO_SHA1, (const uint8_t *)joined, (size_t)joined_length, digest);
    size_t at = 0;
    for (int index = 0; index < 20; index += 3) {
        uint32_t group = (uint32_t)digest[index] << 16;
        if (index + 1 < 20)
            group |= (uint32_t)digest[index + 1] << 8;
        if (index + 2 < 20)
            group |= digest[index + 2];
        accept[at++] = alphabet[(group >> 18) & 63];
        accept[at++] = alphabet[(group >> 12) & 63];
        accept[at++] = index + 1 < 20 ? alphabet[(group >> 6) & 63] : '=';
        accept[at++] = index + 2 < 20 ? alphabet[group & 63] : '=';
    }
    accept[at] = 0;
    return 0;
}

static void test_encode_lengths(void)
{
    uint8_t out[70000];
    uint8_t payload[65536];
    memset(payload, 'a', sizeof payload);
    size_t size = websocket_encode_frame(out, sizeof out, 1, 1, NULL, payload, 125);
    check(size == 2 + 125 && out[0] == 0x81 && out[1] == 125, "encode_7bit_length", "125 bytes: 2-byte header");
    size = websocket_encode_frame(out, sizeof out, 1, 2, NULL, payload, 126);
    check(size == 4 + 126 && out[0] == 0x82 && out[1] == 126 && out[2] == 0 && out[3] == 126, "encode_16bit_length_lower_bound", "126 bytes: 4-byte header");
    size = websocket_encode_frame(out, sizeof out, 1, 2, NULL, payload, 65535);
    check(size == 4 + 65535 && out[1] == 126 && out[2] == 0xFF && out[3] == 0xFF, "encode_16bit_length_upper_bound", "65535 bytes");
    size = websocket_encode_frame(out, sizeof out, 1, 2, NULL, payload, 65536);
    check(size == 10 + 65536 && out[1] == 127 && out[2] == 0 && out[6] == 0 && out[7] == 1 && out[8] == 0 && out[9] == 0,
          "encode_64bit_length", "65536 bytes: 10-byte header, big-endian length");
    uint8_t mask[4] = {1, 2, 3, 4};
    size = websocket_encode_frame(out, sizeof out, 0, 1, mask, (const uint8_t *)"abcde", 5);
    check(size == 2 + 4 + 5 && out[0] == 0x01 && out[1] == (0x80 | 5) && memcmp(out + 2, mask, 4) == 0 && out[6] == ('a' ^ 1) &&
              out[7] == ('b' ^ 2) && out[8] == ('c' ^ 3) && out[9] == ('d' ^ 4) && out[10] == ('e' ^ 1),
          "encode_masking", "payload xor key[i % 4], mask bit set, fin clear");
}

static void test_handshake(void)
{
    begin("chat, superchat");
    size_t length;
    // begin() drained the request; look at a fresh one.
    websocket_free(&connection);
    websocket_init(&connection, 1024);
    connection.random = counting_random;
    websocket_request(&connection, "example.test:81", "/chat?x=1", "chat, superchat", "Origin: http://page.test\n", 25);
    const char *request = (const char *)websocket_output(&connection, &length);
    check(strncmp(request, "GET /chat?x=1 HTTP/1.1\r\nHost: example.test:81\r\n", 46) == 0 && strstr(request, "Upgrade: websocket\r\n") &&
              strstr(request, "Connection: Upgrade\r\n") && strstr(request, "Sec-WebSocket-Version: 13\r\n") &&
              strstr(request, "Sec-WebSocket-Protocol: chat, superchat\r\n") && strstr(request, "Origin: http://page.test\r\n") &&
              strstr(request, "Sec-WebSocket-Key: ") && length > 4 && memcmp(request + length - 4, "\r\n\r\n", 4) == 0,
          "handshake_request_shape", request);
    check(strlen(connection.key) == 24 && connection.key[22] == '=', "handshake_key_is_16_bytes_base64", connection.key);
    websocket_output_taken(&connection, length);
    memset(&recorded, 0, sizeof recorded);
    // The RFC 6455 section 1.3 example: this key must give this accept.
    char accept[64];
    accept_for("dGhlIHNhbXBsZSBub25jZQ==", accept);
    check(strcmp(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0, "handshake_rfc_example_accept", accept);
    int finished = answer("HTTP/1.1 101 Switching Protocols", "Sec-WebSocket-Protocol: superchat\r\nSet-Cookie: a=b\r\n", NULL);
    check(finished == 0 && recorded.count == 1 && recorded.kinds[0] == WEBSOCKET_EVENT_OPEN && strcmp(recorded.protocol, "superchat") == 0 &&
              strstr(recorded.headers, "set-cookie: a=b\n"),
          "handshake_ok_reports_protocol_and_headers", recorded.protocol);
    check(connection.phase == WEBSOCKET_PHASE_OPEN, "handshake_ok_is_open", "phase");
}

static void test_handshake_failures(void)
{
    begin(NULL);
    int finished = answer("HTTP/1.1 101 Switching Protocols", "", "AAAAAAAAAAAAAAAAAAAAAAAAAAA=");
    check(finished == 1 && has_kinds(WEBSOCKET_EVENT_ERROR, WEBSOCKET_EVENT_CLOSED) && recorded.code == 1006 && !recorded.clean, "handshake_wrong_accept_fails",
          "error then close 1006");
    begin(NULL);
    finished = answer("HTTP/1.1 200 OK", "", NULL);
    check(finished == 1 && has_kinds(WEBSOCKET_EVENT_ERROR, WEBSOCKET_EVENT_CLOSED) && recorded.code == 1006, "handshake_status_200_fails", "not 101");
    begin(NULL);
    finished = answer("HTTP/1.1 302 Found", "Location: /x\r\n", NULL);
    check(finished == 1 && recorded.code == 1006, "handshake_redirect_not_followed", "302 fails");
    begin("a");
    finished = answer("HTTP/1.1 101 Switching Protocols", "Sec-WebSocket-Protocol: b\r\n", NULL);
    check(finished == 1 && recorded.code == 1006 && recorded.kinds[0] == WEBSOCKET_EVENT_ERROR, "handshake_unoffered_protocol_fails", "b was not offered");
    begin(NULL);
    finished = answer("HTTP/1.1 101 Switching Protocols", "Sec-WebSocket-Protocol: a\r\n", NULL);
    check(finished == 1 && recorded.code == 1006, "handshake_protocol_when_none_offered_fails", "none offered");
    begin(NULL);
    finished = answer("HTTP/1.1 101 Switching Protocols", "Sec-WebSocket-Extensions: permessage-deflate\r\n", NULL);
    check(finished == 1 && recorded.code == 1006, "handshake_unoffered_extension_fails", "no extension offered");
    // Missing Upgrade header.
    begin(NULL);
    char accept[64];
    accept_for(connection.key, accept);
    char reply[512];
    int length = snprintf(reply, sizeof reply, "HTTP/1.1 101 x\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", accept);
    finished = websocket_feed(&connection, (const uint8_t *)reply, (size_t)length, record, &recorded);
    check(finished == 1 && recorded.code == 1006, "handshake_missing_upgrade_fails", "no Upgrade header");
    // The head split over many reads, with a frame glued to its end.
    begin(NULL);
    accept_for(connection.key, accept);
    length = snprintf(reply, sizeof reply, "HTTP/1.1 101 x\r\nUpgrade: WebSocket\r\nconnection: keep-alive, Upgrade\r\nSEC-WEBSOCKET-ACCEPT: %s\r\n\r\n", accept);
    uint8_t text_frame[8];
    size_t frame_size = websocket_encode_frame(text_frame, sizeof text_frame, 1, 1, NULL, (const uint8_t *)"hey", 3);
    memcpy(reply + length, text_frame, frame_size);
    for (int index = 0; index < length + (int)frame_size; index++)
        websocket_feed(&connection, (const uint8_t *)reply + index, 1, record, &recorded);
    check(recorded.count == 2 && recorded.kinds[0] == WEBSOCKET_EVENT_OPEN && recorded.kinds[1] == WEBSOCKET_EVENT_MESSAGE &&
              strcmp(recorded.text[1], "hey") == 0,
          "handshake_byte_at_a_time_with_glued_frame", "header names are case-insensitive, Connection is a token list");
    // An endless head is refused.
    begin(NULL);
    static uint8_t junk[70000];
    memset(junk, 'x', sizeof junk);
    finished = websocket_feed(&connection, junk, sizeof junk, record, &recorded);
    check(finished == 1 && recorded.code == 1006, "handshake_head_over_64k_fails", "no end of head");
}

static void test_messages(void)
{
    open_ok();
    feed_frame(1, 1, "hello", 5, 0, 0);
    feed_frame(1, 2, "\x00\x01\xff", 3, 0, 0);
    check(recorded.count == 3 && recorded.kinds[1] == WEBSOCKET_EVENT_MESSAGE && !recorded.binary[1] && strcmp(recorded.text[1], "hello") == 0 &&
              recorded.binary[2] && recorded.lengths[2] == 3,
          "message_text_and_binary", "kinds and flags");
    static uint8_t large[65600];
    memset(large, 'z', sizeof large);
    feed_frame(1, 1, large, 65536, 0, 0);
    check(recorded.count == 4 && recorded.lengths[3] == 65536, "message_64bit_length_decoded", "65536 bytes");
    feed_frame(1, 1, "", 0, 0, 0);
    check(recorded.count == 5 && recorded.lengths[4] == 0 && !recorded.binary[4], "message_empty_text", "0 bytes");

    open_ok();
    feed_frame(0, 1, "frag-", 5, 0, 0);
    feed_frame(1, 9, "mid", 3, 0, 0);
    size_t length;
    const uint8_t *out = websocket_output(&connection, &length);
    check(length == 2 + 4 + 3 && out[0] == 0x8A && (out[1] & 0x80) && (out[1] & 0x7F) == 3, "ping_between_fragments_gets_masked_pong", "pong frame");
    uint8_t unmasked[3];
    for (int index = 0; index < 3; index++)
        unmasked[index] = out[6 + index] ^ out[2 + (index % 4)];
    check(memcmp(unmasked, "mid", 3) == 0, "pong_echoes_ping_payload", "payload");
    feed_frame(0, 0, "ment-", 5, 0, 0);
    check(recorded.count == 1, "no_message_before_final_fragment", "still one event (open)");
    feed_frame(1, 0, "ed", 2, 0, 0);
    check(recorded.count == 2 && strcmp(recorded.text[1], "frag-ment-ed") == 0, "fragments_reassembled", recorded.text[1]);

    open_ok();
    feed_frame(1, 10, "unsolicited", 11, 0, 0);
    size_t pong_length;
    websocket_output(&connection, &pong_length);
    check(recorded.count == 1 && pong_length == 0, "unsolicited_pong_ignored", "no event, no output");

    // A frame arriving in pieces.
    open_ok();
    uint8_t buffer[64];
    size_t size = websocket_encode_frame(buffer, sizeof buffer, 1, 1, NULL, (const uint8_t *)"split", 5);
    for (size_t index = 0; index < size; index++)
        websocket_feed(&connection, buffer + index, 1, record, &recorded);
    check(recorded.count == 2 && strcmp(recorded.text[1], "split") == 0, "frame_split_across_reads", "one byte at a time");
}

static void expect_fail(const char *name, int expected_code)
{
    char detail[96];
    snprintf(detail, sizeof detail, "wanted close %d sent, error + closed 1006; got last=%d code=%d sent=%d", expected_code, last_kind(), recorded.code,
             output_close_code());
    check(last_kind() == WEBSOCKET_EVENT_CLOSED && has_kinds(WEBSOCKET_EVENT_ERROR, WEBSOCKET_EVENT_CLOSED) && recorded.code == 1006 && !recorded.clean &&
              output_close_code() == expected_code && connection.phase == WEBSOCKET_PHASE_FINISHED,
          name, detail);
}

static void test_protocol_errors(void)
{
    open_ok();
    clear_output();
    feed_frame(1, 1, "ok\xff", 3, 0, 0);
    expect_fail("invalid_utf8_text_fails_1007", 1007);

    open_ok();
    clear_output();
    feed_frame(0, 1, "\xe2\x82", 2, 0, 0);
    feed_frame(1, 0, "\xac", 1, 0, 0);
    check(recorded.count == 2 && strcmp(recorded.text[1], "\xe2\x82\xac") == 0, "utf8_split_across_fragments_is_valid", "euro sign in two fragments");

    open_ok();
    clear_output();
    feed_frame(1, 1, "\xed\xa0\x80", 3, 0, 0);
    expect_fail("utf8_surrogate_fails_1007", 1007);

    open_ok();
    clear_output();
    feed_frame(1, 1, "\xc0\x80", 2, 0, 0);
    expect_fail("utf8_overlong_fails_1007", 1007);

    open_ok();
    clear_output();
    feed_frame(1, 1, "x", 1, 4, 0);
    expect_fail("reserved_bit_fails_1002", 1002);

    open_ok();
    clear_output();
    feed_frame(1, 1, "masked", 6, 0, 1);
    expect_fail("masked_server_frame_fails_1002", 1002);

    open_ok();
    clear_output();
    feed_frame(1, 3, "x", 1, 0, 0);
    expect_fail("reserved_opcode_fails_1002", 1002);

    open_ok();
    clear_output();
    feed_frame(1, 0, "x", 1, 0, 0);
    expect_fail("continuation_without_start_fails_1002", 1002);

    open_ok();
    clear_output();
    feed_frame(0, 1, "a", 1, 0, 0);
    feed_frame(1, 2, "b", 1, 0, 0);
    expect_fail("new_message_inside_fragments_fails_1002", 1002);

    open_ok();
    clear_output();
    feed_frame(0, 9, "x", 1, 0, 0);
    expect_fail("fragmented_control_frame_fails_1002", 1002);

    open_ok();
    clear_output();
    static uint8_t big[200];
    memset(big, 'p', sizeof big);
    feed_frame(1, 9, big, 126, 0, 0);
    expect_fail("control_frame_over_125_fails_1002", 1002);
}

static void test_close(void)
{
    open_ok();
    clear_output();
    uint8_t payload[16] = {0x03, 0xE8, 'b', 'y', 'e'};
    int finished = feed_frame(1, 8, payload, 5, 0, 0);
    check(finished == 1 && last_kind() == WEBSOCKET_EVENT_CLOSED && recorded.code == 1000 && recorded.clean && strcmp(recorded.reason, "bye") == 0 &&
              recorded.kinds[recorded.count - 2] != WEBSOCKET_EVENT_ERROR,
          "server_close_is_clean", recorded.reason);
    size_t length;
    const uint8_t *out = websocket_output(&connection, &length);
    check(length == 2 + 4 + 5 && (out[0] & 0x0F) == 8 && out[1] == (0x80 | 5), "server_close_is_echoed_masked", "close frame back");
    feed_frame(1, 1, "late", 4, 0, 0);
    check(last_kind() == WEBSOCKET_EVENT_CLOSED, "nothing_delivered_after_closed", "frame after close is ignored");

    open_ok();
    finished = feed_frame(1, 8, "", 0, 0, 0);
    check(finished == 1 && recorded.code == 1005 && recorded.clean, "close_without_code_is_1005", "empty close payload");

    open_ok();
    clear_output();
    uint8_t one[1] = {0x03};
    feed_frame(1, 8, one, 1, 0, 0);
    expect_fail("close_payload_of_one_byte_fails_1002", 1002);

    unsigned bad[] = {0, 999, 1004, 1005, 1006, 1015, 2000, 2999, 5000};
    for (unsigned index = 0; index < sizeof bad / sizeof bad[0]; index++) {
        open_ok();
        clear_output();
        uint8_t two[2] = {(uint8_t)(bad[index] >> 8), (uint8_t)bad[index]};
        feed_frame(1, 8, two, 2, 0, 0);
        char name[64];
        snprintf(name, sizeof name, "close_code_%u_on_the_wire_fails_1002", bad[index]);
        expect_fail(name, 1002);
    }
    unsigned good[] = {1000, 1001, 1002, 1003, 1007, 1008, 1009, 1010, 1011, 1012, 3000, 4999};
    int all_good = 1;
    for (unsigned index = 0; index < sizeof good / sizeof good[0]; index++)
        all_good = all_good && websocket_close_code_valid(good[index]);
    check(all_good && !websocket_close_code_valid(1005) && !websocket_close_code_valid(2999) && !websocket_close_code_valid(5000),
          "close_code_table", "valid and invalid sets");

    open_ok();
    clear_output();
    uint8_t bad_reason[4] = {0x03, 0xE8, 0xff, 0xfe};
    feed_frame(1, 8, bad_reason, 4, 0, 0);
    expect_fail("close_reason_invalid_utf8_fails_1007", 1007);

    // Client-initiated.
    open_ok();
    clear_output();
    check(websocket_close(&connection, 4001, "going", 5) == 0 && connection.phase == WEBSOCKET_PHASE_CLOSING, "client_close_starts_handshake", "phase closing");
    out = websocket_output(&connection, &length);
    check(length == 2 + 4 + 2 + 5 && (out[0] & 0x0F) == 8 && out[1] == (0x80 | 7), "client_close_frame_queued", "close frame out");
    check(websocket_send(&connection, 0, (const uint8_t *)"x", 1) == -1, "send_after_close_refused", "closing");
    size_t before = connection.output_length;
    websocket_close(&connection, 1000, "", 0);
    check(connection.output_length == before, "second_close_is_a_noop", "one Close frame only");
    uint8_t echo[7] = {0x0F, 0xA1, 'g', 'o', 'i', 'n', 'g'};
    clear_output();
    finished = feed_frame(1, 8, echo, 7, 0, 0);
    size_t after;
    websocket_output(&connection, &after);
    check(finished == 1 && recorded.code == 4001 && recorded.clean && strcmp(recorded.reason, "going") == 0 && after == 0, "client_close_answered_is_clean_and_not_echoed", recorded.reason);

    // Messages still arrive while we wait for the peer's Close.
    open_ok();
    websocket_close(&connection, 1000, "", 0);
    feed_frame(1, 1, "still", 5, 0, 0);
    check(last_kind() == WEBSOCKET_EVENT_MESSAGE && strcmp(recorded.text[recorded.count - 1], "still") == 0, "messages_delivered_while_closing", "data before their Close");

    // Close before open: nothing to handshake.
    begin(NULL);
    check(websocket_close(&connection, 1000, "", 0) == -1 && websocket_send(&connection, 0, (const uint8_t *)"x", 1) == -1, "close_and_send_while_connecting_refused", "-1");
}

static void test_limits_and_ends(void)
{
    open_ok();
    clear_output();
    static uint8_t chunk[2000];
    memset(chunk, 'a', sizeof chunk);
    // A header promising 2 MB against the 1 MB cap fails before the payload is read.
    uint8_t header[10] = {0x82, 127, 0, 0, 0, 0, 0, 0x20, 0, 0};
    websocket_feed(&connection, header, sizeof header, record, &recorded);
    expect_fail("oversize_frame_header_fails_1009", 1009);
    check(connection.input_capacity < 2 * 1024 * 1024, "oversize_frame_not_buffered", "no 2 MB allocation");

    open_ok();
    clear_output();
    for (int index = 0; index < 600 && last_kind() != WEBSOCKET_EVENT_CLOSED; index++)
        feed_frame(0, index == 0 ? 2 : 0, chunk, sizeof chunk, 0, 0);
    expect_fail("oversize_fragments_fail_1009", 1009);

    begin(NULL);
    websocket_transport_ended(&connection, record, &recorded);
    check(has_kinds(WEBSOCKET_EVENT_ERROR, WEBSOCKET_EVENT_CLOSED) && recorded.code == 1006 && !recorded.clean, "transport_end_while_connecting_is_1006", "error then close");
    int count = recorded.count;
    websocket_transport_ended(&connection, record, &recorded);
    check(recorded.count == count, "transport_end_twice_reports_once", "exactly one CLOSED");

    open_ok();
    websocket_transport_ended(&connection, record, &recorded);
    check(has_kinds(WEBSOCKET_EVENT_ERROR, WEBSOCKET_EVENT_CLOSED) && recorded.code == 1006, "transport_end_while_open_is_1006", "no Close frame seen");

    open_ok();
    feed_frame(1, 8, "\x03\xe8", 2, 0, 0);
    count = recorded.count;
    websocket_transport_ended(&connection, record, &recorded);
    check(recorded.count == count && recorded.clean, "transport_end_after_close_adds_nothing", "already CLOSED");

    // Two frames' masks differ (a constant mask is what the standard forbids).
    open_ok();
    clear_output();
    websocket_send(&connection, 0, (const uint8_t *)"a", 1);
    websocket_send(&connection, 0, (const uint8_t *)"a", 1);
    size_t length;
    const uint8_t *out = websocket_output(&connection, &length);
    check(length == 2 * (2 + 4 + 1) && memcmp(out + 2, out + 7 + 2, 4) != 0 && out[0] == 0x81 && out[1] == 0x81, "each_frame_has_its_own_mask", "mask keys differ");
}

static void test_utf8(void)
{
    check(websocket_utf8_valid((const uint8_t *)"", 0) && websocket_utf8_valid((const uint8_t *)"plain", 5) && websocket_utf8_valid((const uint8_t *)"\xc3\xa9", 2) &&
              websocket_utf8_valid((const uint8_t *)"\xf0\x9f\x98\x80", 4) && websocket_utf8_valid((const uint8_t *)"\xf4\x8f\xbf\xbf", 4),
          "utf8_valid_accepts", "ascii, 2, 3, 4 byte, U+10FFFF");
    check(!websocket_utf8_valid((const uint8_t *)"\xc3", 1) && !websocket_utf8_valid((const uint8_t *)"\x80", 1) &&
              !websocket_utf8_valid((const uint8_t *)"\xf4\x90\x80\x80", 4) && !websocket_utf8_valid((const uint8_t *)"\xe0\x80\x80", 3) &&
              !websocket_utf8_valid((const uint8_t *)"\xf8\x88\x80\x80\x80", 5) && !websocket_utf8_valid((const uint8_t *)"\xc1\xbf", 2),
          "utf8_valid_rejects", "truncated, stray continuation, past 10FFFF, overlong");
}

int main(void)
{
    websocket_init(&connection, 1024);
    test_encode_lengths();
    test_handshake();
    test_handshake_failures();
    test_messages();
    test_protocol_errors();
    test_close();
    test_limits_and_ends();
    test_utf8();
    websocket_free(&connection);
    return check_summary("websocket");
}
