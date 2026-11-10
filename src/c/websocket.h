// RFC 6455 as a state machine over a byte stream, with no I/O of its own. A skin reads bytes
// from its socket (TLS already removed) and calls websocket_feed; whatever must go to the
// peer (the handshake request, a pong, a close echo, the page's messages) is in the output
// buffer for the skin to write. Linux, the host tests and Android run this same code; Windows
// uses WinHTTP's WebSocket API, which does the framing itself.
//
// One connection, one owner (the skin's thread for that socket); nothing here is shared or
// locked. Lifetime: websocket_init ... websocket_free.
//
// What the page can observe is the WHATWG WebSockets standard's event order, produced here so
// every skin agrees: OPEN once; MESSAGE any number of times; then exactly one CLOSED, and an
// ERROR immediately before it when the close was not clean. After CLOSED the connection is
// finished (websocket_feed returns 1) and the skin only flushes the output buffer, then
// closes the socket.
#ifndef BROWSER_WEBSOCKET_H
#define BROWSER_WEBSOCKET_H

#include <stddef.h>
#include <stdint.h>

enum {
    WEBSOCKET_EVENT_OPEN = 1,
    WEBSOCKET_EVENT_MESSAGE,
    WEBSOCKET_EVENT_CLOSED,
    WEBSOCKET_EVENT_ERROR,
};

typedef struct WebSocketEvent {
    int kind;
    // OPEN: the subprotocol the server chose ("" none) and the answer's header lines, "name: value\n"
    // each (the core stores Set-Cookie from them).
    const char *protocol;
    size_t protocol_length;
    const char *headers;
    size_t headers_length;
    // MESSAGE: valid UTF-8 when !binary. The bytes are valid during the call only.
    int binary;
    const uint8_t *bytes;
    size_t length;
    // CLOSED: code 1005 when the peer's Close carried none, 1006 when the connection ended
    // without a Close; clean is the WebSocket "was clean" flag.
    uint16_t code;
    const char *reason;
    size_t reason_length;
    int clean;
} WebSocketEvent;

typedef void (*WebSocketSink)(void *context, const WebSocketEvent *event);

enum {
    WEBSOCKET_PHASE_HANDSHAKE = 0,
    WEBSOCKET_PHASE_OPEN,
    WEBSOCKET_PHASE_CLOSING,   // our Close is out, waiting for theirs
    WEBSOCKET_PHASE_FINISHED,  // CLOSED was delivered
};

typedef struct WebSocketConnection {
    int phase;
    char key[32];               // Sec-WebSocket-Key we sent
    char *protocols;            // what we offered, "a, b" (NULL: none); an answer must be one of them
    uint8_t *input;             // bytes read and not parsed yet
    size_t input_length;
    size_t input_capacity;
    uint8_t *message;           // the data message being reassembled
    size_t message_length;
    size_t message_capacity;
    int message_binary;
    int message_started;        // a fragment sequence is open
    uint8_t *output;            // bytes the skin must write
    size_t output_length;
    size_t output_capacity;
    size_t maximum_message;     // bytes; over it the connection fails with 1009
    // Fills mask keys and the handshake key. os_random_bytes unless a test sets another.
    void (*random)(void *bytes, size_t length);
    // Nonzero once websocket_close queued our Close frame / once theirs was parsed.
    int close_sent;
    int close_received;
} WebSocketConnection;

void websocket_init(WebSocketConnection *connection, size_t maximum_message_bytes);
void websocket_free(WebSocketConnection *connection);

// Queues the upgrade request. host_header is "host" or "host:port"; target the request target
// ("/path?query"); protocols the offered subprotocols, comma separated, or NULL; extra_headers
// "Name: value\n" lines (Origin, Cookie, User-Agent from the core). 0, or -1 out of memory.
int websocket_request(WebSocketConnection *connection, const char *host_header, const char *target, const char *protocols,
                      const char *extra_headers, size_t extra_headers_length);

// Parses what the peer sent. Returns 0 while the connection lives and 1 once it is finished
// (CLOSED was delivered, possibly by this call). Events are delivered during the call.
int websocket_feed(WebSocketConnection *connection, const uint8_t *bytes, size_t length, WebSocketSink sink, void *context);

// The peer's TCP stream ended or broke. Before CLOSED that is an unclean close, code 1006.
void websocket_transport_ended(WebSocketConnection *connection, WebSocketSink sink, void *context);

// A message as one masked frame. -1 when the connection is not open (still connecting, or
// closing: the page's send() after close() is silently dropped by the standard) or out of memory.
int websocket_send(WebSocketConnection *connection, int binary, const uint8_t *bytes, size_t length);

// Starts the closing handshake: our Close frame queued once; code 0 sends no code. The
// CLOSED event comes when the peer's Close arrives (or the skin gives up and calls
// websocket_transport_ended). -1 when no handshake is possible (not open).
int websocket_close(WebSocketConnection *connection, int code, const char *reason, size_t reason_length);

// The queued output, and the skin saying how much it wrote.
const uint8_t *websocket_output(const WebSocketConnection *connection, size_t *length);
void websocket_output_taken(WebSocketConnection *connection, size_t length);

// The standard's checks, here so every skin's callers and the JS side's native checks agree.
// A code a Close frame may carry on the wire (1000-1003, 1007-1014, 3000-4999).
int websocket_close_code_valid(unsigned code);
// Strict UTF-8 (no overlongs, surrogates or code points past U+10FFFF).
int websocket_utf8_valid(const uint8_t *bytes, size_t length);

// One frame, masked when mask is not NULL (4 bytes), appended to out; for tests and for send/close.
// Returns bytes written, 0 when out has no room (capacity is out_capacity).
size_t websocket_encode_frame(uint8_t *out, size_t out_capacity, int fin, int opcode, const uint8_t *mask, const uint8_t *payload,
                              size_t length);

#endif
