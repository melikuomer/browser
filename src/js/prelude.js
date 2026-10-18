// Web globals every page gets before its own scripts (milestone 5.1): navigator, location,
// history, screen, storage, URL/URLSearchParams, frame callbacks, observers, small
// helpers. Pages assume these exist; without them whole sites die on line one.
//
// How it runs: the shell hands this file to C once per process (JsEngine.processSetPrelude),
// C compiles it to bytecode once, and every page evaluates that bytecode to get this
// function, then calls it with `native` - the handful of C functions that need the tab or
// the DOM. `native` is captured here and never put on the global object, so page scripts
// cannot reach it. Everything made here lives in the page's own JS heap and dies with the
// page (one arena drop); nothing outlives a navigation except what C keeps on purpose
// (localStorage per origin, sessionStorage per tab).
//
// Deliberately absent, so `'x' in navigator` style feature checks fail cleanly instead of
// half-working: fetch, XMLHttpRequest, navigator.serviceWorker/clipboard/sendBeacon/
// userAgentData, WebSocket.
(function (native) {
    'use strict';
    var global = globalThis;
    // Parsed on first use (navigator, screen, devicePixelRatio).
    var parsedEnvironment = null;
    function env() {
        if (!parsedEnvironment)
            parsedEnvironment = JSON.parse(native.environment);
        return parsedEnvironment;
    }

    function define(object, name, value) {
        Object.defineProperty(object, name, { value: value, writable: true, configurable: true, enumerable: false });
    }
    function getter(object, name, get, set) {
        Object.defineProperty(object, name, { get: get, set: set, configurable: true, enumerable: true });
    }
    // A global built on first use, then a plain value. Measured (logs/*-measure-prelude-*.log):
    // building these eagerly cost every page load, most pages never touch them.
    function lazy(object, name, build) {
        Object.defineProperty(object, name, {
            get: function () {
                var value = build();
                Object.defineProperty(object, name, { value: value, writable: true, configurable: true, enumerable: false });
                return value;
            },
            set: function (value) {
                Object.defineProperty(object, name, { value: value, writable: true, configurable: true, enumerable: false });
            },
            configurable: true, enumerable: false,
        });
    }
    function domError(name, message) {
        var error = new Error(message);
        error.name = name;
        return error;
    }

    // ---- percent-encoding and UTF-8 (shared by URL and URLSearchParams) ----------------

    function utf8Bytes(text) {
        var bytes = [];
        for (var index = 0; index < text.length; index++) {
            var code = text.charCodeAt(index);
            if (code >= 0xD800 && code <= 0xDBFF && index + 1 < text.length) {
                var low = text.charCodeAt(index + 1);
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    index++;
                } else {
                    code = 0xFFFD;
                }
            } else if (code >= 0xD800 && code <= 0xDFFF) {
                code = 0xFFFD;
            }
            if (code < 0x80) {
                bytes.push(code);
            } else if (code < 0x800) {
                bytes.push(0xC0 | (code >> 6), 0x80 | (code & 63));
            } else if (code < 0x10000) {
                bytes.push(0xE0 | (code >> 12), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
            } else {
                bytes.push(0xF0 | (code >> 18), 0x80 | ((code >> 12) & 63), 0x80 | ((code >> 6) & 63), 0x80 | (code & 63));
            }
        }
        return bytes;
    }

    // Bytes to a string; a malformed sequence becomes U+FFFD and consumes one byte.
    function utf8Decode(bytes) {
        var output = '';
        for (var index = 0; index < bytes.length;) {
            var first = bytes[index];
            var needed = first < 0x80 ? 1 : (first & 0xE0) === 0xC0 ? 2 : (first & 0xF0) === 0xE0 ? 3 : (first & 0xF8) === 0xF0 ? 4 : 0;
            var code = needed === 1 ? first : needed === 2 ? first & 31 : needed === 3 ? first & 15 : first & 7;
            var valid = needed > 0 && index + needed <= bytes.length;
            for (var next = 1; valid && next < needed; next++) {
                if ((bytes[index + next] & 0xC0) !== 0x80)
                    valid = false;
                else
                    code = (code << 6) | (bytes[index + next] & 63);
            }
            var minimum = [0, 0, 0x80, 0x800, 0x10000][needed];
            if (!valid || code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
                output += '�';
                index++;
                continue;
            }
            output += String.fromCodePoint(code);
            index += needed;
        }
        return output;
    }

    function percentDecode(text, plusIsSpace) {
        var bytes = [];
        for (var index = 0; index < text.length; index++) {
            var character = text[index];
            if (character === '+' && plusIsSpace) {
                bytes.push(32);
            } else if (character === '%' && /^[0-9A-Fa-f]{2}$/.test(text.substr(index + 1, 2))) {
                bytes.push(parseInt(text.substr(index + 1, 2), 16));
                index += 2;
            } else {
                var encoded = utf8Bytes(character === undefined ? '' : text.substr(index, 1));
                // Keep surrogate pairs together.
                var code = text.charCodeAt(index);
                if (code >= 0xD800 && code <= 0xDBFF && index + 1 < text.length) {
                    encoded = utf8Bytes(text.substr(index, 2));
                    index++;
                }
                for (var byte = 0; byte < encoded.length; byte++)
                    bytes.push(encoded[byte]);
            }
        }
        return utf8Decode(bytes);
    }

    var HEX = '0123456789ABCDEF';
    // application/x-www-form-urlencoded: alphanumerics and *-._ stay, space is +.
    function formEncode(text) {
        var bytes = utf8Bytes(String(text));
        var output = '';
        for (var index = 0; index < bytes.length; index++) {
            var byte = bytes[index];
            if ((byte >= 0x30 && byte <= 0x39) || (byte >= 0x41 && byte <= 0x5A) || (byte >= 0x61 && byte <= 0x7A) || byte === 0x2A ||
                byte === 0x2D || byte === 0x2E || byte === 0x5F)
                output += String.fromCharCode(byte);
            else if (byte === 0x20)
                output += '+';
            else
                output += '%' + HEX[byte >> 4] + HEX[byte & 15];
        }
        return output;
    }

    // Percent-encodes what keep() refuses; existing %XX escapes stay as they are.
    function encodeSet(text, keep) {
        var output = '';
        for (var index = 0; index < text.length; index++) {
            var character = text[index];
            var code = text.charCodeAt(index);
            if (code < 0x80 && keep(character)) {
                output += character;
                continue;
            }
            var piece = character;
            if (code >= 0xD800 && code <= 0xDBFF && index + 1 < text.length) {
                piece = text.substr(index, 2);
                index++;
            }
            var bytes = utf8Bytes(piece);
            for (var byte = 0; byte < bytes.length; byte++)
                output += '%' + HEX[bytes[byte] >> 4] + HEX[bytes[byte] & 15];
        }
        return output;
    }
    function keepPath(character) {
        return character > ' ' && character !== '"' && character !== '#' && character !== '<' && character !== '>' && character !== '?' &&
               character !== '`' && character !== '{' && character !== '}' && character !== '\x7F';
    }
    function keepQuery(character) {
        return character > ' ' && character !== '"' && character !== '#' && character !== '<' && character !== '>' && character !== '\x7F';
    }
    function keepFragment(character) {
        return character > ' ' && character !== '"' && character !== '<' && character !== '>' && character !== '`' && character !== '\x7F';
    }
    function keepUserinfo(character) {
        return keepPath(character) && '/:;=@[\\]^|'.indexOf(character) < 0;
    }

    // ---- URL (WHATWG, for http(s); other schemes are kept opaque) -------------------------

    var DEFAULT_PORTS = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443', 'ftp:': '21' };
    function isSpecial(protocol) {
        return Object.prototype.hasOwnProperty.call(DEFAULT_PORTS, protocol) || protocol === 'file:';
    }

    function removeDotSegments(path) {
        var input = path.split('/');
        var output = [];
        for (var index = 0; index < input.length; index++) {
            var segment = input[index];
            var lower = segment.toLowerCase();
            var last = index === input.length - 1;
            if (segment === '..' || lower === '.%2e' || lower === '%2e.' || lower === '%2e%2e') {
                if (output.length > 1)
                    output.pop();
                if (last)
                    output.push('');
            } else if (segment === '.' || lower === '%2e') {
                if (last)
                    output.push('');
            } else {
                output.push(segment);
            }
        }
        var joined = output.join('/');
        return joined.charAt(0) === '/' ? joined : '/' + joined;
    }

    // Parses input against base (a parsed record or null). Returns a record or null.
    function parseUrl(input, base) {
        var text = String(input).replace(/^[\u0000- ]+|[\u0000- ]+$/g, '').replace(/[\t\n\r]/g, '');
        var record = { protocol: '', username: '', password: '', hostname: '', port: '', pathname: '', search: '', hash: '', opaque: false };
        var scheme = /^([A-Za-z][A-Za-z0-9+.\-]*):/.exec(text);
        var rest;
        if (scheme) {
            record.protocol = scheme[1].toLowerCase() + ':';
            rest = text.slice(scheme[0].length);
            if (base && record.protocol === base.protocol && isSpecial(record.protocol) && !/^[\/\\]/.test(rest)) {
                // "http:foo" against an http base is relative.
                return resolveRelative(rest, base);
            }
            if (isSpecial(record.protocol)) {
                rest = rest.replace(/^[\/\\]*/, '');
                return parseAuthority(record, rest);
            }
            if (rest.charAt(0) === '/' && rest.charAt(1) === '/')
                return parseAuthority(record, rest.slice(2));
            // Opaque (mailto:, data:, javascript:, about:): path kept as written.
            record.opaque = true;
            var hashAt = rest.indexOf('#');
            if (hashAt >= 0) {
                record.hash = '#' + encodeSet(rest.slice(hashAt + 1), keepFragment);
                rest = rest.slice(0, hashAt);
            }
            var queryAt = rest.indexOf('?');
            if (queryAt >= 0) {
                record.search = '?' + encodeSet(rest.slice(queryAt + 1), keepQuery);
                rest = rest.slice(0, queryAt);
            }
            record.pathname = rest;
            return record;
        }
        if (!base)
            return null;
        return resolveRelative(text, base);
    }

    function splitTail(record, rest) {
        var hashAt = rest.indexOf('#');
        if (hashAt >= 0) {
            record.hash = hashAt === rest.length - 1 ? '' : '#' + encodeSet(rest.slice(hashAt + 1), keepFragment);
            rest = rest.slice(0, hashAt);
        }
        var queryAt = rest.indexOf('?');
        if (queryAt >= 0) {
            record.search = queryAt === rest.length - 1 ? '' : '?' + encodeSet(rest.slice(queryAt + 1), keepQuery);
            rest = rest.slice(0, queryAt);
        }
        return rest;
    }

    function parseAuthority(record, rest) {
        var end = rest.search(/[\/\\?#]/);
        var authority = end < 0 ? rest : rest.slice(0, end);
        rest = end < 0 ? '' : rest.slice(end);
        var at = authority.lastIndexOf('@');
        if (at >= 0) {
            var userinfo = authority.slice(0, at);
            authority = authority.slice(at + 1);
            var colon = userinfo.indexOf(':');
            record.username = encodeSet(colon < 0 ? userinfo : userinfo.slice(0, colon), keepUserinfo);
            record.password = colon < 0 ? '' : encodeSet(userinfo.slice(colon + 1), keepUserinfo);
        }
        var portMatch = /:(\d*)$/.exec(authority);
        if (portMatch && authority.charAt(0) !== '[' || (portMatch && authority.indexOf(']') < portMatch.index)) {
            authority = authority.slice(0, portMatch.index);
            var port = portMatch[1];
            if (port !== '') {
                var number = parseInt(port, 10);
                if (number > 65535)
                    return null;
                port = String(number);
            }
            record.port = port === DEFAULT_PORTS[record.protocol] ? '' : port;
        }
        var host = percentDecode(authority, false).toLowerCase();
        if (isSpecial(record.protocol) && record.protocol !== 'file:' && host === '')
            return null;
        if (/[\u0000\t\n\r #\/:<>?@\[\\\]^|%]/.test(host.replace(/^\[[0-9a-f:.]+\]$/, '')))
            return null;
        record.hostname = host;
        rest = rest.replace(/\\/g, isSpecial(record.protocol) ? '/' : '\\');
        var path = splitTail(record, rest);
        record.pathname = isSpecial(record.protocol) ? removeDotSegments(encodeSet(path, keepPath)) : encodeSet(path, keepPath);
        return record;
    }

    function resolveRelative(text, base) {
        var record = { protocol: base.protocol, username: base.username, password: base.password, hostname: base.hostname, port: base.port,
                       pathname: base.pathname, search: base.search, hash: '', opaque: false };
        if (base.opaque) {
            if (text.charAt(0) !== '#')
                return null;
            record.opaque = true;
            record.hash = text.length > 1 ? '#' + encodeSet(text.slice(1), keepFragment) : '';
            return record;
        }
        var special = isSpecial(base.protocol);
        if (special)
            text = text.replace(/\\/g, '/');
        if (text.slice(0, 2) === '//') {
            record.username = record.password = record.port = '';
            return parseAuthority(record, text.slice(2));
        }
        if (text.charAt(0) === '/') {
            record.search = '';
            var absolute = splitTail(record, text);
            record.pathname = removeDotSegments(encodeSet(absolute, keepPath));
            return record;
        }
        if (text === '')
            return record;
        if (text.charAt(0) === '?') {
            record.search = '';
            splitTail(record, text);
            return record;
        }
        if (text.charAt(0) === '#') {
            record.hash = text.length > 1 ? '#' + encodeSet(text.slice(1), keepFragment) : '';
            return record;
        }
        record.search = '';
        var relative = splitTail(record, text);
        var directory = base.pathname.slice(0, base.pathname.lastIndexOf('/') + 1);
        record.pathname = removeDotSegments(directory + encodeSet(relative, keepPath));
        return record;
    }

    function serialize(record) {
        var output = record.protocol;
        if (!record.opaque) {
            output += '//';
            if (record.username || record.password)
                output += record.username + (record.password ? ':' + record.password : '') + '@';
            output += record.hostname + (record.port ? ':' + record.port : '');
        }
        return output + record.pathname + record.search + record.hash;
    }

    var URL_RECORD = Symbol('url record');
    var URL_PARAMS = Symbol('url params');

    function URL(input, base) {
        if (!(this instanceof URL))
            throw new TypeError("Constructor URL requires 'new'");
        var baseRecord = null;
        if (base !== undefined) {
            baseRecord = base instanceof URL ? base[URL_RECORD] : parseUrl(String(base), null);
            if (!baseRecord)
                throw new TypeError('Invalid base URL: ' + base);
        }
        var record = parseUrl(input instanceof URL ? input.href : String(input), baseRecord);
        if (!record)
            throw new TypeError('Invalid URL: ' + input);
        this[URL_RECORD] = record;
        this[URL_PARAMS] = null;
    }
    URL.canParse = function (input, base) {
        try {
            new URL(input, base);
            return true;
        } catch (error) {
            return false;
        }
    };
    URL.parse = function (input, base) {
        try {
            return new URL(input, base);
        } catch (error) {
            return null;
        }
    };
    function urlAccessor(name, read, write) {
        Object.defineProperty(URL.prototype, name, {
            get: function () { return read(this[URL_RECORD], this); },
            set: write ? function (value) { write(this[URL_RECORD], String(value), this); } : undefined,
            enumerable: true, configurable: true,
        });
    }
    urlAccessor('href', function (record) { return serialize(record); }, function (record, value, url) {
        var parsed = parseUrl(value, null);
        if (!parsed)
            throw new TypeError('Invalid URL: ' + value);
        url[URL_RECORD] = parsed;
        if (url[URL_PARAMS])
            url[URL_PARAMS]._replace(parsed.search);
    });
    urlAccessor('origin', function (record) {
        return isSpecial(record.protocol) && record.protocol !== 'file:' ? record.protocol + '//' + record.hostname + (record.port ? ':' + record.port : '') : 'null';
    });
    urlAccessor('protocol', function (record) { return record.protocol; }, function (record, value) {
        var scheme = /^([A-Za-z][A-Za-z0-9+.\-]*):?/.exec(value);
        if (scheme && isSpecial(scheme[1].toLowerCase() + ':') === isSpecial(record.protocol))
            record.protocol = scheme[1].toLowerCase() + ':';
    });
    urlAccessor('username', function (record) { return record.username; }, function (record, value) { record.username = encodeSet(value, keepUserinfo); });
    urlAccessor('password', function (record) { return record.password; }, function (record, value) { record.password = encodeSet(value, keepUserinfo); });
    urlAccessor('host', function (record) { return record.hostname + (record.port ? ':' + record.port : ''); }, function (record, value) {
        var parsed = parseUrl(record.protocol + '//' + value, null);
        if (parsed) {
            record.hostname = parsed.hostname;
            record.port = parsed.port;
        }
    });
    urlAccessor('hostname', function (record) { return record.hostname; }, function (record, value) {
        var parsed = parseUrl(record.protocol + '//' + value, null);
        if (parsed)
            record.hostname = parsed.hostname;
    });
    urlAccessor('port', function (record) { return record.port; }, function (record, value) {
        var digits = /^\d*/.exec(value)[0];
        if (digits === '' || parseInt(digits, 10) <= 65535)
            record.port = digits === '' || String(parseInt(digits, 10)) === DEFAULT_PORTS[record.protocol] ? '' : String(parseInt(digits, 10));
    });
    urlAccessor('pathname', function (record) { return record.pathname; }, function (record, value) {
        if (!record.opaque)
            record.pathname = removeDotSegments(encodeSet(value.charAt(0) === '/' ? value : '/' + value, keepPath));
    });
    urlAccessor('search', function (record) { return record.search === '?' ? '' : record.search; }, function (record, value, url) {
        var query = value.charAt(0) === '?' ? value.slice(1) : value;
        record.search = query === '' ? '' : '?' + encodeSet(query, keepQuery);
        if (url[URL_PARAMS])
            url[URL_PARAMS]._replace(record.search);
    });
    urlAccessor('hash', function (record) { return record.hash === '#' ? '' : record.hash; }, function (record, value) {
        var fragment = value.charAt(0) === '#' ? value.slice(1) : value;
        record.hash = fragment === '' ? '' : '#' + encodeSet(fragment, keepFragment);
    });
    Object.defineProperty(URL.prototype, 'searchParams', {
        get: function () {
            if (!this[URL_PARAMS]) {
                var params = new URLSearchParams(this[URL_RECORD].search);
                params._url = this;
                this[URL_PARAMS] = params;
            }
            return this[URL_PARAMS];
        },
        enumerable: true, configurable: true,
    });
    define(URL.prototype, 'toString', function () { return this.href; });
    define(URL.prototype, 'toJSON', function () { return this.href; });

    // ---- URLSearchParams ------------------------------------------------------------------

    var PARAMS_LIST = Symbol('params list');
    function parseQuery(text) {
        var list = [];
        var query = text.charAt(0) === '?' ? text.slice(1) : text;
        var pieces = query.split('&');
        for (var index = 0; index < pieces.length; index++) {
            if (pieces[index] === '')
                continue;
            var equals = pieces[index].indexOf('=');
            var name = equals < 0 ? pieces[index] : pieces[index].slice(0, equals);
            var value = equals < 0 ? '' : pieces[index].slice(equals + 1);
            list.push([percentDecode(name, true), percentDecode(value, true)]);
        }
        return list;
    }
    function URLSearchParams(init) {
        if (!(this instanceof URLSearchParams))
            throw new TypeError("Constructor URLSearchParams requires 'new'");
        this._url = null;
        var list = [];
        if (init instanceof URLSearchParams) {
            list = init[PARAMS_LIST].map(function (pair) { return [pair[0], pair[1]]; });
        } else if (init !== null && typeof init === 'object' && typeof init[Symbol.iterator] === 'function') {
            for (var pair of init) {
                var entry = Array.from(pair);
                if (entry.length !== 2)
                    throw new TypeError('URLSearchParams: each pair needs exactly two items');
                list.push([String(entry[0]), String(entry[1])]);
            }
        } else if (init !== null && typeof init === 'object') {
            Object.keys(init).forEach(function (key) { list.push([key, String(init[key])]); });
        } else if (init !== undefined) {
            list = parseQuery(String(init));
        }
        this[PARAMS_LIST] = list;
    }
    var paramsMethods = {
        _replace: function (search) { this[PARAMS_LIST] = parseQuery(search || ''); },
        _update: function () {
            if (!this._url)
                return;
            var text = this.toString();
            this._url[URL_RECORD].search = text === '' ? '' : '?' + text;
        },
        append: function (name, value) { this[PARAMS_LIST].push([String(name), String(value)]); this._update(); },
        delete: function (name, value) {
            name = String(name);
            this[PARAMS_LIST] = this[PARAMS_LIST].filter(function (pair) { return pair[0] !== name || (value !== undefined && pair[1] !== String(value)); });
            this._update();
        },
        get: function (name) {
            name = String(name);
            for (var index = 0; index < this[PARAMS_LIST].length; index++)
                if (this[PARAMS_LIST][index][0] === name)
                    return this[PARAMS_LIST][index][1];
            return null;
        },
        getAll: function (name) {
            name = String(name);
            return this[PARAMS_LIST].filter(function (pair) { return pair[0] === name; }).map(function (pair) { return pair[1]; });
        },
        has: function (name, value) {
            name = String(name);
            return this[PARAMS_LIST].some(function (pair) { return pair[0] === name && (value === undefined || pair[1] === String(value)); });
        },
        set: function (name, value) {
            name = String(name);
            value = String(value);
            var list = [];
            var done = false;
            this[PARAMS_LIST].forEach(function (pair) {
                if (pair[0] !== name)
                    list.push(pair);
                else if (!done) {
                    list.push([name, value]);
                    done = true;
                }
            });
            if (!done)
                list.push([name, value]);
            this[PARAMS_LIST] = list;
            this._update();
        },
        sort: function () {
            // Stable sort by UTF-16 code units of the name, as the spec says.
            var indexed = this[PARAMS_LIST].map(function (pair, index) { return [pair, index]; });
            indexed.sort(function (a, b) { return a[0][0] < b[0][0] ? -1 : a[0][0] > b[0][0] ? 1 : a[1] - b[1]; });
            this[PARAMS_LIST] = indexed.map(function (item) { return item[0]; });
            this._update();
        },
        toString: function () {
            return this[PARAMS_LIST].map(function (pair) { return formEncode(pair[0]) + '=' + formEncode(pair[1]); }).join('&');
        },
        forEach: function (callback, thisArgument) {
            var list = this[PARAMS_LIST].slice();
            for (var index = 0; index < list.length; index++)
                callback.call(thisArgument, list[index][1], list[index][0], this);
        },
        entries: function () { return this[PARAMS_LIST].map(function (pair) { return [pair[0], pair[1]]; })[Symbol.iterator](); },
        keys: function () { return this[PARAMS_LIST].map(function (pair) { return pair[0]; })[Symbol.iterator](); },
        values: function () { return this[PARAMS_LIST].map(function (pair) { return pair[1]; })[Symbol.iterator](); },
    };
    Object.keys(paramsMethods).forEach(function (name) { define(URLSearchParams.prototype, name, paramsMethods[name]); });
    define(URLSearchParams.prototype, Symbol.iterator, paramsMethods.entries);
    Object.defineProperty(URLSearchParams.prototype, 'size', { get: function () { return this[PARAMS_LIST].length; }, configurable: true });

    define(global, 'URL', URL);
    define(global, 'URLSearchParams', URLSearchParams);

    // ---- location and history -----------------------------------------------------------

    var REQUEST_NAVIGATE = 1;
    var REQUEST_HISTORY_PUSH = 2;
    var REQUEST_HISTORY_REPLACE = 3;
    var REQUEST_HISTORY_GO = 4;
    var REQUEST_RELOAD = 5;
    var REQUEST_SCROLL = 6;
    var REQUEST_FRAME = 7;

    function currentRecord() {
        return parseUrl(native.url(), null) || parseUrl('about:blank', null);
    }
    function navigateTo(target, replace) {
        var base = currentRecord();
        var record = parseUrl(String(target), base);
        if (!record)
            throw domError('SyntaxError', "'" + target + "' is not a valid URL");
        var next = serialize(record);
        var sameDocument = !record.opaque && !base.opaque && serialize(Object.assign({}, record, { hash: '' })) ===
                           serialize(Object.assign({}, base, { hash: '' })) && record.hash !== '';
        if (sameDocument) {
            // Only the fragment changes: no load, a history entry, and hashchange.
            native.setUrl(next);
            native.request(replace ? REQUEST_HISTORY_REPLACE : REQUEST_HISTORY_PUSH, next, 0, 0);
            // No hashchange event yet (there is no window event dispatch from script).
            return;
        }
        native.request(REQUEST_NAVIGATE, next, replace ? 1 : 0, 0);
    }

    var location = Object.create(null);
    ['href', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin', 'username', 'password'].forEach(function (name) {
        getter(location, name, function () {
            var url = new URL(native.url());
            return url[name];
        }, name === 'origin' ? undefined : function (value) {
            if (name === 'href')
                return navigateTo(value, false);
            var url = new URL(native.url());
            url[name] = value;
            navigateTo(url.href, false);
        });
    });
    define(location, 'assign', function (url) { navigateTo(url, false); });
    define(location, 'replace', function (url) { navigateTo(url, true); });
    define(location, 'reload', function () { native.request(REQUEST_RELOAD, undefined, 0, 0); });
    define(location, 'toString', function () { return location.href; });
    define(location, 'valueOf', function () { return location; });
    define(location, Symbol.toPrimitive, function () { return location.href; });
    Object.defineProperty(location, 'ancestorOrigins', { value: [], enumerable: false });
    Object.preventExtensions(location);

    var locationProperty = {
        get: function () { return location; },
        set: function (value) { navigateTo(value, false); },
        configurable: false, enumerable: true,
    };
    Object.defineProperty(global, 'location', locationProperty);
    if (global.document)
        Object.defineProperty(global.document, 'location', locationProperty);

    var historyState = null;
    var history = {
        get length() { return native.historyLength(); },
        get state() { return historyState; },
        scrollRestoration: 'auto',
        back: function () { native.request(REQUEST_HISTORY_GO, undefined, -1, 0); },
        forward: function () { native.request(REQUEST_HISTORY_GO, undefined, 1, 0); },
        go: function (delta) {
            delta = Number(delta) || 0;
            if (delta === 0)
                native.request(REQUEST_RELOAD, undefined, 0, 0);
            else
                native.request(REQUEST_HISTORY_GO, undefined, delta, 0);
        },
        pushState: function (state, unused, url) { changeState(state, url, REQUEST_HISTORY_PUSH); },
        replaceState: function (state, unused, url) { changeState(state, url, REQUEST_HISTORY_REPLACE); },
    };
    function changeState(state, url, kind) {
        var current = currentRecord();
        var next = native.url();
        if (url !== undefined && url !== null) {
            var record = parseUrl(String(url), current);
            if (!record)
                throw domError('SecurityError', "'" + url + "' is not a valid URL");
            var target = new URL(serialize(record));
            if (target.origin !== new URL(native.url()).origin)
                throw domError('SecurityError', 'pushState/replaceState to another origin');
            next = serialize(record);
        }
        historyState = state === undefined ? null : state;
        native.setUrl(next);
        native.request(kind, next, 0, 0);
    }
    define(global, 'history', history);

    // ---- navigator, screen, viewport ----------------------------------------------------

    lazy(global, 'navigator', buildNavigator);
    function buildNavigator() {
    var languages = Object.freeze(env().languages.slice());
    var navigator = {};
    var navigatorValues = {
        userAgent: env().userAgent,
        appVersion: env().userAgent.replace(/^Mozilla\//, ''),
        appName: 'Netscape',
        appCodeName: 'Mozilla',
        product: 'Gecko',
        productSub: '20030107',
        vendor: env().vendor,
        vendorSub: '',
        platform: env().platform,
        language: languages[0] || 'en-US',
        languages: languages,
        onLine: true,
        cookieEnabled: false,
        doNotTrack: null,
        maxTouchPoints: env().maxTouchPoints,
        hardwareConcurrency: env().hardwareConcurrency,
        deviceMemory: env().deviceMemory,
        webdriver: false,
        pdfViewerEnabled: false,
    };
    Object.keys(navigatorValues).forEach(function (name) {
        Object.defineProperty(navigator, name, { value: navigatorValues[name], enumerable: true });
    });
    define(navigator, 'javaEnabled', function () { return false; });
    return Object.freeze(navigator);
    }

    lazy(global, 'screen', function () { return Object.freeze({
        width: env().screenWidth, height: env().screenHeight,
        availWidth: env().screenWidth, availHeight: env().screenHeight,
        colorDepth: 24, pixelDepth: 24,
        orientation: Object.freeze({ type: env().screenWidth > env().screenHeight ? 'landscape-primary' : 'portrait-primary', angle: 0 }),
    }); });
    getter(global, 'devicePixelRatio', function () { return env().devicePixelRatio; });
    getter(global, 'innerWidth', function () { return native.viewport()[0]; });
    getter(global, 'innerHeight', function () { return native.viewport()[1]; });
    getter(global, 'outerWidth', function () { return native.viewport()[0]; });
    getter(global, 'outerHeight', function () { return native.viewport()[1]; });
    getter(global, 'scrollX', function () { return native.viewport()[2]; });
    getter(global, 'scrollY', function () { return native.viewport()[3]; });
    getter(global, 'pageXOffset', function () { return native.viewport()[2]; });
    getter(global, 'pageYOffset', function () { return native.viewport()[3]; });
    function scrollRequest(x, y) {
        if (x !== null && typeof x === 'object') {
            var options = x;
            var current = native.viewport();
            x = options.left === undefined ? current[2] : options.left;
            y = options.top === undefined ? current[3] : options.top;
        }
        native.request(REQUEST_SCROLL, undefined, Number(x) || 0, Number(y) || 0);
    }
    define(global, 'scrollTo', scrollRequest);
    define(global, 'scroll', scrollRequest);
    define(global, 'scrollBy', function (x, y) {
        var current = native.viewport();
        if (x !== null && typeof x === 'object')
            return scrollRequest(current[2] + (x.left || 0), current[3] + (x.top || 0));
        scrollRequest(current[2] + (Number(x) || 0), current[3] + (Number(y) || 0));
    });
    define(global, 'top', global);
    define(global, 'parent', global);
    define(global, 'frames', global);
    define(global, 'opener', null);
    define(global, 'closed', false);
    define(global, 'name', '');
    getter(global, 'isSecureContext', function () { return /^https:/.test(native.url()); });
    getter(global, 'origin', function () { return new URL(native.url()).origin; });

    // ---- time and frames ---------------------------------------------------------------

    var timeOrigin = Date.now() - native.now();
    var performance = {
        now: function () { return native.now(); },
        timeOrigin: timeOrigin,
        mark: function () {},
        measure: function () {},
        clearMarks: function () {},
        clearMeasures: function () {},
        getEntries: function () { return []; },
        getEntriesByName: function () { return []; },
        getEntriesByType: function () { return []; },
        toJSON: function () { return { timeOrigin: timeOrigin }; },
    };
    define(global, 'performance', performance);

    function reportError(error) {
        native.reportError(error);
    }
    define(global, 'reportError', reportError);

    function queueMicrotask(callback) {
        if (typeof callback !== 'function')
            throw new TypeError("queueMicrotask: argument is not a function");
        Promise.resolve().then(function () {
            try {
                callback();
            } catch (error) {
                reportError(error);
            }
        });
    }
    define(global, 'queueMicrotask', queueMicrotask);

    // Frame callbacks: page lifetime (they live in this heap) and run when the shell's frame
    // comes (hooks.frame). A callback added during a frame runs in the next one.
    var frameCallbacks = new Map();
    var nextFrameId = 1;
    define(global, 'requestAnimationFrame', function (callback) {
        if (typeof callback !== 'function')
            throw new TypeError('requestAnimationFrame: argument is not a function');
        var id = nextFrameId++;
        frameCallbacks.set(id, callback);
        native.request(REQUEST_FRAME, undefined, 0, 0);
        return id;
    });
    define(global, 'cancelAnimationFrame', function (id) { frameCallbacks.delete(id); });
    define(global, 'requestIdleCallback', function (callback) {
        return setTimeout(function () { callback({ didTimeout: false, timeRemaining: function () { return 0; } }); }, 1);
    });
    define(global, 'cancelIdleCallback', function (id) { clearTimeout(id); });

    // ---- base64 ------------------------------------------------------------------------

    var BASE64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
    define(global, 'btoa', function (text) {
        text = String(text);
        var output = '';
        for (var index = 0; index < text.length; index += 3) {
            var a = text.charCodeAt(index);
            var b = text.charCodeAt(index + 1);
            var c = text.charCodeAt(index + 2);
            if (a > 255 || b > 255 || c > 255)
                throw domError('InvalidCharacterError', 'btoa: the string has characters outside Latin-1');
            var triple = (a << 16) | ((b || 0) << 8) | (c || 0);
            output += BASE64[triple >> 18] + BASE64[(triple >> 12) & 63] + (index + 1 < text.length ? BASE64[(triple >> 6) & 63] : '=') +
                      (index + 2 < text.length ? BASE64[triple & 63] : '=');
        }
        return output;
    });
    define(global, 'atob', function (text) {
        text = String(text).replace(/[\t\n\f\r ]/g, '');
        if (text.length % 4 === 0)
            text = text.replace(/==?$/, '');
        if (text.length % 4 === 1 || /[^A-Za-z0-9+\/]/.test(text))
            throw domError('InvalidCharacterError', 'atob: not valid base64');
        var output = '';
        var buffer = 0;
        var bits = 0;
        for (var index = 0; index < text.length; index++) {
            buffer = (buffer << 6) | BASE64.indexOf(text[index]);
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                output += String.fromCharCode((buffer >> bits) & 255);
            }
        }
        return output;
    });

    // ---- storage -----------------------------------------------------------------------
    //
    // C holds the data (localStorage per origin for the process, sessionStorage per tab and
    // origin); this is the Storage interface over it, with a Proxy so `localStorage.key`
    // and `localStorage.key = value` work like the methods.

    var STORAGE_GET = 0;
    var STORAGE_SET = 1;
    var STORAGE_REMOVE = 2;
    var STORAGE_CLEAR = 3;
    var STORAGE_KEY = 4;
    var STORAGE_LENGTH = 5;
    function makeStorage(area) {
        function origin() { return new URL(native.url()).origin; }
        var methods = {
            getItem: function (key) { return native.storage(area, STORAGE_GET, origin(), String(key), ''); },
            setItem: function (key, value) { native.storage(area, STORAGE_SET, origin(), String(key), String(value)); },
            removeItem: function (key) { native.storage(area, STORAGE_REMOVE, origin(), String(key), ''); },
            clear: function () { native.storage(area, STORAGE_CLEAR, origin(), '', ''); },
            key: function (index) { return native.storage(area, STORAGE_KEY, origin(), String(Number(index) | 0), ''); },
        };
        function keys() {
            var count = native.storage(area, STORAGE_LENGTH, origin(), '', '');
            var list = [];
            for (var index = 0; index < count; index++)
                list.push(native.storage(area, STORAGE_KEY, origin(), String(index), ''));
            return list;
        }
        var target = Object.create(null);
        return new Proxy(target, {
            get: function (unused, property) {
                if (property === 'length')
                    return native.storage(area, STORAGE_LENGTH, origin(), '', '');
                if (Object.prototype.hasOwnProperty.call(methods, property))
                    return methods[property];
                if (typeof property !== 'string')
                    return undefined;
                var value = methods.getItem(property);
                return value === null ? undefined : value;
            },
            set: function (unused, property, value) {
                if (typeof property === 'string')
                    methods.setItem(property, value);
                return true;
            },
            has: function (unused, property) {
                return typeof property === 'string' && (Object.prototype.hasOwnProperty.call(methods, property) || property === 'length' ||
                                                        methods.getItem(property) !== null);
            },
            deleteProperty: function (unused, property) {
                if (typeof property === 'string')
                    methods.removeItem(property);
                return true;
            },
            ownKeys: function () { return keys(); },
            getOwnPropertyDescriptor: function (unused, property) {
                if (typeof property !== 'string')
                    return undefined;
                var value = methods.getItem(property);
                return value === null ? undefined : { value: value, writable: true, enumerable: true, configurable: true };
            },
        });
    }
    lazy(global, 'localStorage', function () { return makeStorage(0); });
    lazy(global, 'sessionStorage', function () { return makeStorage(1); });

    // ---- media and style ---------------------------------------------------------------

    define(global, 'matchMedia', function (query) {
        // matches is always false for now (owner's call, INBOX 19:00): the listeners exist
        // so sites that wire them up do not throw.
        return {
            matches: false, media: String(query), onchange: null,
            addListener: function () {}, removeListener: function () {},
            addEventListener: function () {}, removeEventListener: function () {},
            dispatchEvent: function () { return false; },
        };
    });
    define(global, 'getComputedStyle', function (element) {
        var display = native.display(element);
        return {
            display: display,
            getPropertyValue: function (name) { return String(name).toLowerCase() === 'display' ? display : ''; },
        };
    });

    // ---- console -----------------------------------------------------------------------

    if (global.console) {
        define(global.console, 'clear', function () { native.clearConsole(); });
        ['trace', 'dir', 'table', 'group', 'groupCollapsed'].forEach(function (name) {
            if (!global.console[name])
                define(global.console, name, global.console.log);
        });
        ['groupEnd', 'time', 'timeEnd', 'timeLog', 'count', 'countReset', 'assert', 'profile', 'profileEnd'].forEach(function (name) {
            if (!global.console[name])
                define(global.console, name, function () {});
        });
    }

    // ---- MutationObserver ---------------------------------------------------------------
    //
    // C calls hooks.mutation from the DOM bindings, but only while at least one observer is
    // connected (native.observing tells it), so pages without observers pay nothing.
    // Records are delivered in a microtask, as in browsers.

    var observers = [];
    var deliveryQueued = false;
    function connectedCount() {
        var count = 0;
        for (var index = 0; index < observers.length; index++)
            count += observers[index]._targets.length > 0 ? 1 : 0;
        return count;
    }
    function MutationObserver(callback) {
        if (!(this instanceof MutationObserver))
            throw new TypeError("Constructor MutationObserver requires 'new'");
        if (typeof callback !== 'function')
            throw new TypeError('MutationObserver: callback is not a function');
        this._callback = callback;
        this._targets = [];
        this._records = [];
    }
    define(MutationObserver.prototype, 'observe', function (target, options) {
        options = options || {};
        var attributes = options.attributes;
        if (attributes === undefined && (options.attributeOldValue !== undefined || options.attributeFilter !== undefined))
            attributes = true;
        var characterData = options.characterData;
        if (characterData === undefined && options.characterDataOldValue !== undefined)
            characterData = true;
        if (!options.childList && !attributes && !characterData)
            throw new TypeError("MutationObserver.observe: one of childList, attributes or characterData must be true");
        var entry = {
            target: target, childList: !!options.childList, attributes: !!attributes, characterData: !!characterData,
            subtree: !!options.subtree, attributeOldValue: !!options.attributeOldValue,
            characterDataOldValue: !!options.characterDataOldValue,
            attributeFilter: options.attributeFilter ? Array.from(options.attributeFilter, String) : null,
        };
        this._targets = this._targets.filter(function (existing) { return existing.target !== target; });
        this._targets.push(entry);
        if (observers.indexOf(this) < 0)
            observers.push(this);
        native.observing(connectedCount());
    });
    define(MutationObserver.prototype, 'disconnect', function () {
        this._targets = [];
        this._records = [];
        native.observing(connectedCount());
    });
    define(MutationObserver.prototype, 'takeRecords', function () {
        var records = this._records;
        this._records = [];
        return records;
    });
    function deliverMutations() {
        deliveryQueued = false;
        var pending = observers.slice();
        for (var index = 0; index < pending.length; index++) {
            var observer = pending[index];
            var records = observer._records;
            if (records.length === 0)
                continue;
            observer._records = [];
            try {
                observer._callback.call(observer, records, observer);
            } catch (error) {
                reportError(error);
            }
        }
    }
    function interested(entry, record) {
        if (entry.target !== record.target && !(entry.subtree && entry.target.contains && entry.target.contains(record.target)))
            return false;
        if (record.type === 'childList')
            return entry.childList;
        if (record.type === 'characterData')
            return entry.characterData;
        if (!entry.attributes)
            return false;
        return !entry.attributeFilter || entry.attributeFilter.indexOf(record.attributeName) >= 0;
    }
    function mutation(type, target, name, oldValue, added, removed, previous, next) {
        for (var index = 0; index < observers.length; index++) {
            var observer = observers[index];
            for (var position = 0; position < observer._targets.length; position++) {
                var entry = observer._targets[position];
                if (!interested(entry, { type: type, target: target, attributeName: name }))
                    continue;
                var keepOld = type === 'attributes' ? entry.attributeOldValue : type === 'characterData' ? entry.characterDataOldValue : false;
                observer._records.push({
                    type: type, target: target,
                    addedNodes: added || [], removedNodes: removed || [],
                    previousSibling: previous || null, nextSibling: next || null,
                    attributeName: type === 'attributes' ? name : null, attributeNamespace: null,
                    oldValue: keepOld ? oldValue : null,
                });
                break;
            }
        }
        if (!deliveryQueued) {
            deliveryQueued = true;
            Promise.resolve().then(deliverMutations);
        }
    }
    define(global, 'MutationObserver', MutationObserver);

    // ---- IntersectionObserver (minimal) ---------------------------------------------------
    //
    // isIntersecting from layout against the viewport, checked once per frame; an entry goes
    // out when the answer changes (and once right after observe). Thresholds, root and
    // rootMargin are accepted and ignored: the answer is "any part on screen or not".

    var intersectionObservers = [];
    function IntersectionObserver(callback, options) {
        if (!(this instanceof IntersectionObserver))
            throw new TypeError("Constructor IntersectionObserver requires 'new'");
        if (typeof callback !== 'function')
            throw new TypeError('IntersectionObserver: callback is not a function');
        options = options || {};
        this._callback = callback;
        this._targets = [];
        this.root = options.root || null;
        this.rootMargin = options.rootMargin || '0px 0px 0px 0px';
        this.thresholds = Array.isArray(options.threshold) ? options.threshold.slice() : [options.threshold || 0];
    }
    define(IntersectionObserver.prototype, 'observe', function (target) {
        if (this._targets.some(function (entry) { return entry.target === target; }))
            return;
        this._targets.push({ target: target, last: null });
        if (intersectionObservers.indexOf(this) < 0)
            intersectionObservers.push(this);
        native.request(REQUEST_FRAME, undefined, 0, 0);
    });
    define(IntersectionObserver.prototype, 'unobserve', function (target) {
        this._targets = this._targets.filter(function (entry) { return entry.target !== target; });
    });
    define(IntersectionObserver.prototype, 'disconnect', function () {
        this._targets = [];
        var self = this;
        intersectionObservers = intersectionObservers.filter(function (observer) { return observer !== self; });
    });
    define(IntersectionObserver.prototype, 'takeRecords', function () { return []; });
    function checkIntersections(timestamp) {
        var viewport = native.viewport();
        var top = viewport[3];
        var bottom = top + viewport[1];
        for (var index = 0; index < intersectionObservers.length; index++) {
            var observer = intersectionObservers[index];
            var entries = [];
            for (var position = 0; position < observer._targets.length; position++) {
                var entry = observer._targets[position];
                var box = native.box(entry.target);
                var intersecting = !!box && box[1] < bottom && box[1] + box[3] > top && box[3] >= 0;
                if (entry.last === intersecting)
                    continue;
                entry.last = intersecting;
                var rectangle = box ? { x: box[0], y: box[1] - top, left: box[0], top: box[1] - top, width: box[2], height: box[3],
                                        right: box[0] + box[2], bottom: box[1] - top + box[3] }
                                    : { x: 0, y: 0, left: 0, top: 0, width: 0, height: 0, right: 0, bottom: 0 };
                entries.push({
                    target: entry.target, isIntersecting: intersecting, intersectionRatio: intersecting ? 1 : 0, time: timestamp,
                    boundingClientRect: rectangle, intersectionRect: intersecting ? rectangle : { x: 0, y: 0, width: 0, height: 0, top: 0, left: 0, right: 0, bottom: 0 },
                    rootBounds: { x: 0, y: 0, left: 0, top: 0, width: viewport[0], height: viewport[1], right: viewport[0], bottom: viewport[1] },
                });
            }
            if (entries.length) {
                try {
                    observer._callback.call(observer, entries, observer);
                } catch (error) {
                    reportError(error);
                }
            }
        }
    }
    define(global, 'IntersectionObserver', IntersectionObserver);

    // ---- DOM odds and ends -----------------------------------------------------------------

    // Cookies are not kept at all (yet): reading gives "", writing is dropped, so the many
    // `document.cookie.split(';')` readers get nothing instead of a TypeError.
    if (global.document) {
        Object.defineProperty(global.document, 'cookie', { get: function () { return ''; }, set: function () {}, configurable: true });
    }

    // Constructors for instanceof checks: their prototype is the real wrapper prototype.
    // There is one element prototype, so HTMLElement and Element are the same set here.
    function illegalConstructor(name, prototype) {
        var constructor = function () { throw new TypeError('Illegal constructor'); };
        Object.defineProperty(constructor, 'name', { value: name });
        constructor.prototype = prototype;
        define(global, name, constructor);
    }
    if (global.document) {
        var elementPrototype = Object.getPrototypeOf(global.document.createElement('div'));
        var nodePrototype = Object.getPrototypeOf(elementPrototype);
        illegalConstructor('Node', nodePrototype);
        illegalConstructor('Element', elementPrototype);
        illegalConstructor('HTMLElement', elementPrototype);
        illegalConstructor('Text', Object.getPrototypeOf(global.document.createTextNode('')));
        illegalConstructor('Document', Object.getPrototypeOf(global.document));
        illegalConstructor('HTMLDocument', Object.getPrototypeOf(global.document));
        // Geometry from layout (CSS px). Each call lays the page out once: see native_box.
        define(elementPrototype, 'getBoundingClientRect', function () {
            var box = native.box(this);
            var viewport = native.viewport();
            var x = box ? box[0] - viewport[2] : 0;
            var y = box ? box[1] - viewport[3] : 0;
            var width = box ? box[2] : 0;
            var height = box ? box[3] : 0;
            return { x: x, y: y, left: x, top: y, width: width, height: height, right: x + width, bottom: y + height,
                     toJSON: function () { return { x: x, y: y, width: width, height: height }; } };
        });
        ['offsetLeft', 'offsetTop', 'offsetWidth', 'offsetHeight'].forEach(function (name, index) {
            Object.defineProperty(elementPrototype, name, {
                get: function () {
                    var box = native.box(this);
                    return box ? box[index] : 0;
                },
                configurable: true,
            });
        });
        Object.defineProperty(elementPrototype, 'clientWidth', { get: function () { var box = native.box(this); return box ? box[2] : 0; }, configurable: true });
        Object.defineProperty(elementPrototype, 'clientHeight', { get: function () { var box = native.box(this); return box ? box[3] : 0; }, configurable: true });
    }

    // ---- what C calls back ----------------------------------------------------------------

    return {
        mutation: mutation,
        // One frame: animation callbacks, then intersection checks. Returns whether another
        // frame is wanted (callbacks added meanwhile).
        frame: function (timestamp) {
            var due = frameCallbacks;
            frameCallbacks = new Map();
            due.forEach(function (callback) {
                try {
                    callback(timestamp);
                } catch (error) {
                    reportError(error);
                }
            });
            if (intersectionObservers.length)
                checkIntersections(timestamp);
            return frameCallbacks.size > 0;
        },
    };
})
