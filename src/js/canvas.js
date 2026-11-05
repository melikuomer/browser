// CanvasRenderingContext2D without pixels, read into a page the first time it asks for a 2D
// context (native.module). Called with (native, shared); returns the constructor and
// contextFor(canvas).
//
// What is real: the drawing state (styles, line settings, font, text alignment), its
// save/restore stack, the current transform, line dashes, and measureText, which uses the
// same font table layout does. What is not: nothing is rasterized. Paths, fills, text and
// images are accepted and dropped, getImageData answers transparent black, isPointInPath
// says no, and toDataURL is a blank image. Chart.js and React-Stockcharts do their layout
// in JS and only then draw, so their JS work runs in full; the canvas stays empty.
(function (native, shared) {
    'use strict';
    var faceRegular = 0;
    var faceBold = 1;
    var faceMonospace = 2;

    function defaultState() {
        return {
            fillStyle: '#000000', strokeStyle: '#000000', lineWidth: 1, lineCap: 'butt', lineJoin: 'miter', miterLimit: 10,
            lineDashOffset: 0, font: '10px sans-serif', textAlign: 'start', textBaseline: 'alphabetic', direction: 'inherit',
            globalAlpha: 1, globalCompositeOperation: 'source-over', shadowBlur: 0, shadowColor: 'rgba(0, 0, 0, 0)',
            shadowOffsetX: 0, shadowOffsetY: 0, imageSmoothingEnabled: true, imageSmoothingQuality: 'low', filter: 'none',
            letterSpacing: '0px', fontKerning: 'auto',
            // a b c d e f, as DOMMatrix names them
            transform: [1, 0, 0, 1, 0, 0],
            dash: []
        };
    }
    function copyState(state) {
        var copy = {};
        for (var key in state)
            copy[key] = state[key];
        copy.transform = state.transform.slice();
        copy.dash = state.dash.slice();
        return copy;
    }

    function CanvasRenderingContext2D() {
        throw new TypeError('Illegal constructor');
    }
    var prototype = CanvasRenderingContext2D.prototype;
    var plainProperties = ['fillStyle', 'strokeStyle', 'lineWidth', 'lineCap', 'lineJoin', 'miterLimit', 'lineDashOffset', 'font',
                           'textAlign', 'textBaseline', 'direction', 'globalAlpha', 'globalCompositeOperation', 'shadowBlur',
                           'shadowColor', 'shadowOffsetX', 'shadowOffsetY', 'imageSmoothingEnabled', 'imageSmoothingQuality',
                           'filter', 'letterSpacing', 'fontKerning'];
    plainProperties.forEach(function (name) {
        Object.defineProperty(prototype, name, {
            get: function () { return this._state[name]; },
            set: function (value) {
                // Numbers that are not finite are ignored, as the spec says for lineWidth & co.
                if (typeof this._state[name] === 'number') {
                    value = Number(value);
                    if (!isFinite(value)) return;
                }
                this._state[name] = typeof this._state[name] === 'boolean' ? Boolean(value) : value;
            },
            configurable: true, enumerable: true
        });
    });
    var nothing = function () {};
    ['beginPath', 'closePath', 'moveTo', 'lineTo', 'bezierCurveTo', 'quadraticCurveTo', 'arc', 'arcTo', 'ellipse', 'rect',
     'roundRect', 'fill', 'stroke', 'clip', 'fillRect', 'strokeRect', 'clearRect', 'fillText', 'strokeText', 'drawImage',
     'putImageData', 'drawFocusIfNeeded', 'reset'].forEach(function (name) {
        prototype[name] = nothing;
    });
    prototype.save = function () { this._stack.push(copyState(this._state)); };
    prototype.restore = function () { if (this._stack.length) this._state = this._stack.pop(); };
    prototype.reset = function () { this._state = defaultState(); this._stack = []; };
    prototype.setLineDash = function (segments) {
        var list = Array.prototype.map.call(segments || [], Number);
        if (list.some(function (value) { return !isFinite(value) || value < 0; })) return;
        this._state.dash = list.length % 2 ? list.concat(list) : list;
    };
    prototype.getLineDash = function () { return this._state.dash.slice(); };
    // The transform: [a b c d e f] maps (x, y) to (a x + c y + e, b x + d y + f).
    prototype.setTransform = function (a, b, c, d, e, f) {
        if (a !== null && typeof a === 'object')
            this._state.transform = [a.a, a.b, a.c, a.d, a.e, a.f].map(function (value) { return value === undefined ? 0 : Number(value); });
        else if (arguments.length === 0)
            this._state.transform = [1, 0, 0, 1, 0, 0];
        else
            this._state.transform = [a, b, c, d, e, f].map(Number);
    };
    prototype.resetTransform = function () { this._state.transform = [1, 0, 0, 1, 0, 0]; };
    prototype.transform = function (a, b, c, d, e, f) {
        var m = this._state.transform;
        this._state.transform = [m[0] * a + m[2] * b, m[1] * a + m[3] * b, m[0] * c + m[2] * d, m[1] * c + m[3] * d,
                                 m[0] * e + m[2] * f + m[4], m[1] * e + m[3] * f + m[5]];
    };
    prototype.translate = function (x, y) { this.transform(1, 0, 0, 1, Number(x), Number(y)); };
    prototype.scale = function (x, y) { this.transform(Number(x), 0, 0, Number(y), 0, 0); };
    prototype.rotate = function (angle) {
        var cos = Math.cos(angle);
        var sin = Math.sin(angle);
        this.transform(cos, sin, -sin, cos, 0, 0);
    };
    prototype.getTransform = function () {
        var m = this._state.transform;
        return { a: m[0], b: m[1], c: m[2], d: m[3], e: m[4], f: m[5], m11: m[0], m12: m[1], m21: m[2], m22: m[3], m41: m[4], m42: m[5],
                 is2D: true, isIdentity: m[0] === 1 && m[1] === 0 && m[2] === 0 && m[3] === 1 && m[4] === 0 && m[5] === 0 };
    };
    prototype.isPointInPath = function () { return false; };
    prototype.isPointInStroke = function () { return false; };
    // CanvasGradient and CanvasPattern are real interfaces (pages test `instanceof` and probe
    // their methods), but nothing is rasterized in this canvas, so the stops and the pattern
    // image are not kept: a fill with either paints nothing, which is also what the first-stop
    // fallback a software painter would use would show on a canvas that is never drawn.
    function CanvasGradient() {
        throw new TypeError('Illegal constructor');
    }
    function CanvasPattern() {
        throw new TypeError('Illegal constructor');
    }
    [[CanvasGradient, 'CanvasGradient'], [CanvasPattern, 'CanvasPattern']].forEach(function (pair) {
        Object.defineProperty(pair[0].prototype, Symbol.toStringTag, { value: pair[1], configurable: true });
        native.platformPrototype(pair[0].prototype);
    });
    CanvasGradient.prototype.addColorStop = function addColorStop(offset, color) {
        if (arguments.length < 2)
            throw new TypeError("Failed to execute 'addColorStop' on 'CanvasGradient': 2 arguments required, but only " + arguments.length + ' present.');
        var position = Number(offset);
        if (!isFinite(position))
            throw new TypeError("Failed to execute 'addColorStop' on 'CanvasGradient': The provided double value is non-finite.");
        if (position < 0 || position > 1)
            throw new DOMException("Failed to execute 'addColorStop' on 'CanvasGradient': The provided value (" + position + ") is outside the range (0.0, 1.0).", 'IndexSizeError');
    };
    CanvasPattern.prototype.setTransform = nothing;
    var gradient = function () { return Object.create(CanvasGradient.prototype); };
    prototype.createLinearGradient = gradient;
    prototype.createRadialGradient = gradient;
    prototype.createConicGradient = gradient;
    prototype.createPattern = function () { return Object.create(CanvasPattern.prototype); };
    var imageData = function (width, height) {
        width = Math.max(0, Math.floor(Math.abs(Number(width)) || 0));
        height = Math.max(0, Math.floor(Math.abs(Number(height)) || 0));
        return { width: width, height: height, data: new Uint8ClampedArray(width * height * 4), colorSpace: 'srgb' };
    };
    prototype.createImageData = function (width, height) {
        if (width !== null && typeof width === 'object') return imageData(width.width, width.height);
        return imageData(width, height);
    };
    prototype.getImageData = function (x, y, width, height) { return imageData(width, height); };
    prototype.getContextAttributes = function () { return { alpha: true, colorSpace: 'srgb', desynchronized: false, willReadFrequently: false }; };

    // The CSS font shorthand, as far as measuring needs: the px size (pt and em converted;
    // anything else is 10 px) and whether it is bold or monospace.
    function parseFont(font) {
        var size = 10;
        var match = /(\d*\.?\d+)(px|pt|em|rem)\b/.exec(font);
        if (match) {
            size = parseFloat(match[1]);
            if (match[2] === 'pt') size = size * 4 / 3;
            if (match[2] === 'em' || match[2] === 'rem') size = size * 16;
        }
        var bold = /\b(bold|bolder|[6-9]00)\b/.test(font);
        var face = /monospace|courier|mono\b/i.test(font) ? faceMonospace : faceRegular;
        return { size: size, face: face + (bold ? faceBold : 0) };
    }
    prototype.measureText = function (text) {
        var font = parseFont(this._state.font);
        var width = native.measureText(String(text), font.size, font.face);
        // Vertical metrics in proportion to the size, as a typical sans face has them.
        var ascent = font.size * 0.8;
        var descent = font.size * 0.2;
        return {
            width: width, actualBoundingBoxLeft: 0, actualBoundingBoxRight: width, actualBoundingBoxAscent: ascent,
            actualBoundingBoxDescent: descent, fontBoundingBoxAscent: ascent, fontBoundingBoxDescent: descent,
            emHeightAscent: ascent, emHeightDescent: descent, hangingBaseline: ascent * 0.8, alphabeticBaseline: 0,
            ideographicBaseline: -descent
        };
    };

    // The rest of HTMLCanvasElement, installed when this module loads (first getContext):
    // width and height default to 300 x 150; toDataURL is a blank 1x1 PNG.
    var canvasPrototype = shared.canvasPrototype;
    [['width', 300], ['height', 150]].forEach(function (pair) {
        Object.defineProperty(canvasPrototype, pair[0], {
            get: function () {
                var value = parseInt(this.getAttribute(pair[0]), 10);
                return value >= 0 ? value : pair[1];
            },
            set: function (value) { this.setAttribute(pair[0], String(Math.max(0, Math.floor(Number(value)) || 0))); },
            configurable: true, enumerable: true
        });
    });
    shared.define(canvasPrototype, 'toDataURL', function () {
        return 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNkYAAAAAYAAjCB0C8AAAAASUVORK5CYII=';
    });
    shared.define(canvasPrototype, 'toBlob', function (callback) { if (typeof callback === 'function') setTimeout(callback, 0, null); });

    var contexts = new WeakMap();
    function contextFor(canvas) {
        var context = contexts.get(canvas);
        if (!context) {
            context = Object.create(prototype);
            Object.defineProperties(context, {
                canvas: { value: canvas, enumerable: true },
                _state: { value: defaultState(), writable: true },
                _stack: { value: [], writable: true }
            });
            contexts.set(canvas, context);
        }
        return context;
    }
    return { CanvasRenderingContext2D: CanvasRenderingContext2D, CanvasGradient: CanvasGradient, CanvasPattern: CanvasPattern, contextFor: contextFor };
})
