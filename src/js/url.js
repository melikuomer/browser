// URL and URLSearchParams (WHATWG parsing for http(s); other schemes kept opaque), split out
// of prelude.js so pages that never touch a URL do not pay for reading this bytecode
// (measured: PROGRESS.md "Milestone 5.2"). Called once per page on first use with
// (native, shared); returns its exports.
(function (native, shared) {
    'use strict';
    var define = shared.define;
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
    // A blob: URL's origin is its path's when that is an http(s) URL (URL Standard): what a
    // worker started from a page's object URL reports as location.origin (#83).
    urlAccessor('origin', function (record) {
        if (record.protocol === 'blob:') {
            var inner = parseUrl(record.pathname, null);
            return inner && (inner.protocol === 'http:' || inner.protocol === 'https:') ? inner.protocol + '//' + inner.hostname + (inner.port ? ':' + inner.port : '')
                                                                                      : 'null';
        }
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



    return { URL: URL, URLSearchParams: URLSearchParams, parseUrl: parseUrl, serialize: serialize };
})
