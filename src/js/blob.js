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

    // UTF-8 only (labels utf-8/utf8/unicode-1-1-utf-8); anything else is a RangeError, as
    // for an unknown label in a browser.
    function TextDecoder(label, options) {
        if (!(this instanceof TextDecoder))
            throw new TypeError("Failed to construct 'TextDecoder': Please use the 'new' operator");
        label = label === undefined ? 'utf-8' : String(label).trim().toLowerCase();
        if (label !== 'utf-8' && label !== 'utf8' && label !== 'unicode-1-1-utf-8')
            throw new RangeError("Failed to construct 'TextDecoder': The encoding label provided ('" + label + "') is invalid.");
        this.encoding = 'utf-8';
        this.fatal = !!(options && options.fatal);
        this.ignoreBOM = !!(options && options.ignoreBOM);
    }
    TextDecoder.prototype.decode = function (input) {
        if (input === undefined)
            return '';
        var bytes = input instanceof ArrayBuffer ? new Uint8Array(input) : new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
        var text = decode(bytes);
        return !this.ignoreBOM && text.charCodeAt(0) === 0xFEFF ? text.slice(1) : text;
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
