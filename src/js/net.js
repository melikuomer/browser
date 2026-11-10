// fetch(), Headers, Request, Response, AbortController and XMLHttpRequest (m7.3, #40 (4)).
// Loaded into a page on first use (like url.js) and called with (native, shared).
//
// The bytes travel through the browser core: native.net queues a request, the core fetches it
// with the same stack, headers and cookie jar as page loads (browser_tab.c poll_net), and the
// answer comes back through the prelude's netDone hook, or, for a streamed request (fetch()
// since #75, EventSource), as netChunk pieces (head first, then the body as it arrives) ended
// by netDone. Page lifetime: a page that is gone gets nothing, and a navigation drops what is
// in flight. What this file decides is the web's part:
//   - same-origin requests send cookies by default; cross-origin ones send an Origin header
//     and only include cookies with credentials: 'include' / withCredentials;
//   - a cross-origin answer is readable only when its Access-Control-Allow-Origin names this
//     origin or "*" (not "*" when cookies were sent), otherwise the fetch fails like a
//     network error ("Failed to fetch"); mode 'no-cors' gets an opaque response instead;
//   - no CORS preflight is made (requests with custom headers or methods go out as they
//     are, which is more permissive than a browser); synchronous XMLHttpRequest blocks the
//     JS thread on the shell (native.syncFetch), as the module loader does.
(function (native, shared) {
    'use strict';
    var global = globalThis;
    var pending = new Map();  // request id -> function (status, url, headers, body, error)

    function typeError(message) { return new TypeError(message); }
    function domError(name, message) {
        return new globalThis.DOMException(message, name);
    }

    // ---- Headers ---------------------------------------------------------------------

    function Headers(init) {
        if (!(this instanceof Headers)) throw typeError("Headers requires 'new'");
        Object.defineProperty(this, '_list', { value: [], writable: true });
        // 'immutable' for the headers of a response that came from the network (and of
        // Response.error/redirect): script may read them, not change them.
        Object.defineProperty(this, '_guard', { value: 'none', writable: true });
        if (init instanceof Headers) {
            init.forEach(function (value, name) { this.append(name, value); }, this);
        } else if (Array.isArray(init)) {
            init.forEach(function (pair) { this.append(pair[0], pair[1]); }, this);
        } else if (init && typeof init === 'object') {
            Object.keys(init).forEach(function (name) { this.append(name, init[name]); }, this);
        }
    }
    function checkMutable(headers) {
        if (headers._guard === 'immutable')
            throw typeError("Failed to execute on 'Headers': Headers are immutable");
    }
    function immutable(headers) {
        headers._guard = 'immutable';
        return headers;
    }
    Headers.prototype.append = function (name, value) {
        checkMutable(this);
        name = String(name).toLowerCase();
        value = String(value).trim();
        var existing = this._list.find(function (pair) { return pair[0] === name; });
        if (existing) existing[1] = existing[1] + ', ' + value;
        else this._list.push([name, value]);
    };
    Headers.prototype.set = function (name, value) {
        checkMutable(this);
        name = String(name).toLowerCase();
        this._list = this._list.filter(function (pair) { return pair[0] !== name; });
        this._list.push([name, String(value).trim()]);
    };
    Headers.prototype.get = function (name) {
        name = String(name).toLowerCase();
        var found = this._list.find(function (pair) { return pair[0] === name; });
        return found ? found[1] : null;
    };
    Headers.prototype.has = function (name) { return this.get(name) !== null; };
    Headers.prototype['delete'] = function (name) {
        checkMutable(this);
        name = String(name).toLowerCase();
        this._list = this._list.filter(function (pair) { return pair[0] !== name; });
    };
    Headers.prototype.forEach = function (callback, thisArgument) {
        this._list.slice().sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; })
            .forEach(function (pair) { callback.call(thisArgument, pair[1], pair[0], this); }, this);
    };
    Headers.prototype.entries = function () {
        var pairs = [];
        this.forEach(function (value, name) { pairs.push([name, value]); });
        return pairs[Symbol.iterator]();
    };
    Headers.prototype.keys = function () { var names = []; this.forEach(function (value, name) { names.push(name); }); return names[Symbol.iterator](); };
    Headers.prototype.values = function () { var values = []; this.forEach(function (value) { values.push(value); }); return values[Symbol.iterator](); };
    Headers.prototype[Symbol.iterator] = Headers.prototype.entries;
    function headerLines(headers) {
        var text = '';
        headers.forEach(function (value, name) { text += name + ': ' + value.replace(/[\r\n]/g, ' ') + '\n'; });
        return text;
    }
    function parseHeaderLines(text) {
        var headers = new Headers();
        String(text).split('\n').forEach(function (line) {
            var colon = line.indexOf(':');
            if (colon > 0) headers.append(line.slice(0, colon), line.slice(colon + 1));
        });
        return headers;
    }

    // ---- AbortController / AbortSignal ----------------------------------------------

    function AbortSignal() {
        if (!(this instanceof AbortSignal)) throw typeError('Illegal constructor');
        Object.defineProperty(this, '_listeners', { value: [] });
        this.aborted = false;
        this.reason = undefined;
        this.onabort = null;
    }
    AbortSignal.prototype.addEventListener = function (type, listener) { if (type === 'abort' && listener) this._listeners.push(listener); };
    AbortSignal.prototype.removeEventListener = function (type, listener) {
        var index = this._listeners.indexOf(listener);
        if (index >= 0) this._listeners.splice(index, 1);
    };
    AbortSignal.prototype.throwIfAborted = function () { if (this.aborted) throw this.reason; };
    function signalAbort(signal, reason) {
        if (signal.aborted) return;
        signal.aborted = true;
        signal.reason = reason === undefined ? domError('AbortError', 'signal is aborted without reason') : reason;
        var event = { type: 'abort', target: signal };
        if (typeof signal.onabort === 'function') signal.onabort(event);
        signal._listeners.slice().forEach(function (listener) {
            if (typeof listener === 'function') listener.call(signal, event);
            else if (listener && typeof listener.handleEvent === 'function') listener.handleEvent(event);
        });
    }
    AbortSignal.abort = function (reason) { var signal = new AbortSignal(); signalAbort(signal, reason); return signal; };
    AbortSignal.timeout = function (milliseconds) {
        var signal = new AbortSignal();
        shared.intrinsics.setTimeout(function () { signalAbort(signal, domError('TimeoutError', 'signal timed out')); }, milliseconds);
        return signal;
    };
    function AbortController() {
        if (!(this instanceof AbortController)) throw typeError("AbortController requires 'new'");
        this.signal = new AbortSignal();
    }
    AbortController.prototype.abort = function (reason) { signalAbort(this.signal, reason); };

    // ---- Response ----------------------------------------------------------------------

    var statusTexts = { 200: 'OK', 201: 'Created', 204: 'No Content', 206: 'Partial Content', 301: 'Moved Permanently', 302: 'Found',
                        304: 'Not Modified', 400: 'Bad Request', 401: 'Unauthorized', 403: 'Forbidden', 404: 'Not Found', 429: 'Too Many Requests',
                        500: 'Internal Server Error', 502: 'Bad Gateway', 503: 'Service Unavailable' };

    // multipart/form-data for a FormData body: strings as text parts; Files as their bytes
    // (read synchronously from the in-memory Blob).
    function multipart(form) {
        var boundary = '----browserFormBoundary' + Math.random().toString(16).slice(2) + Math.random().toString(16).slice(2);
        var parts = [];
        var quote = function (text) { return String(text).replace(/\r?\n|\r/g, '\r\n').replace(/"/g, '%22'); };
        form.forEach(function (value, name) {
            var head = '--' + boundary + '\r\nContent-Disposition: form-data; name="' + quote(name) + '"';
            if (typeof value === 'string') {
                parts.push(utf8Buffer(head + '\r\n\r\n' + value.replace(/\r?\n|\r/g, '\r\n') + '\r\n'));
            } else {
                parts.push(utf8Buffer(head + '; filename="' + quote(value.name) + '"\r\nContent-Type: ' + (value.type || 'application/octet-stream') + '\r\n\r\n'));
                parts.push(value._bytes.buffer.slice(value._bytes.byteOffset, value._bytes.byteOffset + value._bytes.byteLength));
                parts.push(utf8Buffer('\r\n'));
            }
        });
        // An empty form is still "--boundary--": the HTML standard's encoding, and WPT's
        // response-form-data (response-consume-empty wants an empty body; the two disagree).
        parts.push(utf8Buffer('--' + boundary + '--\r\n'));
        var total = parts.reduce(function (sum, part) { return sum + part.byteLength; }, 0);
        var bytes = new Uint8Array(total);
        var at = 0;
        parts.forEach(function (part) { bytes.set(new Uint8Array(part), at); at += part.byteLength; });
        return { body: bytes.buffer, type: 'multipart/form-data; boundary=' + boundary };
    }

    function bodyBytes(body) {
        if (body === undefined || body === null) return new ArrayBuffer(0);
        if (body instanceof ArrayBuffer) return body.slice(0);
        if (ArrayBuffer.isView(body)) return body.buffer.slice(body.byteOffset, body.byteOffset + body.byteLength);
        return utf8Buffer(String(body));
    }
    function utf8Buffer(text) {
        var bytes = [];
        for (var index = 0; index < text.length; index++) {
            var code = text.codePointAt(index);
            if (code > 0xFFFF) index++;
            if (code >= 0xD800 && code <= 0xDFFF) code = 0xFFFD;
            if (code < 0x80) bytes.push(code);
            else if (code < 0x800) bytes.push(0xC0 | (code >> 6), 0x80 | (code & 63));
            else if (code < 0x10000) bytes.push(0xE0 | (code >> 12), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
            else bytes.push(0xF0 | (code >> 18), 0x80 | ((code >> 12) & 63), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
        }
        return new Uint8Array(bytes).buffer;
    }

    // ---- bodies (#75) ------------------------------------------------------------------------
    //
    // A Request's or Response's body is one record:
    //   bytes    a body made in memory (a string, a buffer, a Blob, a form): a Uint8Array nobody
    //            writes to (consuming copies it, a clone shares it);
    //   network  a response body still arriving (networkBody below);
    //   stream   the ReadableStream script sees as .body, made the first time it asks: text(),
    //            json() and friends read bytes or network pieces directly, without streams.js,
    //            a stream or a promise per piece -- most pages never touch .body;
    //   used     read through one of those, not through stream.
    // bodyUsed is "used, or the stream is disturbed", as the standard's "body is disturbed".
    function streamsInternal() {
        return shared.streams().internal;
    }
    function memoryBody(bytes) {
        return { bytes: bytes, network: null, stream: null, used: false };
    }
    function bodyUsed(body) {
        if (body === null)
            return false;
        if (body.used)
            return true;
        return body.stream !== null && streamsInternal().disturbed(body.stream);
    }
    function bodyLocked(body) {
        return body !== null && body.stream !== null && streamsInternal().locked(body.stream);
    }
    function bodyStream(body) {
        if (body === null)
            return null;
        if (body.stream !== null)
            return body.stream;
        var internal = streamsInternal();
        if (body.used) {
            body.stream = internal.consumedStream();
        } else if (body.network !== null) {
            body.stream = networkStream(body.network);
        } else {
            var bytes = body.bytes;
            body.stream = internal.streamFromSource(function (controller) {
                // A copy: the reader owns the chunk it gets and may write into it.
                if (bytes.byteLength > 0)
                    internal.enqueue(controller, bytes.slice());
                internal.close(controller);
            }, function () {
            });
        }
        return body.stream;
    }
    function viewOf(value) {
        if (value instanceof ArrayBuffer)
            return new Uint8Array(value);
        return new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
    }
    // Fetch's "extract a body": the record and the Content-Type it implies (null: none).
    function extractBody(object, context) {
        if (object instanceof ArrayBuffer || ArrayBuffer.isView(object))
            return { body: memoryBody(viewOf(object).slice()), type: null };
        if (typeof object === 'object' && object !== null) {
            if (global.Blob && object instanceof global.Blob)
                return { body: memoryBody(object._bytes), type: object.type === '' ? null : object.type };
            if (global.FormData && object instanceof global.FormData) {
                var encoded = multipart(object);
                return { body: memoryBody(new Uint8Array(encoded.body)), type: encoded.type };
            }
            if (global.URLSearchParams && object instanceof global.URLSearchParams)
                return { body: memoryBody(new Uint8Array(utf8Buffer(String(object)))), type: 'application/x-www-form-urlencoded;charset=UTF-8' };
            if (global.ReadableStream && streamsInternal().isReadableStream(object)) {
                if (streamsInternal().locked(object) || streamsInternal().disturbed(object))
                    throw typeError(context + ': The provided ReadableStream is locked or disturbed.');
                return { body: { bytes: null, network: null, stream: object, used: false }, type: null };
            }
        }
        return { body: memoryBody(new Uint8Array(utf8Buffer(String(object)))), type: 'text/plain;charset=UTF-8' };
    }
    // Fetch's "consume body": all of the bytes, once, as a Uint8Array the caller owns, handed
    // to convert; the promise resolves with what convert returns. The bytes travel by callback,
    // never through a promise: resolving one with them would look up a then() a page may have
    // planted on Object.prototype.
    function consumeBody(body, context, convert) {
        return new Promise(function (resolve, reject) {
            function success(bytes) {
                try {
                    resolve(convert(bytes));
                } catch (error) {
                    reject(error);
                }
            }
            if (body === null) {
                success(new Uint8Array(0));
                return;
            }
            if (bodyUsed(body) || bodyLocked(body)) {
                reject(typeError("Failed to execute '" + context + "': body stream already read"));
                return;
            }
            if (body.stream !== null) {
                streamsInternal().readAllBytes(body.stream, success, reject);
                return;
            }
            body.used = true;
            if (body.network !== null) {
                networkAllBytes(body.network, success, reject);
                return;
            }
            success(body.bytes.slice());
        });
    }
    function bufferOf(bytes) {
        if (bytes.byteOffset === 0 && bytes.byteLength === bytes.buffer.byteLength)
            return bytes.buffer;
        return bytes.slice().buffer;
    }
    // UTF-8 decode as fetch's text() does it: a leading BOM goes.
    function decodeText(bytes) {
        var text = native.decodeUtf8(bufferOf(bytes));
        return text.charCodeAt(0) === 0xFEFF ? text.slice(1) : text;
    }
    // The Content-Type a body's MIME type comes from, for blob() and formData().
    function parseFormBody(bytes, type) {
        var form = new global.FormData();
        var essence = type.split(';')[0].trim().toLowerCase();
        if (essence === 'application/x-www-form-urlencoded') {
            new global.URLSearchParams(decodeText(bytes)).forEach(function (value, name) {
                form.append(name, value);
            });
            return form;
        }
        var boundaryMatch = /;\s*boundary=("?)([^";]+)\1/i.exec(type);
        if (essence !== 'multipart/form-data' || !boundaryMatch)
            throw typeError("Failed to fetch: could not parse content as FormData.");
        // multipart/form-data, read as Latin-1 so byte offsets and string offsets agree.
        var latin = '';
        for (var index = 0; index < bytes.length; index++)
            latin += String.fromCharCode(bytes[index]);
        var delimiter = '--' + boundaryMatch[2];
        if (latin.indexOf(delimiter + '--') < 0)
            throw typeError("Failed to fetch: could not parse content as FormData.");
        var parts = latin.split(delimiter);
        for (var part = 1; part < parts.length; part++) {
            var chunk = parts[part];
            if (chunk.slice(0, 2) === '--')
                break;
            chunk = chunk.replace(/^\r\n/, '').replace(/\r\n$/, '');
            var split = chunk.indexOf('\r\n\r\n');
            if (split < 0)
                throw typeError("Failed to fetch: could not parse content as FormData.");
            var head = chunk.slice(0, split);
            var content = chunk.slice(split + 4);
            var nameMatch = /name="([^"]*)"/i.exec(head);
            if (!nameMatch)
                throw typeError("Failed to fetch: could not parse content as FormData.");
            var contentBytes = new Uint8Array(content.length);
            for (var at = 0; at < content.length; at++)
                contentBytes[at] = content.charCodeAt(at);
            var fileMatch = /filename="([^"]*)"/i.exec(head);
            if (fileMatch) {
                var typeMatch = /content-type:\s*([^\r\n]*)/i.exec(head);
                form.append(nameMatch[1], new global.File([contentBytes], fileMatch[1], { type: typeMatch ? typeMatch[1] : '' }));
            } else {
                form.append(nameMatch[1], decodeText(contentBytes));
            }
        }
        return form;
    }
    // The body methods Request and Response share; state(object) is its record or throws.
    function defineBodyMembers(prototype, state, name) {
        function consume(object, member, convert) {
            var record;
            try {
                record = state(object);
            } catch (error) {
                return Promise.reject(error);
            }
            return consumeBody(record.body, member + "' on '" + name, convert);
        }
        function same(bytes) {
            return bytes;
        }
        function parseJson(bytes) {
            return JSON.parse(decodeText(bytes));
        }
        var members = {
            get body() { return bodyStream(state(this).body); },
            get bodyUsed() { return bodyUsed(state(this).body); },
            arrayBuffer() { return consume(this, 'arrayBuffer', bufferOf); },
            bytes() { return consume(this, 'bytes', same); },
            text() { return consume(this, 'text', decodeText); },
            json() { return consume(this, 'json', parseJson); },
            blob() {
                var type = this.headers.get('content-type') || '';
                return consume(this, 'blob', function (bytes) { return new global.Blob([bytes], { type: type }); });
            },
            formData() {
                var type = this.headers.get('content-type') || '';
                return consume(this, 'formData', function (bytes) { return parseFormBody(bytes, type); });
            }
        };
        Object.getOwnPropertyNames(members).forEach(function (member) {
            var descriptor = Object.getOwnPropertyDescriptor(members, member);
            descriptor.enumerable = true;
            descriptor.configurable = true;
            if ('value' in descriptor)
                descriptor.writable = true;
            Object.defineProperty(prototype, member, descriptor);
        });
    }

    // ---- a response body arriving from the network ----------------------------------------------
    //
    // Pieces wait here in arrival order until something takes them: a stream reader one at a
    // time (pull, high-water mark 0: nothing moves into the stream's queue before a read asks,
    // so a slow reader holds each piece once, not twice), or text() and friends all at once at
    // the end. The network itself is not slowed down: the platform reads the answer as fast as
    // it comes (the core has no flow control on a request), so an unread body grows here.
    function networkBody(id) {
        return { id: id, pieces: [], head: 0, size: 0, ended: false, error: null, waitingPull: null, waitingWhole: null, cancelled: false };
    }
    function networkTake(network) {
        var piece = network.pieces[network.head];
        network.pieces[network.head] = undefined;
        network.head++;
        if (network.head === network.pieces.length) {
            network.pieces = [];
            network.head = 0;
        }
        network.size -= piece.byteLength;
        return piece;
    }
    function networkPush(network, buffer) {
        if (network.ended || network.cancelled || !buffer || buffer.byteLength === 0)
            return;
        var piece = new Uint8Array(buffer);
        if (network.waitingPull !== null) {
            var waiting = network.waitingPull;
            network.waitingPull = null;
            streamsInternal().enqueue(waiting.controller, piece);
            waiting.resolve();
            return;
        }
        network.pieces.push(piece);
        network.size += piece.byteLength;
    }
    function networkAll(network) {
        var bytes = new Uint8Array(network.size);
        var at = 0;
        while (network.head < network.pieces.length) {
            var piece = networkTake(network);
            bytes.set(piece, at);
            at += piece.byteLength;
        }
        return bytes;
    }
    function networkEnd(network, error) {
        if (network.ended)
            return;
        network.ended = true;
        network.error = error;
        if (network.waitingPull !== null) {
            var waiting = network.waitingPull;
            network.waitingPull = null;
            if (error)
                streamsInternal().error(waiting.controller, error);
            else
                streamsInternal().close(waiting.controller);
            waiting.resolve();
        }
        if (network.waitingWhole !== null) {
            var whole = network.waitingWhole;
            network.waitingWhole = null;
            if (error)
                whole.failure(error);
            else
                whole.success(networkAll(network));
        }
    }
    function networkAllBytes(network, success, failure) {
        if (!network.ended) {
            network.waitingWhole = { success: success, failure: failure };
            return;
        }
        if (network.error)
            failure(network.error);
        else
            success(networkAll(network));
    }
    function networkStream(network) {
        var internal = streamsInternal();
        return internal.streamFromSource(function (controller) {
            if (network.head < network.pieces.length) {
                internal.enqueue(controller, networkTake(network));
                if (network.ended && network.head === network.pieces.length && !network.error)
                    internal.close(controller);
                return undefined;
            }
            if (network.ended) {
                if (network.error)
                    internal.error(controller, network.error);
                else
                    internal.close(controller);
                return undefined;
            }
            return new Promise(function (resolve) {
                network.waitingPull = { controller: controller, resolve: resolve };
            });
        }, function () {
            // The reader gave up: drop what came and stop the request.
            network.cancelled = true;
            network.pieces = [];
            network.head = 0;
            network.size = 0;
            if (!network.ended) {
                network.ended = true;
                streamedRequests['delete'](network.id);
                native.netCancel(network.id);
            }
        });
    }

    // ---- Response ----------------------------------------------------------------------------

    var nullBodyStatuses = [101, 103, 204, 205, 304];
    var redirectStatuses = [301, 302, 303, 307, 308];
    function responseState(object) {
        var state = object !== null && typeof object === 'object' ? object._response : undefined;
        if (state === undefined)
            throw typeError('Illegal invocation');
        return state;
    }
    function makeResponse(state) {
        var response = Object.create(Response.prototype);
        Object.defineProperty(response, '_response', { value: state });
        return response;
    }
    function responseInit(init, headers, extracted) {
        var source = init === undefined || init === null ? {} : init;
        if (typeof source !== 'object' && typeof source !== 'function')
            throw typeError("Failed to construct 'Response': cannot convert to dictionary.");
        var status = source.status === undefined ? 200 : (+source.status) & 0xFFFF;
        if (status < 200 || status > 599)
            throw new RangeError("Failed to construct 'Response': The status provided (" + status + ") is outside the range [200, 599].");
        var statusText = source.statusText === undefined ? '' : `${source.statusText}`;
        if (!/^[\t\x20-\x7E\x80-\xFF]*$/.test(statusText))
            throw typeError("Failed to construct 'Response': Invalid statusText");
        if (source.headers !== undefined)
            new Headers(source.headers).forEach(function (value, name) { headers.append(name, value); });
        if (extracted !== null) {
            if (nullBodyStatuses.indexOf(status) >= 0)
                throw typeError("Failed to construct 'Response': Response with null body status cannot have body");
            if (extracted.type !== null && !headers.has('content-type'))
                headers.append('content-type', extracted.type);
        }
        return { status: status, statusText: statusText };
    }
    function Response(body, init) {
        if (!(this instanceof Response))
            throw typeError("Failed to construct 'Response': Please use the 'new' operator");
        var extracted = body === undefined || body === null ? null : extractBody(body, "Failed to construct 'Response'");
        var headers = new Headers();
        var converted = responseInit(init, headers, extracted);
        Object.defineProperty(this, '_response', {
            value: { status: converted.status, statusText: converted.statusText, headers: headers, url: '', redirected: false, type: 'default',
                     body: extracted === null ? null : extracted.body }
        });
    }
    var responseMembers = {
        get status() { return responseState(this).status; },
        get statusText() { return responseState(this).statusText; },
        get ok() {
            var status = responseState(this).status;
            return status >= 200 && status < 300;
        },
        get headers() { return responseState(this).headers; },
        get url() { return responseState(this).url; },
        get redirected() { return responseState(this).redirected; },
        get type() { return responseState(this).type; },
        clone() {
            var state = responseState(this);
            if (bodyUsed(state.body) || bodyLocked(state.body))
                throw typeError("Failed to execute 'clone' on 'Response': Response body is already used");
            var body = null;
            if (state.body !== null) {
                if (state.body.stream === null && state.body.network === null) {
                    body = memoryBody(state.body.bytes);
                } else {
                    var branches = streamsInternal().tee(bodyStream(state.body));
                    state.body.stream = branches[0];
                    body = { bytes: null, network: null, stream: branches[1], used: false };
                }
            }
            var headers = new Headers(state.headers);
            headers._guard = state.headers._guard;
            return makeResponse({ status: state.status, statusText: state.statusText, headers: headers, url: state.url,
                                  redirected: state.redirected, type: state.type, body: body });
        }
    };
    Object.getOwnPropertyNames(responseMembers).forEach(function (member) {
        var descriptor = Object.getOwnPropertyDescriptor(responseMembers, member);
        descriptor.enumerable = true;
        descriptor.configurable = true;
        if ('value' in descriptor)
            descriptor.writable = true;
        Object.defineProperty(Response.prototype, member, descriptor);
    });
    defineBodyMembers(Response.prototype, responseState, 'Response');
    Object.defineProperty(Response.prototype, Symbol.toStringTag, { value: 'Response', configurable: true });
    Response.error = function () {
        return makeResponse({ status: 0, statusText: '', headers: immutable(new Headers()), url: '', redirected: false, type: 'error', body: null });
    };
    Response.json = function (data, init) {
        var text = JSON.stringify(data);
        if (text === undefined)
            throw typeError("Failed to execute 'json' on 'Response': The data is not JSON serializable");
        var response = new Response(text, init);
        var headers = responseState(response).headers;
        if (!headers.has('content-type') || headers.get('content-type') === 'text/plain;charset=UTF-8')
            headers.set('content-type', 'application/json');
        return response;
    };
    Response.redirect = function (url, status) {
        var parsed;
        try {
            parsed = new URL(String(url), global.location.href);
        } catch (error) {
            throw typeError("Failed to execute 'redirect' on 'Response': Invalid URL");
        }
        var code = status === undefined ? 302 : (+status) & 0xFFFF;
        if (redirectStatuses.indexOf(code) < 0)
            throw new RangeError("Failed to execute 'redirect' on 'Response': Invalid status code");
        return makeResponse({ status: code, statusText: '', headers: immutable(new Headers({ location: parsed.href })), url: '', redirected: false,
                              type: 'default', body: null });
    };

    // ---- Request -------------------------------------------------------------------------

    function requestState(object) {
        var state = object !== null && typeof object === 'object' ? object._request : undefined;
        if (state === undefined)
            throw typeError('Illegal invocation');
        return state;
    }
    function Request(input, init) {
        if (!(this instanceof Request))
            throw typeError("Failed to construct 'Request': Please use the 'new' operator");
        var context = "Failed to construct 'Request'";
        init = init === undefined || init === null ? {} : init;
        var from = input instanceof Request ? input : null;
        var fromState = from ? requestState(from) : null;
        this.url = from ? from.url : new URL(String(input), global.location.href).href;
        this.method = String(init.method || (from ? from.method : 'GET')).toUpperCase();
        this.headers = new Headers(init.headers || (from ? from.headers : undefined));
        this.mode = init.mode || (from ? from.mode : 'cors');
        this.credentials = init.credentials || (from ? from.credentials : 'same-origin');
        this.signal = init.signal || (from ? from.signal : null);
        var body = null;
        if (init.body !== undefined && init.body !== null) {
            if (this.method === 'GET' || this.method === 'HEAD')
                throw typeError(context + ': Request with GET/HEAD method cannot have body.');
            var extracted = extractBody(init.body, context);
            if (extracted.body.stream !== null && init.duplex !== 'half')
                throw typeError(context + ": The duplex member must be specified for a request with a streaming body");
            if (extracted.type !== null && !this.headers.has('content-type'))
                this.headers.append('content-type', extracted.type);
            body = extracted.body;
        } else if (fromState !== null && fromState.body !== null) {
            // The body moves to the new request; the old one reads as used from now on.
            if (bodyUsed(fromState.body) || bodyLocked(fromState.body))
                throw typeError(context + ': Cannot construct a Request with a Request object that has already been used.');
            body = { bytes: fromState.body.bytes, network: fromState.body.network, stream: fromState.body.stream, used: false };
            fromState.body.used = true;
        }
        Object.defineProperty(this, '_request', { value: { body: body } });
    }
    Request.prototype.clone = function () {
        var state = requestState(this);
        if (bodyUsed(state.body) || bodyLocked(state.body))
            throw typeError("Failed to execute 'clone' on 'Request': Request body is already used");
        var copy = new Request(this.url, { method: this.method, headers: this.headers, mode: this.mode, credentials: this.credentials,
                                           signal: this.signal });
        if (state.body !== null) {
            if (state.body.stream === null && state.body.network === null) {
                requestState(copy).body = memoryBody(state.body.bytes);
            } else {
                var branches = streamsInternal().tee(bodyStream(state.body));
                state.body.stream = branches[0];
                requestState(copy).body = { bytes: null, network: null, stream: branches[1], used: false };
            }
        }
        return copy;
    };
    defineBodyMembers(Request.prototype, requestState, 'Request');
    Object.defineProperty(Request.prototype, Symbol.toStringTag, { value: 'Request', configurable: true });

    // ---- the request itself ---------------------------------------------------------------

    function originOf(url) {
        var parsed = new URL(url);
        return parsed.origin;
    }

    // Sends one request; done(error, status, url, headerText, bytes) runs once.
    // data:[<type>][;base64],<data> (fetch's data: URL processor, simplified): the bytes
    // and the type (text/plain;charset=US-ASCII when none). null when there is no comma
    // or the base64 does not decode.
    function parseDataUrl(url) {
        var comma = url.indexOf(',');
        if (comma < 0) return null;
        var header = url.slice(5, comma).trim();
        var payload = url.slice(comma + 1);
        var base64 = /;\s*base64$/i.test(header);
        if (base64) header = header.replace(/;\s*base64$/i, '');
        var bytes;
        try {
            if (base64) {
                var binary = atob(decodeURIComponent(payload).replace(/\s/g, ''));
                bytes = new Uint8Array(binary.length);
                for (var index = 0; index < binary.length; index++) bytes[index] = binary.charCodeAt(index);
            } else {
                bytes = [];
                for (var at = 0; at < payload.length; at++) {
                    var code = payload.charCodeAt(at);
                    if (payload[at] === '%' && /^[0-9a-fA-F]{2}$/.test(payload.substr(at + 1, 2))) {
                        bytes.push(parseInt(payload.substr(at + 1, 2), 16));
                        at += 2;
                    } else if (code < 0x80) {
                        bytes.push(code);
                    } else {
                        var encoded = new TextEncoder().encode(payload[at]);
                        for (var part = 0; part < encoded.length; part++) bytes.push(encoded[part]);
                    }
                }
                bytes = new Uint8Array(bytes);
            }
        } catch (error) {
            return null;
        }
        var type = header === '' ? 'text/plain;charset=US-ASCII' : header[0] === ';' ? 'text/plain' + header : header;
        return { bytes: bytes.buffer, type: type };
    }

    function send(method, url, headers, body, credentials, done) {
        var id = native.net(method, url, headerLines(headers), body === null || body === undefined ? null : body, credentials);
        pending.set(id, done);
        return id;
    }

    function readable(response, pageOrigin, url, credentials) {
        if (originOf(url) === pageOrigin) return true;
        var allow = response.get('access-control-allow-origin');
        if (allow === pageOrigin) return !credentials || response.get('access-control-allow-credentials') === 'true';
        return allow === '*' && !credentials;
    }

    // A request body as native.net takes it: null or bytes. A stream body is read to the end
    // first (the core sends whole bodies; streaming uploads are not supported).

    // fetch() goes over the streamed request path (flag 2), as EventSource does: the promise
    // resolves at the response head and the body arrives piece by piece (Response.body
    // streams it; text() waits for the end). Kagi's search results come this way (#75).
    function fetch(input, init) {
        var request;
        try {
            request = new Request(input, init);
        } catch (error) {
            return Promise.reject(error);
        }
        return new Promise(function (resolve, reject) {
            var scheme = request.url.slice(0, request.url.indexOf(':')).toLowerCase();
            if (scheme === 'data') {
                var parsed = parseDataUrl(request.url);
                if (!parsed) {
                    reject(typeError('Failed to fetch: malformed data: URL'));
                    return;
                }
                resolve(makeResponse({ status: 200, statusText: 'OK', headers: immutable(new Headers({ 'content-type': parsed.type })), url: request.url,
                                       redirected: false, type: 'basic', body: memoryBody(new Uint8Array(parsed.bytes)) }));
                return;
            }
            if (scheme !== 'http' && scheme !== 'https') {
                reject(typeError('Failed to fetch: ' + scheme + ': is not supported'));
                return;
            }
            var signal = request.signal;
            if (signal && signal.aborted) {
                reject(signal.reason);
                return;
            }
            var pageOrigin = global.location.origin;
            var sameOrigin = originOf(request.url) === pageOrigin;
            var credentials = request.credentials === 'include' || (request.credentials === 'same-origin' && sameOrigin);
            var headers = new Headers(request.headers);
            if (!sameOrigin && request.mode !== 'no-cors')
                headers.set('origin', pageOrigin);
            var nullBody = request.method === 'HEAD';
            var response = null;
            var network = null;
            var settled = false;
            var id = 0;
            function onAbort() {
                if (!settled) {
                    settled = true;
                    reject(signal.reason);
                }
                if (id !== 0 && streamedRequests.has(id)) {
                    streamedRequests['delete'](id);
                    native.netCancel(id);
                }
                if (network !== null)
                    networkEnd(network, signal.reason);
            }
            function start(bodyBytes) {
                if (settled)
                    return;
                id = native.net(request.method, request.url, headerLines(headers), bodyBytes, (credentials ? 1 : 0) | 2);
                streamedRequests.set(id, {
                    chunk: function (status, url, headerText, bytes, whole) {
                        if (response === null) {
                            var finalUrl = url || request.url;
                            var responseHeaders = parseHeaderLines(headerText);
                            if (!sameOrigin && request.mode === 'no-cors') {
                                response = makeResponse({ status: 0, statusText: '', headers: immutable(new Headers()), url: '', redirected: false, type: 'opaque',
                                                          body: null });
                            } else if (!readable(responseHeaders, pageOrigin, finalUrl, credentials)) {
                                streamedRequests['delete'](id);
                                // Stop the rest of a body nobody may read (an answer that came
                                // whole has nothing left to stop).
                                if (!whole)
                                    native.netCancel(id);
                                settled = true;
                                native.netNote(id);
                                reject(typeError('Failed to fetch: blocked by CORS (no Access-Control-Allow-Origin for ' + pageOrigin + ')'));
                                return;
                            } else {
                                var hasBody = !nullBody && nullBodyStatuses.indexOf(status) < 0;
                                network = hasBody ? networkBody(id) : null;
                                response = makeResponse({ status: status, statusText: statusTexts[status] || '', headers: immutable(responseHeaders), url: finalUrl,
                                                          redirected: finalUrl !== request.url, type: sameOrigin ? 'basic' : 'cors',
                                                          body: network === null ? null : { bytes: null, network: network, stream: null, used: false } });
                            }
                            if (!settled) {
                                settled = true;
                                resolve(response);
                            }
                        }
                        if (network !== null)
                            networkPush(network, bytes);
                    },
                    done: function (error, status, url, headerText) {
                        streamedRequests['delete'](id);
                        if (signal)
                            signal.removeEventListener('abort', onAbort);
                        if (response === null && !error)
                            this.chunk(status, url, headerText, null, true);
                        if (response === null || !settled) {
                            if (!settled) {
                                settled = true;
                                reject(typeError('Failed to fetch' + (error ? ': ' + error : '')));
                            }
                            return;
                        }
                        if (network !== null)
                            networkEnd(network, error ? typeError('network error: ' + error) : null);
                    }
                });
            }
            if (signal)
                signal.addEventListener('abort', onAbort);
            var body = requestState(request).body;
            if (body !== null && (body.stream !== null || body.network !== null)) {
                // A stream body is read to the end first: the core sends whole bodies
                // (streaming uploads are not supported).
                consumeBody(body, 'fetch', start).then(undefined, function (error) {
                    if (!settled) {
                        settled = true;
                        reject(error);
                    }
                });
            } else if (body !== null) {
                body.used = true;
                start(body.bytes);
            } else {
                start(null);
            }
        });
    }

    // ---- navigator.sendBeacon (#74 (4)) ------------------------------------------------------
    //
    // A POST the page neither waits for nor reads: credentials 'include', the answer dropped.
    // Keepalive's quota is kept: at most 64 KiB of beacon bodies in flight per page; past it
    // sendBeacon answers false and sends nothing, as browsers do. Outliving the page is what
    // every request here already does: the queue is taken right after the script that filled
    // it returns (browser_tab.c tab_after_script -> poll_net; m18's MainActivity.afterScript ->
    // pollNet did the same), and a request handed to the network completes even if its page
    // is gone (only the answer is dropped, by page serial). A beacon queued by a script whose
    // page is torn down before that script returns is lost with the queue.
    var BEACON_QUOTA = 65536;
    var beaconBytesInFlight = 0;
    var safelistedTypes = ['application/x-www-form-urlencoded', 'multipart/form-data', 'text/plain'];
    function sendBeacon(url, data) {
        if (arguments.length < 1)
            throw typeError("Failed to execute 'sendBeacon' on 'Navigator': 1 argument required, but only 0 present.");
        var target;
        try {
            target = new URL(String(url), global.location.href);
        } catch (error) {
            throw typeError("Failed to execute 'sendBeacon' on 'Navigator': The URL argument is ill-formed or unsupported.");
        }
        if (target.protocol !== 'http:' && target.protocol !== 'https:')
            throw typeError("Failed to execute 'sendBeacon' on 'Navigator': Beacons are only supported over HTTP(S).");
        // The body and its type, as fetch's "extract a body" gives them.
        var body = new ArrayBuffer(0);
        var type = null;
        if (data !== undefined && data !== null) {
            if (data instanceof ArrayBuffer || ArrayBuffer.isView(data)) {
                body = bodyBytes(data);
            } else if (typeof data === 'object' && data instanceof global.Blob) {
                body = data._bytes.slice().buffer;
                type = data.type || null;
            } else if (typeof data === 'object' && data instanceof global.FormData) {
                var encoded = multipart(data);
                body = encoded.body;
                type = encoded.type;
            } else if (typeof data === 'object' && data instanceof global.URLSearchParams) {
                body = utf8Buffer(String(data));
                type = 'application/x-www-form-urlencoded;charset=UTF-8';
            } else {
                body = utf8Buffer(String(data));
                type = 'text/plain;charset=UTF-8';
            }
        }
        if (beaconBytesInFlight + body.byteLength > BEACON_QUOTA)
            return false;
        var headers = new Headers();
        if (type !== null)
            headers.set('content-type', type);
        // A POST carries its Origin whatever the mode; a non-safelisted type makes the request
        // CORS in browsers, which changes nothing here since the answer is never read.
        headers.set('origin', global.location.origin);
        var size = body.byteLength;
        beaconBytesInFlight += size;
        send('POST', target.href, headers, body, true, function () { beaconBytesInFlight -= size; });
        return true;
    }

    // ---- XMLHttpRequest ---------------------------------------------------------------------

    var XHR_EVENTS = ['readystatechange', 'loadstart', 'progress', 'load', 'error', 'abort', 'timeout', 'loadend'];

    function XMLHttpRequest() {
        if (!(this instanceof XMLHttpRequest)) throw typeError("XMLHttpRequest requires 'new'");
        Object.defineProperty(this, '_state', { value: { listeners: {}, headers: new Headers(), id: 0, generation: 0 }, writable: true });
        this.readyState = 0;
        this.status = 0;
        this.statusText = '';
        this.responseType = '';
        this.responseURL = '';
        this.withCredentials = false;
        this.timeout = 0;
        this.upload = { addEventListener: function () {}, removeEventListener: function () {} };
        XHR_EVENTS.forEach(function (name) { this['on' + name] = null; }, this);
        Object.defineProperty(this, '_responseBytes', { value: null, writable: true });
        Object.defineProperty(this, '_responseHeaders', { value: null, writable: true });
    }
    XMLHttpRequest.UNSENT = 0;
    XMLHttpRequest.OPENED = 1;
    XMLHttpRequest.HEADERS_RECEIVED = 2;
    XMLHttpRequest.LOADING = 3;
    XMLHttpRequest.DONE = 4;
    function fire(xhr, type) {
        var event = { type: type, target: xhr, currentTarget: xhr, loaded: 0, total: 0, lengthComputable: false };
        var handler = xhr['on' + type];
        if (typeof handler === 'function') {
            try { handler.call(xhr, event); } catch (error) { shared.reportError(error); }
        }
        (xhr._state.listeners[type] || []).slice().forEach(function (listener) {
            try { listener.call(xhr, event); } catch (error) { shared.reportError(error); }
        });
    }
    XMLHttpRequest.prototype.addEventListener = function (type, listener) {
        if (typeof listener !== 'function') return;
        (this._state.listeners[type] = this._state.listeners[type] || []).push(listener);
    };
    XMLHttpRequest.prototype.removeEventListener = function (type, listener) {
        var list = this._state.listeners[type] || [];
        var index = list.indexOf(listener);
        if (index >= 0) list.splice(index, 1);
    };
    XMLHttpRequest.prototype.open = function (method, url, async) {
        var state = this._state;
        // async false: send() blocks on native.syncFetch (the shell's network, like imports).
        state.sync = arguments.length > 2 && !async;
        state.method = String(method).toUpperCase();
        state.url = new URL(String(url), global.location.href).href;
        state.headers = new Headers();
        state.generation++;
        this.readyState = 1;
        this.status = 0;
        this.responseURL = '';
        this._responseBytes = null;
        this._responseHeaders = null;
        fire(this, 'readystatechange');
    };
    XMLHttpRequest.prototype.setRequestHeader = function (name, value) {
        if (this.readyState !== 1) throw domError('InvalidStateError', 'open() first');
        this._state.headers.append(name, value);
    };
    XMLHttpRequest.prototype.send = function (body) {
        if (this.readyState !== 1) throw domError('InvalidStateError', 'open() first');
        var xhr = this;
        var state = this._state;
        var generation = state.generation;
        var pageOrigin = global.location.origin;
        var sameOrigin = originOf(state.url) === pageOrigin;
        var credentials = sameOrigin || this.withCredentials;
        if (!sameOrigin) state.headers.set('origin', pageOrigin);
        var scheme = state.url.slice(0, state.url.indexOf(':')).toLowerCase();
        fire(this, 'loadstart');
        var fail = function (type) {
            xhr.readyState = 4;
            xhr.status = 0;
            fire(xhr, 'readystatechange');
            fire(xhr, type);
            fire(xhr, 'loadend');
        };
        if (scheme !== 'http' && scheme !== 'https') {
            shared.intrinsics.setTimeout(function () { if (state.generation === generation) fail('error'); }, 0);
            return;
        }
        var payload = state.method === 'GET' || state.method === 'HEAD' ? null : body;
        if (payload && typeof FormData !== 'undefined' && payload instanceof FormData) {
            var encoded = multipart(payload);
            payload = encoded.body;
            if (!state.headers.has('content-type')) state.headers.set('content-type', encoded.type);
        }
        if (payload !== null && payload !== undefined && typeof payload === 'object' && !(payload instanceof ArrayBuffer) && !ArrayBuffer.isView(payload)) {
            if (typeof URLSearchParams !== 'undefined' && payload instanceof URLSearchParams) {
                if (!state.headers.has('content-type')) state.headers.set('content-type', 'application/x-www-form-urlencoded;charset=UTF-8');
            }
            payload = String(payload);
        }
        if (typeof payload === 'string' && !state.headers.has('content-type')) state.headers.set('content-type', 'text/plain;charset=UTF-8');
        var finish = function (error, status, url, headerText, bytes) {
            if (state.generation !== generation) return;
            var headers = error ? null : parseHeaderLines(headerText);
            if (error || !readable(headers, pageOrigin, url || state.url, credentials && !sameOrigin)) {
                if (!error) native.netNote(state.id);  // the answer came; CORS kept it (#112's log says so)
                fail('error');
                return;
            }
            xhr._responseHeaders = headers;
            xhr._responseBytes = bytes;
            xhr.status = status;
            xhr.statusText = statusTexts[status] || '';
            xhr.responseURL = url || state.url;
            xhr.readyState = 2;
            fire(xhr, 'readystatechange');
            xhr.readyState = 3;
            fire(xhr, 'readystatechange');
            fire(xhr, 'progress');
            xhr.readyState = 4;
            fire(xhr, 'readystatechange');
            fire(xhr, 'load');
            fire(xhr, 'loadend');
        };
        if (state.sync) {
            var answer = native.syncFetch(state.method, state.url, headerLines(state.headers),
                                          payload === null || payload === undefined ? null : payload, credentials);
            if (!answer) {
                fail('error');
                throw domError('NetworkError', 'Failed to load ' + state.url);
            }
            finish(null, answer[0], answer[1], answer[2], answer[3]);
            return;
        }
        // Flag 8: an XMLHttpRequest, for the network log (#112).
        state.id = send(state.method, state.url, state.headers, payload, (credentials ? 1 : 0) | 8, finish);
    };
    XMLHttpRequest.prototype.abort = function () {
        var state = this._state;
        if (this.readyState === 0 || this.readyState === 4) return;
        state.generation++;
        pending['delete'](state.id);
        this.readyState = 4;
        this.status = 0;
        fire(this, 'readystatechange');
        fire(this, 'abort');
        fire(this, 'loadend');
        this.readyState = 0;
    };
    XMLHttpRequest.prototype.getResponseHeader = function (name) {
        return this._responseHeaders ? this._responseHeaders.get(name) : null;
    };
    XMLHttpRequest.prototype.getAllResponseHeaders = function () {
        if (!this._responseHeaders) return '';
        var text = '';
        this._responseHeaders.forEach(function (value, name) { text += name + ': ' + value + '\r\n'; });
        return text;
    };
    XMLHttpRequest.prototype.overrideMimeType = function () {};
    Object.defineProperty(XMLHttpRequest.prototype, 'responseText', {
        get: function () {
            if (this.responseType !== '' && this.responseType !== 'text') throw domError('InvalidStateError', 'responseType is ' + this.responseType);
            return this._responseBytes ? native.decodeUtf8(this._responseBytes) : '';
        },
        configurable: true
    });
    Object.defineProperty(XMLHttpRequest.prototype, 'response', {
        get: function () {
            if (this.readyState !== 4 || !this._responseBytes) return this.responseType === '' || this.responseType === 'text' ? '' : null;
            if (this.responseType === 'arraybuffer') return this._responseBytes;
            if (this.responseType === 'json') {
                try { return JSON.parse(native.decodeUtf8(this._responseBytes)); } catch (error) { return null; }
            }
            return native.decodeUtf8(this._responseBytes);
        },
        configurable: true
    });

    // ---- EventSource (HTML 9.2, #54) ------------------------------------------------------
    // Over a streamed request: the shell hands the body over in pieces as they arrive
    // (netChunk) and ends it with netDone. Parsing follows the standard's event stream
    // interpretation: lines end in CR, LF or CRLF; "field: value"; a blank line dispatches.
    // Reconnection: after the stream ends or fails once open, CONNECTING, an error event, and
    // a new request after `retry` ms carrying Last-Event-ID. A non-200 or non-event-stream
    // answer fails the connection for good. Cross-origin answers need CORS like fetch.
    var streamedRequests = new Map();  // request id -> { chunk(status, url, headers, bytes), done(error, status) }

    function EventSource(url, init) {
        if (!(this instanceof EventSource)) throw typeError("Failed to construct 'EventSource': Please use the 'new' operator");
        global.EventTarget.call(this);
        var resolved;
        try {
            resolved = new URL(String(url), global.location.href).href;
        } catch (error) {
            throw domError('SyntaxError', "Failed to construct 'EventSource': The URL '" + url + "' is invalid.");
        }
        Object.defineProperty(this, 'url', { value: resolved, enumerable: true });
        Object.defineProperty(this, 'withCredentials', { value: !!(init && init.withCredentials), enumerable: true });
        this.readyState = 0;
        this.onopen = null;
        this.onmessage = null;
        this.onerror = null;
        this._lastEventId = '';
        this._retry = 3000;
        this._request = 0;
        this._timer = 0;
        eventSourceConnect(this);
    }
    function wireEventSource() {
        if (Object.getPrototypeOf(EventSource.prototype) === Object.prototype && global.EventTarget)
            Object.setPrototypeOf(EventSource.prototype, global.EventTarget.prototype);
    }
    EventSource.CONNECTING = EventSource.prototype.CONNECTING = 0;
    EventSource.OPEN = EventSource.prototype.OPEN = 1;
    EventSource.CLOSED = EventSource.prototype.CLOSED = 2;
    EventSource.prototype.close = function () {
        if (this.readyState === 2) return;
        this.readyState = 2;
        if (this._timer) { shared.intrinsics.clearTimeout(this._timer); this._timer = 0; }
        if (this._request) {
            streamedRequests['delete'](this._request);
            native.netCancel(this._request);
            this._request = 0;
        }
    };
    function eventSourceFire(source, type, init) {
        var event = init ? new global.MessageEvent(type, init) : new global.Event(type);
        var handler = source['on' + type];
        if ((type === 'open' || type === 'message' || type === 'error') && typeof handler === 'function') {
            try { handler.call(source, event); } catch (error) { shared.reportError(error); }
        }
        source.dispatchEvent(event);
    }
    function eventSourceReconnect(source) {
        if (source.readyState === 2) return;
        source.readyState = 0;
        eventSourceFire(source, 'error');
        if (source.readyState === 2) return;  // closed by the error handler
        source._timer = shared.intrinsics.setTimeout(function () {
            source._timer = 0;
            if (source.readyState === 0) eventSourceConnect(source);
        }, source._retry);
    }
    function eventSourceFail(source) {
        if (source.readyState === 2) return;
        source.readyState = 2;
        if (source._request) {
            streamedRequests['delete'](source._request);
            native.netCancel(source._request);
            source._request = 0;
        }
        eventSourceFire(source, 'error');
    }
    function eventSourceConnect(source) {
        var pageOrigin = global.location.origin;
        var sameOrigin = originOf(source.url) === pageOrigin;
        var credentials = sameOrigin || source.withCredentials;
        var headers = new Headers({ 'Accept': 'text/event-stream', 'Cache-Control': 'no-cache' });
        if (source._lastEventId !== '') headers.set('Last-Event-ID', source._lastEventId);
        if (!sameOrigin) headers.set('Origin', pageOrigin);
        var opened = false;
        var pendingBytes = [];  // the tail of an unfinished UTF-8 character
        var text = '';
        var started = false;      // the stream's first character seen (a BOM there is dropped)
        var lineEndedInCr = false;  // the last piece ended in a CR: an LF first in the next is its CRLF
        var data = '';
        var eventType = '';
        var lastIdSeen = source._lastEventId;
        function dispatch() {
            source._lastEventId = lastIdSeen;
            if (data === '') { eventType = ''; return; }
            if (data[data.length - 1] === '\n') data = data.slice(0, -1);
            var type = eventType || 'message';
            var payload = data;
            data = '';
            eventType = '';
            eventSourceFire(source, type, { data: payload, origin: originOf(source.url), lastEventId: source._lastEventId });
        }
        function line(text) {
            if (text === '') { dispatch(); return; }
            if (text[0] === ':') return;
            var colon = text.indexOf(':');
            var field = colon < 0 ? text : text.slice(0, colon);
            var value = colon < 0 ? '' : text.slice(colon + 1);
            if (value[0] === ' ') value = value.slice(1);
            if (field === 'event') eventType = value;
            else if (field === 'data') data += value + '\n';
            else if (field === 'id') { if (value.indexOf('\0') < 0) lastIdSeen = value; }
            else if (field === 'retry') { if (/^[0-9]+$/.test(value)) source._retry = parseInt(value, 10); }
        }
        function feed(bytes) {
            var view = new Uint8Array(bytes);
            var all = new Uint8Array(pendingBytes.length + view.length);
            all.set(pendingBytes, 0);
            all.set(view, pendingBytes.length);
            // Keep an incomplete UTF-8 sequence at the end for the next piece.
            var end = all.length;
            var back = 0;
            while (back < 3 && end - back - 1 >= 0 && (all[end - back - 1] & 0xC0) === 0x80) back++;
            var lead = end - back - 1;
            if (lead >= 0) {
                var first = all[lead];
                var need = first >= 0xF0 ? 4 : first >= 0xE0 ? 3 : first >= 0xC0 ? 2 : 1;
                if (need > back + 1) end = lead;
            }
            pendingBytes = Array.prototype.slice.call(all.subarray(end));
            var decoded = native.decodeUtf8(all.slice(0, end).buffer);
            if (decoded === '') return;
            // The standard ignores one U+FEFF at the start of the stream (bug hunt m17 F7).
            if (!started && decoded[0] === '\uFEFF') decoded = decoded.slice(1);
            started = true;
            // A CR that ended the last piece was already a line end; an LF opening this one is
            // the rest of its CRLF. Waiting for the next byte instead held a complete event back
            // until the server sent more (bug hunt m17 F6).
            if (lineEndedInCr && decoded[0] === '\n') decoded = decoded.slice(1);
            lineEndedInCr = false;
            text += decoded;
            var start = 0;
            for (var index = 0; index < text.length; index++) {
                var character = text[index];
                if (character !== '\n' && character !== '\r') continue;
                line(text.slice(start, index));
                if (source.readyState === 2) return;
                if (character === '\r' && index + 1 === text.length) lineEndedInCr = true;
                if (character === '\r' && text[index + 1] === '\n') index++;
                start = index + 1;
            }
            text = text.slice(start);
        }
        var id = native.net('GET', source.url, headerLines(headers), null, (credentials ? 1 : 0) | 2 | 16);
        source._request = id;
        streamedRequests.set(id, {
            // last: the whole answer came at once (netDone); a failure then cancels nothing.
            chunk: function (status, url, headerText, bytes, last) {
                if (source.readyState === 2 || source._request !== id) return;
                if (!opened) {
                    var response = parseHeaderLines(headerText);
                    var type = (response.get('content-type') || '').split(';')[0].trim().toLowerCase();
                    if (status !== 200 || type !== 'text/event-stream' || !readable(response, pageOrigin, url || source.url, credentials)) {
                        if (status === 200 && type === 'text/event-stream') native.netNote(id);
                        if (last) source._request = 0;
                        eventSourceFail(source);
                        return;
                    }
                    opened = true;
                    source.readyState = 1;
                    eventSourceFire(source, 'open');
                    if (source.readyState === 2) return;
                }
                feed(bytes);
            },
            done: function (error, status, url, headerText) {
                // An answer that came whole and empty never reached chunk(): its headers are
                // checked here, as a first piece's are. An empty 200 of the wrong type skipped
                // the check and reconnected forever (bug hunt m17 F5).
                if (!opened && !error && source.readyState !== 2 && source._request === id)
                    this.chunk(status, url, headerText, new ArrayBuffer(0), true);
                streamedRequests['delete'](id);
                if (source.readyState === 2 || source._request !== id) return;
                source._request = 0;
                if (!opened && (error || status !== 200)) {
                    // Never opened: a network error reconnects, an HTTP answer fails.
                    if (error) eventSourceReconnect(source); else eventSourceFail(source);
                    return;
                }
                eventSourceReconnect(source);
            }
        });
    }

    // ---- WebSocket (WHATWG WebSockets, #193) ------------------------------------------------
    // The page's side of a socket: argument checks, the state machine the standard defines
    // (readyState, bufferedAmount, event order), and the queue to the core (native.ws), which does
    // the policy and hands the connection to the platform. Framing and the closing handshake are
    // src/c/websocket.c (Windows: WinHTTP). Events come back through the prelude's wsEvent hook,
    // one per task, so a handler that throws does not stop the next event.
    // Not here: permessage-deflate (so `extensions` is always ""), WebSocketStream, workers.
    var WS_OPEN = 1, WS_TEXT = 2, WS_BINARY = 3, WS_CLOSE = 4;
    var WS_EVENT_OPEN = 1, WS_EVENT_MESSAGE = 2, WS_EVENT_CLOSED = 3, WS_EVENT_ERROR = 4;
    // Chrome counts 255 per host; per page is the simple bound that still stops a page opening
    // thousands of threads in the shell. Past it the constructor succeeds and the socket fails
    // asynchronously, as Chrome's does.
    var WS_PAGE_LIMIT = 255;
    // Fetch's bad ports (the same list is in browser_ws.c, which refuses them again).
    var BAD_PORTS = {};
    [1, 7, 9, 11, 13, 15, 17, 19, 20, 21, 22, 23, 25, 37, 42, 43, 53, 69, 77, 79, 87, 95, 101, 102, 103, 104, 109, 110, 111, 113, 115, 117, 119,
     123, 135, 137, 139, 143, 161, 179, 389, 427, 465, 512, 513, 514, 515, 526, 530, 531, 532, 540, 548, 554, 556, 563, 587, 601, 636, 989, 990,
     993, 995, 1719, 1720, 1723, 2049, 3659, 4045, 5060, 5061, 6000, 6566, 6665, 6666, 6667, 6668, 6669, 6679, 6697, 10080].forEach(function (port) {
        BAD_PORTS[port] = true;
    });
    var sockets = new Map();  // id -> WebSocket, until its close event

    function utf8Bytes(text) {
        return new (shared.blob().TextEncoder)().encode(text);
    }

    function WebSocket(url, protocols) {
        if (!(this instanceof WebSocket)) throw typeError("Failed to construct 'WebSocket': Please use the 'new' operator");
        if (arguments.length < 1) throw typeError("Failed to construct 'WebSocket': 1 argument required, but only 0 present.");
        global.EventTarget.call(this);
        var parsed;
        try {
            parsed = new URL(String(url), global.location.href);
        } catch (error) {
            throw domError('SyntaxError', "Failed to construct 'WebSocket': The URL '" + url + "' is invalid.");
        }
        var scheme = parsed.protocol === 'http:' ? 'ws:' : parsed.protocol === 'https:' ? 'wss:' : parsed.protocol;
        if (scheme !== 'ws:' && scheme !== 'wss:')
            throw domError('SyntaxError', "Failed to construct 'WebSocket': The URL's scheme must be either 'http', 'https', 'ws', or 'wss'. '" +
                           parsed.protocol.slice(0, -1) + "' is not allowed.");
        if (parsed.href.indexOf('#') >= 0)
            throw domError('SyntaxError', "Failed to construct 'WebSocket': The URL contains a fragment identifier ('" + parsed.hash + "'). Fragment identifiers are not allowed in WebSocket URLs.");
        var list = [];
        if (protocols !== undefined) {
            list = typeof protocols === 'string' ? [protocols] : Array.prototype.map.call(protocols, String);
            var seen = {};
            list.forEach(function (name) {
                if (!/^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/.test(name))
                    throw domError('SyntaxError', "Failed to construct 'WebSocket': The subprotocol '" + name + "' is invalid.");
                if (seen[name] === true)
                    throw domError('SyntaxError', "Failed to construct 'WebSocket': The subprotocol '" + name + "' is duplicated.");
                seen[name] = true;
            });
        }
        var pageScheme = global.location.protocol;
        if (pageScheme === 'file:')
            throw domError('SecurityError', "Failed to construct 'WebSocket': a page loaded from a file cannot open a WebSocket.");
        if (pageScheme === 'https:' && scheme === 'ws:')
            throw domError('SecurityError', "Failed to construct 'WebSocket': An insecure WebSocket connection may not be initiated from a page loaded over HTTPS.");
        var port = parsed.port || (scheme === 'wss:' ? '443' : '80');
        if (BAD_PORTS[port] === true)
            throw domError('SecurityError', "Failed to construct 'WebSocket': The port " + port + ' is not allowed.');
        var href = scheme.slice(0, -1) + parsed.href.slice(parsed.href.indexOf(':'));
        Object.defineProperty(this, 'url', { value: href, enumerable: true });
        Object.defineProperty(this, '_state', { value: { handlers: {}, binaryType: 'blob', readyState: 0, protocol: '', buffered: 0, id: 0 } });
        var socket = this;
        if (sockets.size >= WS_PAGE_LIMIT) {
            shared.intrinsics.setTimeout(function () {
                socket._state.readyState = 3;
                socketFire(socket, 'error');
                socketFire(socket, 'close', { wasClean: false, code: 1006, reason: '' });
            }, 0);
            return;
        }
        var origin = global.location.origin;
        this._state.id = native.ws(WS_OPEN, 0, href, list.join(', '), origin === 'null' || !origin ? 'null' : origin);
        sockets.set(this._state.id, this);
    }
    function wireWebSocket() {
        if (Object.getPrototypeOf(WebSocket.prototype) === Object.prototype && global.EventTarget)
            Object.setPrototypeOf(WebSocket.prototype, global.EventTarget.prototype);
    }
    WebSocket.CONNECTING = WebSocket.prototype.CONNECTING = 0;
    WebSocket.OPEN = WebSocket.prototype.OPEN = 1;
    WebSocket.CLOSING = WebSocket.prototype.CLOSING = 2;
    WebSocket.CLOSED = WebSocket.prototype.CLOSED = 3;
    ['open', 'message', 'error', 'close'].forEach(function (type) {
        Object.defineProperty(WebSocket.prototype, 'on' + type, {
            get: function () { return this._state.handlers[type] || null; },
            set: function (value) { this._state.handlers[type] = typeof value === 'function' ? value : null; },
            enumerable: true, configurable: true
        });
    });
    Object.defineProperty(WebSocket.prototype, 'readyState', { get: function () { return this._state.readyState; }, enumerable: true, configurable: true });
    Object.defineProperty(WebSocket.prototype, 'protocol', { get: function () { return this._state.protocol; }, enumerable: true, configurable: true });
    Object.defineProperty(WebSocket.prototype, 'extensions', { get: function () { return ''; }, enumerable: true, configurable: true });
    Object.defineProperty(WebSocket.prototype, 'bufferedAmount', { get: function () { return this._state.buffered; }, enumerable: true, configurable: true });
    Object.defineProperty(WebSocket.prototype, 'binaryType', {
        get: function () { return this._state.binaryType; },
        set: function (value) {
            value = String(value);
            if (value === 'blob' || value === 'arraybuffer') this._state.binaryType = value;
        },
        enumerable: true, configurable: true
    });
    function socketFire(socket, type, init) {
        var event;
        if (type === 'message') event = new global.MessageEvent(type, init);
        else if (type === 'close') event = new global.CloseEvent(type, init);
        else event = new global.Event(type);
        var handler = socket._state.handlers[type];
        if (typeof handler === 'function') {
            try { handler.call(socket, event); } catch (error) { shared.reportError(error); }
        }
        socket.dispatchEvent(event);
    }
    WebSocket.prototype.send = function (data) {
        var state = this._state;
        if (state.readyState === 0) throw domError('InvalidStateError', "Failed to execute 'send' on 'WebSocket': Still in CONNECTING state.");
        var bytes;
        var binary = true;
        if (typeof data === 'string') {
            bytes = utf8Bytes(data);
            binary = false;
        } else if (global.Blob && data instanceof global.Blob) {
            bytes = data._bytes;
        } else if (data instanceof ArrayBuffer) {
            bytes = new Uint8Array(data);
        } else if (ArrayBuffer.isView(data)) {
            bytes = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
        } else {
            bytes = utf8Bytes(String(data));
            binary = false;
        }
        // After close() the data is not sent, and bufferedAmount still grows by its size (the standard).
        if (state.readyState !== 1) {
            state.buffered += bytes.length;
            return;
        }
        var length = bytes.length;
        state.buffered += length;
        native.ws(binary ? WS_BINARY : WS_TEXT, state.id, '', '', bytes);
        // The core hands a message to the platform in the same turn it takes it from here, so what
        // is "buffered" is only what has not left this call stack's task; there is no deeper queue
        // to observe. The count drops on the next task, as it does in browsers for a small message.
        shared.intrinsics.setTimeout(function () { state.buffered -= length; }, 0);
    };
    WebSocket.prototype.close = function (code, reason) {
        var state = this._state;
        var given = code !== undefined;
        if (given) {
            code = Number(code);
            code = code !== code ? 0 : Math.min(Math.max(code, 0), 65535);
            code = Math.round(code);
            if (code !== 1000 && (code < 3000 || code > 4999))
                throw domError('InvalidAccessError', "Failed to execute 'close' on 'WebSocket': The code must be either 1000, or between 3000 and 4999. " + code + ' is neither.');
        }
        var reasonBytes = reason === undefined ? null : utf8Bytes(String(reason));
        if (reasonBytes && reasonBytes.length > 123)
            throw domError('SyntaxError', "Failed to execute 'close' on 'WebSocket': The message must not be greater than 123 bytes.");
        if (state.readyState === 2 || state.readyState === 3) return;
        // While CONNECTING the core abandons the connection and the platform answers with error and a
        // 1006 close, as the standard's "fail the WebSocket connection" has it.
        state.readyState = 2;
        native.ws(WS_CLOSE, state.id, given ? String(code) : '', reasonBytes ? String(reason) : '', null);
    };
    function wsEvent(id, kind, number, flag, bytes) {
        var socket = sockets.get(id);
        if (!socket) return;
        var state = socket._state;
        if (kind === WS_EVENT_OPEN) {
            if (state.readyState !== 0) return;
            state.readyState = 1;
            state.protocol = bytes.byteLength ? native.decodeUtf8(bytes) : '';
            socketFire(socket, 'open');
        } else if (kind === WS_EVENT_MESSAGE) {
            // A message that arrives once close() was called is not delivered (the standard).
            if (state.readyState !== 1) return;
            var data;
            if (!number) data = native.decodeUtf8(bytes);
            else if (state.binaryType === 'arraybuffer') data = bytes;
            else data = new global.Blob([bytes]);
            socketFire(socket, 'message', { data: data, origin: originOf(socket.url) });
        } else if (kind === WS_EVENT_ERROR) {
            socketFire(socket, 'error');
        } else if (kind === WS_EVENT_CLOSED) {
            sockets['delete'](id);
            state.readyState = 3;
            socketFire(socket, 'close', { wasClean: !!flag, code: number, reason: bytes.byteLength ? native.decodeUtf8(bytes) : '' });
        }
    }

    return {
        fetch: fetch, Headers: Headers, Request: Request, Response: Response, XMLHttpRequest: XMLHttpRequest,
        AbortController: AbortController, AbortSignal: AbortSignal, sendBeacon: sendBeacon,
        // A real AbortSignal, not just something whose prototype is AbortSignal's (pipeTo options).
        isAbortSignal: function (value) {
            return value instanceof AbortSignal && Object.prototype.hasOwnProperty.call(value, '_listeners');
        },
        get EventSource() { wireEventSource(); return EventSource; },
        get WebSocket() { wireWebSocket(); return WebSocket; },
        wsEvent: wsEvent,
        // A piece of a streamed answer (EventSource, fetch): the head first (no bytes), then
        // the body as it arrives; done() ends it.
        chunk: function (id, status, url, headerText, bytes) {
            var stream = streamedRequests.get(id);
            if (stream) stream.chunk(status, url, headerText, bytes);
        },
        // A script element's fetch (no-cors, the browser reads it for itself): resolves
        // with the text for a 2xx answer, rejects otherwise. Cookies go along as for a
        // parsed <script src>.
        // isJavaScript (a MIME essence test, the prelude's list): the answer is for a classic
        // script, so Fetch's MIME type and nosniff blocks apply (browser_load.c
        // script_blocked_by_type has the same rule for parsed scripts). Absent for a stylesheet.
        fetchScriptText: function (url, isJavaScript) {
            return new Promise(function (resolve, reject) {
                send('GET', url, new Headers(), null, true, function (error, status, finalUrl, headerText, bytes) {
                    if (error || status < 200 || status > 299) {
                        reject(typeError('script load failed: ' + (error || 'HTTP ' + status)));
                        return;
                    }
                    if (isJavaScript) {
                        var headers = parseHeaderLines(headerText);
                        var essence = String(headers.get('content-type') || '').split(';')[0].trim().toLowerCase();
                        var nosniff = String(headers.get('x-content-type-options') || '').split(',')[0].trim().toLowerCase() === 'nosniff';
                        if (/^(audio|image|video)\/./.test(essence) || essence === 'text/csv' || (nosniff && !isJavaScript(essence))) {
                            reject(typeError('script load failed: blocked, Content-Type ' + (essence || 'absent')));
                            return;
                        }
                    }
                    resolve(new TextDecoder().decode(new Uint8Array(bytes)));
                });
            });
        },
        // The prelude's netDone hook lands here: one answer (status 0 + error: failed).
        done: function (id, status, url, headerText, bytes, error) {
            var stream = streamedRequests.get(id);
            if (stream) {
                // A streamed answer that came whole arrives here alone (the core hands those
                // over as head, body and end; this path is for answers made in JS's tests). An
                // empty one reaches only done(), which checks its headers itself.
                if (!error && bytes && bytes.byteLength)
                    stream.chunk(status, url, headerText, bytes, true);
                stream.done(error, status, url, headerText);
                return;
            }
            var callback = pending.get(id);
            if (!callback) return;
            pending['delete'](id);
            callback(error, status, url, headerText, bytes);
        }
    };
})
