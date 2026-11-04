// Blob, File, TextEncoder and TextDecoder, read into a page the first time it names one
// of them (native.module). Called with (native, shared); returns the four constructors and
// the object-URL registry URL.createObjectURL uses.
//
// A Blob is its bytes (a Uint8Array, built once from the parts). Object URLs are
// "blob:<origin>/<uuid>" names in a page-lifetime map; nothing here loads them (fetch and
// <a download> do not resolve blob: URLs yet), they only have to exist and be revocable.
(function (native, shared) {
    'use strict';
    function encodeUtf8(text) {
        text = String(text);
        var bytes = [];
        for (var index = 0; index < text.length; index++) {
            var code = text.charCodeAt(index);
            if (code >= 0xD800 && code <= 0xDBFF && index + 1 < text.length) {
                var next = text.charCodeAt(index + 1);
                if (next >= 0xDC00 && next <= 0xDFFF) {
                    code = 0x10000 + ((code - 0xD800) << 10) + (next - 0xDC00);
                    index++;
                }
            }
            if (code >= 0xD800 && code <= 0xDFFF)
                code = 0xFFFD;  // a lone surrogate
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
        return new Uint8Array(bytes);
    }
    function bytesOf(part) {
        if (part instanceof Blob)
            return part._bytes;
        if (part instanceof ArrayBuffer)
            return new Uint8Array(part.slice(0));
        if (ArrayBuffer.isView(part))
            return new Uint8Array(part.buffer.slice(part.byteOffset, part.byteOffset + part.byteLength));
        return encodeUtf8(part);
    }

    function Blob(parts, options) {
        if (!(this instanceof Blob))
            throw new TypeError("Failed to construct 'Blob': Please use the 'new' operator");
        var pieces = Array.prototype.map.call(parts || [], bytesOf);
        var total = pieces.reduce(function (sum, piece) { return sum + piece.length; }, 0);
        var bytes = new Uint8Array(total);
        var offset = 0;
        pieces.forEach(function (piece) {
            bytes.set(piece, offset);
            offset += piece.length;
        });
        Object.defineProperty(this, '_bytes', { value: bytes });
        Object.defineProperty(this, 'type', { value: options && options.type ? String(options.type).toLowerCase() : '', enumerable: true });
    }
    Object.defineProperty(Blob.prototype, 'size', { get: function () { return this._bytes.length; }, configurable: true });
    // native.decodeUtf8 reads an ArrayBuffer, whole.
    function decode(bytes) {
        return native.decodeUtf8(bytes.byteOffset === 0 && bytes.byteLength === bytes.buffer.byteLength ? bytes.buffer : bytes.slice().buffer);
    }
    Blob.prototype.text = function () { return Promise.resolve(decode(this._bytes)); };
    Blob.prototype.arrayBuffer = function () { return Promise.resolve(this._bytes.slice().buffer); };
    Blob.prototype.bytes = function () { return Promise.resolve(this._bytes.slice()); };
    Blob.prototype.slice = function (start, end, type) {
        var size = this._bytes.length;
        var from = start === undefined ? 0 : start < 0 ? Math.max(size + start, 0) : Math.min(start, size);
        var to = end === undefined ? size : end < 0 ? Math.max(size + end, 0) : Math.min(end, size);
        return new Blob([this._bytes.subarray(from, Math.max(from, to))], { type: type === undefined ? '' : type });
    };

    function File(parts, name, options) {
        if (!(this instanceof File))
            throw new TypeError("Failed to construct 'File': Please use the 'new' operator");
        Blob.call(this, parts, options);
        Object.defineProperty(this, 'name', { value: String(name), enumerable: true });
        Object.defineProperty(this, 'lastModified', { value: options && options.lastModified !== undefined ? Number(options.lastModified) : Date.now(), enumerable: true });
    }
    File.prototype = Object.create(Blob.prototype, { constructor: { value: File, writable: true, configurable: true } });

    function TextEncoder() {
        if (!(this instanceof TextEncoder))
            throw new TypeError("Failed to construct 'TextEncoder': Please use the 'new' operator");
    }
    TextEncoder.prototype.encoding = 'utf-8';
    TextEncoder.prototype.encode = function (text) { return encodeUtf8(text === undefined ? '' : text); };
    TextEncoder.prototype.encodeInto = function (text, destination) {
        var bytes = encodeUtf8(text);
        var written = Math.min(bytes.length, destination.length);
        destination.set(bytes.subarray(0, written));
        return { read: String(text).length, written: written };
    };

    // UTF-8, UTF-16 and windows-1252 (the Encoding standard's labels for them); any other label
    // is a RangeError, as for an unknown label in a browser (the other legacy encodings are
    // decoded in C for documents, but not offered to script). windows-1252 is here because
    // iso-8859-1, latin1 and ascii are its labels and scripts ask for them by those names
    // (#169: Turnstile's widget). decode(bytes,
    // {stream: true}) keeps an unfinished sequence at the end for the next call: pages decode
    // fetch bodies piece by piece (#75, Kagi's search stream), and a character split across two
    // pieces must come out whole.
    var encodingLabels = {
        'utf-8': 'utf-8', 'utf8': 'utf-8', 'unicode-1-1-utf-8': 'utf-8', 'unicode11utf8': 'utf-8', 'unicode20utf8': 'utf-8',
        'x-unicode20utf8': 'utf-8',
        'utf-16le': 'utf-16le', 'utf-16': 'utf-16le', 'ucs-2': 'utf-16le', 'unicode': 'utf-16le', 'csunicode': 'utf-16le',
        'iso-10646-ucs-2': 'utf-16le', 'unicodefeff': 'utf-16le',
        'utf-16be': 'utf-16be', 'unicodefffe': 'utf-16be',
        'windows-1252': 'windows-1252', 'ansi_x3.4-1968': 'windows-1252', 'ascii': 'windows-1252', 'cp1252': 'windows-1252',
        'cp819': 'windows-1252', 'csisolatin1': 'windows-1252', 'ibm819': 'windows-1252', 'iso-8859-1': 'windows-1252',
        'iso-ir-100': 'windows-1252', 'iso8859-1': 'windows-1252', 'iso88591': 'windows-1252', 'iso_8859-1': 'windows-1252',
        'iso_8859-1:1987': 'windows-1252', 'l1': 'windows-1252', 'latin1': 'windows-1252', 'us-ascii': 'windows-1252',
        'x-cp1252': 'windows-1252'
    };
    // windows-1252 bytes 0x80-0x9F (the Encoding standard's index); the rest are Latin-1. The
    // five unassigned bytes decode to the C1 code point of the same value.
    var windows1252High = [
        0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178
    ];
    function TextDecoder(label, options) {
        if (!(this instanceof TextDecoder))
            throw new TypeError("Failed to construct 'TextDecoder': Please use the 'new' operator");
        label = label === undefined ? 'utf-8' : String(label).replace(/^[\t\n\f\r ]+|[\t\n\f\r ]+$/g, '').toLowerCase();
        if (!Object.prototype.hasOwnProperty.call(encodingLabels, label))
            throw new RangeError("Failed to construct 'TextDecoder': The encoding label provided ('" + label + "') is invalid.");
        this.encoding = encodingLabels[label];
        this.fatal = !!(options && options.fatal);
        this.ignoreBOM = !!(options && options.ignoreBOM);
        Object.defineProperty(this, '_pending', { value: null, writable: true });
        Object.defineProperty(this, '_started', { value: false, writable: true });
    }
    // How much of bytes decodes now: all of it, less an unfinished sequence at the end that
    // could still become valid (one that cannot is an error now, and decodes as one).
    function completeLength(bytes) {
        var length = bytes.length;
        var start = length - 1;
        while (start >= 0 && length - start <= 3 && (bytes[start] & 0xC0) === 0x80)
            start--;
        if (start < 0)
            return length;
        var lead = bytes[start];
        var need = lead >= 0xC2 && lead <= 0xDF ? 2 : lead >= 0xE0 && lead <= 0xEF ? 3 : lead >= 0xF0 && lead <= 0xF4 ? 4 : 0;
        if (need === 0 || length - start >= need)
            return length;
        if (length - start >= 2) {
            var second = bytes[start + 1];
            var lower = lead === 0xE0 ? 0xA0 : lead === 0xF0 ? 0x90 : 0x80;
            var upper = lead === 0xED ? 0x9F : lead === 0xF4 ? 0x8F : 0xBF;
            if (second < lower || second > upper)
                return length;
        }
        return start;
    }
    // The Encoding standard's UTF-8 decoder finds no error (fatal mode only: a JS walk).
    function validUtf8(bytes) {
        var index = 0;
        while (index < bytes.length) {
            var lead = bytes[index];
            if (lead < 0x80) {
                index++;
                continue;
            }
            var need = 0;
            var lower = 0x80;
            var upper = 0xBF;
            if (lead >= 0xC2 && lead <= 0xDF) {
                need = 1;
            } else if (lead >= 0xE0 && lead <= 0xEF) {
                need = 2;
                lower = lead === 0xE0 ? 0xA0 : 0x80;
                upper = lead === 0xED ? 0x9F : 0xBF;
            } else if (lead >= 0xF0 && lead <= 0xF4) {
                need = 3;
                lower = lead === 0xF0 ? 0x90 : 0x80;
                upper = lead === 0xF4 ? 0x8F : 0xBF;
            } else {
                return false;
            }
            if (index + need >= bytes.length)
                return false;
            if (bytes[index + 1] < lower || bytes[index + 1] > upper)
                return false;
            for (var follow = 2; follow <= need; follow++) {
                if ((bytes[index + follow] & 0xC0) !== 0x80)
                    return false;
            }
            index += need + 1;
        }
        return true;
    }
    // UTF-16 code units to text, lone surrogates as U+FFFD (fatal: null). The caller has
    // already held back an odd byte and a lead surrogate that may still find its trail.
    function utf16Text(bytes, end, bigEndian, fatal) {
        var units = [];
        var text = '';
        for (var index = 0; index + 1 < end; index += 2) {
            var unit = bigEndian ? (bytes[index] << 8) | bytes[index + 1] : bytes[index] | (bytes[index + 1] << 8);
            if (unit >= 0xD800 && unit <= 0xDBFF) {
                var next = index + 3 < end ? (bigEndian ? (bytes[index + 2] << 8) | bytes[index + 3] : bytes[index + 2] | (bytes[index + 3] << 8)) : -1;
                if (next >= 0xDC00 && next <= 0xDFFF) {
                    units.push(unit, next);
                    index += 2;
                } else {
                    if (fatal)
                        return null;
                    units.push(0xFFFD);
                }
            } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
                if (fatal)
                    return null;
                units.push(0xFFFD);
            } else {
                units.push(unit);
            }
            if (units.length >= 8192) {
                text += String.fromCharCode.apply(null, units);
                units = [];
            }
        }
        return text + String.fromCharCode.apply(null, units);
    }
    function utf16CompleteLength(bytes, bigEndian) {
        var end = bytes.length - (bytes.length % 2);
        if (end >= 2) {
            var last = bigEndian ? (bytes[end - 2] << 8) | bytes[end - 1] : bytes[end - 2] | (bytes[end - 1] << 8);
            if (last >= 0xD800 && last <= 0xDBFF)
                end -= 2;
        }
        return end;
    }
    var noBytes = new Uint8Array(0);
    TextDecoder.prototype.decode = function (input, options) {
        if (options !== undefined && options !== null && typeof options !== 'object' && typeof options !== 'function')
            throw new TypeError("Failed to execute 'decode' on 'TextDecoder': The provided value is not of type 'TextDecodeOptions'.");
        var stream = !!(options && options.stream);
        var bytes;
        if (input === undefined)
            bytes = noBytes;
        else if (input instanceof ArrayBuffer || (typeof SharedArrayBuffer !== 'undefined' && input instanceof SharedArrayBuffer))
            bytes = new Uint8Array(input);
        else if (ArrayBuffer.isView(input))
            bytes = new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
        else
            throw new TypeError("Failed to execute 'decode' on 'TextDecoder': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");
        if (this._pending !== null) {
            var joined = new Uint8Array(this._pending.length + bytes.length);
            joined.set(this._pending, 0);
            joined.set(bytes, this._pending.length);
            bytes = joined;
            this._pending = null;
        }
        var text;
        if (this.encoding === 'windows-1252') {
            // Single bytes: nothing is ever pending and nothing is ever invalid.
            var units = [];
            text = '';
            for (var index = 0; index < bytes.length; index++) {
                var byte = bytes[index];
                units.push(byte >= 0x80 && byte <= 0x9F ? windows1252High[byte - 0x80] : byte);
                if (units.length >= 8192) {
                    text += String.fromCharCode.apply(null, units);
                    units = [];
                }
            }
            text += String.fromCharCode.apply(null, units);
        } else if (this.encoding === 'utf-8') {
            var end = stream ? completeLength(bytes) : bytes.length;
            if (end < bytes.length)
                this._pending = bytes.slice(end);
            var part = end === bytes.length ? bytes : bytes.subarray(0, end);
            if (this.fatal && !validUtf8(part)) {
                this._pending = null;
                this._started = false;
                throw new TypeError("Failed to execute 'decode' on 'TextDecoder': The encoded data was not valid.");
            }
            text = part.length > 0 ? decode(part) : '';
        } else {
            var bigEndian = this.encoding === 'utf-16be';
            var unitsEnd = stream ? utf16CompleteLength(bytes, bigEndian) : bytes.length;
            if (unitsEnd < bytes.length && stream)
                this._pending = bytes.slice(unitsEnd);
            text = utf16Text(bytes, unitsEnd, bigEndian, this.fatal);
            // At the end of the stream, a byte left over is an error (U+FFFD).
            if (text !== null && !stream && unitsEnd % 2 === 1)
                text = this.fatal ? null : text + '\uFFFD';
            if (text === null) {
                this._pending = null;
                this._started = false;
                throw new TypeError("Failed to execute 'decode' on 'TextDecoder': The encoded data was not valid.");
            }
        }
        if (!this._started && text.length > 0) {
            this._started = true;
            if (!this.ignoreBOM && text.charCodeAt(0) === 0xFEFF)
                text = text.slice(1);
        }
        if (!stream) {
            this._started = false;
            this._pending = null;
        }
        return text;
    };

    var objectUrls = new Map();
    var counter = 0;
    function createObjectURL(blob) {
        if (!(blob instanceof Blob))
            throw new TypeError("Failed to execute 'createObjectURL' on 'URL': parameter 1 is not of type 'Blob'.");
        counter++;
        var hex = (counter.toString(16) + Math.floor(Math.random() * 0xFFFFFFFF).toString(16) + '000000000000').slice(0, 12);
        var url = 'blob:' + shared.origin() + '/00000000-0000-4000-8000-' + hex;
        objectUrls.set(url, blob);
        return url;
    }
    function revokeObjectURL(url) { objectUrls.delete(String(url)); }

    function objectUrlBlob(url) { return objectUrls.get(String(url)) || null; }

    return { Blob: Blob, File: File, TextEncoder: TextEncoder, TextDecoder: TextDecoder,
             createObjectURL: createObjectURL, revokeObjectURL: revokeObjectURL, objectUrlBlob: objectUrlBlob };
})
