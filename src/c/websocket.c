// See websocket.h.
#include "websocket.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "os.h"
#include "webcrypto.h"

#define HANDSHAKE_HEAD_LIMIT (64u * 1024)
#define CONTROL_PAYLOAD_LIMIT 125

enum {
    OPCODE_CONTINUATION = 0,
    OPCODE_TEXT = 1,
    OPCODE_BINARY = 2,
    OPCODE_CLOSE = 8,
    OPCODE_PING = 9,
    OPCODE_PONG = 10,
};

// ---- growable buffers --------------------------------------------------------------------------

static int buffer_reserve(uint8_t **bytes, size_t *capacity, size_t needed)
{
    if (needed <= *capacity)
        return 0;
    size_t grown = *capacity ? *capacity : 4096;
    while (grown < needed)
        grown *= 2;
    uint8_t *replacement = realloc(*bytes, grown);
    if (!replacement)
        return -1;
    *bytes = replacement;
    *capacity = grown;
    return 0;
}

static int output_append(WebSocketConnection *connection, const void *bytes, size_t length)
{
    if (buffer_reserve(&connection->output, &connection->output_capacity, connection->output_length + length) != 0)
        return -1;
    memcpy(connection->output + connection->output_length, bytes, length);
    connection->output_length += length;
    return 0;
}

void websocket_init(WebSocketConnection *connection, size_t maximum_message_bytes)
{
    memset(connection, 0, sizeof *connection);
    connection->maximum_message = maximum_message_bytes;
    connection->random = os_random_bytes;
}

void websocket_free(WebSocketConnection *connection)
{
    free(connection->protocols);
    free(connection->input);
    free(connection->message);
    free(connection->output);
    memset(connection, 0, sizeof *connection);
}

const uint8_t *websocket_output(const WebSocketConnection *connection, size_t *length)
{
    *length = connection->output_length;
    return connection->output;
}

void websocket_output_taken(WebSocketConnection *connection, size_t length)
{
    if (length >= connection->output_length) {
        connection->output_length = 0;
        return;
    }
    memmove(connection->output, connection->output + length, connection->output_length - length);
    connection->output_length -= length;
}

// ---- the standard's small checks -----------------------------------------------------------------

int websocket_close_code_valid(unsigned code)
{
    // 1004, 1005, 1006 and 1015 are reserved for what an endpoint reports, never for the wire.
    // 1012-1014 are registered (service restart, try again later, bad gateway) and servers send them.
    if (code >= 1000 && code <= 1003)
        return 1;
    if (code >= 1007 && code <= 1014)
        return 1;
    return code >= 3000 && code <= 4999;
}

int websocket_utf8_valid(const uint8_t *bytes, size_t length)
{
    size_t at = 0;
    while (at < length) {
        uint8_t lead = bytes[at];
        size_t extra;
        uint32_t code_point;
        uint32_t smallest;
        if (lead < 0x80) {
            at++;
            continue;
        } else if (lead >= 0xC2 && lead <= 0xDF) {
            extra = 1;
            code_point = lead & 0x1Fu;
            smallest = 0x80;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            extra = 2;
            code_point = lead & 0x0Fu;
            smallest = 0x800;
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            extra = 3;
            code_point = lead & 0x07u;
            smallest = 0x10000;
        } else {
            return 0;
        }
        if (extra >= length - at)
            return 0;
        for (size_t index = 1; index <= extra; index++) {
            uint8_t next = bytes[at + index];
            if ((next & 0xC0) != 0x80)
                return 0;
            code_point = (code_point << 6) | (next & 0x3Fu);
        }
        if (code_point < smallest || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF))
            return 0;
        at += extra + 1;
    }
    return 1;
}

// ---- base64 of a SHA-1: the handshake's only use of either --------------------------------------------

static void base64_encode(const uint8_t *bytes, size_t length, char *out)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t at = 0;
    for (size_t index = 0; index < length; index += 3) {
        uint32_t group = (uint32_t)bytes[index] << 16;
        if (index + 1 < length)
            group |= (uint32_t)bytes[index + 1] << 8;
        if (index + 2 < length)
            group |= bytes[index + 2];
        out[at++] = alphabet[(group >> 18) & 63];
        out[at++] = alphabet[(group >> 12) & 63];
        out[at++] = index + 1 < length ? alphabet[(group >> 6) & 63] : '=';
        out[at++] = index + 2 < length ? alphabet[group & 63] : '=';
    }
    out[at] = 0;
}

// RFC 6455 section 4.2.2: base64(SHA-1(key + the fixed GUID)).
static void accept_value(const char *key, char *accept)
{
    char joined[96];
    int length = snprintf(joined, sizeof joined, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    uint8_t digest[20];
    webcrypto_digest(WEBCRYPTO_SHA1, (const uint8_t *)joined, (size_t)length, digest);
    base64_encode(digest, sizeof digest, accept);
}

// ---- frames ----------------------------------------------------------------------------------------

size_t websocket_encode_frame(uint8_t *out, size_t out_capacity, int fin, int opcode, const uint8_t *mask, const uint8_t *payload,
                              size_t length)
{
    size_t header = 2 + (length >= 65536 ? 8 : length >= 126 ? 2 : 0) + (mask ? 4 : 0);
    if (out_capacity < header + length)
        return 0;
    size_t at = 0;
    out[at++] = (uint8_t)((fin ? 0x80 : 0) | (opcode & 0x0F));
    uint8_t mask_bit = mask ? 0x80 : 0;
    if (length < 126) {
        out[at++] = (uint8_t)(mask_bit | length);
    } else if (length < 65536) {
        out[at++] = (uint8_t)(mask_bit | 126);
        out[at++] = (uint8_t)(length >> 8);
        out[at++] = (uint8_t)length;
    } else {
        out[at++] = (uint8_t)(mask_bit | 127);
        for (int shift = 56; shift >= 0; shift -= 8)
            out[at++] = (uint8_t)((uint64_t)length >> shift);
    }
    if (mask) {
        memcpy(out + at, mask, 4);
        at += 4;
    }
    for (size_t index = 0; index < length; index++)
        out[at + index] = mask ? (uint8_t)(payload[index] ^ mask[index % 4]) : payload[index];
    return at + length;
}

// Queues one masked client frame. The mask is fresh for every frame: a predictable one is what
// the standard's masking exists to prevent (cache poisoning through a proxy that reads our bytes
// as HTTP).
static int queue_frame(WebSocketConnection *connection, int opcode, const uint8_t *payload, size_t length)
{
    size_t room = length + 14;
    if (buffer_reserve(&connection->output, &connection->output_capacity, connection->output_length + room) != 0)
        return -1;
    uint8_t mask[4];
    connection->random(mask, sizeof mask);
    size_t written = websocket_encode_frame(connection->output + connection->output_length, connection->output_capacity - connection->output_length, 1,
                                            opcode, mask, payload, length);
    if (written == 0)
        return -1;
    connection->output_length += written;
    return 0;
}

// ---- events ------------------------------------------------------------------------------------------

static void deliver_closed(WebSocketConnection *connection, uint16_t code, const uint8_t *reason, size_t reason_length, int clean, WebSocketSink sink,
                           void *context)
{
    connection->phase = WEBSOCKET_PHASE_FINISHED;
    if (!clean) {
        WebSocketEvent error;
        memset(&error, 0, sizeof error);
        error.kind = WEBSOCKET_EVENT_ERROR;
        sink(context, &error);
    }
    WebSocketEvent event;
    memset(&event, 0, sizeof event);
    event.kind = WEBSOCKET_EVENT_CLOSED;
    event.code = code;
    event.reason = (const char *)reason;
    event.reason_length = reason_length;
    event.clean = clean;
    sink(context, &event);
}

// "Fail the WebSocket connection": when it was open, tell the peer why with a Close frame, then
// the page sees error and a 1006 close (the standard: no Close frame was received, so the
// connection did not close cleanly).
static void fail(WebSocketConnection *connection, int code, WebSocketSink sink, void *context)
{
    if (connection->phase == WEBSOCKET_PHASE_FINISHED)
        return;
    if ((connection->phase == WEBSOCKET_PHASE_OPEN || connection->phase == WEBSOCKET_PHASE_CLOSING) && !connection->close_sent && code > 0) {
        uint8_t payload[2] = {(uint8_t)(code >> 8), (uint8_t)code};
        queue_frame(connection, OPCODE_CLOSE, payload, sizeof payload);
        connection->close_sent = 1;
    }
    deliver_closed(connection, 1006, NULL, 0, 0, sink, context);
}

void websocket_transport_ended(WebSocketConnection *connection, WebSocketSink sink, void *context)
{
    fail(connection, 0, sink, context);
}

// ---- the handshake ---------------------------------------------------------------------------------------

int websocket_request(WebSocketConnection *connection, const char *host_header, const char *target, const char *protocols,
                      const char *extra_headers, size_t extra_headers_length)
{
    uint8_t nonce[16];
    connection->random(nonce, sizeof nonce);
    base64_encode(nonce, sizeof nonce, connection->key);
    if (protocols && protocols[0]) {
        connection->protocols = strdup(protocols);
        if (!connection->protocols)
            return -1;
    }
    char head[2048];
    int length = snprintf(head, sizeof head,
                          "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n",
                          target, host_header, connection->key);
    if (length < 0 || (size_t)length >= sizeof head)
        return -1;
    if (output_append(connection, head, (size_t)length) != 0)
        return -1;
    if (connection->protocols) {
        length = snprintf(head, sizeof head, "Sec-WebSocket-Protocol: %s\r\n", connection->protocols);
        if (length < 0 || (size_t)length >= sizeof head || output_append(connection, head, (size_t)length) != 0)
            return -1;
    }
    // The core's header lines, "Name: value\n", go out with CRLF endings.
    size_t start = 0;
    while (start < extra_headers_length) {
        size_t end = start;
        while (end < extra_headers_length && extra_headers[end] != '\n')
            end++;
        if (end > start && (output_append(connection, extra_headers + start, end - start) != 0 || output_append(connection, "\r\n", 2) != 0))
            return -1;
        start = end + 1;
    }
    return output_append(connection, "\r\n", 2);
}

static int token_list_has(const char *value, size_t length, const char *token)
{
    size_t token_length = strlen(token);
    size_t at = 0;
    while (at < length) {
        while (at < length && (value[at] == ' ' || value[at] == '\t' || value[at] == ','))
            at++;
        size_t end = at;
        while (end < length && value[end] != ',')
            end++;
        size_t stop = end;
        while (stop > at && (value[stop - 1] == ' ' || value[stop - 1] == '\t'))
            stop--;
        if (stop - at == token_length && strncasecmp(value + at, token, token_length) == 0)
            return 1;
        at = end;
    }
    return 0;
}

// The offered protocols are a list; the answer must be exactly one of them.
static int protocol_was_offered(const WebSocketConnection *connection, const char *value, size_t length)
{
    if (!connection->protocols || length == 0 || length >= 256 || memchr(value, ',', length))
        return 0;
    char copy[256];
    memcpy(copy, value, length);
    copy[length] = 0;
    return token_list_has(connection->protocols, strlen(connection->protocols), copy);
}

static int name_is(const char *name, size_t name_length, const char *wanted)
{
    return name_length == strlen(wanted) && strncasecmp(name, wanted, name_length) == 0;
}

// Reads the server's answer once its head is complete. Returns bytes of head consumed, 0 when the
// head is not complete yet, -1 when it is complete and unacceptable.
static long handshake_parse(WebSocketConnection *connection, WebSocketSink sink, void *context)
{
    const uint8_t *input = connection->input;
    size_t head_end = 0;
    for (size_t at = 0; at + 4 <= connection->input_length; at++) {
        if (memcmp(input + at, "\r\n\r\n", 4) == 0) {
            head_end = at + 4;
            break;
        }
    }
    if (head_end == 0)
        return connection->input_length > HANDSHAKE_HEAD_LIMIT ? -1 : 0;
    if (head_end > HANDSHAKE_HEAD_LIMIT)
        return -1;
    // Status line: a 101 and nothing else. A redirect is not followed (the standard says so).
    const char *line = (const char *)input;
    if (head_end < 12 || strncmp(line, "HTTP/1.", 7) != 0 || line[8] != ' ' || strncmp(line + 9, "101", 3) != 0)
        return -1;
    char *lowered = malloc(head_end + 1);
    if (!lowered)
        return -1;
    size_t lowered_length = 0;
    int upgrade_ok = 0;
    int connection_ok = 0;
    int accept_ok = 0;
    int protocol_ok = 1;
    int extension_seen = 0;
    const char *chosen = "";
    size_t chosen_length = 0;
    char expected[64];
    accept_value(connection->key, expected);
    const char *cursor = line;
    const char *stop = line + head_end - 2;
    const char *eol = memchr(cursor, '\n', (size_t)(stop - cursor));
    cursor = eol ? eol + 1 : stop;
    while (cursor < stop) {
        const char *end = memchr(cursor, '\r', (size_t)(stop - cursor));
        if (!end)
            end = stop;
        const char *colon = memchr(cursor, ':', (size_t)(end - cursor));
        if (colon) {
            const char *name = cursor;
            size_t name_length = (size_t)(colon - cursor);
            const char *value = colon + 1;
            while (value < end && (*value == ' ' || *value == '\t'))
                value++;
            size_t value_length = (size_t)(end - value);
            while (value_length > 0 && (value[value_length - 1] == ' ' || value[value_length - 1] == '\t'))
                value_length--;
            for (size_t index = 0; index < name_length; index++) {
                char letter = name[index];
                lowered[lowered_length++] = (char)(letter >= 'A' && letter <= 'Z' ? letter + 32 : letter);
            }
            lowered[lowered_length++] = ':';
            lowered[lowered_length++] = ' ';
            memcpy(lowered + lowered_length, value, value_length);
            lowered_length += value_length;
            lowered[lowered_length++] = '\n';
            if (name_is(name, name_length, "upgrade") && value_length == 9 && strncasecmp(value, "websocket", 9) == 0)
                upgrade_ok = 1;
            else if (name_is(name, name_length, "connection") && token_list_has(value, value_length, "upgrade"))
                connection_ok = 1;
            else if (name_is(name, name_length, "sec-websocket-accept") && value_length == strlen(expected) && memcmp(value, expected, value_length) == 0)
                accept_ok = 1;
            else if (name_is(name, name_length, "sec-websocket-protocol")) {
                protocol_ok = protocol_was_offered(connection, value, value_length);
                chosen = value;
                chosen_length = value_length;
            } else if (name_is(name, name_length, "sec-websocket-extensions") && value_length > 0)
                extension_seen = 1;
        }
        cursor = end < stop ? end + 2 : stop;
    }
    int acceptable = upgrade_ok && connection_ok && accept_ok && protocol_ok && !extension_seen;
    if (acceptable) {
        connection->phase = WEBSOCKET_PHASE_OPEN;
        WebSocketEvent event;
        memset(&event, 0, sizeof event);
        event.kind = WEBSOCKET_EVENT_OPEN;
        event.protocol = chosen;
        event.protocol_length = chosen_length;
        event.headers = lowered;
        event.headers_length = lowered_length;
        sink(context, &event);
    }
    free(lowered);
    return acceptable ? (long)head_end : -1;
}

// ---- reading frames --------------------------------------------------------------------------------------

// Handles one complete frame. Returns 0 to go on, 1 when the connection is finished.
static int frame_handle(WebSocketConnection *connection, int fin, int opcode, const uint8_t *payload, size_t length, WebSocketSink sink,
                        void *context)
{
    if (opcode == OPCODE_PING) {
        queue_frame(connection, OPCODE_PONG, payload, length);
        return 0;
    }
    if (opcode == OPCODE_PONG)
        return 0;
    if (opcode == OPCODE_CLOSE) {
        uint16_t code = 1005;
        const uint8_t *reason = payload;
        size_t reason_length = 0;
        if (length == 1) {
            fail(connection, 1002, sink, context);
            return 1;
        }
        if (length >= 2) {
            code = (uint16_t)((payload[0] << 8) | payload[1]);
            reason = payload + 2;
            reason_length = length - 2;
            if (!websocket_close_code_valid(code)) {
                fail(connection, 1002, sink, context);
                return 1;
            }
            if (!websocket_utf8_valid(reason, reason_length)) {
                fail(connection, 1007, sink, context);
                return 1;
            }
        }
        connection->close_received = 1;
        if (!connection->close_sent) {
            queue_frame(connection, OPCODE_CLOSE, payload, length);
            connection->close_sent = 1;
        }
        deliver_closed(connection, code, reason, reason_length, 1, sink, context);
        return 1;
    }
    // A data frame. Unfragmented messages are delivered straight from the input buffer.
    if (opcode != OPCODE_CONTINUATION) {
        connection->message_binary = opcode == OPCODE_BINARY;
        connection->message_started = 1;
        connection->message_length = 0;
    }
    const uint8_t *whole = payload;
    size_t whole_length = length;
    if (!fin || connection->message_length > 0) {
        if (buffer_reserve(&connection->message, &connection->message_capacity, connection->message_length + length) != 0) {
            fail(connection, 1009, sink, context);
            return 1;
        }
        memcpy(connection->message + connection->message_length, payload, length);
        connection->message_length += length;
        whole = connection->message;
        whole_length = connection->message_length;
    }
    if (!fin)
        return 0;
    connection->message_started = 0;
    connection->message_length = 0;
    if (!connection->message_binary && !websocket_utf8_valid(whole, whole_length)) {
        fail(connection, 1007, sink, context);
        return 1;
    }
    WebSocketEvent event;
    memset(&event, 0, sizeof event);
    event.kind = WEBSOCKET_EVENT_MESSAGE;
    event.binary = connection->message_binary;
    event.bytes = whole;
    event.length = whole_length;
    sink(context, &event);
    return 0;
}

// Parses every complete frame in the input. Returns bytes consumed; the phase says whether it
// finished.
static size_t frames_parse(WebSocketConnection *connection, size_t at, WebSocketSink sink, void *context)
{
    while (connection->phase != WEBSOCKET_PHASE_FINISHED) {
        size_t available = connection->input_length - at;
        if (available < 2)
            break;
        const uint8_t *frame = connection->input + at;
        int fin = (frame[0] & 0x80) != 0;
        int reserved = frame[0] & 0x70;
        int opcode = frame[0] & 0x0F;
        int masked = (frame[1] & 0x80) != 0;
        uint64_t length = frame[1] & 0x7F;
        size_t header = 2;
        // Everything that can be judged from the first two bytes is judged before waiting for more:
        // a broken peer is cut off at once, not after it has sent whatever it promised.
        int control = opcode >= 8;
        int known = opcode <= 2 || (opcode >= 8 && opcode <= 10);
        if (reserved || masked || !known) {
            fail(connection, 1002, sink, context);
            break;
        }
        if (control && (!fin || length > CONTROL_PAYLOAD_LIMIT)) {
            fail(connection, 1002, sink, context);
            break;
        }
        if (!control && ((opcode == OPCODE_CONTINUATION) != (connection->message_started != 0))) {
            fail(connection, 1002, sink, context);
            break;
        }
        if (length == 126) {
            if (available < 4)
                break;
            length = (uint64_t)((frame[2] << 8) | frame[3]);
            header = 4;
        } else if (length == 127) {
            if (available < 10)
                break;
            length = 0;
            for (int index = 0; index < 8; index++)
                length = (length << 8) | frame[2 + index];
            header = 10;
            if (length >> 63) {
                fail(connection, 1002, sink, context);
                break;
            }
        }
        if (!control && (length > connection->maximum_message || connection->message_length + length > connection->maximum_message)) {
            fail(connection, 1009, sink, context);
            break;
        }
        if (available - header < length)
            break;
        int finished = frame_handle(connection, fin, opcode, frame + header, (size_t)length, sink, context);
        at += header + (size_t)length;
        if (finished)
            break;
    }
    return at;
}

int websocket_feed(WebSocketConnection *connection, const uint8_t *bytes, size_t length, WebSocketSink sink, void *context)
{
    if (connection->phase == WEBSOCKET_PHASE_FINISHED)
        return 1;
    if (buffer_reserve(&connection->input, &connection->input_capacity, connection->input_length + length) != 0) {
        fail(connection, 1009, sink, context);
        return 1;
    }
    memcpy(connection->input + connection->input_length, bytes, length);
    connection->input_length += length;
    size_t at = 0;
    if (connection->phase == WEBSOCKET_PHASE_HANDSHAKE) {
        long consumed = handshake_parse(connection, sink, context);
        if (consumed < 0) {
            fail(connection, 0, sink, context);
            return 1;
        }
        at = (size_t)consumed;
    }
    if (connection->phase != WEBSOCKET_PHASE_HANDSHAKE && connection->phase != WEBSOCKET_PHASE_FINISHED)
        at = frames_parse(connection, at, sink, context);
    if (connection->phase == WEBSOCKET_PHASE_FINISHED) {
        connection->input_length = 0;
        return 1;
    }
    if (at > 0) {
        memmove(connection->input, connection->input + at, connection->input_length - at);
        connection->input_length -= at;
    }
    return 0;
}

// ---- sending -------------------------------------------------------------------------------------------------

int websocket_send(WebSocketConnection *connection, int binary, const uint8_t *bytes, size_t length)
{
    if (connection->phase != WEBSOCKET_PHASE_OPEN)
        return -1;
    return queue_frame(connection, binary ? OPCODE_BINARY : OPCODE_TEXT, bytes, length);
}

int websocket_close(WebSocketConnection *connection, int code, const char *reason, size_t reason_length)
{
    if (connection->phase == WEBSOCKET_PHASE_HANDSHAKE)
        return -1;
    if (connection->phase != WEBSOCKET_PHASE_OPEN)
        return 0;
    uint8_t payload[2 + CONTROL_PAYLOAD_LIMIT];
    size_t length = 0;
    if (code > 0) {
        if (reason_length > CONTROL_PAYLOAD_LIMIT - 2)
            reason_length = CONTROL_PAYLOAD_LIMIT - 2;
        payload[0] = (uint8_t)(code >> 8);
        payload[1] = (uint8_t)code;
        memcpy(payload + 2, reason, reason_length);
        length = 2 + reason_length;
    }
    if (queue_frame(connection, OPCODE_CLOSE, payload, length) != 0)
        return -1;
    connection->close_sent = 1;
    connection->phase = WEBSOCKET_PHASE_CLOSING;
    return 0;
}
