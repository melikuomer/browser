// crypto.subtle (#148): the Web Cryptography API's SubtleCrypto and CryptoKey over the C
// primitives in src/c/webcrypto.c. Loaded on the first read of crypto.subtle, in pages and in
// workers; called with (native, shared) and returns { SubtleCrypto, CryptoKey, subtle }.
//
// Algorithms: SHA-1/256/384/512 (digest), HMAC (sign, verify, generateKey, importKey and
// exportKey as raw or jwk), AES-GCM (encrypt, decrypt, wrapKey, unwrapKey; keys as raw or jwk),
// ECDH on P-256 (generateKey, deriveBits, deriveKey; public keys as raw, spki or jwk, private
// keys as jwk). Anything else is what the standard says an unrecognized algorithm is: a
// NotSupportedError. Not here: RSA, ECDSA, Ed25519/X25519, AES-CBC/CTR/KW, PBKDF2, HKDF, and
// pkcs8 key import/export.
//
// Each promise settles from a task, not from inside the call, as the standard's "queue a global
// task on the crypto task source" does; the work itself runs synchronously before that task is
// queued, since the inputs are page-sized and C does them in microseconds (not measured per
// algorithm; AES-GCM's GHASH here is bit-serial, see webcrypto.c).
(function (native, shared) {
    'use strict';
    var domError = shared.domError;
    var KEY = new WeakMap();  // CryptoKey -> { type, extractable, algorithm, usages, material, ... }

    function illegal(name) {
        var constructor = function () { throw new TypeError('Illegal constructor'); };
        Object.defineProperty(constructor, 'name', { value: name });
        return constructor;
    }

    // ---- bytes ----------------------------------------------------------------------------------

    // "Get a copy of the bytes held by the buffer source".
    function bytesOf(value, what) {
        if (value instanceof ArrayBuffer)
            return new Uint8Array(value.slice(0));
        if (ArrayBuffer.isView(value))
            return new Uint8Array(value.buffer.slice(value.byteOffset, value.byteOffset + value.byteLength));
        throw new TypeError(what + ' is not of type (ArrayBuffer or ArrayBufferView)');
    }
    // base64url (RFC 4648 section 5, no padding) and UTF-8, here rather than borrowed from the
    // realm's btoa/TextEncoder, which a page may have replaced.
    var ALPHABET = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_';
    function base64url(bytes) {
        var text = '';
        for (var index = 0; index < bytes.length; index += 3) {
            var chunk = bytes[index] << 16 | (index + 1 < bytes.length ? bytes[index + 1] << 8 : 0) | (index + 2 < bytes.length ? bytes[index + 2] : 0);
            text += ALPHABET[chunk >> 18 & 63] + ALPHABET[chunk >> 12 & 63];
            if (index + 1 < bytes.length)
                text += ALPHABET[chunk >> 6 & 63];
            if (index + 2 < bytes.length)
                text += ALPHABET[chunk & 63];
        }
        return text;
    }
    function fromBase64url(text) {
        if (typeof text !== 'string' || !/^[A-Za-z0-9_-]*$/.test(text) || text.length % 4 === 1)
            throw domError('DataError', 'The JWK member is not valid base64url');
        var bytes = new Uint8Array(Math.floor(text.length * 3 / 4));
        var bits = 0;
        var count = 0;
        var at = 0;
        for (var index = 0; index < text.length; index++) {
            bits = bits << 6 | ALPHABET.indexOf(text[index]);
            count += 6;
            if (count >= 8) {
                count -= 8;
                bytes[at++] = bits >> count & 255;
            }
        }
        return bytes;
    }
    function utf8(text) {
        var out = [];
        for (var index = 0; index < text.length; index++) {
            var code = text.codePointAt(index);
            if (code > 0xffff)
                index++;
            if (code < 0x80) {
                out.push(code);
            } else if (code < 0x800) {
                out.push(0xc0 | code >> 6, 0x80 | code & 63);
            } else if (code < 0x10000) {
                out.push(0xe0 | code >> 12, 0x80 | code >> 6 & 63, 0x80 | code & 63);
            } else {
                out.push(0xf0 | code >> 18, 0x80 | code >> 12 & 63, 0x80 | code >> 6 & 63, 0x80 | code & 63);
            }
        }
        return new Uint8Array(out);
    }
    function utf8Decode(bytes) {
        var text = '';
        for (var index = 0; index < bytes.length; index++)
            text += '%' + (bytes[index] < 16 ? '0' : '') + bytes[index].toString(16);
        return decodeURIComponent(text);
    }
    function concat(a, b) {
        var joined = new Uint8Array(a.length + b.length);
        joined.set(a, 0);
        joined.set(b, a.length);
        return joined;
    }

    // ---- algorithm normalization ------------------------------------------------------------------

    var HASHES = { 'SHA-1': [0, 512], 'SHA-256': [1, 512], 'SHA-384': [2, 1024], 'SHA-512': [3, 1024] };  // [native index, block bits]
    var NAMES = ['SHA-1', 'SHA-256', 'SHA-384', 'SHA-512', 'HMAC', 'AES-GCM', 'ECDH'];
    // Which operations each algorithm registers, in the standard's terms.
    var OPERATIONS = {
        'SHA-1': { digest: 1 }, 'SHA-256': { digest: 1 }, 'SHA-384': { digest: 1 }, 'SHA-512': { digest: 1 },
        'HMAC': { sign: 1, verify: 1, generateKey: 1, importKey: 1, exportKey: 1, 'get key length': 1 },
        'AES-GCM': { encrypt: 1, decrypt: 1, generateKey: 1, importKey: 1, exportKey: 1, 'get key length': 1, wrapKey: 1, unwrapKey: 1 },
        'ECDH': { generateKey: 1, importKey: 1, exportKey: 1, deriveBits: 1 },
    };

    function canonicalName(name) {
        var upper = String(name).toUpperCase();
        for (var index = 0; index < NAMES.length; index++) {
            if (NAMES[index].toUpperCase() === upper)
                return NAMES[index];
        }
        return null;
    }

    // "Normalize an algorithm": a string is { name }, a dictionary needs a name; the dictionary
    // members each operation reads are converted here, so a bad one rejects before any work.
    function normalize(algorithm, operation) {
        if (typeof algorithm === 'string')
            return normalize({ name: algorithm }, operation);
        if (algorithm === null || typeof algorithm !== 'object')
            throw new TypeError('Algorithm: an object or a string is required');
        if (algorithm.name === undefined)
            throw new TypeError("Algorithm: the required member 'name' is missing");
        var name = canonicalName(algorithm.name);
        if (name === null || !OPERATIONS[name][operation])
            throw domError('NotSupportedError', 'Algorithm: Unrecognized name');
        var result = { name: name };
        if (name === 'HMAC' && (operation === 'importKey' || operation === 'generateKey' || operation === 'get key length')) {
            if (algorithm.hash === undefined)
                throw new TypeError("HmacImportParams: the required member 'hash' is missing");
            result.hash = normalize(algorithm.hash, 'digest');
            if (algorithm.length !== undefined)
                result.length = unsignedLong(algorithm.length);
        }
        if (name === 'AES-GCM' && (operation === 'generateKey' || operation === 'get key length')) {
            if (algorithm.length === undefined)
                throw new TypeError("AesKeyGenParams: the required member 'length' is missing");
            result.length = unsignedShort(algorithm.length);
        }
        if (name === 'AES-GCM' && (operation === 'encrypt' || operation === 'decrypt' || operation === 'wrapKey' || operation === 'unwrapKey')) {
            if (algorithm.iv === undefined)
                throw new TypeError("AesGcmParams: the required member 'iv' is missing");
            result.iv = bytesOf(algorithm.iv, 'iv');
            if (algorithm.additionalData !== undefined)
                result.additionalData = bytesOf(algorithm.additionalData, 'additionalData');
            if (algorithm.tagLength !== undefined)
                result.tagLength = octet(algorithm.tagLength);
        }
        if (name === 'ECDH' && (operation === 'generateKey' || operation === 'importKey')) {
            if (algorithm.namedCurve === undefined)
                throw new TypeError("EcKeyImportParams: the required member 'namedCurve' is missing");
            result.namedCurve = String(algorithm.namedCurve);
        }
        if (name === 'ECDH' && operation === 'deriveBits') {
            if (algorithm['public'] === undefined)
                throw new TypeError("EcdhKeyDeriveParams: the required member 'public' is missing");
            if (!KEY.has(algorithm['public']))
                throw new TypeError("EcdhKeyDeriveParams: 'public' is not a CryptoKey");
            result['public'] = algorithm['public'];
        }
        return result;
    }
    function unsignedLong(value) {
        var number = Number(value);
        if (!isFinite(number))
            return 0;
        return (Math.trunc(number) % 4294967296 + 4294967296) % 4294967296;
    }
    function unsignedShort(value) {
        return unsignedLong(value) % 65536;
    }
    function octet(value) {
        return unsignedLong(value) % 256;
    }

    // ---- CryptoKey --------------------------------------------------------------------------------

    var CryptoKey = illegal('CryptoKey');
    var KEY_USAGES = ['encrypt', 'decrypt', 'sign', 'verify', 'deriveKey', 'deriveBits', 'wrapKey', 'unwrapKey'];
    function slots(key) {
        var record = KEY.get(key);
        if (!record)
            throw new TypeError('Illegal invocation');
        return record;
    }
    ['type', 'extractable', 'algorithm', 'usages'].forEach(function (name) {
        Object.defineProperty(CryptoKey.prototype, name, {
            get: function () {
                var record = slots(this);
                // algorithm and usages are the same object each time ([SameObject]-like caching,
                // as the standard's "cached" internal slots say).
                if (name === 'algorithm') {
                    if (!record.cachedAlgorithm)
                        record.cachedAlgorithm = JSON.parse(JSON.stringify(record.algorithm));
                    return record.cachedAlgorithm;
                }
                if (name === 'usages') {
                    if (!record.cachedUsages)
                        record.cachedUsages = record.usages.slice();
                    return record.cachedUsages;
                }
                return record[name];
            },
            enumerable: true, configurable: true
        });
    });
    Object.defineProperty(CryptoKey.prototype, Symbol.toStringTag, { value: 'CryptoKey', configurable: true });

    function makeKey(type, extractable, algorithm, usages, material) {
        var key = Object.create(CryptoKey.prototype);
        // Usages are kept in the standard's order, without repeats.
        var ordered = KEY_USAGES.filter(function (usage) { return usages.indexOf(usage) >= 0; });
        KEY.set(key, { type: type, extractable: extractable, algorithm: algorithm, usages: ordered, material: material });
        return key;
    }
    function checkUsages(usages, allowed) {
        for (var index = 0; index < usages.length; index++) {
            if (allowed.indexOf(usages[index]) < 0)
                throw domError('SyntaxError', "Cannot create a key using the specified key usages.");
        }
    }
    function usageList(value) {
        if (value === null || typeof value !== 'object' || typeof value[Symbol.iterator] !== 'function')
            throw new TypeError('keyUsages: a sequence is required');
        var list = [];
        for (var usage of value) {
            usage = String(usage);
            if (KEY_USAGES.indexOf(usage) < 0)
                throw new TypeError("keyUsages: '" + usage + "' is not a valid KeyUsage");
            list.push(usage);
        }
        return list;
    }

    // ---- the algorithms ---------------------------------------------------------------------------

    var P256_SPKI_PREFIX = [0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a, 0x86,
                            0x48, 0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00];

    function hmacLength(algorithm, bytes) {
        var bits = bytes.length * 8;
        if (algorithm.length === undefined)
            return bits;
        if (algorithm.length > bits || algorithm.length <= bits - 8)
            throw domError('DataError', 'The HMAC key length does not match the key data');
        return algorithm.length;
    }
    function jwkHashName(algorithmName, hashName) {
        var suffix = hashName === 'SHA-1' ? '1' : hashName.slice(4);
        return algorithmName === 'HMAC' ? 'HS' + suffix : null;
    }
    function checkJwk(jwk, kty, use, usages, extractable, alg) {
        if (jwk === null || typeof jwk !== 'object')
            throw new TypeError('keyData: a JsonWebKey dictionary is required');
        if (jwk.kty !== kty)
            throw domError('DataError', "The JWK 'kty' member was not '" + kty + "'");
        if (alg && jwk.alg !== undefined && jwk.alg !== alg)
            throw domError('DataError', "The JWK 'alg' member was not '" + alg + "'");
        if (usages.length > 0 && jwk.use !== undefined && jwk.use !== use)
            throw domError('DataError', "The JWK 'use' member was inconsistent with the requested usages");
        if (jwk.key_ops !== undefined) {
            if (!Array.isArray(jwk.key_ops))
                throw domError('DataError', "The JWK 'key_ops' member is not a list");
            for (var index = 0; index < usages.length; index++) {
                if (jwk.key_ops.indexOf(usages[index]) < 0)
                    throw domError('DataError', "The JWK 'key_ops' member was inconsistent with the requested usages");
            }
        }
        if (jwk.ext === false && extractable)
            throw domError('DataError', "The JWK 'ext' member was false and the key was asked to be extractable");
    }

    function importKey(format, keyData, algorithm, extractable, usages) {
        var name = algorithm.name;
        var bytes = null;
        if (format === 'raw' || format === 'spki' || format === 'pkcs8')
            bytes = bytesOf(keyData, 'keyData');
        else if (format !== 'jwk')
            throw new TypeError("The provided value '" + format + "' is not a valid enum value of type KeyFormat.");
        if (name === 'HMAC') {
            checkUsages(usages, ['sign', 'verify']);
            if (format === 'jwk') {
                checkJwk(keyData, 'oct', 'sig', usages, extractable, jwkHashName('HMAC', algorithm.hash.name));
                bytes = fromBase64url(keyData.k);
            } else if (format !== 'raw') {
                throw domError('NotSupportedError', 'HMAC keys import as raw or jwk');
            }
            if (bytes.length === 0)
                throw domError('DataError', 'The HMAC key is empty');
            var length = hmacLength(algorithm, bytes);
            var key = makeKey('secret', extractable, { name: 'HMAC', hash: { name: algorithm.hash.name }, length: length }, usages, bytes);
            if (usages.length === 0)
                throw domError('SyntaxError', 'Usages cannot be empty when creating a key.');
            return key;
        }
        if (name === 'AES-GCM') {
            checkUsages(usages, ['encrypt', 'decrypt', 'wrapKey', 'unwrapKey']);
            if (format === 'jwk') {
                checkJwk(keyData, 'oct', 'enc', usages, extractable, null);
                bytes = fromBase64url(keyData.k);
                var expected = { 16: 'A128GCM', 24: 'A192GCM', 32: 'A256GCM' }[bytes.length];
                if (expected && keyData.alg !== undefined && keyData.alg !== expected)
                    throw domError('DataError', "The JWK 'alg' member was not '" + expected + "'");
            } else if (format !== 'raw') {
                throw domError('NotSupportedError', 'AES-GCM keys import as raw or jwk');
            }
            if (bytes.length !== 16 && bytes.length !== 24 && bytes.length !== 32)
                throw domError('DataError', 'AES key data must be 128, 192 or 256 bits');
            if (usages.length === 0)
                throw domError('SyntaxError', 'Usages cannot be empty when creating a key.');
            return makeKey('secret', extractable, { name: 'AES-GCM', length: bytes.length * 8 }, usages, bytes);
        }
        // ECDH
        if (algorithm.namedCurve !== 'P-256')
            throw domError('NotSupportedError', 'ECDH supports the P-256 curve only');
        var curve = { name: 'ECDH', namedCurve: 'P-256' };
        if (format === 'raw' || format === 'spki') {
            checkUsages(usages, []);
            var point = bytes;
            if (format === 'spki') {
                var prefixMatches = bytes.length === 91;
                for (var index = 0; prefixMatches && index < P256_SPKI_PREFIX.length; index++)
                    prefixMatches = bytes[index] === P256_SPKI_PREFIX[index];
                if (!prefixMatches)
                    throw domError('DataError', 'The SPKI is not an uncompressed P-256 public key');
                point = bytes.subarray(26);
            }
            if (point.length !== 65 || !native.cryptoP256(1, point))
                throw domError('DataError', 'The key is not a valid P-256 point');
            return makeKey('public', extractable, curve, usages, new Uint8Array(point));
        }
        if (format === 'pkcs8')
            throw domError('NotSupportedError', 'pkcs8 import is not supported here');
        checkJwk(keyData, 'EC', 'enc', usages, extractable, null);
        if (keyData.crv !== 'P-256')
            throw domError('DataError', "The JWK 'crv' member was not 'P-256'");
        var x = fromBase64url(keyData.x);
        var y = fromBase64url(keyData.y);
        if (x.length !== 32 || y.length !== 32)
            throw domError('DataError', 'The JWK x and y members must be 32 bytes');
        var publicPoint = concat(concat(new Uint8Array([4]), x), y);
        if (!native.cryptoP256(1, publicPoint))
            throw domError('DataError', 'The key is not a valid P-256 point');
        if (keyData.d === undefined) {
            checkUsages(usages, []);
            return makeKey('public', extractable, curve, usages, publicPoint);
        }
        checkUsages(usages, ['deriveKey', 'deriveBits']);
        var privateBytes = fromBase64url(keyData.d);
        if (privateBytes.length !== 32)
            throw domError('DataError', 'The JWK d member must be 32 bytes');
        var derived = native.cryptoP256(0, privateBytes);
        if (!derived)
            throw domError('DataError', 'The JWK d member is not a valid P-256 private key');
        derived = new Uint8Array(derived);
        for (var at = 0; at < 65; at++) {
            if (derived[at] !== publicPoint[at])
                throw domError('DataError', 'The JWK d member does not match x and y');
        }
        if (usages.length === 0)
            throw domError('SyntaxError', 'Usages cannot be empty when creating a key.');
        var privateKey = makeKey('private', extractable, curve, usages, privateBytes);
        KEY.get(privateKey).publicPoint = publicPoint;
        return privateKey;
    }

    function exportKey(format, key) {
        var record = slots(key);
        if (!record.extractable)
            throw domError('InvalidAccessError', 'key is not extractable');
        var name = record.algorithm.name;
        if (format === 'raw') {
            if (name === 'ECDH' && record.type !== 'public')
                throw domError('InvalidAccessError', 'Only public ECDH keys export as raw');
            return new Uint8Array(record.material).buffer;
        }
        if (format === 'spki') {
            if (name !== 'ECDH' || record.type !== 'public')
                throw domError(name === 'ECDH' ? 'InvalidAccessError' : 'NotSupportedError', 'spki is for public keys');
            return concat(new Uint8Array(P256_SPKI_PREFIX), record.material).buffer;
        }
        if (format === 'pkcs8')
            throw domError('NotSupportedError', 'pkcs8 export is not supported here');
        if (format !== 'jwk')
            throw new TypeError("The provided value '" + format + "' is not a valid enum value of type KeyFormat.");
        var jwk = {};
        if (name === 'ECDH') {
            var point = record.type === 'public' ? record.material : record.publicPoint;
            jwk.kty = 'EC';
            jwk.crv = 'P-256';
            jwk.x = base64url(point.subarray(1, 33));
            jwk.y = base64url(point.subarray(33, 65));
            if (record.type === 'private')
                jwk.d = base64url(record.material);
        } else {
            jwk.kty = 'oct';
            jwk.k = base64url(record.material);
            jwk.alg = name === 'HMAC' ? jwkHashName('HMAC', record.algorithm.hash.name) : 'A' + record.material.length * 8 + 'GCM';
        }
        jwk.key_ops = record.usages.slice();
        jwk.ext = record.extractable;
        return jwk;
    }

    function generateKey(algorithm, extractable, usages) {
        var name = algorithm.name;
        if (name === 'HMAC') {
            checkUsages(usages, ['sign', 'verify']);
            var bits = algorithm.length !== undefined ? algorithm.length : HASHES[algorithm.hash.name][1];
            if (bits === 0)
                throw domError('OperationError', 'HMAC key length must not be 0');
            var material = native.random(new Uint8Array(Math.ceil(bits / 8)));
            if (bits % 8)
                material[material.length - 1] &= 0xff << (8 - bits % 8);
            if (usages.length === 0)
                throw domError('SyntaxError', 'Usages cannot be empty when creating a key.');
            return makeKey('secret', extractable, { name: 'HMAC', hash: { name: algorithm.hash.name }, length: bits }, usages, material);
        }
        if (name === 'AES-GCM') {
            checkUsages(usages, ['encrypt', 'decrypt', 'wrapKey', 'unwrapKey']);
            if (algorithm.length !== 128 && algorithm.length !== 192 && algorithm.length !== 256)
                throw domError('OperationError', 'AES key length must be 128, 192 or 256 bits');
            if (usages.length === 0)
                throw domError('SyntaxError', 'Usages cannot be empty when creating a key.');
            return makeKey('secret', extractable, { name: 'AES-GCM', length: algorithm.length }, usages, native.random(new Uint8Array(algorithm.length / 8)));
        }
        checkUsages(usages, ['deriveKey', 'deriveBits']);
        if (algorithm.namedCurve !== 'P-256')
            throw domError('NotSupportedError', 'ECDH supports the P-256 curve only');
        // A uniform scalar in [1, n-1]: draw 32 bytes until one is in range (n is within 2^-32
        // of 2^256, so a redraw almost never happens).
        var scalar;
        var point = null;
        while (point === null) {
            scalar = native.random(new Uint8Array(32));
            point = native.cryptoP256(0, scalar);
        }
        var curve = { name: 'ECDH', namedCurve: 'P-256' };
        var publicKey = makeKey('public', true, curve, [], new Uint8Array(point));
        if (usages.length === 0)
            throw domError('SyntaxError', 'Usages cannot be empty when creating a key.');
        var privateKey = makeKey('private', extractable, curve, usages, scalar);
        KEY.get(privateKey).publicPoint = new Uint8Array(point);
        return { publicKey: publicKey, privateKey: privateKey };
    }

    function requireKey(key, algorithm, usage) {
        var record = slots(key);
        if (record.algorithm.name !== algorithm.name)
            throw domError('InvalidAccessError', "The requested operation is not valid for the provided key");
        if (record.usages.indexOf(usage) < 0)
            throw domError('InvalidAccessError', "key.usages does not permit this operation");
        return record;
    }

    function hmacSign(record, data) {
        return new Uint8Array(native.cryptoHmac(HASHES[record.algorithm.hash.name][0], record.material, data));
    }

    function aesGcm(encrypting, algorithm, record, data) {
        var tagLength = algorithm.tagLength === undefined ? 128 : algorithm.tagLength;
        if ([32, 64, 96, 104, 112, 120, 128].indexOf(tagLength) < 0)
            throw domError('OperationError', 'The tag length is not supported');
        if (!encrypting && data.length < tagLength / 8)
            throw domError('OperationError', 'The data is shorter than the tag');
        var result = native.cryptoAesGcm(encrypting, record.material, algorithm.iv, algorithm.additionalData || new Uint8Array(0), data,
                                         tagLength / 8);
        if (result === null)
            throw domError('OperationError', encrypting ? 'The encryption failed' : 'The operation failed for an operation-specific reason');
        return result;
    }

    function deriveBits(algorithm, baseKey, length) {
        var record = slots(baseKey);
        var peer = slots(algorithm['public']);
        if (peer.type !== 'public')
            throw domError('InvalidAccessError', "The 'public' key is not a public key");
        if (peer.algorithm.name !== 'ECDH' || peer.algorithm.namedCurve !== record.algorithm.namedCurve)
            throw domError('InvalidAccessError', "The 'public' key is not an ECDH key on the same curve");
        var secret = native.cryptoP256(2, record.material, peer.material);
        if (secret === null)
            throw domError('OperationError', 'The ECDH computation failed');
        secret = new Uint8Array(secret);
        if (length === null)
            return secret.buffer;
        if (length > 256)
            throw domError('OperationError', 'length is larger than the secret');
        var out = secret.slice(0, Math.ceil(length / 8));
        if (length % 8)
            out[out.length - 1] &= 0xff << (8 - length % 8);
        return out.buffer;
    }

    function keyLength(algorithm) {
        if (algorithm.name === 'AES-GCM') {
            if (algorithm.length !== 128 && algorithm.length !== 192 && algorithm.length !== 256)
                throw domError('OperationError', 'AES key length must be 128, 192 or 256 bits');
            return algorithm.length;
        }
        if (algorithm.length === undefined)
            return HASHES[algorithm.hash.name][1];
        if (algorithm.length === 0)
            throw new TypeError('HMAC key length must not be 0');
        return algorithm.length;
    }

    // ---- SubtleCrypto -----------------------------------------------------------------------------

    var SubtleCrypto = illegal('SubtleCrypto');
    Object.defineProperty(SubtleCrypto.prototype, Symbol.toStringTag, { value: 'SubtleCrypto', configurable: true });

    // Runs the operation now and settles its promise from a task; a throw anywhere (argument
    // conversion included) is a rejection, as the standard's methods never throw.
    function operation(work) {
        return new Promise(function (resolve, reject) {
            var outcome;
            var failed = false;
            try {
                outcome = work();
            } catch (error) {
                outcome = error;
                failed = true;
            }
            shared.queueTask(function () {
                if (failed)
                    reject(outcome);
                else
                    resolve(outcome);
            });
        });
    }
    function method(name, length, body) {
        var wrapped = {
            [name]: function () {
                var argumentsList = arguments;
                var self = this;
                if (!(self instanceof SubtleCrypto))
                    return Promise.reject(new TypeError('Illegal invocation'));
                if (argumentsList.length < length)
                    return Promise.reject(new TypeError("Failed to execute '" + name + "' on 'SubtleCrypto': " + length +
                                                        ' arguments required, but only ' + argumentsList.length + ' present.'));
                return operation(function () { return body.apply(null, argumentsList); });
            }
        }[name];
        Object.defineProperty(wrapped, 'length', { value: length });
        Object.defineProperty(SubtleCrypto.prototype, name, { value: wrapped, writable: true, enumerable: true, configurable: true });
    }
    function format(value) {
        var text = String(value);
        if (['raw', 'spki', 'pkcs8', 'jwk'].indexOf(text) < 0)
            throw new TypeError("The provided value '" + text + "' is not a valid enum value of type KeyFormat.");
        return text;
    }
    function cryptoKey(value, what) {
        if (!KEY.has(value))
            throw new TypeError(what + ' is not of type CryptoKey');
        return value;
    }

    method('digest', 2, function (algorithm, data) {
        var normalized = normalize(algorithm, 'digest');
        var bytes = bytesOf(data, 'data');
        return native.cryptoDigest(HASHES[normalized.name][0], bytes);
    });
    method('importKey', 5, function (keyFormat, keyData, algorithm, extractable, keyUsages) {
        keyFormat = format(keyFormat);
        var usages = usageList(keyUsages);
        return importKey(keyFormat, keyData, normalize(algorithm, 'importKey'), !!extractable, usages);
    });
    method('exportKey', 2, function (keyFormat, key) {
        keyFormat = format(keyFormat);
        return exportKey(keyFormat, cryptoKey(key, 'key'));
    });
    method('generateKey', 3, function (algorithm, extractable, keyUsages) {
        var usages = usageList(keyUsages);
        return generateKey(normalize(algorithm, 'generateKey'), !!extractable, usages);
    });
    method('sign', 3, function (algorithm, key, data) {
        var normalized = normalize(algorithm, 'sign');
        var bytes = bytesOf(data, 'data');
        var record = requireKey(cryptoKey(key, 'key'), normalized, 'sign');
        return hmacSign(record, bytes).buffer;
    });
    method('verify', 4, function (algorithm, key, signature, data) {
        var normalized = normalize(algorithm, 'verify');
        var expected = bytesOf(signature, 'signature');
        var bytes = bytesOf(data, 'data');
        var record = requireKey(cryptoKey(key, 'key'), normalized, 'verify');
        var actual = hmacSign(record, bytes);
        if (actual.length !== expected.length)
            return false;
        var difference = 0;
        for (var index = 0; index < actual.length; index++)
            difference |= actual[index] ^ expected[index];
        return difference === 0;
    });
    method('encrypt', 3, function (algorithm, key, data) {
        var normalized = normalize(algorithm, 'encrypt');
        var bytes = bytesOf(data, 'data');
        return aesGcm(true, normalized, requireKey(cryptoKey(key, 'key'), normalized, 'encrypt'), bytes);
    });
    method('decrypt', 3, function (algorithm, key, data) {
        var normalized = normalize(algorithm, 'decrypt');
        var bytes = bytesOf(data, 'data');
        return aesGcm(false, normalized, requireKey(cryptoKey(key, 'key'), normalized, 'decrypt'), bytes);
    });
    method('deriveBits', 2, function (algorithm, baseKey, length) {
        var normalized = normalize(algorithm, 'deriveBits');
        var bits = length === undefined || length === null ? null : unsignedLong(length);
        requireKey(cryptoKey(baseKey, 'baseKey'), normalized, 'deriveBits');
        return deriveBits(normalized, baseKey, bits);
    });
    method('deriveKey', 5, function (algorithm, baseKey, derivedKeyType, extractable, keyUsages) {
        var normalized = normalize(algorithm, 'deriveBits');
        var importType = normalize(derivedKeyType, 'importKey');
        var lengthType = normalize(derivedKeyType, 'get key length');
        var usages = usageList(keyUsages);
        requireKey(cryptoKey(baseKey, 'baseKey'), normalized, 'deriveKey');
        var bits = deriveBits(normalized, baseKey, keyLength(lengthType));
        return importKey('raw', bits, importType, !!extractable, usages);
    });
    method('wrapKey', 4, function (keyFormat, key, wrappingKey, wrapAlgorithm) {
        keyFormat = format(keyFormat);
        var normalized = normalize(wrapAlgorithm, 'wrapKey');
        var record = requireKey(cryptoKey(wrappingKey, 'wrappingKey'), normalized, 'wrapKey');
        var exported = exportKey(keyFormat, cryptoKey(key, 'key'));
        var bytes = keyFormat === 'jwk' ? utf8(JSON.stringify(exported)) : new Uint8Array(exported);
        return aesGcm(true, normalized, record, bytes);
    });
    method('unwrapKey', 7, function (keyFormat, wrappedKey, unwrappingKey, unwrapAlgorithm, unwrappedKeyAlgorithm, extractable, keyUsages) {
        keyFormat = format(keyFormat);
        var normalized = normalize(unwrapAlgorithm, 'unwrapKey');
        var importAlgorithm = normalize(unwrappedKeyAlgorithm, 'importKey');
        var usages = usageList(keyUsages);
        var record = requireKey(cryptoKey(unwrappingKey, 'unwrappingKey'), normalized, 'unwrapKey');
        var plain = new Uint8Array(aesGcm(false, normalized, record, bytesOf(wrappedKey, 'wrappedKey')));
        var keyData = plain;
        if (keyFormat === 'jwk') {
            try {
                keyData = JSON.parse(utf8Decode(plain));
            } catch (error) {
                throw domError('DataError', 'The unwrapped key is not a JWK');
            }
        }
        return importKey(keyFormat, keyData, importAlgorithm, !!extractable, usages);
    });

    return { SubtleCrypto: SubtleCrypto, CryptoKey: CryptoKey, subtle: Object.create(SubtleCrypto.prototype) };
})
