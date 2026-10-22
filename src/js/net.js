// fetch(), Headers, Request, Response, AbortController and XMLHttpRequest (m7.3, #40 (4)).
// Loaded into a page on first use (like url.js) and called with (native, shared).
//
// The bytes travel through the shell: native.net queues a request, MainActivity fetches it
// with the same stack, headers and cookie jar as page loads, and the answer comes back
// through the prelude's netDone hook (page lifetime: a page that is gone gets nothing, and
// a navigation drops what is in flight). What this file decides is the web's part:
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
        if (init instanceof Headers) {
            init.forEach(function (value, name) { this.append(name, value); }, this);
        } else if (Array.isArray(init)) {
            init.forEach(function (pair) { this.append(pair[0], pair[1]); }, this);
        } else if (init && typeof init === 'object') {
            Object.keys(init).forEach(function (name) { this.append(name, init[name]); }, this);
        }
    }
    Headers.prototype.append = function (name, value) {
        name = String(name).toLowerCase();
        value = String(value).trim();
        var existing = this._list.find(function (pair) { return pair[0] === name; });
        if (existing) existing[1] = existing[1] + ', ' + value;
        else this._list.push([name, value]);
    };
    Headers.prototype.set = function (name, value) {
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
        setTimeout(function () { signalAbort(signal, domError('TimeoutError', 'signal timed out')); }, milliseconds);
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

    function Response(body, init) {
        if (!(this instanceof Response)) throw typeError("Response requires 'new'");
        init = init || {};
        Object.defineProperty(this, '_bytes', { value: bodyBytes(body), writable: true });
        this.status = init.status === undefined ? 200 : init.status | 0;
        this.statusText = init.statusText !== undefined ? String(init.statusText) : '';
        this.headers = init.headers instanceof Headers ? init.headers : new Headers(init.headers);
        this.ok = this.status >= 200 && this.status < 300;
        this.url = init._url || '';
        this.redirected = !!init._redirected;
        this.type = init._type || 'default';
        this.bodyUsed = false;
    }
    function consume(response) {
        if (response.bodyUsed) return Promise.reject(typeError('body stream already read'));
        response.bodyUsed = true;
        return Promise.resolve(response._bytes);
    }
    Response.prototype.arrayBuffer = function () { return consume(this); };
    Response.prototype.text = function () { return consume(this).then(function (bytes) { return native.decodeUtf8(bytes); }); };
    Response.prototype.json = function () { return this.text().then(function (text) { return JSON.parse(text); }); };
    Response.prototype.clone = function () {
        if (this.bodyUsed) throw typeError('body already read');
        var copy = new Response(this._bytes.slice(0), { status: this.status, statusText: this.statusText, headers: new Headers(this.headers),
                                                        _url: this.url, _redirected: this.redirected, _type: this.type });
        return copy;
    };
    Response.error = function () { var response = new Response(null, { status: 0, _type: 'error' }); response.ok = false; return response; };
    Response.json = function (data, init) {
        var response = new Response(JSON.stringify(data), init);
        if (!response.headers.has('content-type')) response.headers.set('content-type', 'application/json');
        return response;
    };

    // ---- Request -------------------------------------------------------------------------

    function Request(input, init) {
        if (!(this instanceof Request)) throw typeError("Request requires 'new'");
        init = init || {};
        var from = input instanceof Request ? input : null;
        this.url = from ? from.url : new URL(String(input), global.location.href).href;
        this.method = String(init.method || (from ? from.method : 'GET')).toUpperCase();
        this.headers = new Headers(init.headers || (from ? from.headers : undefined));
        this.mode = init.mode || (from ? from.mode : 'cors');
        this.credentials = init.credentials || (from ? from.credentials : 'same-origin');
        this.signal = init.signal || (from ? from.signal : null);
        Object.defineProperty(this, '_body', { value: init.body !== undefined ? init.body : from ? from._body : null, writable: true });
    }
    Request.prototype.clone = function () { return new Request(this); };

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
                resolve(new Response(parsed.bytes, { status: 200, statusText: 'OK', headers: { 'content-type': parsed.type },
                                                     _url: request.url, _type: 'basic' }));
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
            if (!sameOrigin && request.mode !== 'no-cors') headers.set('origin', pageOrigin);
            var settled = false;
            var id = send(request.method, request.url, headers, request._body, credentials, function (error, status, url, headerText, bytes) {
                if (settled) return;
                settled = true;
                if (error) {
                    reject(typeError('Failed to fetch: ' + error));
                    return;
                }
                var responseHeaders = parseHeaderLines(headerText);
                if (!sameOrigin && request.mode === 'no-cors') {
                    resolve(new Response(null, { status: 0, _type: 'opaque' }));
                    return;
                }
                if (!readable(responseHeaders, pageOrigin, url || request.url, credentials)) {
                    reject(typeError('Failed to fetch: blocked by CORS (no Access-Control-Allow-Origin for ' + pageOrigin + ')'));
                    return;
                }
                var response = new Response(bytes, { status: status, statusText: statusTexts[status] || '', headers: responseHeaders,
                                                     _url: url || request.url, _redirected: !!url && url !== request.url,
                                                     _type: sameOrigin ? 'basic' : 'cors' });
                resolve(response);
            });
            if (signal) {
                signal.addEventListener('abort', function () {
                    if (settled) return;
                    settled = true;
                    pending['delete'](id);
                    reject(signal.reason);
                });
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
            setTimeout(function () { if (state.generation === generation) fail('error'); }, 0);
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
        state.id = send(state.method, state.url, state.headers, payload, credentials, finish);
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
    var streams = new Map();  // request id -> { chunk(status, url, headers, bytes), done(error) }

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
        if (this._timer) { clearTimeout(this._timer); this._timer = 0; }
        if (this._request) {
            streams['delete'](this._request);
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
        source._timer = setTimeout(function () {
            source._timer = 0;
            if (source.readyState === 0) eventSourceConnect(source);
        }, source._retry);
    }
    function eventSourceFail(source) {
        if (source.readyState === 2) return;
        source.readyState = 2;
        if (source._request) {
            streams['delete'](source._request);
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
        var id = native.net('GET', source.url, headerLines(headers), null, (credentials ? 1 : 0) | 2);
        source._request = id;
        streams.set(id, {
            // last: the whole answer came at once (netDone); a failure then cancels nothing.
            chunk: function (status, url, headerText, bytes, last) {
                if (source.readyState === 2 || source._request !== id) return;
                if (!opened) {
                    var response = parseHeaderLines(headerText);
                    var type = (response.get('content-type') || '').split(';')[0].trim().toLowerCase();
                    if (status !== 200 || type !== 'text/event-stream' || !readable(response, pageOrigin, url || source.url, credentials)) {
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
            done: function (error, status) {
                streams['delete'](id);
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

    return {
        fetch: fetch, Headers: Headers, Request: Request, Response: Response, XMLHttpRequest: XMLHttpRequest,
        AbortController: AbortController, AbortSignal: AbortSignal, sendBeacon: sendBeacon,
        get EventSource() { wireEventSource(); return EventSource; },
        // A piece of a streamed answer (EventSource).
        chunk: function (id, status, url, headerText, bytes) {
            var stream = streams.get(id);
            if (stream) stream.chunk(status, url, headerText, bytes);
        },
        // A script element's fetch (no-cors, the browser reads it for itself): resolves
        // with the text for a 2xx answer, rejects otherwise. Cookies go along as for a
        // parsed <script src>.
        fetchScriptText: function (url) {
            return new Promise(function (resolve, reject) {
                send('GET', url, new Headers(), null, true, function (error, status, finalUrl, headerText, bytes) {
                    if (error || status < 200 || status > 299) {
                        reject(typeError('script load failed: ' + (error || 'HTTP ' + status)));
                        return;
                    }
                    resolve(new TextDecoder().decode(new Uint8Array(bytes)));
                });
            });
        },
        // The prelude's netDone hook lands here: one answer (status 0 + error: failed).
        done: function (id, status, url, headerText, bytes, error) {
            var stream = streams.get(id);
            if (stream) {
                // A streamed answer that came whole (a short or an empty one) arrives here alone,
                // and goes through the same header check as a first piece: an empty 200 of the
                // wrong type skipped it and reconnected forever (bug hunt m17 F5).
                if (!error) stream.chunk(status, url, headerText, bytes || new ArrayBuffer(0), true);
                stream.done(error, status);
                return;
            }
            var callback = pending.get(id);
            if (!callback) return;
            pending['delete'](id);
            callback(error, status, url, headerText, bytes);
        }
    };
})
