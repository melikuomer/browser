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
// half-working: navigator.serviceWorker/userAgentData. (navigator.clipboard exists
// since #133: writeText copies, reading is refused.) (fetch,
// XMLHttpRequest and EventSource exist since m7.3, src/js/net.js; navigator.sendBeacon
// since #74, on the same path.) WebSocket (#193, net.js) exists only where the platform has a
// client that really connects (native.webSocket): on a platform without one the name is absent,
// not a class whose connections all fail.
(function (native) {
    'use strict';
    var global = globalThis;
    // Promise and friends as they are before any page script runs: streams.js must not see a
    // page's patched Promise.prototype.then (the Streams standard says so, and WPT checks it).
    var intrinsics = {
        Promise: Promise, then: Promise.prototype.then, resolve: Promise.resolve, reject: Promise.reject, apply: Reflect.apply,
        // The C timers, for the prelude's own tasks (#123): a page may replace window.setTimeout
        // (WhatsApp puts React's Scheduler behind it, and that Scheduler runs on a MessageChannel:
        // if MessagePort delivery went through the page's setTimeout, each would wait on the other).
        setTimeout: global.setTimeout, clearTimeout: global.clearTimeout
    };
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
                // A constructor built here is a platform interface: structuredClone refuses
                // its instances (native.platformPrototype; to the engine they are plain objects).
                if (typeof value === 'function' && value.prototype !== null && typeof value.prototype === 'object')
                    native.platformPrototype(value.prototype);
                Object.defineProperty(object, name, { value: value, writable: true, configurable: true, enumerable: false });
                return value;
            },
            set: function (value) {
                Object.defineProperty(object, name, { value: value, writable: true, configurable: true, enumerable: false });
            },
            configurable: true, enumerable: false,
        });
    }
    // DOMException is QuickJS-ng's own (name, message, code, the legacy constants); the
    // bindings throw it from C too (throw_dom_error in js_dom.c).
    function domError(name, message) {
        return new global.DOMException(message, name);
    }

    // Interface objects for objects made here (window, navigator, location, dataset...): the
    // instances inherit a prototype named by Symbol.toStringTag, and the constructor, which
    // only throws, is built the first time a page names it. Pages test these with instanceof,
    // and a missing right operand is a TypeError that kills the whole script (facebook's
    // bootloader: `e.dataset instanceof window.DOMStringMap`, #74). The prototype exists from
    // the first instance on, so an instance made before the name is read still matches.
    var interfacePrototypes = Object.create(null);
    function interfacePrototype(name, parent) {
        var prototype = interfacePrototypes[name];
        if (!prototype) {
            prototype = Object.create(parent === undefined ? Object.prototype : parent);
            Object.defineProperty(prototype, Symbol.toStringTag, { value: name, configurable: true });
            interfacePrototypes[name] = prototype;
            native.platformPrototype(prototype);
        }
        return prototype;
    }
    function exposeInterface(name, prototypeOf) {
        lazy(global, name, function () {
            var prototype = prototypeOf ? prototypeOf() : interfacePrototype(name);
            var constructor = function () { throw new TypeError('Illegal constructor'); };
            Object.defineProperty(constructor, 'name', { value: name });
            constructor.prototype = prototype;
            define(prototype, 'constructor', constructor);
            return constructor;
        });
    }
    ['Location', 'History', 'Navigator', 'Screen', 'Performance', 'Storage', 'MediaQueryList', 'VisualViewport', 'DOMStringMap',
     'DOMImplementation', 'Clipboard', 'PluginArray', 'MimeTypeArray', 'Plugin', 'MimeType'].forEach(function (name) { exposeInterface(name); });
    // window is a Window: the global's prototype (EventTarget's goes under it once a page
    // names EventTarget, eventtarget.js).
    // QuickJS tags its global object "global" with an own Symbol.toStringTag; browsers say
    // "[object Window]" (from the prototype), and some scripts detect a window by that string.
    var windowPrototype = interfacePrototype('Window');
    Object.setPrototypeOf(global, windowPrototype);
    delete global[Symbol.toStringTag];
    exposeInterface('Window');

    // ---- URL and URLSearchParams: src/js/url.js, read into the page on first use ---------

    var urlExports = null;
    function urlModule() {
        if (!urlExports)
            urlExports = native.module('url')(native, { define: define });
        return urlExports;
    }
    function parseUrl(input, base) { return urlModule().parseUrl(input, base); }
    function serialize(record) { return urlModule().serialize(record); }
    // Blob, File, TextEncoder, TextDecoder and object URLs: blob.js, read on first use.
    var blobExports = null;
    function blobModule() {
        if (!blobExports)
            blobExports = native.module('blob')(native, { origin: function () { return global.location.origin; } });
        return blobExports;
    }
    ['Blob', 'File', 'TextEncoder', 'TextDecoder'].forEach(function (name) {
        lazy(global, name, function () { return blobModule()[name]; });
    });
    // Permissions, MediaDevices, the WebGL interface objects (src/js/webapis.js, read on first use):
    // what a standards browser without the hardware answers. Trusted Types are in the same file.
    var webapisExports = null;
    function webapisModule() {
        if (!webapisExports)
            webapisExports = native.module('webapis')(native, { global: global, domError: domError });
        return webapisExports;
    }
    ['Permissions', 'PermissionStatus', 'MediaDevices', 'StorageManager', 'Notification', 'WebGLRenderingContext', 'WebGL2RenderingContext', 'TrustedHTML', 'TrustedScript',
     'TrustedScriptURL', 'TrustedTypePolicy', 'TrustedTypePolicyFactory', 'trustedTypes'].forEach(function (name) {
        lazy(global, name, function () { return webapisModule()[name]; });
    });
    // The media module (#89): its exports once a page touched media (a MediaSource's object URL
    // is its); null before, so a page without media never reads it.
    var mediaExports = null;
    var mediaModule = null;
    lazy(global, 'URL', function () {
        var URLConstructor = urlModule().URL;
        if (!URLConstructor.createObjectURL) {
            define(URLConstructor, 'createObjectURL', function (object) {
                if (mediaExports && mediaExports.isMediaSource(object))
                    return mediaExports.createObjectURL(object);
                return blobModule().createObjectURL(object);
            });
            define(URLConstructor, 'revokeObjectURL', function (url) {
                blobModule().revokeObjectURL(url);
                if (mediaExports) mediaExports.revokeObjectURL(url);
            });
        }
        return URLConstructor;
    });
    lazy(global, 'URLSearchParams', function () { return urlModule().URLSearchParams; });

    // ---- fetch, XMLHttpRequest and friends: src/js/net.js, read into the page on first use

    var netExports = null;
    function netModule() {
        if (!netExports)
            netExports = native.module('net')(native, { define: define, reportError: function (error) { native.reportError(error); }, streams: streamsModule,
                                                        blob: blobModule, intrinsics: intrinsics });
        return netExports;
    }
    // ReadableStream, WritableStream, TransformStream and friends (#75): streams.js, read on
    // first use (a page that names none of them, or reads no fetch body as a stream, never pays
    // for it).
    var streamsExports = null;
    var streamNames = ['ReadableStream', 'ReadableStreamDefaultReader', 'ReadableStreamDefaultController', 'WritableStream',
                       'WritableStreamDefaultWriter', 'WritableStreamDefaultController', 'TransformStream', 'TransformStreamDefaultController',
                       'ByteLengthQueuingStrategy', 'CountQueuingStrategy', 'TextEncoderStream', 'TextDecoderStream'];
    var streamGetters = Object.create(null);
    function streamsModule() {
        if (!streamsExports) {
            streamsExports = native.module('streams')(native, {
                intrinsics: intrinsics,
                isAbortSignal: function (value) { return netModule().isAbortSignal(value); },
                abortController: function () { return new (netModule().AbortController)(); },
                TextEncoder: function () { return blobModule().TextEncoder; },
                TextDecoder: function () { return blobModule().TextDecoder; }
            });
            // Once read, every name it defines is a plain value on the global, as interface
            // objects are, not only the name that was asked for (a page that compares
            // property descriptors sees no getter).
            streamNames.forEach(function (name) {
                var descriptor = Object.getOwnPropertyDescriptor(global, name);
                if (descriptor && descriptor.get === streamGetters[name])
                    define(global, name, streamsExports[name]);
            });
        }
        return streamsExports;
    }
    streamNames.forEach(function (name) {
        lazy(global, name, function () { return streamsModule()[name]; });
        streamGetters[name] = Object.getOwnPropertyDescriptor(global, name).get;
    });
    // structuredClone (#54, #83): serialize and deserialize in C (js_web.c); transfer moves
    // ArrayBuffers (the source is detached).
    define(global, 'structuredClone', function structuredClone(value, options) {
        if (arguments.length < 1) throw new TypeError("Failed to execute 'structuredClone' on 'Window': 1 argument required, but only 0 present.");
        var transfer = options === undefined || options === null || options.transfer === undefined ? undefined : Array.from(options.transfer);
        return native.structuredClone(value, transfer);
    });
    // Dedicated workers (#83): src/js/worker.js, read on first use; the worker itself runs on a
    // thread of its own (js_worker.c). SharedArrayBuffer is not exposed: without cross-origin
    // isolation browsers do not, and a page that saw it would expect to share it with a worker.
    delete global.SharedArrayBuffer;
    var workerExports = null;
    lazy(global, 'Worker', function () {
        if (!workerExports)
            workerExports = native.module('worker')(native, {
                global: global,
                intrinsics: intrinsics,
                objectUrlBlob: function (url) { return blobExports ? blobExports.objectUrlBlob(url) : null; },
                // The document's base URL: its first <base href>, resolved against its URL.
                base: function () {
                    var element = global.document.querySelector('base[href]');
                    try {
                        return element ? new (urlModule().URL)(element.getAttribute('href'), global.location.href).href : global.location.href;
                    } catch (error) {
                        return global.location.href;
                    }
                },
                propagate: function (init) {
                    var event = new (buildEventClasses().ErrorEvent)('error', init);
                    global.dispatchEvent(event);
                    return event.defaultPrevented;
                }
            });
        return workerExports.Worker;
    });
    ['fetch', 'Headers', 'Request', 'Response', 'XMLHttpRequest', 'AbortController', 'AbortSignal', 'EventSource'].forEach(function (name) {
        lazy(global, name, function () { return netModule()[name]; });
    });
    if (native.webSocket)
        lazy(global, 'WebSocket', function () { return netModule().WebSocket; });

    // ---- Intl: src/js/intl.js, a minimal stand-in (QuickJS-ng has none), on first use ----
    if (typeof global.Intl === 'undefined') {
        lazy(global, 'Intl', function () { return native.module('intl')(native, { languages: function () { return env().languages || ['en-US']; } }); });
        // Number#toLocaleString goes through it, as in a browser.
        Object.defineProperty(Number.prototype, 'toLocaleString', {
            value: function (locales, options) { return new global.Intl.NumberFormat(locales, options).format(this.valueOf()); },
            writable: true, configurable: true
        });
    }

    // ---- location and history -----------------------------------------------------------

    var REQUEST_NAVIGATE = 1;
    var REQUEST_HISTORY_PUSH = 2;
    var REQUEST_HISTORY_REPLACE = 3;
    var REQUEST_HISTORY_GO = 4;
    var REQUEST_RELOAD = 5;
    var REQUEST_SCROLL = 6;
    var REQUEST_FRAME = 7;
    var REQUEST_OPEN = 8;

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
            var previous = serialize(base);
            native.setUrl(next);
            native.request(replace ? REQUEST_HISTORY_REPLACE : REQUEST_HISTORY_PUSH, next, 0, 0);
            // hashchange as a task, when the fragment changed (the spec's rule).
            if (record.hash !== base.hash) {
                intrinsics.setTimeout(function () {
                    var init = { oldURL: previous, newURL: next };
                    var event = global.HashChangeEvent ? new global.HashChangeEvent('hashchange', init) : Object.assign(new global.Event('hashchange'), init);
                    global.dispatchEvent(event);
                }, 0);
            }
            return;
        }
        native.request(REQUEST_NAVIGATE, next, replace ? 1 : 0, 0);
    }

    var location = Object.create(interfacePrototype('Location'));
    ['href', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin', 'username', 'password'].forEach(function (name) {
        getter(location, name, function () {
            var parsed = new (urlModule().URL)(native.url());
            return parsed[name];
        }, name === 'origin' ? undefined : function (value) {
            if (name === 'href')
                return navigateTo(value, false);
            var parsed = new (urlModule().URL)(native.url());
            parsed[name] = value;
            navigateTo(parsed.href, false);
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
    // History's methods act on the History object they are called on, whichever realm the
    // function came from (HTML: this's relevant global object): YouTube binds a hidden iframe's
    // pushState to the top window's history (#93). Each realm files its history's own steps in a
    // map every realm of the tab reaches (native.realmShared); `this` picks the entry.
    var realmShared = native.realmShared();
    if (!realmShared.histories)
        realmShared.histories = new WeakMap();
    var histories = realmShared.histories;
    var historySteps = function (object) {
        var steps = histories.get(object);
        if (!steps)
            throw new TypeError('Illegal invocation');
        return steps;
    };
    var historyGo = function (delta) {
        delta = Number(delta) || 0;
        if (delta === 0)
            native.request(REQUEST_RELOAD, undefined, 0, 0);
        else
            native.request(REQUEST_HISTORY_GO, undefined, delta, 0);
    };
    var history = {
        get length() { return native.historyLength(); },
        get state() { return historyState; },
        scrollRestoration: 'auto',
        back: function () { historySteps(this).go(-1); },
        forward: function () { historySteps(this).go(1); },
        go: function (delta) { historySteps(this).go(delta); },
        pushState: function (state, unused, url) { historySteps(this).change(state, url, REQUEST_HISTORY_PUSH); },
        replaceState: function (state, unused, url) { historySteps(this).change(state, url, REQUEST_HISTORY_REPLACE); },
    };
    Object.setPrototypeOf(history, interfacePrototype('History'));
    histories.set(history, { change: changeState, go: historyGo });
    function changeState(state, url, kind) {
        var current = currentRecord();
        var next = native.url();
        if (url !== undefined && url !== null) {
            var record = parseUrl(String(url), current);
            if (!record)
                throw domError('SecurityError', "'" + url + "' is not a valid URL");
            var target = new (urlModule().URL)(serialize(record));
            if (target.origin !== new (urlModule().URL)(native.url()).origin)
                throw domError('SecurityError', 'pushState/replaceState to another origin');
            next = serialize(record);
        }
        historyState = state === undefined ? null : state;
        native.setUrl(next);
        native.request(kind, next, 0, 0);
    }
    define(global, 'history', history);

    // ---- navigator, screen, viewport ----------------------------------------------------

    // navigator and screen are WebIDL platform objects: every attribute is a getter on the
    // interface prototype and the object itself is an ordinary, extensible object with no own
    // properties. Pages write expandos on them (OneTrust: `navigator.sayswho = ...`, then reads
    // it back; a frozen navigator dropped the write and the read was undefined, #100), and
    // challenge scripts treat own properties on navigator as tampering.
    function platformObject(prototype, values) {
        Object.keys(values).forEach(function (name) {
            var value = values[name];
            getter(prototype, name, function () { return value; });
        });
        return Object.create(prototype);
    }
    lazy(global, 'navigator', buildNavigator);
    function buildNavigator() {
    var languages = Object.freeze(env().languages.slice());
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
        cookieEnabled: true,  // the process jar (document.cookie, request cookies); false until m7 had one
        doNotTrack: null,
        maxTouchPoints: env().maxTouchPoints,
        hardwareConcurrency: env().hardwareConcurrency,
        deviceMemory: env().deviceMemory,
        webdriver: false,
        pdfViewerEnabled: false,
    };
    // NavigatorPlugins (HTML): with no inline PDF viewer, plugins and mimeTypes are empty arrays,
    // the same object on every read; refresh() does nothing.
    var pluginArray = Object.create(interfacePrototype('PluginArray'));
    var mimeTypeArray = Object.create(interfacePrototype('MimeTypeArray'));
    [interfacePrototype('PluginArray'), interfacePrototype('MimeTypeArray')].forEach(function (arrayPrototype) {
        getter(arrayPrototype, 'length', function () { return 0; });
        define(arrayPrototype, 'item', function item(index) { return null; });
        define(arrayPrototype, 'namedItem', function namedItem(name) { return null; });
    });
    define(interfacePrototype('PluginArray'), 'refresh', function refresh() {});
    navigatorValues.plugins = pluginArray;
    navigatorValues.mimeTypes = mimeTypeArray;
    var prototype = interfacePrototype('Navigator');
    define(prototype, 'javaEnabled', function javaEnabled() { return false; });
    // net.js does the work.
    define(prototype, 'sendBeacon', function sendBeacon(url, data) {
        return netModule().sendBeacon.apply(undefined, arguments);
    });
    // navigator.clipboard (#133): writeText hands the text to the shell for the system clipboard
    // (a page request, as downloads are); there is no permission prompt and no user-activation
    // check. Reading is refused, as a browser that was denied the permission does.
    var clipboardPrototype = interfacePrototype('Clipboard');
    define(clipboardPrototype, 'writeText', function writeText(text) {
        native.clipboardWrite(String(text));
        return Promise.resolve();
    });
    var refuseRead = function () { return Promise.reject(domError('NotAllowedError', 'Read permission denied.')); };
    define(clipboardPrototype, 'readText', refuseRead);
    define(clipboardPrototype, 'read', refuseRead);
    define(clipboardPrototype, 'write', function write() { return Promise.reject(domError('NotAllowedError', 'Write permission denied.')); });
    navigatorValues.clipboard = Object.create(clipboardPrototype);
    getter(prototype, 'permissions', function () { return webapisModule().permissions; });
    // [SecureContext] members are not there at all on an insecure page, so 'mediaDevices' in
    // navigator is false, as in a browser. The page's URL is settled by the time navigator is
    // first read. getGamepads: no gamepad is connected, and there is no empty slot to report.
    if (global.isSecureContext) {
        getter(prototype, 'mediaDevices', function () { return webapisModule().mediaDevices; });
        getter(prototype, 'storage', function () { return webapisModule().storage; });
        define(prototype, 'getGamepads', function getGamepads() { return []; });
    }
    return platformObject(prototype, navigatorValues);
    }

    lazy(global, 'screen', function () { return platformObject(interfacePrototype('Screen'), {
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
    // visualViewport: the layout viewport here (no pinch zoom, scale 1). Its resize/scroll
    // events never fire (kagi only registers for them).
    lazy(global, 'visualViewport', function () {
        var nothing = function () {};
        var viewport = {
            get width() { return native.viewport()[0]; },
            get height() { return native.viewport()[1]; },
            get pageLeft() { return native.viewport()[2]; },
            get pageTop() { return native.viewport()[3]; },
            offsetLeft: 0, offsetTop: 0, scale: 1, onresize: null, onscroll: null,
            addEventListener: nothing, removeEventListener: nothing, dispatchEvent: function () { return true; }
        };
        return Object.freeze(Object.setPrototypeOf(viewport, interfacePrototype('VisualViewport')));
    });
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
    // A top-level page has no container; a frame's is set by the core (js_seam.c install_frame).
    define(global, 'frameElement', null);
    define(global, 'frames', global);
    // window.open, HTML's window open steps (#111: YouTube's player opens channel pages with it).
    // Each tab is its own context here, with no WindowProxy reaching across, so a new tab opens
    // as if with noopener and the caller gets null. _self, _parent and _top all name this tab
    // (no page here sits in a frame that owns it): it navigates, and the answer is this window.
    // A new tab needs a tap in the last few seconds and uses it up; anything else is a blocked
    // popup, answered with null, which is what pages already expect from popup blockers.
    define(global, 'open', function open(url, target, features) {
        void features;
        var text = url === undefined ? '' : String(url);
        var name = target === undefined || String(target) === '' ? '_blank' : String(target);
        var record = null;
        if (text !== '') {
            record = parseUrl(text, currentRecord());
            if (!record)
                throw domError('SyntaxError', "'" + text + "' is not a valid URL");
        }
        var lower = name.toLowerCase();
        if (lower === '_self' || lower === '_parent' || lower === '_top') {
            if (record)
                navigateTo(serialize(record), false);
            return global;
        }
        // about:blank in a new tab (an empty url) is a window the opener would then write into;
        // without a WindowProxy it would stay empty, so it is not opened.
        if (record)
            native.request(REQUEST_OPEN, serialize(record), 0, 0);
        return null;
    });
    define(global, 'opener', null);
    define(global, 'closed', false);
    define(global, 'name', '');
    // Secure Contexts' "potentially trustworthy" origins: https/wss, file, and loopback hosts
    // (127.0.0.0/8, [::1], localhost and *.localhost). Ancestor frames are not consulted.
    getter(global, 'isSecureContext', function () {
        return /^(https|wss|file):/.test(native.url()) ||
            /^(http|ws):\/\/([^\/?#@]*@)?(localhost|[^\/?#:]*\.localhost|127\.\d{1,3}\.\d{1,3}\.\d{1,3}|\[::1\])(:\d*)?([\/?#]|$)/i.test(native.url());
    });
    getter(global, 'origin', function () { return new (urlModule().URL)(native.url()).origin; });

    // ---- time and frames ---------------------------------------------------------------

    // The time origin is the navigation's fetch start when the shell told us (its request
    // times, native.timing), else the page's start; performance.now() counts from it.
    var shellTimes = native.timing();
    var pageStart = shellTimes[3];
    var timeOrigin = shellTimes[0] > 0 ? shellTimes[0] : pageStart;
    var lifecycle = {};  // wall clock ms of DOMContentLoaded and load, as they happen
    function navigationTiming() {
        var fetchStart = timeOrigin;
        var responseStart = shellTimes[1] > 0 ? shellTimes[1] : pageStart;
        var responseEnd = shellTimes[2] > 0 ? shellTimes[2] : pageStart;
        return {
            navigationStart: fetchStart, fetchStart: fetchStart, domainLookupStart: fetchStart, domainLookupEnd: fetchStart,
            connectStart: fetchStart, connectEnd: fetchStart, secureConnectionStart: 0, requestStart: fetchStart,
            responseStart: responseStart, responseEnd: responseEnd, domLoading: pageStart, domInteractive: lifecycle.contentLoaded || 0,
            domContentLoadedEventStart: lifecycle.contentLoaded || 0, domContentLoadedEventEnd: lifecycle.contentLoadedEnd || 0,
            domComplete: lifecycle.load || 0, loadEventStart: lifecycle.load || 0, loadEventEnd: lifecycle.loadEnd || 0,
            redirectStart: 0, redirectEnd: 0, unloadEventStart: 0, unloadEventEnd: 0
        };
    }
    // The navigation entry is a PerformanceNavigationTiming, under PerformanceResourceTiming
    // and PerformanceEntry as in browsers.
    function navigationTimingPrototype() {
        var entry = interfacePrototype('PerformanceEntry');
        var resource = interfacePrototype('PerformanceResourceTiming', entry);
        if (!Object.prototype.hasOwnProperty.call(resource, 'serverTiming'))
            getter(resource, 'serverTiming', function () { return serverTimingOf(this); });
        return interfacePrototype('PerformanceNavigationTiming', resource);
    }
    // serverTiming (#190): the document's Server-Timing header, parsed on first read and kept per
    // entry (a FrozenArray is the same object every time). Only the navigation entry exists, and
    // the shell hands over the top document's header (native.serverTiming; "" in a frame).
    // Metric = token *( ";" param ), params name=token|quoted-string; dur that is no number reads
    // 0 and a metric without a token name is dropped, as browsers do.
    var serverTimingArrays = new WeakMap();
    var serverTimingFields = new WeakMap();
    function splitOutsideQuotes(text, separator) {
        var parts = [];
        var quoted = false;
        var start = 0;
        for (var index = 0; index < text.length; index++) {
            var character = text[index];
            if (quoted && character === '\\')
                index++;
            else if (character === '"')
                quoted = !quoted;
            else if (!quoted && character === separator) {
                parts.push(text.slice(start, index));
                start = index + 1;
            }
        }
        parts.push(text.slice(start));
        return parts;
    }
    function serverTimingValue(text) {
        text = text.trim();
        if (text.length >= 2 && text[0] === '"' && text[text.length - 1] === '"')
            return text.slice(1, -1).replace(/\\(.)/g, '$1');
        return text;
    }
    function parseServerTiming(text) {
        var metrics = [];
        splitOutsideQuotes(text, ',').forEach(function (metric) {
            var pieces = splitOutsideQuotes(metric, ';');
            var name = pieces[0].trim();
            if (!/^[!#$%&'*+.^_`|~0-9A-Za-z-]+$/.test(name))
                return;
            var duration = 0;
            var description = '';
            for (var index = 1; index < pieces.length; index++) {
                var equals = pieces[index].indexOf('=');
                if (equals < 0)
                    continue;
                var key = pieces[index].slice(0, equals).trim().toLowerCase();
                var value = serverTimingValue(pieces[index].slice(equals + 1));
                if (key === 'dur')
                    duration = isFinite(parseFloat(value)) ? parseFloat(value) : 0;
                else if (key === 'desc')
                    description = value;
            }
            var timing = Object.create(interfacePrototype('PerformanceServerTiming'));
            serverTimingFields.set(timing, { name: name, duration: duration, description: description });
            metrics.push(timing);
        });
        return Object.freeze(metrics);
    }
    function serverTimingOf(entry) {
        if (!Object.prototype.hasOwnProperty.call(entry, 'entryType') || entry.entryType !== 'navigation')
            return Object.freeze([]);
        var cached = serverTimingArrays.get(entry);
        if (!cached) {
            cached = parseServerTiming(native.serverTiming());
            serverTimingArrays.set(entry, cached);
        }
        return cached;
    }
    ['name', 'duration', 'description'].forEach(function (key) {
        getter(interfacePrototype('PerformanceServerTiming'), key, function () {
            var fields = serverTimingFields.get(this);
            if (fields === undefined)
                throw new TypeError('Illegal invocation');
            return fields[key];
        });
    });
    define(interfacePrototype('PerformanceServerTiming'), 'toJSON', function toJSON() {
        var fields = serverTimingFields.get(this);
        if (fields === undefined)
            throw new TypeError('Illegal invocation');
        return { name: fields.name, duration: fields.duration, description: fields.description };
    });
    exposeInterface('PerformanceServerTiming');
    exposeInterface('PerformanceEntry');
    exposeInterface('PerformanceResourceTiming', function () { return Object.getPrototypeOf(navigationTimingPrototype()); });
    exposeInterface('PerformanceNavigationTiming', navigationTimingPrototype);
    function navigationEntry() {
        var timing = navigationTiming();
        var relative = function (value) { return value ? value - timeOrigin : 0; };
        return Object.setPrototypeOf({
            name: native.url(), entryType: 'navigation', startTime: 0, initiatorType: 'navigation', type: 'navigate',
            duration: relative(timing.loadEventEnd), fetchStart: 0, requestStart: 0, responseStart: relative(timing.responseStart),
            responseEnd: relative(timing.responseEnd), domInteractive: relative(timing.domInteractive),
            domContentLoadedEventStart: relative(timing.domContentLoadedEventStart), domContentLoadedEventEnd: relative(timing.domContentLoadedEventEnd),
            domComplete: relative(timing.domComplete), loadEventStart: relative(timing.loadEventStart), loadEventEnd: relative(timing.loadEventEnd),
            redirectCount: 0, transferSize: 0, encodedBodySize: 0, decodedBodySize: 0, toJSON: function () { return this; }
        }, navigationTimingPrototype());
    }
    // User Timing (#100): marks and measures, kept in insertion order for the page's life (the
    // spec's user timing buffer has no limit) and queued to the observers. Facebook's login
    // page observes 'mark' and was told "no supported entry type in [mark]". The entries keep
    // their fields in entryFields and read them through getters on the interface prototypes,
    // as WebIDL attributes do; the prototypes get those getters on the first mark or measure.
    var userTimingEntries = [];
    var entryFields = new WeakMap();
    var userTimingPrototypes = null;
    function userTimingPrototype(entryType) {
        if (!userTimingPrototypes) {
            var entry = interfacePrototype('PerformanceEntry');
            ['name', 'entryType', 'startTime', 'duration'].forEach(function (key) {
                getter(entry, key, function () {
                    var fields = entryFields.get(this);
                    return fields === undefined ? undefined : fields[key];
                });
            });
            define(entry, 'toJSON', function toJSON() {
                return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration };
            });
            userTimingPrototypes = { mark: interfacePrototype('PerformanceMark', entry), measure: interfacePrototype('PerformanceMeasure', entry) };
            ['mark', 'measure'].forEach(function (type) {
                getter(userTimingPrototypes[type], 'detail', function () {
                    var fields = entryFields.get(this);
                    return fields === undefined ? undefined : fields.detail;
                });
            });
        }
        return userTimingPrototypes[entryType];
    }
    // The entry's own copy of detail (StructuredSerialize, then deserialize): a DataCloneError
    // for what cannot be cloned.
    function userTimingEntry(entryType, name, startTime, duration, detail) {
        var entry = Object.create(userTimingPrototype(entryType));
        entryFields.set(entry, {
            name: name, entryType: entryType, startTime: startTime, duration: duration,
            detail: detail === undefined || detail === null ? null : native.structuredClone(detail, undefined)
        });
        return entry;
    }
    // The read-only attributes of PerformanceTiming: on a Window these name navigation times,
    // not marks.
    var timingAttributes = ['navigationStart', 'unloadEventStart', 'unloadEventEnd', 'redirectStart', 'redirectEnd', 'fetchStart',
        'domainLookupStart', 'domainLookupEnd', 'connectStart', 'connectEnd', 'secureConnectionStart', 'requestStart', 'responseStart',
        'responseEnd', 'domLoading', 'domInteractive', 'domContentLoadedEventStart', 'domContentLoadedEventEnd', 'domComplete',
        'loadEventStart', 'loadEventEnd'];
    function timeStamp(value, what) {
        var number = +value;
        if (!isFinite(number))
            throw new TypeError("Failed to execute '" + what + "' on 'Performance': The provided double value is non-finite.");
        if (number < 0)
            throw new TypeError("Failed to execute '" + what + "' on 'Performance': '" + what + "' cannot have a negative time stamp.");
        return number;
    }
    function createMark(name, options) {
        name = String(name);
        if (timingAttributes.indexOf(name) >= 0)
            throw domError('SyntaxError', "Failed to execute 'mark' on 'Performance': '" + name + "' is part of the PerformanceTiming interface, and cannot be used as a mark name.");
        options = options === undefined || options === null ? {} : options;
        var startTime = options.startTime !== undefined ? timeStamp(options.startTime, 'mark') : performance.now();
        return userTimingEntry('mark', name, startTime, 0, options.detail);
    }
    // "Convert a mark to a timestamp": a navigation time by its PerformanceTiming name (0 there
    // means it has not happened yet), the newest mark of that name, or a number as it is.
    function markTime(mark) {
        if (typeof mark === 'number')
            return timeStamp(mark, 'measure');
        mark = String(mark);
        if (timingAttributes.indexOf(mark) >= 0) {
            var timing = navigationTiming();
            if (!timing[mark])
                throw domError('InvalidAccessError', "Failed to execute 'measure' on 'Performance': '" + mark + "' is empty: either the event hasn't happened yet, or it would provide cross-origin timing information.");
            return timing[mark] - timing.navigationStart;
        }
        for (var index = userTimingEntries.length - 1; index >= 0; index--) {
            var fields = entryFields.get(userTimingEntries[index]);
            if (fields.entryType === 'mark' && fields.name === mark)
                return fields.startTime;
        }
        throw domError('SyntaxError', "Failed to execute 'measure' on 'Performance': The mark '" + mark + "' does not exist.");
    }
    function addUserTimingEntry(entry) {
        userTimingEntries.push(entry);
        performanceObservers.forEach(function (observer) { queuePerformanceEntries(observer, [entry]); });
        return entry;
    }
    function clearUserTiming(entryType) {
        return function (name) {
            userTimingEntries = userTimingEntries.filter(function (entry) {
                var fields = entryFields.get(entry);
                return fields.entryType !== entryType || (name !== undefined && fields.name !== String(name));
            });
        };
    }
    // The page's timeline: the navigation entry, then marks and measures, by start time (a
    // stable sort keeps insertion order among equal times).
    function timeline(keep) {
        var entries = [navigationEntry()].concat(userTimingEntries).filter(keep);
        return entries.sort(function (a, b) { return a.startTime - b.startTime; });
    }
    lazy(global, 'PerformanceMark', function () {
        var PerformanceMark = function PerformanceMark(name, options) {
            if (!new.target) throw new TypeError("Failed to construct 'PerformanceMark': Please use the 'new' operator");
            if (arguments.length < 1) throw new TypeError("Failed to construct 'PerformanceMark': 1 argument required, but only 0 present.");
            return createMark(name, options);
        };
        PerformanceMark.prototype = userTimingPrototype('mark');
        define(PerformanceMark.prototype, 'constructor', PerformanceMark);
        return PerformanceMark;
    });
    exposeInterface('PerformanceMeasure', function () { return userTimingPrototype('measure'); });
    var performance = {
        now: function () { return native.now() + (pageStart - timeOrigin); },
        timeOrigin: timeOrigin,
        mark: function mark(name, options) {
            if (arguments.length < 1) throw new TypeError("Failed to execute 'mark' on 'Performance': 1 argument required, but only 0 present.");
            return addUserTimingEntry(createMark(name, options));
        },
        measure: function measure(name, startOrOptions, endMark) {
            if (arguments.length < 1) throw new TypeError("Failed to execute 'measure' on 'Performance': 1 argument required, but only 0 present.");
            name = String(name);
            // (DOMString or PerformanceMeasureOptions): undefined, null and objects are the
            // dictionary, anything else a mark name.
            var options = startOrOptions === undefined || startOrOptions === null || typeof startOrOptions === 'object' || typeof startOrOptions === 'function'
                ? (startOrOptions || {}) : null;
            var startMark = options ? undefined : String(startOrOptions);
            var hasStart = options !== null && options.start !== undefined;
            var hasEnd = options !== null && options.end !== undefined;
            var hasDuration = options !== null && options.duration !== undefined;
            if (options && (hasStart || hasEnd || hasDuration || options.detail !== undefined)) {
                if (endMark !== undefined)
                    throw new TypeError("Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, |end_mark| must not be passed.");
                if (!hasStart && !hasEnd)
                    throw new TypeError("Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, at least one of its 'start' or 'end' properties must be present.");
                if (hasStart && hasDuration && hasEnd)
                    throw new TypeError("Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, it must not have all of its 'start', 'duration', and 'end' properties defined");
            }
            // (DOMString or DOMHighResTimeStamp) members: a number stays a time, the rest is a name.
            var member = function (value) { return typeof value === 'number' ? value : String(value); };
            var endTime;
            if (endMark !== undefined)
                endTime = markTime(String(endMark));
            else if (hasEnd)
                endTime = markTime(member(options.end));
            else if (hasStart && hasDuration)
                endTime = markTime(member(options.start)) + markTime(+options.duration);
            else
                endTime = performance.now();
            var startTime;
            if (hasStart)
                startTime = markTime(member(options.start));
            else if (hasDuration && hasEnd)
                startTime = markTime(member(options.end)) - markTime(+options.duration);
            else if (startMark !== undefined)
                startTime = markTime(startMark);
            else
                startTime = 0;
            return addUserTimingEntry(userTimingEntry('measure', name, startTime, endTime - startTime, options ? options.detail : undefined));
        },
        clearMarks: clearUserTiming('mark'),
        clearMeasures: clearUserTiming('measure'),
        getEntries: function getEntries() {
            return timeline(function () { return true; });
        },
        getEntriesByName: function getEntriesByName(name, type) {
            name = String(name);
            return timeline(function (entry) { return entry.name === name && (type === undefined || entry.entryType === String(type)); });
        },
        getEntriesByType: function getEntriesByType(type) {
            type = String(type);
            return timeline(function (entry) { return entry.entryType === type; });
        },
        // Resource Timing's buffer controls. This timeline records no resource entries, so the
        // buffer can never fill: the size is kept for nobody and clearing has nothing to drop.
        // They exist because scripts call them unguarded (#161: Taboola's request path threw
        // here and took a path no other browser takes).
        setResourceTimingBufferSize: function setResourceTimingBufferSize(maxSize) {
            if (arguments.length < 1) throw new TypeError("Failed to execute 'setResourceTimingBufferSize' on 'Performance': 1 argument required, but only 0 present.");
        },
        clearResourceTimings: function clearResourceTimings() {},
        toJSON: function () { return { timeOrigin: timeOrigin, timing: navigationTiming() }; },
    };
    Object.defineProperty(performance, 'timing', { get: navigationTiming, enumerable: true, configurable: true });
    Object.defineProperty(performance, 'navigation', { value: { type: 0, redirectCount: 0 }, enumerable: true, configurable: true });
    Object.setPrototypeOf(performance, interfacePrototype('Performance'));
    define(global, 'performance', performance);
    if (global.document) {
        global.document.addEventListener('DOMContentLoaded', function () { lifecycle.contentLoaded = Date.now(); lifecycle.contentLoadedEnd = Date.now(); });
        global.addEventListener('load', function () {
            lifecycle.load = Date.now();
            lifecycle.loadEnd = Date.now();
            if (performanceObservers.length) {
                var entry = navigationEntry();
                performanceObservers.forEach(function (observer) { queuePerformanceEntries(observer, [entry]); });
            }
        });
    }

    // PerformanceObserver (#76): Cloudflare's challenge observes entryTypes ['resource',
    // 'navigation'] and died on `new PerformanceObserver` ("not a function"). This page
    // timeline has the navigation entry and, since #100, marks and measures (fetches are timed
    // by the shell, not here: no resource entries yet). The navigation entry is queued to the
    // observers registered by the end of the load event, as browsers do, and replayed to
    // observe({type: 'navigation', buffered: true}). Callbacks run as a task, with the
    // entries in a PerformanceObserverEntryList.
    var performanceObservers = [];
    var supportedEntryTypes = Object.freeze(['mark', 'measure', 'navigation']);
    var entryListPrototype = null;
    function entryList(entries) {
        if (!entryListPrototype) {
            entryListPrototype = interfacePrototype('PerformanceObserverEntryList');
            define(entryListPrototype, 'getEntries', function () { return this._entries.slice(); });
            define(entryListPrototype, 'getEntriesByType', function (type) {
                return this._entries.filter(function (entry) { return entry.entryType === String(type); });
            });
            define(entryListPrototype, 'getEntriesByName', function (name, type) {
                return this._entries.filter(function (entry) { return entry.name === String(name) && (type === undefined || entry.entryType === String(type)); });
            });
        }
        var list = Object.create(entryListPrototype);
        Object.defineProperty(list, '_entries', { value: entries });
        return list;
    }
    function queuePerformanceEntries(observer, entries) {
        entries = entries.filter(function (entry) { return observer._types.indexOf(entry.entryType) >= 0; });
        if (!entries.length) return;
        observer._buffer = observer._buffer.concat(entries);
        if (observer._queued) return;
        observer._queued = true;
        intrinsics.setTimeout(function () {
            observer._queued = false;
            if (!observer._buffer.length) return;
            var delivered = observer._buffer;
            observer._buffer = [];
            try {
                observer._callback.call(observer, entryList(delivered), observer, { droppedEntriesCount: 0 });
            } catch (error) {
                reportError(error);
            }
        }, 0);
    }
    exposeInterface('PerformanceObserverEntryList');
    lazy(global, 'PerformanceObserver', function () {
        var PerformanceObserver = function PerformanceObserver(callback) {
            if (!new.target) throw new TypeError("Failed to construct 'PerformanceObserver': Please use the 'new' operator");
            if (typeof callback !== 'function') throw new TypeError("Failed to construct 'PerformanceObserver': parameter 1 is not of type 'Function'.");
            Object.defineProperty(this, '_callback', { value: callback });
            Object.defineProperty(this, '_types', { value: [], writable: true });
            Object.defineProperty(this, '_buffer', { value: [], writable: true });
            Object.defineProperty(this, '_mode', { value: null, writable: true });
            Object.defineProperty(this, '_queued', { value: false, writable: true });
        };
        var prototype = interfacePrototype('PerformanceObserver');
        PerformanceObserver.prototype = prototype;
        define(prototype, 'constructor', PerformanceObserver);
        Object.defineProperty(PerformanceObserver, 'supportedEntryTypes', { get: function () { return supportedEntryTypes; }, configurable: true, enumerable: true });
        define(prototype, 'observe', function observe(options) {
            options = options || {};
            var hasList = options.entryTypes !== undefined;
            var hasType = options.type !== undefined;
            if (!hasList && !hasType)
                throw new TypeError("Failed to execute 'observe' on 'PerformanceObserver': either an 'entryTypes' or a 'type' member must be present.");
            if (hasList && (hasType || options.buffered !== undefined))
                throw new TypeError("Failed to execute 'observe' on 'PerformanceObserver': An observe() call must not include both entryTypes and type arguments.");
            var mode = hasList ? 'multiple' : 'single';
            if (this._mode && this._mode !== mode)
                throw domError('InvalidModificationError', "Failed to execute 'observe' on 'PerformanceObserver': This observer has already been called with " +
                               (this._mode === 'multiple' ? 'entryTypes' : 'type') + '.');
            var types = (hasList ? Array.prototype.slice.call(options.entryTypes) : [options.type]).map(String).filter(function (type) {
                return supportedEntryTypes.indexOf(type) >= 0;
            });
            if (!types.length) {
                global.console.warn('PerformanceObserver.observe: no supported entry type in ' + (hasList ? '[' + options.entryTypes + ']' : options.type) + '; ignored.');
                return;
            }
            this._mode = mode;
            if (hasList) {
                this._types = types;
            } else if (this._types.indexOf(types[0]) < 0) {
                this._types = this._types.concat(types);
            }
            if (performanceObservers.indexOf(this) < 0) performanceObservers.push(this);
            // The navigation entry exists once the load event ended (lifecycle.loadEnd).
            if (hasType && options.buffered) {
                var type = types[0];
                if (type === 'navigation')
                    queuePerformanceEntries(this, lifecycle.loadEnd ? [navigationEntry()] : []);
                else
                    queuePerformanceEntries(this, userTimingEntries.filter(function (entry) { return entry.entryType === type; }));
            }
        });
        define(prototype, 'disconnect', function disconnect() {
            var index = performanceObservers.indexOf(this);
            if (index >= 0) performanceObservers.splice(index, 1);
            this._buffer = [];
            this._types = [];
            this._mode = null;
        });
        define(prototype, 'takeRecords', function takeRecords() {
            var records = this._buffer;
            this._buffer = [];
            return records;
        });
        return PerformanceObserver;
    });

    function reportError(error) {
        native.reportError(error);
    }
    define(global, 'reportError', reportError);
    // Modal dialogs are not shown: alert's text goes to the console, confirm says no and
    // prompt gives nothing, as if the user had dismissed each at once.
    define(global, 'alert', function (message) { console.log('[alert] ' + (message === undefined ? '' : String(message))); });
    define(global, 'confirm', function () { return false; });
    define(global, 'prompt', function () { return null; });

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
        return intrinsics.setTimeout(function () { callback({ didTimeout: false, timeRemaining: function () { return 0; } }); }, 1);
    });
    define(global, 'cancelIdleCallback', function (id) { intrinsics.clearTimeout(id); });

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
    // native.atob: the decode is in C (js_web.c says why); undefined means not base64.
    define(global, 'atob', function (text) {
        var output = native.atob(String(text));
        if (output === undefined)
            throw domError('InvalidCharacterError', 'atob: not valid base64');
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
        function origin() { return new (urlModule().URL)(native.url()).origin; }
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
        var target = Object.create(interfacePrototype('Storage'));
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
        return Object.setPrototypeOf({
            matches: false, media: String(query), onchange: null,
            addListener: function () {}, removeListener: function () {},
            addEventListener: function () {}, removeEventListener: function () {},
            dispatchEvent: function () { return false; },
        }, interfacePrototype('MediaQueryList'));
    });
    // Real computed values for the properties style.c computes ("" for the rest); camelCase
    // and dashed names both work, like a CSSStyleDeclaration.
    define(global, 'getComputedStyle', function (element) {
        function dashed(name) {
            return String(name).replace(/[A-Z]/g, function (letter) { return '-' + letter.toLowerCase(); });
        }
        // width/height: the used size in px when the element is laid out, as browsers resolve
        // them (the content box, or the border box under box-sizing: border-box); "auto"
        // would be NaN to every script that parses it.
        function value(name) {
            if ((name === 'width' || name === 'height') && native.box) {
                var box = native.box(element);
                if (box) {
                    var sides = name === 'width' ? ['left', 'right'] : ['top', 'bottom'];
                    var size = box[name === 'width' ? 2 : 3];
                    if (native.computed(element, 'box-sizing') !== 'border-box') {
                        for (var index = 0; index < 2; index++) {
                            size -= parseFloat(native.computed(element, 'padding-' + sides[index])) || 0;
                            size -= parseFloat(native.computed(element, 'border-' + sides[index] + '-width')) || 0;
                        }
                    }
                    return Math.max(0, Math.round(size * 1000) / 1000) + 'px';
                }
            }
            return native.computed(element, name);
        }
        var declaration = {
            getPropertyValue: function (name) { return value(dashed(name)); },
        };
        return new Proxy(declaration, {
            get: function (target, property) {
                if (property in target)
                    return target[property];
                if (typeof property !== 'string')
                    return undefined;
                return value(dashed(property));
            },
        });
    });

    // The CSS namespace (CSSOM, css-conditional). supports() answers whether this engine keeps a
    // declaration (native.cssSupports: the rule sheets go through), so a page's feature checks see
    // what it really does; selector() asks the selector parser. escape() is CSSOM's "serialize an
    // identifier". Built on first use (YouTube reads CSS.supports at start-up, #93).
    lazy(global, 'CSS', function () {
        var space = ' \t\n\r\f';
        var declaration = function (name, value, important) {
            value = value.trim();
            if (important)
                value = value.replace(/![ \t\n\r\f]*important$/i, '').trim();
            else if (/![ \t\n\r\f]*important$/i.test(value))
                return false;
            return native.cssSupports(/^--/.test(name) ? name : name.toLowerCase(), value);
        };
        // selector() takes one <complex-selector>: a list (a top-level comma) is not one.
        var selector = function (text) {
            var depth = 0;
            for (var index = 0; index < text.length; index++) {
                if (text[index] === '(' || text[index] === '[')
                    depth++;
                else if (text[index] === ')' || text[index] === ']')
                    depth--;
                else if (text[index] === ',' && depth === 0)
                    return false;
            }
            try {
                global.document.createDocumentFragment().querySelector(text);
                return true;
            } catch (error) {
                return false;
            }
        };
        // A <supports-condition>: true or false, null when text is not one.
        var condition = function (text) {
            var position = 0;
            var skip = function () {
                while (position < text.length && space.indexOf(text[position]) >= 0)
                    position++;
            };
            // The contents of the parenthesized block opening at position; position moves past it.
            var block = function () {
                var depth = 0;
                for (var index = position; index < text.length; index++) {
                    var character = text[index];
                    if (character === '"' || character === "'") {
                        index = text.indexOf(character, index + 1);
                        if (index < 0)
                            return null;
                    } else if (character === '(') {
                        depth++;
                    } else if (character === ')' && --depth === 0) {
                        var contents = text.slice(position + 1, index);
                        position = index + 1;
                        return contents;
                    }
                }
                return null;
            };
            var inParens = function () {
                skip();
                var name = /^[A-Za-z-][A-Za-z0-9-]*(?=\()/.exec(text.slice(position));
                if (name) {
                    position += name[0].length;
                    var argument = block();
                    if (argument === null)
                        return null;
                    return name[0].toLowerCase() === 'selector' ? selector(argument) : false;
                }
                if (text[position] !== '(')
                    return null;
                var contents = block();
                if (contents === null)
                    return null;
                var nested = condition(contents);
                if (nested !== null)
                    return nested;
                var colon = contents.indexOf(':');
                var property = colon > 0 ? contents.slice(0, colon).trim() : '';
                if (/^(--|-?[A-Za-z_])[A-Za-z0-9_-]*$/.test(property))
                    return declaration(property, contents.slice(colon + 1), true);
                return false;  // <general-enclosed>: a valid condition this engine does not know
            };
            skip();
            if (/^not[ \t\n\r\f]/i.test(text.slice(position))) {
                position += 3;
                var negated = inParens();
                skip();
                return negated === null || position < text.length ? null : !negated;
            }
            var result = inParens();
            if (result === null)
                return null;
            var joiner = null;
            for (;;) {
                skip();
                if (position >= text.length)
                    return result;
                var word = /^(and|or)[ \t\n\r\f]/i.exec(text.slice(position));
                if (!word || (joiner !== null && joiner !== word[1].toLowerCase()))
                    return null;
                joiner = word[1].toLowerCase();
                position += word[1].length;
                var next = inParens();
                if (next === null)
                    return null;
                result = joiner === 'and' ? result && next : result || next;
            }
        };
        var namespace = {};
        Object.defineProperty(namespace, Symbol.toStringTag, { value: 'CSS', configurable: true });
        Object.defineProperty(namespace, 'supports', {
            value: function supports(first, second) {
                if (arguments.length >= 2)
                    return declaration(String(first), String(second), false);
                if (arguments.length === 0)
                    throw new TypeError("Failed to execute 'supports' on 'CSS': 1 argument required, but only 0 present.");
                var text = String(first);
                return condition(text) === true || condition('(' + text + ')') === true;
            },
            writable: true, configurable: true, enumerable: true
        });
        Object.defineProperty(namespace, 'escape', {
            value: function escape(identifier) {
                if (arguments.length === 0)
                    throw new TypeError("Failed to execute 'escape' on 'CSS': 1 argument required, but only 0 present.");
                var text = String(identifier);
                var out = '';
                for (var index = 0; index < text.length; index++) {
                    var code = text.charCodeAt(index);
                    var character = text[index];
                    if (code === 0)
                        out += '�';
                    else if ((code >= 1 && code <= 0x1F) || code === 0x7F || (index === 0 && code >= 0x30 && code <= 0x39) ||
                             (index === 1 && code >= 0x30 && code <= 0x39 && text.charCodeAt(0) === 0x2D))
                        out += '\\' + code.toString(16) + ' ';
                    else if (index === 0 && text.length === 1 && code === 0x2D)
                        out += '\\' + character;
                    else if (code >= 0x80 || code === 0x2D || code === 0x5F || /[0-9A-Za-z]/.test(character))
                        out += character;
                    else
                        out += '\\' + character;
                }
                return out;
            },
            writable: true, configurable: true, enumerable: true
        });
        return namespace;
    });

    // ---- console -----------------------------------------------------------------------

    if (global.console) {
        // log/info/warn/error/debug are C's (js_seam.c console_log): the Console Standard's
        // Formatter (#113) runs there, and only when someone looks at the console (#162).
        define(global.console, 'clear', function () { native.clearConsole(); });
        ['trace', 'dir', 'dirxml', 'table', 'group', 'groupCollapsed'].forEach(function (name) {
            if (!global.console[name])
                define(global.console, name, global.console.log);
        });
        ['groupEnd', 'time', 'timeEnd', 'timeLog', 'count', 'countReset', 'assert', 'profile', 'profileEnd'].forEach(function (name) {
            if (!global.console[name])
                define(global.console, name, function () {});
        });
    }

    // ---- MutationObserver, IntersectionObserver: src/js/observers.js, on first use --------

    var observerExports = null;
    var customElementsExports = null;
    function observers() {
        if (!observerExports)
            observerExports = native.module('observers')(native, { define: define, reportError: reportError });
        return observerExports;
    }
    lazy(global, 'MutationObserver', function () { return observers().MutationObserver; });
    lazy(global, 'IntersectionObserver', function () { return observers().IntersectionObserver; });
    lazy(global, 'ResizeObserver', function () { return observers().ResizeObserver; });

    // ---- DOM odds and ends -----------------------------------------------------------------

    // The process cookie jar (src/c/cookie.c): HttpOnly cookies are neither shown nor
    // replaceable from here; an assignment is one Set-Cookie line.
    if (global.document) {
        Object.defineProperty(global.document, 'cookie', {
            get: function () { return native.cookie(); },
            set: function (value) { native.cookie(String(value)); },
            configurable: true
        });
    }

    // Constructors for instanceof checks: their prototype is the real wrapper prototype.
    // There is one element prototype, so HTMLElement and Element are the same set here.
    // tagged: also record the name for Symbol.toStringTag (below), for prototypes that get no
    // own 'constructor' property.
    function illegalConstructor(name, prototype, tagged) {
        var constructor = function () { throw new TypeError('Illegal constructor'); };
        Object.defineProperty(constructor, 'name', { value: name });
        constructor.prototype = prototype;
        define(global, name, constructor);
        if (tagged)
            prototype[interfaceName] = name;
    }
    // Object.prototype.toString gives "[object HTMLDivElement]" as in browsers: Vue's
    // reactive() proxies whatever is tagged plain "Object", and a proxied element fails every
    // native getter (the receiver is the Proxy, not the wrapper). One getter on Node.prototype
    // names the nearest prototype by its own constructor (the per-tag interfaces have one) or
    // by the recorded name. A Symbol.toStringTag property per interface cost 45 us per page,
    // a recorded name on each ~25 us (measured, PROGRESS.md milestone 8).
    var interfaceName = Symbol('interface name');
    var hasOwn = Object.prototype.hasOwnProperty;
    var toStringTag = function () {
        for (var prototype = Object.getPrototypeOf(this); prototype; prototype = Object.getPrototypeOf(prototype)) {
            if (hasOwn.call(prototype, interfaceName)) return prototype[interfaceName];
            if (hasOwn.call(prototype, 'constructor') && typeof prototype.constructor === 'function') return prototype.constructor.name;
        }
        return undefined;
    };
    if (global.document) {
        var elementPrototype = Object.getPrototypeOf(global.document.createElement('div'));
        var nodePrototype = Object.getPrototypeOf(elementPrototype);
        Object.defineProperty(nodePrototype, Symbol.toStringTag, { get: toStringTag, configurable: true });
        illegalConstructor('Node', nodePrototype, true);
        illegalConstructor('Element', elementPrototype, true);
        // Node.baseURI (DOM): the node document's base URL, which is the first <base href>
        // resolved against the document's URL, or that URL. (about:blank and srcdoc documents
        // inheriting their creator's base URL are not modelled: they answer their own URL.)
        getter(nodePrototype, 'baseURI', function () {
            var owner = this.nodeType === 9 ? this : this.ownerDocument;
            var address = owner && owner.URL ? owner.URL : native.url();
            var base = owner && owner.querySelector ? owner.querySelector('base[href]') : null;
            if (base) {
                try {
                    return new (urlModule().URL)(base.getAttribute('href'), address).href;
                } catch (error) {
                    // An href that does not parse leaves the fallback base URL, as HTML's
                    // "set the frozen base URL" does.
                }
            }
            return address;
        });
        // nonce (HTML, HTMLOrSVGElement): an internal slot, not the attribute. Setting or changing
        // the content attribute sets the slot; setting the IDL attribute sets only the slot. The
        // slot is kept here with the attribute value it was set against, so an attribute change
        // after an IDL set wins again. One gap: the attribute set again to that same value is not
        // seen as a change. No CSP, so the attribute is never hidden on insertion.
        var nonceSlots = new WeakMap();
        Object.defineProperty(elementPrototype, 'nonce', {
            get: function () {
                var attribute = this.getAttribute('nonce');
                var slot = nonceSlots.get(this);
                if (slot && slot.attribute === attribute)
                    return slot.value;
                return attribute === null ? '' : attribute;
            },
            set: function (value) {
                nonceSlots.set(this, { value: String(value), attribute: this.getAttribute('nonce') });
            },
            enumerable: true, configurable: true
        });
        // HTMLElement: illegal to construct, except as the super() of a custom element class,
        // which customelements.js answers (construct is set when that module loads).
        var customConstruct = null;
        var HTMLElementConstructor = function HTMLElement() {
            if (customConstruct && new.target)
                return customConstruct(new.target);
            throw new TypeError('Illegal constructor');
        };
        HTMLElementConstructor.prototype = elementPrototype;
        define(global, 'HTMLElement', HTMLElementConstructor);
        elementPrototype[interfaceName] = 'HTMLElement';
        // new Text(data) / new Comment(data): a node of this document, as the DOM says.
        var characterConstructor = function (name, make) {
            var prototype = Object.getPrototypeOf(make(''));
            var constructor = function () {
                if (!new.target) throw new TypeError("Failed to construct '" + name + "': Please use the 'new' operator");
                return make(arguments[0] === undefined ? '' : String(arguments[0]));
            };
            Object.defineProperty(constructor, 'name', { value: name });
            constructor.prototype = prototype;
            define(global, name, constructor);
            prototype[interfaceName] = name;
        };
        characterConstructor('Text', function (data) { return global.document.createTextNode(data); });
        characterConstructor('Comment', function (data) { return global.document.createComment(data); });
        // CharacterData: the interface Text and Comment share, slid in between them and Node,
        // with the DOM's offset methods over data (offsets in UTF-16 units, as the spec says).
        var characterDataPrototype = Object.create(nodePrototype);
        illegalConstructor('CharacterData', characterDataPrototype, true);
        Object.setPrototypeOf(global.Text.prototype, characterDataPrototype);
        Object.setPrototypeOf(global.Comment.prototype, characterDataPrototype);
        // ProcessingInstruction and CDATASection (m10): made by script only, for XML
        // documents (createDocument, new Document()). CDATASection's prototype sits under
        // Text's already (C made it so); the instruction's goes under CharacterData. The
        // standard refuses CDATA in HTML documents: xmlDocuments says which are not.
        var xmlDocuments = new WeakSet();
        var documentMethods = Object.getPrototypeOf(global.document);
        var nativeCreateCDATASection = documentMethods.createCDATASection;
        var instructionPrototype = Object.getPrototypeOf(global.document.createProcessingInstruction('x', ''));
        Object.setPrototypeOf(instructionPrototype, characterDataPrototype);
        illegalConstructor('ProcessingInstruction', instructionPrototype, true);
        illegalConstructor('CDATASection', Object.getPrototypeOf(nativeCreateCDATASection.call(global.document, '')), true);
        define(documentMethods, 'createCDATASection', function createCDATASection(data) {
            if (!xmlDocuments.has(this))
                throw domError('NotSupportedError', "Failed to execute 'createCDATASection' on 'Document': This operation is not supported for HTML documents.");
            return nativeCreateCDATASection.call(this, data);
        });
        var checkOffset = function (node, offset) {
            offset = offset >>> 0;
            if (offset > node.data.length) throw domError('IndexSizeError', 'The offset ' + offset + ' is larger than the data (' + node.data.length + ')');
            return offset;
        };
        Object.defineProperty(characterDataPrototype, 'length', { get: function () { return this.data.length; }, configurable: true, enumerable: true });
        define(characterDataPrototype, 'substringData', function (offset, count) {
            offset = checkOffset(this, offset);
            return this.data.substr(offset, count >>> 0);
        });
        define(characterDataPrototype, 'appendData', function (data) { this.data = this.data + String(data); });
        define(characterDataPrototype, 'insertData', function (offset, data) {
            offset = checkOffset(this, offset);
            this.data = this.data.slice(0, offset) + String(data) + this.data.slice(offset);
        });
        define(characterDataPrototype, 'deleteData', function (offset, count) {
            offset = checkOffset(this, offset);
            this.data = this.data.slice(0, offset) + this.data.slice(offset + (count >>> 0));
        });
        define(characterDataPrototype, 'replaceData', function (offset, count, data) {
            offset = checkOffset(this, offset);
            this.data = this.data.slice(0, offset) + String(data) + this.data.slice(offset + (count >>> 0));
        });
        // moveBefore: insertBefore that keeps a node's state across the move. Nothing here has
        // state the move could lose (no animations, focus is kept by index), so it is insertBefore
        // with moveBefore's extra precondition (both sides connected, or both not).
        define(nodePrototype, 'moveBefore', function (node, child) {
            if (arguments.length < 2) throw new TypeError("Failed to execute 'moveBefore' on 'Node': 2 arguments required");
            if (!node || typeof node.nodeType !== 'number') throw new TypeError("Failed to execute 'moveBefore' on 'Node': parameter 1 is not of type 'Node'");
            if (this.isConnected !== node.isConnected || (this.getRootNode && node.getRootNode && this.getRootNode() !== node.getRootNode() && node.parentNode))
                throw domError('HierarchyRequestError', "Failed to execute 'moveBefore' on 'Node': the node and the new parent are not in the same tree");
            if (node.nodeType !== 1 && node.nodeType !== 3 && node.nodeType !== 8)
                throw domError('HierarchyRequestError', "Failed to execute 'moveBefore' on 'Node': only elements and character data move");
            this.insertBefore(node, child);
        });
        // ShadowRoot's prototype is only reachable through a shadow root: made on first use,
        // so a page that never names it does not pay for a host and a root.
        lazy(global, 'ShadowRoot', function () {
            var prototype = Object.getPrototypeOf(global.document.createElement('div').attachShadow({ mode: 'open' }));
            var constructor = function ShadowRoot() { throw new TypeError('Illegal constructor'); };
            constructor.prototype = prototype;
            prototype[interfaceName] = 'ShadowRoot';
            return constructor;
        });
        // classList and style objects come from C with their own prototypes; their interface
        // objects are made the first time a page names them.
        [['DOMTokenList', 'classList'], ['CSSStyleDeclaration', 'style']].forEach(function (pair) {
            lazy(global, pair[0], function () {
                var prototype = Object.getPrototypeOf(global.document.createElement('div')[pair[1]]);
                var constructor = function () { throw new TypeError('Illegal constructor'); };
                Object.defineProperty(constructor, 'name', { value: pair[0] });
                constructor.prototype = prototype;
                if (!hasOwn.call(prototype, Symbol.toStringTag))
                    Object.defineProperty(prototype, Symbol.toStringTag, { value: pair[0], configurable: true });
                return constructor;
            });
        });
        illegalConstructor('Document', Object.getPrototypeOf(global.document), true);
        illegalConstructor('HTMLDocument', Object.getPrototypeOf(global.document), true);
        // Collections are arrays with item() (snapshots; see getElementsByTagName). NodeList
        // and HTMLCollection share that prototype so instanceof and NodeList.prototype.forEach
        // patches (TodoMVC ES5 helpers.js) work; it gets no constructor property, or every
        // slice()/map() on a collection would construct through it.
        var collectionPrototype = Object.getPrototypeOf(global.document.querySelectorAll('html'));
        illegalConstructor('HTMLCollection', collectionPrototype);
        illegalConstructor('NodeList', collectionPrototype);
        Object.defineProperty(collectionPrototype, Symbol.toStringTag, { value: 'NodeList', configurable: true });
        // SVG elements come from createElementNS (parsed <svg> content is not in the SVG
        // namespace yet). Nothing in SVG is laid out or drawn: getBBox and friends answer
        // zeros so measuring code runs, and every chart is invisible.
        var svgPrototype = Object.create(elementPrototype);
        illegalConstructor('SVGElement', svgPrototype, true);
        illegalConstructor('SVGGraphicsElement', Object.create(svgPrototype), true);
        illegalConstructor('SVGSVGElement', Object.create(global.SVGGraphicsElement.prototype), true);
        native.tagPrototype('#svg', global.SVGGraphicsElement.prototype);
        native.tagPrototype('svg', global.SVGSVGElement.prototype);
        // SVGAnimatedString: what an SVG <a>'s href is. None is made here (parsed SVG is not in
        // the SVG namespace), but VitePress asks `link.href instanceof SVGAnimatedString` for
        // every link it may prefetch (fmhy.net, #126), so the interface has to exist.
        lazy(global, 'SVGAnimatedString', function () {
            var constructor = function SVGAnimatedString() { throw new TypeError('Illegal constructor'); };
            var prototype = constructor.prototype;
            Object.defineProperty(prototype, Symbol.toStringTag, { value: 'SVGAnimatedString', configurable: true });
            ['baseVal', 'animVal'].forEach(function (name) {
                Object.defineProperty(prototype, name, { get: function () { return ''; }, enumerable: true, configurable: true });
            });
            return constructor;
        });
        var zeroBox = function () { return { x: 0, y: 0, width: 0, height: 0 }; };
        define(svgPrototype, 'getBBox', zeroBox);
        define(svgPrototype, 'getComputedTextLength', function () { return 0; });
        define(svgPrototype, 'getTotalLength', function () { return 0; });
        define(svgPrototype, 'getScreenCTM', function () { return { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0 }; });
        // The *NS attribute methods: the namespace is dropped (xlink:href is stored under its
        // qualified name, which is what serialization and most readers use).
        var xlinkSpace = 'http://www.w3.org/1999/xlink';
        var nsName = function (space, name) {
            name = String(name);
            if (space === xlinkSpace && name.indexOf(':') < 0 && this.hasAttribute('xlink:' + name)) return 'xlink:' + name;
            return name;
        };
        // insertAdjacentElement/Text/HTML: one placement rule for the four positions.
        // (testharness.js's results table uses insertAdjacentText.)
        var insertAdjacent = function (element, where, node) {
            var position = String(where).toLowerCase();
            var parent = element.parentNode;
            if (position === 'beforebegin') {
                if (!parent) return null;
                parent.insertBefore(node, element);
            } else if (position === 'afterbegin') {
                element.insertBefore(node, element.firstChild);
            } else if (position === 'beforeend') {
                element.appendChild(node);
            } else if (position === 'afterend') {
                if (!parent) return null;
                parent.insertBefore(node, element.nextSibling);
            } else {
                throw domError('SyntaxError', "'" + where + "' is not one of beforebegin, afterbegin, beforeend, afterend");
            }
            return node;
        };
        define(elementPrototype, 'insertAdjacentElement', function (where, element) { return insertAdjacent(this, where, element); });
        define(elementPrototype, 'insertAdjacentText', function (where, data) {
            insertAdjacent(this, where, this.ownerDocument.createTextNode(String(data)));
        });
        define(elementPrototype, 'insertAdjacentHTML', function (where, html) {
            // Parsed in the context the spec names: the parent for the outside positions.
            var position = String(where).toLowerCase();
            var context = position === 'beforebegin' || position === 'afterend' ? this.parentNode : this;
            if (!context || context.nodeType !== 1) context = this.ownerDocument.createElement('body');
            var holder = this.ownerDocument.createElement(context.localName);
            holder.innerHTML = html;
            var fragment = this.ownerDocument.createDocumentFragment();
            while (holder.firstChild) fragment.appendChild(holder.firstChild);
            insertAdjacent(this, where, fragment);
        });
        define(elementPrototype, 'setAttributeNS', function (space, name, value) { this.setAttribute(String(name), value); });
        define(elementPrototype, 'getAttributeNS', function (space, name) { return this.getAttribute(nsName.call(this, space, name)); });
        define(elementPrototype, 'hasAttributeNS', function (space, name) { return this.hasAttribute(nsName.call(this, space, name)); });
        define(elementPrototype, 'removeAttributeNS', function (space, name) { this.removeAttribute(nsName.call(this, space, name)); });
        define(elementPrototype, 'toggleAttribute', function (name, force) {
            var qualified = String(name);
            var forced = arguments.length > 1 ? Boolean(force) : undefined;
            if (this.hasAttribute(qualified)) {
                if (forced === true) return true;
                this.removeAttribute(qualified);
                return false;
            }
            if (forced === false) return false;
            this.setAttribute(qualified, '');
            return true;
        });
        // The form controls' properties are C getters on the one element prototype
        // (js_dom.c element_functions), but in browsers only the controls have them. A custom
        // element's class (strict code) that assigns this.form = ... must get an own property, as
        // it does in browsers; here it threw "no setter for property" (deepmind.google's footer,
        // every page). The owning elements keep the getter and the assignment does nothing, which
        // is what sloppy code sees in browsers (strict code there throws; not modelled).
        [['form', 'button fieldset input object output select textarea legend option'], ['elements', 'form fieldset'],
         ['options', 'select datalist'], ['length', 'form select']].forEach(function (entry) {
            var name = entry[0];
            var owners = entry[1].split(' ');
            var descriptor = Object.getOwnPropertyDescriptor(elementPrototype, name);
            if (!descriptor || !descriptor.get || descriptor.set) return;
            Object.defineProperty(elementPrototype, name, {
                get: descriptor.get,
                set: function (value) {
                    if (owners.indexOf(this.localName) >= 0) return;
                    Object.defineProperty(this, name, { value: value, writable: true, enumerable: true, configurable: true });
                },
                enumerable: descriptor.enumerable, configurable: true
            });
        });
        // One interface per tag family, each prototype inheriting the element prototype,
        // so `x instanceof HTMLDetailsElement` holds for <details> only (kagi checks it).
        // Tags not listed (section, nav, b...) are plain HTMLElements; tags the tree builder
        // does not know get HTMLUnknownElement.
        var interfaces = {
            HTMLAnchorElement: 'a', HTMLAreaElement: 'area', HTMLAudioElement: 'audio', HTMLBaseElement: 'base',
            HTMLBodyElement: 'body', HTMLBRElement: 'br', HTMLButtonElement: 'button', HTMLCanvasElement: 'canvas',
            HTMLTableCaptionElement: 'caption', HTMLTableColElement: 'col colgroup', HTMLModElement: 'del ins',
            HTMLDetailsElement: 'details', HTMLDialogElement: 'dialog', HTMLDivElement: 'div', HTMLDListElement: 'dl',
            HTMLEmbedElement: 'embed', HTMLFieldSetElement: 'fieldset', HTMLFormElement: 'form',
            HTMLHeadingElement: 'h1 h2 h3 h4 h5 h6', HTMLHeadElement: 'head', HTMLHRElement: 'hr', HTMLHtmlElement: 'html',
            HTMLIFrameElement: 'iframe', HTMLImageElement: 'img', HTMLInputElement: 'input', HTMLLabelElement: 'label', HTMLLegendElement: 'legend',
            HTMLOutputElement: 'output', HTMLMeterElement: 'meter', HTMLDataListElement: 'datalist', HTMLTimeElement: 'time', HTMLDataElement: 'data',
            HTMLLIElement: 'li', HTMLLinkElement: 'link', HTMLMenuElement: 'menu', HTMLMetaElement: 'meta',
            HTMLObjectElement: 'object', HTMLOListElement: 'ol', HTMLOptGroupElement: 'optgroup', HTMLOptionElement: 'option',
            HTMLParagraphElement: 'p', HTMLParamElement: 'param', HTMLPictureElement: 'picture', HTMLPreElement: 'pre listing xmp', HTMLProgressElement: 'progress',
            HTMLQuoteElement: 'q blockquote', HTMLScriptElement: 'script', HTMLSelectElement: 'select', HTMLSlotElement: 'slot', HTMLSourceElement: 'source',
            HTMLSpanElement: 'span', HTMLStyleElement: 'style', HTMLTableElement: 'table', HTMLTableSectionElement: 'tbody thead tfoot',
            HTMLTableCellElement: 'td th', HTMLTemplateElement: 'template', HTMLTextAreaElement: 'textarea',
            HTMLTitleElement: 'title', HTMLTableRowElement: 'tr', HTMLTrackElement: 'track', HTMLUListElement: 'ul',
            HTMLVideoElement: 'video', HTMLUnknownElement: '',
            HTMLFontElement: 'font', HTMLMarqueeElement: 'marquee', HTMLFrameElement: 'frame', HTMLFrameSetElement: 'frameset',
            HTMLDirectoryElement: 'dir'
        };
        // <audio> and <video> share HTMLMediaElement, as in browsers (`x instanceof
        // HTMLMediaElement` picks the media path in players and lazy loaders).
        var mediaPrototype = Object.create(elementPrototype);
        illegalConstructor('HTMLMediaElement', mediaPrototype);
        define(mediaPrototype, 'constructor', global.HTMLMediaElement);
        Object.keys(interfaces).forEach(function (name) {
            var prototype = Object.create(name === 'HTMLAudioElement' || name === 'HTMLVideoElement' ? mediaPrototype : elementPrototype);
            illegalConstructor(name, prototype);
            // The interface constructors are the super() of customized built-ins
            // (class extends HTMLParagraphElement): illegal to call otherwise.
            var builtin = function () {
                if (customConstruct && new.target)
                    return customConstruct(new.target);
                throw new TypeError('Illegal constructor');
            };
            Object.defineProperty(builtin, 'name', { value: name });
            builtin.prototype = prototype;
            define(global, name, builtin);
            Object.defineProperty(prototype, 'constructor', { value: global[name], writable: true, configurable: true });
            interfaces[name].split(' ').forEach(function (tag) { native.tagPrototype(tag, prototype); });
        });
        // The media elements' members (#89): media.js, read on first use; the prototype carries
        // forwarding accessors and methods so a page that never touches a <video> pays nothing.
        // The constants are here (feature checks read them without touching anything).
        var mediaConstants = { NETWORK_EMPTY: 0, NETWORK_IDLE: 1, NETWORK_LOADING: 2, NETWORK_NO_SOURCE: 3, HAVE_NOTHING: 0,
                               HAVE_METADATA: 1, HAVE_CURRENT_DATA: 2, HAVE_FUTURE_DATA: 3, HAVE_ENOUGH_DATA: 4 };
        Object.keys(mediaConstants).forEach(function (name) {
            Object.defineProperty(global.HTMLMediaElement, name, { value: mediaConstants[name], enumerable: true });
            Object.defineProperty(mediaPrototype, name, { value: mediaConstants[name], enumerable: true });
        });
        mediaModule = function () {
            if (!mediaExports)
                mediaExports = native.module('media')(native, { global: global, domError: domError, define: define, reportError: reportError });
            return mediaExports;
        };
        var forwardMedia = function (prototype, group, names) {
            names.forEach(function (name) {
                var methods = ['load', 'canPlayType', 'fastSeek', 'getStartDate', 'play', 'pause', 'addTextTrack', 'setSinkId', 'getVideoPlaybackQuality'];
                if (methods.indexOf(name) >= 0) {
                    define(prototype, name, function () { return mediaModule()[group][name].value.apply(this, arguments); });
                    return;
                }
                Object.defineProperty(prototype, name, {
                    get: function () { return mediaModule()[group][name].get.call(this); },
                    set: function (value) {
                        var entry = mediaModule()[group][name];
                        if (entry.set) entry.set.call(this, value);
                    },
                    configurable: true, enumerable: true
                });
            });
        };
        forwardMedia(mediaPrototype, 'element', ['error', 'src', 'srcObject', 'currentSrc', 'crossOrigin', 'networkState', 'preload', 'buffered',
            'load', 'canPlayType', 'readyState', 'seeking', 'currentTime', 'fastSeek', 'duration', 'getStartDate', 'paused',
            'defaultPlaybackRate', 'playbackRate', 'preservesPitch', 'played', 'seekable', 'ended', 'autoplay', 'loop', 'play', 'pause',
            'controls', 'volume', 'muted', 'defaultMuted', 'textTracks', 'audioTracks', 'videoTracks', 'addTextTrack', 'setSinkId', 'sinkId']);
        forwardMedia(global.HTMLVideoElement.prototype, 'video', ['width', 'height', 'videoWidth', 'videoHeight', 'poster', 'playsInline',
            'disablePictureInPicture', 'getVideoPlaybackQuality']);
        ['MediaSource', 'SourceBuffer', 'SourceBufferList', 'TimeRanges', 'MediaError', 'Audio', 'VideoPlaybackQuality'].forEach(function (name) {
            lazy(global, name, function () { return mediaModule()[name]; });
        });
        // HTMLHyperlinkElementUtils on <a> and <area>: the URL parts of the href, parsed
        // against the document; a setter rewrites the href attribute. No href (or one that
        // does not parse): protocol ":" and every other part "".
        var hyperlinkUrl = function (element) {
            var raw = element.getAttribute('href');
            if (raw === null) return null;
            try {
                return new global.URL(raw, global.location.href);
            } catch (error) {
                return null;
            }
        };
        [global.HTMLAnchorElement.prototype, global.HTMLAreaElement.prototype].forEach(function (prototype) {
            ['protocol', 'username', 'password', 'host', 'hostname', 'port', 'pathname', 'search', 'hash'].forEach(function (name) {
                Object.defineProperty(prototype, name, {
                    get: function () {
                        var url = hyperlinkUrl(this);
                        return url ? url[name] : (name === 'protocol' ? ':' : '');
                    },
                    set: function (value) {
                        var url = hyperlinkUrl(this);
                        if (!url) return;
                        url[name] = value;
                        this.setAttribute('href', url.href);
                    },
                    configurable: true, enumerable: true
                });
            });
            Object.defineProperty(prototype, 'origin', {
                get: function () { var url = hyperlinkUrl(this); return url ? url.origin : ''; }, configurable: true, enumerable: true
            });
            define(prototype, 'toString', function () { return this.href; });
        });
        // <label> (#54): control is the element its for= names when that is labelable, else
        // its first labelable descendant; form is the control's form.
        var labelable = function (element) {
            if (!element || element.namespaceURI !== 'http://www.w3.org/1999/xhtml') return false;
            var name = element.localName;
            if (name === 'input') return String(element.getAttribute('type') || '').toLowerCase() !== 'hidden';
            return name === 'button' || name === 'meter' || name === 'output' || name === 'progress' || name === 'select' || name === 'textarea';
        };
        Object.defineProperty(global.HTMLLabelElement.prototype, 'control', {
            get: function () {
                if (this.hasAttribute('for')) {
                    var named = this.ownerDocument.getElementById(this.getAttribute('for'));
                    return labelable(named) ? named : null;
                }
                var all = this.getElementsByTagName('*');
                for (var index = 0; index < all.length; index++) if (labelable(all[index])) return all[index];
                return null;
            },
            configurable: true, enumerable: true
        });
        Object.defineProperty(global.HTMLLabelElement.prototype, 'form', {
            get: function () { var control = this.control; return control && control.form !== undefined ? control.form : null; },
            configurable: true, enumerable: true
        });
        // <progress>: value and max reflect their attributes (layout paints value / max of
        // the bar). Indeterminate (no value attribute): position -1.
        var progressPrototype = global.HTMLProgressElement.prototype;
        var progressMax = function (element) {
            var max = parseFloat(element.getAttribute('max'));
            return max > 0 && isFinite(max) ? max : 1;
        };
        Object.defineProperty(progressPrototype, 'max', {
            get: function () { return progressMax(this); },
            set: function (value) { if (Number(value) > 0) this.setAttribute('max', String(Number(value))); },
            configurable: true
        });
        Object.defineProperty(progressPrototype, 'value', {
            get: function () {
                var value = parseFloat(this.getAttribute('value'));
                if (!(value > 0) || !isFinite(value)) return 0;
                return Math.min(value, progressMax(this));
            },
            set: function (value) { this.setAttribute('value', String(Number(value))); },
            configurable: true
        });
        Object.defineProperty(progressPrototype, 'position', {
            get: function () { return this.hasAttribute('value') ? this.value / progressMax(this) : -1; },
            configurable: true
        });
        // <canvas>: a 2D context without pixels (canvas.js says what is real). Everything but
        // getContext is installed by canvas.js on the first getContext call, so pages without
        // a canvas pay for one define. Until then canvas.width/height read the attribute, 0
        // when absent instead of 300 x 150.
        var canvasExports = null;
        var canvasModule = function () {
            if (!canvasExports) canvasExports = native.module('canvas')(native, { canvasPrototype: global.HTMLCanvasElement.prototype, define: define });
            return canvasExports;
        };
        lazy(global, 'CanvasRenderingContext2D', function () { return canvasModule().CanvasRenderingContext2D; });
        lazy(global, 'CanvasGradient', function () { return canvasModule().CanvasGradient; });
        lazy(global, 'CanvasPattern', function () { return canvasModule().CanvasPattern; });
        define(global.HTMLCanvasElement.prototype, 'getContext', function (kind) { return kind === '2d' ? canvasModule().contextFor(this) : null; });
        // new Image(width, height): an <img>. Only images in the document load (the shell asks
        // for laid-out ones), so a detached Image fires no load/error. facebook's inline
        // script builds beacons with it.
        var ImageConstructor = function Image(width, height) {
            var image = global.document.createElement('img');
            if (width !== undefined) image.setAttribute('width', String(width));
            if (height !== undefined) image.setAttribute('height', String(height));
            return image;
        };
        ImageConstructor.prototype = global.HTMLImageElement.prototype;
        define(global, 'Image', ImageConstructor);
        // The image's fetch as the shell reports it (native.imageState): complete and the
        // natural size; currentSrc is the resolved src (srcset choice is not exposed).
        var imagePrototype = global.HTMLImageElement.prototype;
        Object.defineProperty(imagePrototype, 'complete', { get: function () { return native.imageState(this)[0]; }, configurable: true, enumerable: true });
        Object.defineProperty(imagePrototype, 'naturalWidth', { get: function () { return native.imageState(this)[1]; }, configurable: true, enumerable: true });
        Object.defineProperty(imagePrototype, 'naturalHeight', { get: function () { return native.imageState(this)[2]; }, configurable: true, enumerable: true });
        // A detached image whose src is set still loads (new Image(); img.src = ...; onload).
        var findDescriptor = function (object, name) {
            for (; object; object = Object.getPrototypeOf(object)) {
                var found = Object.getOwnPropertyDescriptor(object, name);
                if (found) return found;
            }
            return undefined;
        };
        var srcDescriptor = findDescriptor(imagePrototype, 'src');
        if (srcDescriptor && srcDescriptor.set) {
            Object.defineProperty(imagePrototype, 'src', {
                get: srcDescriptor.get,
                set: function (value) {
                    srcDescriptor.set.call(this, value);
                    if (!this.isConnected) native.requestImage(this);
                },
                configurable: true, enumerable: true
            });
        }
        Object.defineProperty(imagePrototype, 'currentSrc', {
            get: function () { return this.hasAttribute('src') ? this.src : ''; }, configurable: true, enumerable: true
        });
        define(imagePrototype, 'decode', function () {
            var image = this;
            return new Promise(function (resolve, reject) {
                var settle = function () {
                    var state = native.imageState(image);
                    if (!state[0]) return false;
                    // Loaded with a size but pixel data that does not decode: HTML's "decoding fails" case.
                    if (state[1] > 0 && !state[3]) resolve(); else reject(domError('EncodingError', 'The source image cannot be decoded.'));
                    return true;
                };
                if (settle()) return;
                image.addEventListener('load', settle, { once: true });
                image.addEventListener('error', settle, { once: true });
            });
        });
        // crypto: a Crypto (Web Cryptography API), its operations on Crypto.prototype as WebIDL
        // puts them. Random numbers come from the platform CSPRNG (native.random); crypto.subtle
        // is src/js/webcrypto.js, read on first use (#148).
        var quota = function () {
            var error = new Error('getRandomValues: more than 65536 bytes asked for');
            error.name = 'QuotaExceededError';
            return error;
        };
        var cryptoPrototype = interfacePrototype('Crypto');
        var cryptoObject = Object.create(cryptoPrototype);
        var checkCrypto = function (object) {
            if (object !== cryptoObject)
                throw new TypeError('Illegal invocation');
        };
        define(cryptoPrototype, 'getRandomValues', function getRandomValues(array) {
            checkCrypto(this);
            var integer = array instanceof Int8Array || array instanceof Uint8Array || array instanceof Uint8ClampedArray ||
                array instanceof Int16Array || array instanceof Uint16Array || array instanceof Int32Array || array instanceof Uint32Array ||
                (typeof BigInt64Array !== 'undefined' && (array instanceof BigInt64Array || array instanceof BigUint64Array));
            if (!integer) {
                var mismatch = new TypeError('getRandomValues: an integer typed array is required');
                mismatch.name = 'TypeMismatchError';
                throw mismatch;
            }
            if (array.byteLength > 65536) throw quota();
            return native.random(array);
        });
        define(cryptoPrototype, 'randomUUID', function randomUUID() {
            checkCrypto(this);
            var bytes = native.random(new Uint8Array(16));
            bytes[6] = (bytes[6] & 0x0f) | 0x40;
            bytes[8] = (bytes[8] & 0x3f) | 0x80;
            var hex = '';
            for (var index = 0; index < 16; index++) {
                hex += (bytes[index] < 16 ? '0' : '') + bytes[index].toString(16);
                if (index === 3 || index === 5 || index === 7 || index === 9) hex += '-';
            }
            return hex;
        });
        var webcryptoExports = null;
        var webcryptoModule = function () {
            if (webcryptoExports === null)
                webcryptoExports = native.module('webcrypto')(native, { domError: domError, queueTask: function (task) { intrinsics.setTimeout(task, 0); } });
            return webcryptoExports;
        };
        // subtle is [SecureContext]: undefined on an insecure page. Decided on each read rather
        // than when the prelude runs, since a frame's URL can be settled after that.
        getter(cryptoPrototype, 'subtle', function () {
            checkCrypto(this);
            return global.isSecureContext ? webcryptoModule().subtle : undefined;
        });
        exposeInterface('Crypto');
        lazy(global, 'SubtleCrypto', function () { return webcryptoModule().SubtleCrypto; });
        lazy(global, 'CryptoKey', function () { return webcryptoModule().CryptoKey; });
        define(global, 'crypto', cryptoObject);
        // getElementsByTagName / getElementsByClassName as selector queries, live as
        // HTMLCollection is (#155): lazysizes keeps getElementsByClassName('lazyload') for the
        // page's life and unveils whatever is still in it; a snapshot kept every loaded image
        // there, and myanimelist's covers were fetched again on every check. The list is the
        // querySelectorAll array behind a Proxy that fills it again, in place, on any read after
        // the document changed (native.treeGeneration moves on every tree or attribute change),
        // so array methods, Array.from and the list's prototype work as before. Each read
        // costs one native call; a query runs only after a change. facebook's inline script
        // reads getElementsByTagName("html")[0]; jQuery's ready path and wikipedia's scripts
        // call it too.
        var documentPrototype = Object.getPrototypeOf(global.document);
        var liveList = function (root, selector) {
            var owner = root.nodeType === 9 ? root : root.ownerDocument;
            var items = root.querySelectorAll(selector);
            var generation = native.treeGeneration(owner);
            var refresh = function () {
                var now = native.treeGeneration(owner);
                if (now === generation)
                    return;
                generation = now;
                var fresh = root.querySelectorAll(selector);
                items.length = fresh.length;
                for (var index = 0; index < fresh.length; index++)
                    items[index] = fresh[index];
            };
            return new Proxy(items, {
                get: function (target, key) { refresh(); return target[key]; },
                has: function (target, key) { refresh(); return key in target; },
                ownKeys: function (target) { refresh(); return Reflect.ownKeys(target); },
                getOwnPropertyDescriptor: function (target, key) { refresh(); return Reflect.getOwnPropertyDescriptor(target, key); }
            });
        };
        var getElementsByTagName = function (name) {
            name = String(name);
            if (name === '*') return liveList(this, '*');
            // Namespaced or odd names select nothing in an HTML document here.
            if (!/^[A-Za-z][A-Za-z0-9-]*$/.test(name)) return [];
            return liveList(this, name);
        };
        var getElementsByClassName = function (names) {
            var list = String(names).split(/[ \t\n\f\r]+/).filter(function (name) { return name.length > 0; });
            if (list.length === 0) return [];
            return liveList(this, list.map(function (name) {
                // CSS.escape's job for the characters a class can hold but a selector cannot.
                return '.' + name.replace(/[^A-Za-z0-9_\-\u0080-\uFFFF]/g, function (character) {
                    return '\\' + character.charCodeAt(0).toString(16) + ' ';
                }).replace(/^\.([0-9])/, '.\\3$1 ');
            }).join(''));
        };
        // The document's named collections (HTML "DOM tree accessors"; #87: Cloudflare Turnstile's
        // api.js reads document.scripts.length). Snapshots like the collections above, not live,
        // and a new one each read (browsers return the same live object).
        // They answer by id and name too, as HTMLCollection does: document.forms["formlibgen"] is
        // how libgen's dark-mode script finds its form (#126). Named entries are non-enumerable
        // own properties added on each read, and never shadow what the prototype or an index has.
        var addNamedEntries = function (list) {
            for (var index = 0; index < list.length; index++) {
                var element = list[index];
                var keys = [element.getAttribute('id'), element.getAttribute('name')];
                for (var which = 0; which < 2; which++) {
                    var key = keys[which];
                    if (!key || key in list || allIndex(key) >= 0) continue;
                    Object.defineProperty(list, key, { value: element, writable: false, enumerable: false, configurable: true });
                }
            }
            return list;
        };
        [['scripts', 'script'], ['images', 'img'], ['forms', 'form'], ['links', 'a[href], area[href]'], ['anchors', 'a[name]'],
         ['embeds', 'embed'], ['plugins', 'embed']].forEach(function (pair) {
            Object.defineProperty(documentPrototype, pair[0], {
                get: function () { return addNamedEntries(this.querySelectorAll(pair[1])); }, enumerable: true, configurable: true
            });
        });
        // document.all (HTML's HTMLAllCollection): every element in tree order, by index and by id
        // or name, and callable like item(). It has [[IsHTMLDDA]] (native.markHTMLDDA): typeof
        // "undefined", falsy and == undefined, yet !== undefined, so `value === document.all` tells
        // undefined apart from it. YouTube's binding sanitizer asks exactly that for every value;
        // with no document.all every undefined binding counted as one and became "zClosurez",
        // which hid the search results (#93). Lists are made when asked for (not live).
        var allNamed = { a: 1, button: 1, embed: 1, form: 1, frame: 1, frameset: 1, iframe: 1, img: 1, input: 1, map: 1, meta: 1,
                         object: 1, select: 1, textarea: 1 };
        var allIndex = function (key) {
            // An array index: the canonical numeric string of an integer below 2^32 - 1.
            if (typeof key !== 'string' || !/^(0|[1-9][0-9]*)$/.test(key))
                return -1;
            var number = Number(key);
            return number < 4294967295 ? number : -1;
        };
        var allNamedItems = function (document, name) {
            if (name === '')
                return [];
            return Array.prototype.filter.call(document.querySelectorAll('*'), function (element) {
                return element.getAttribute('id') === name || (allNamed[element.localName] === 1 && element.getAttribute('name') === name);
            });
        };
        var allCollection = function (document) {
            var listPrototype = Object.getPrototypeOf(document.querySelectorAll('html'));
            var named = function (name) {
                var found = allNamedItems(document, name);
                if (found.length === 0)
                    return null;
                if (found.length === 1)
                    return found[0];
                return Object.setPrototypeOf(found, listPrototype);
            };
            var item = function (nameOrIndex) {
                if (nameOrIndex === undefined)
                    return null;
                var key = String(nameOrIndex);
                var index = allIndex(key);
                if (index >= 0) {
                    var element = document.querySelectorAll('*')[index];
                    return element === undefined ? null : element;
                }
                return named(key);
            };
            var members = Object.create(allPrototype);
            // Methods, so none is a constructor: new document.all() is a TypeError, as the standard says.
            var methods = {
                item() { return item(arguments[0]); },
                namedItem(name) {
                    if (arguments.length === 0)
                        throw new TypeError("Failed to execute 'namedItem' on 'HTMLAllCollection': 1 argument required, but only 0 present.");
                    return named(String(name));
                },
                all(nameOrIndex) { return item(nameOrIndex); }
            };
            define(members, 'item', methods.item);
            define(members, 'namedItem', methods.namedItem);
            var target = methods.all;
            Object.setPrototypeOf(target, allPrototype);
            var collection = new Proxy(target, {
                get: function (unused, key) {
                    if (key === 'length')
                        return document.querySelectorAll('*').length;
                    if (typeof key === 'symbol' || key in members)
                        return members[key];
                    var index = allIndex(key);
                    if (index >= 0)
                        return document.querySelectorAll('*')[index];
                    var found = named(key);
                    return found === null ? undefined : found;
                },
                has: function (unused, key) {
                    if (key === 'length' || key in members)
                        return true;
                    if (typeof key === 'symbol')
                        return false;
                    var index = allIndex(key);
                    return index >= 0 ? index < document.querySelectorAll('*').length : named(key) !== null;
                },
                apply: function (unused, thisValue, list) {
                    return item(list[0]);
                }
            });
            native.markHTMLDDA(collection);
            return collection;
        };
        var allPrototype = Object.create(Object.prototype);
        illegalConstructor('HTMLAllCollection', allPrototype, true);
        define(allPrototype, 'constructor', global.HTMLAllCollection);
        define(allPrototype, Symbol.iterator, Array.prototype[Symbol.iterator]);
        var allCollections = new WeakMap();
        Object.defineProperty(documentPrototype, 'all', {
            get: function () {
                var collection = allCollections.get(this);
                if (!collection) {
                    collection = allCollection(this);
                    allCollections.set(this, collection);
                }
                return collection;
            },
            enumerable: true, configurable: true
        });
        // DocumentFragment (jQuery's support checks, prism): `new DocumentFragment()` makes one
        // in this document, as document.createDocumentFragment() does.
        var fragmentPrototype = Object.getPrototypeOf(global.document.createDocumentFragment());
        var FragmentConstructor = function DocumentFragment() { return global.document.createDocumentFragment(); };
        FragmentConstructor.prototype = fragmentPrototype;
        Object.defineProperty(fragmentPrototype, 'constructor', { value: FragmentConstructor, writable: true, configurable: true });
        define(global, 'DocumentFragment', FragmentConstructor);
        // <template>: content is a DocumentFragment outside the tree. Parsed (or innerHTML'd)
        // children are moved into it whenever content is read, and querySelector never looks
        // inside a template (C, document_next_queryable), so the two views agree. A deep clone
        // copies the contents of every template it holds (HTML's cloning steps; the cloneNode
        // wrapper below): YouTube's Polymer stamps clones of templates (#93).
        var templateContents = new WeakMap();
        var templateContentSet = new WeakSet();
        var templateContentCount = 0;  // contents made in this realm: none, and a clone has none to copy
        var innerHTMLDescriptor = Object.getOwnPropertyDescriptor(elementPrototype, 'innerHTML');
        var contentOf = function (template) {
            var content = templateContents.get(template);
            if (!content) {
                content = template.ownerDocument.createDocumentFragment();
                templateContents.set(template, content);
                templateContentSet.add(content);
                templateContentCount++;
            }
            while (template.firstChild) content.appendChild(template.firstChild);
            return content;
        };
        var templatePrototype = global.HTMLTemplateElement.prototype;
        Object.defineProperty(templatePrototype, 'content', { get: function () { return contentOf(this); }, configurable: true });
        Object.defineProperty(templatePrototype, 'innerHTML', {
            get: function () {
                var holder = this.ownerDocument.createElement('div');
                holder.appendChild(contentOf(this).cloneNode(true));
                return innerHTMLDescriptor.get.call(holder);
            },
            set: function (markup) {
                var content = contentOf(this);
                while (content.firstChild) content.removeChild(content.firstChild);
                innerHTMLDescriptor.set.call(this, markup);
                contentOf(this);
            },
            configurable: true
        });
        // The contents the C clone cannot see (they live in templateContents): each template in the
        // source subtree, the source included, gives its contents' deep copy to the template at the
        // same place in the copy. Templates whose children were never moved into contents carry
        // them as children, and the C clone copied those.
        var cloneWithContents = nodePrototype.cloneNode;
        define(nodePrototype, 'cloneNode', function cloneNode(deep) {
            var copy = cloneWithContents.call(this, deep);
            if (!deep || templateContentCount === 0 || (this.nodeType !== 1 && this.nodeType !== 11))
                return copy;
            var sources = Array.prototype.slice.call(this.querySelectorAll('template'));
            var copies = Array.prototype.slice.call(copy.querySelectorAll('template'));
            if (this.nodeType === 1 && this.localName === 'template') {
                sources.unshift(this);
                copies.unshift(copy);
            }
            for (var index = 0; index < sources.length && index < copies.length; index++) {
                var content = templateContents.get(sources[index]);
                if (content && content.firstChild)
                    contentOf(copies[index]).appendChild(content.cloneNode(true));
            }
            return copy;
        });
        // One document per realm, so importing is cloning and adopting is detaching.
        define(documentPrototype, 'importNode', function (node, deep) { return node.cloneNode(!!deep); });
        define(documentPrototype, 'adoptNode', function (node) {
            if (node.parentNode) node.parentNode.removeChild(node);
            return node;
        });
        // customElements (customelements.js), read on first use.
        var nativeCreateElement = documentPrototype.createElement;
        var customElementsModule = function () {
            if (!customElementsExports) {
                customElementsExports = native.module('customelements')(native, {
                    global: global, nodePrototype: nodePrototype, createElement: nativeCreateElement, reportError: reportError,
                    isTemplateContent: function (node) { return templateContentSet.has(node); },
                    setConstruct: function (construct) { customConstruct = construct; }
                });
            }
            return customElementsExports;
        };
        lazy(global, 'CustomElementRegistry', function () {
            var constructor = function CustomElementRegistry() { throw new TypeError('Illegal constructor'); };
            constructor.prototype = customElementsModule().registryPrototype;
            Object.defineProperty(constructor.prototype, 'constructor', { value: constructor, writable: true, configurable: true });
            return constructor;
        });
        lazy(global, 'customElements', function () {
            if (!customElementsExports) {
                customElementsExports = native.module('customelements')(native, {
                    global: global, nodePrototype: nodePrototype, createElement: nativeCreateElement, reportError: reportError,
                    isTemplateContent: function (node) { return templateContentSet.has(node); },
                    setConstruct: function (construct) { customConstruct = construct; }
                });
            }
            return customElementsExports.registry;
        });
        // EventTarget (eventtarget.js) and CSSStyleSheet (stylesheets.js), read on first use.
        lazy(global, 'EventTarget', function () {
            return native.module('eventtarget')(native, { global: global, windowPrototype: windowPrototype, nodePrototype: nodePrototype, reportError: reportError });
        });
        // Adopted stylesheets: each CSSStyleSheet gets an id the first time any tree scope
        // adopts it, and its text goes to the style set once (again when it changes).
        // adoptedLists keeps the arrays script handed over, per document or shadow root.
        var adoptedLists = new WeakMap();
        var sheetIds = new WeakMap();
        var nextSheetId = 1;
        var setAdopted = function (owner, sheets) {
            if (sheets === null || typeof sheets !== 'object' || typeof sheets.length !== 'number')
                throw new TypeError("Failed to set the 'adoptedStyleSheets' property: The provided value cannot be converted to a sequence.");
            var list = Array.prototype.slice.call(sheets);
            var ids = list.map(function (sheet) {
                if (!sheet || typeof sheet._text !== 'function')
                    throw new TypeError("Failed to set the 'adoptedStyleSheets' property: Failed to convert value to 'CSSStyleSheet'.");
                var id = sheetIds.get(sheet);
                if (!id) {
                    id = nextSheetId++;
                    sheetIds.set(sheet, id);
                    native.defineSheet(id, sheet._text());
                }
                return id;
            });
            adoptedLists.set(owner, list);
            native.adoptSheets(owner, ids);
        };
        var getAdopted = function (owner) {
            var list = adoptedLists.get(owner);
            if (!list) {
                list = [];
                adoptedLists.set(owner, list);
            }
            return list;
        };
        // Called by stylesheets.js when a sheet's text changes.
        var styleSheetChanged = function (sheet) {
            var id = sheetIds.get(sheet);
            if (id)
                native.defineSheet(id, sheet._text());
            var owner = sheetOwners && sheetOwners.get(sheet);
            if (owner && owner.isConnected)
                native.setElementSheet(owner, sheet._text());
        };
        lazy(global, 'CSSStyleSheet', function () {
            return native.module('stylesheets')(native, { changed: function (sheet) { styleSheetChanged(sheet); } });
        });
        // <style>.sheet (#74 (3)): WebBloks (facebook's login UI) appends a <style data-styled>
        // and feeds it rules with sheet.insertRule; with no sheet its nullthrows threw and the
        // UI never rendered. The sheet is a CSSStyleSheet over the element's text, made on the
        // first read and kept while that text stays the same; insertRule/deleteRule hand the
        // whole new text to the style system (native.setElementSheet, the path a script-inserted
        // <link> takes). A new text makes a new sheet, dropping rules inserted into the old one,
        // as in browsers. null while the element is not in a document.
        // Sharp edge: every insertRule re-parses the whole sheet in C (quadratic in the rule
        // count); measured for facebook in PROGRESS.md "#74 (3)".
        var sheetOwners = null;
        var elementSheets = null;
        Object.defineProperty(global.HTMLStyleElement.prototype, 'sheet', {
            get: function () {
                if (!this.isConnected) return null;
                if (!elementSheets) {
                    elementSheets = new WeakMap();
                    sheetOwners = new WeakMap();
                }
                var text = this.textContent;
                var made = elementSheets.get(this);
                if (made && made.text === text) return made.sheet;
                var sheet = new global.CSSStyleSheet();
                sheet.replaceSync(text);
                Object.defineProperty(sheet, 'ownerNode', { value: this, configurable: true });
                if (made) sheetOwners['delete'](made.sheet);
                sheetOwners.set(sheet, this);
                elementSheets.set(this, { text: text, sheet: sheet });
                return sheet;
            },
            configurable: true, enumerable: true
        });
        // <link rel=stylesheet>.sheet and document.styleSheets (#87: Cloudflare Turnstile's api.js
        // reads document.styleSheets.length). A linked sheet is a CSSStyleSheet with its href and
        // owner, made on the first read; its rules are not readable here (the core keeps the
        // text it applied): cssRules is empty, a sharp edge for scripts that read linked rules.
        var linkSheets = new WeakMap();
        var isStylesheetLink = function (link) {
            return /(^|\s)stylesheet(\s|$)/i.test(link.getAttribute('rel') || '') && link.hasAttribute('href');
        };
        Object.defineProperty(global.HTMLLinkElement.prototype, 'sheet', {
            get: function () {
                if (!this.isConnected || !isStylesheetLink(this)) return null;
                var made = linkSheets.get(this);
                if (made && made.href === this.href) return made.sheet;
                var sheet = new global.CSSStyleSheet();
                Object.defineProperty(sheet, 'ownerNode', { value: this, configurable: true });
                Object.defineProperty(sheet, 'href', { value: this.href, configurable: true, enumerable: true });
                linkSheets.set(this, { href: this.href, sheet: sheet });
                return sheet;
            },
            configurable: true, enumerable: true
        });
        Object.defineProperty(documentPrototype, 'styleSheets', {
            get: function () {
                var list = [];
                var owners = this.querySelectorAll('style, link');
                for (var index = 0; index < owners.length; index++) {
                    var sheet = owners[index].sheet;
                    if (sheet) list.push(sheet);
                }
                return Object.setPrototypeOf(list, collectionPrototype);
            },
            configurable: true, enumerable: true
        });
        Object.defineProperty(documentPrototype, 'adoptedStyleSheets', {
            get: function () { return getAdopted(this); },
            set: function (sheets) { setAdopted(this, sheets); },
            configurable: true
        });
        // TreeWalker, NodeIterator, NodeFilter: traversal.js, read on first use.
        var traversalExports = null;
        var traversal = function () {
            if (!traversalExports) traversalExports = native.module('traversal')(native, {});
            return traversalExports;
        };
        lazy(global, 'NodeFilter', function () { return traversal().NodeFilter; });
        lazy(global, 'TreeWalker', function () { return traversal().TreeWalker; });
        lazy(global, 'NodeIterator', function () { return traversal().NodeIterator; });
        define(documentPrototype, 'createTreeWalker', function (root, whatToShow, filter) { return traversal().createTreeWalker(root, whatToShow, filter); });
        define(documentPrototype, 'createNodeIterator', function (root, whatToShow, filter) { return traversal().createNodeIterator(root, whatToShow, filter); });
        define(fragmentPrototype, 'getElementById', function (id) {
            var found = null;
            this.querySelectorAll('[id]').some(function (element) {
                if (element.id === String(id)) found = element;
                return found !== null;
            });
            return found;
        });
        // ParentNode / ChildNode conveniences (append, prepend, replaceChildren, before, after,
        // replaceWith) over appendChild/insertBefore: strings become text nodes, several
        // arguments go in through one fragment so they land in order.
        var oneNode = function (values) {
            if (values.length === 1 && typeof values[0] === 'object' && values[0] !== null) return values[0];
            var fragment = global.document.createDocumentFragment();
            for (var index = 0; index < values.length; index++) {
                var value = values[index];
                fragment.appendChild(typeof value === 'object' && value !== null ? value : global.document.createTextNode(String(value)));
            }
            return fragment;
        };
        var parentNodeMethods = {
            append: function () { this.appendChild(oneNode(arguments)); },
            prepend: function () { this.insertBefore(oneNode(arguments), this.firstChild); },
            replaceChildren: function () {
                var node = oneNode(arguments);
                while (this.firstChild) this.removeChild(this.firstChild);
                this.appendChild(node);
            }
        };
        var childNodeMethods = {
            before: function () { if (this.parentNode) this.parentNode.insertBefore(oneNode(arguments), this); },
            after: function () { if (this.parentNode) this.parentNode.insertBefore(oneNode(arguments), this.nextSibling); },
            replaceWith: function () {
                var parent = this.parentNode;
                if (!parent) return;
                var next = this.nextSibling;
                var node = oneNode(arguments);
                parent.removeChild(this);
                parent.insertBefore(node, next && next.parentNode === parent ? next : null);
            }
        };
        [elementPrototype, documentPrototype, fragmentPrototype].forEach(function (prototype) {
            Object.keys(parentNodeMethods).forEach(function (name) { define(prototype, name, parentNodeMethods[name]); });
        });
        [elementPrototype, characterDataPrototype].forEach(function (prototype) {
            Object.keys(childNodeMethods).forEach(function (name) { define(prototype, name, childNodeMethods[name]); });
        });
        var countElementChildren = function () {
            var count = 0;
            for (var child = this.firstElementChild; child; child = child.nextElementSibling) count++;
            return count;
        };
        [elementPrototype, documentPrototype, fragmentPrototype].forEach(function (prototype) {
            Object.defineProperty(prototype, 'childElementCount', { get: countElementChildren, configurable: true, enumerable: true });
        });
        // nodeValue is null but on character data (whose prototypes have their own).
        Object.defineProperty(nodePrototype, 'nodeValue', { get: function () { return null; }, set: function () {}, configurable: true, enumerable: true });
        // Document's URL and encoding facts. Script-made documents are about:blank; every
        // document is UTF-8 here (the shell decodes before parsing). compatMode reads the
        // doctype, which is close to the parser's quirks decision for real pages.
        var documentURL = function () { return this === global.document ? global.location.href : 'about:blank'; };
        var utf8 = function () { return 'UTF-8'; };
        // referrer: no request here carries a referrer (no Referer header is ever sent), so no
        // document has one, and HTML says that is the empty string. sahibinden.com's analytics
        // read its length (#100).
        [['URL', documentURL], ['documentURI', documentURL], ['characterSet', utf8], ['charset', utf8], ['inputEncoding', utf8],
         ['referrer', function () { return ''; }],
         ['contentType', function () { return xmlDocuments.has(this) ? 'application/xml' : 'text/html'; }],
         ['compatMode', function () {
             if (xmlDocuments.has(this)) return 'CSS1Compat';
             var doctype = this.doctype;
             return doctype && doctype.name.toLowerCase() === 'html' ? 'CSS1Compat' : 'BackCompat';
         }]].forEach(function (entry) {
            Object.defineProperty(documentPrototype, entry[0], { get: entry[1], configurable: true, enumerable: true });
        });
        // Elements made here are HTML, SVG or MathML, none with a prefix.
        Object.defineProperty(elementPrototype, 'prefix', { get: function () { return null; }, configurable: true, enumerable: true });
        // document.createRange(): only createContextualFragment does anything (prism parses
        // markup with it); the rest are no-ops so callers do not throw. Selections and
        // ranges over the page are not modelled.
        // Range and Selection: selection.js, read on first use.
        var selectionExports = null;
        var selectionModule = function () {
            if (!selectionExports) selectionExports = native.module('selection')(native, { global: global, intrinsics: intrinsics });
            return selectionExports;
        };
        lazy(global, 'Range', function () { return selectionModule().Range; });
        lazy(global, 'Selection', function () { return selectionModule().Selection; });
        define(documentPrototype, 'createRange', function () { return new (selectionModule().Range)(); });
        define(documentPrototype, 'getSelection', function () { return selectionModule().selectionFor(this); });
        define(global, 'getSelection', function () { return selectionModule().selectionFor(global.document); });
        define(documentPrototype, 'caretRangeFromPoint', function (x, y) { return selectionModule().caretRangeFromPoint(this, x, y); });
        // The tab on screen is the focused window: there is one window per tab and scripts
        // only run in the visible one.
        define(documentPrototype, 'hasFocus', function () { return true; });
        // Same reason: the document scripts run in is the one on screen (#177: api.js reports it).
        getter(documentPrototype, 'visibilityState', function () { return 'visible'; });
        getter(documentPrototype, 'hidden', function () { return false; });
        // Editing commands are not done here (no contenteditable editing): each answers as a browser
        // does for a command it does not support. wpDiscuz's Quill calls execCommand at load (#125).
        // Except 'copy' (#133, selection.js copyCommand, read in on first use: the per-page prelude
        // stays as small as it was).
        var unsupportedCommand = function () { return false; };
        ['queryCommandState', 'queryCommandIndeterm'].forEach(function (name) {
            define(documentPrototype, name, unsupportedCommand);
        });
        var isCopy = function (name) { return String(name).toLowerCase() === 'copy'; };
        define(documentPrototype, 'queryCommandSupported', isCopy);
        define(documentPrototype, 'queryCommandEnabled', isCopy);
        define(documentPrototype, 'execCommand', function (name) { return isCopy(name) && selectionModule().copyCommand(this); });
        define(documentPrototype, 'queryCommandValue', function () { return ''; });
        // compareDocumentPosition: the DOCUMENT_POSITION_* bits for this vs other.
        var positionNames = ['DISCONNECTED', 'PRECEDING', 'FOLLOWING', 'CONTAINS', 'CONTAINED_BY', 'IMPLEMENTATION_SPECIFIC'];
        // The Node constants live on the interface and its prototype (node.ELEMENT_NODE).
        var nodeConstant = function (name, value) {
            var constant = { value: value, enumerable: true };
            Object.defineProperty(global.Node, name, constant);
            Object.defineProperty(nodePrototype, name, constant);
        };
        positionNames.forEach(function (name, index) { nodeConstant('DOCUMENT_POSITION_' + name, 1 << index); });
        ['ELEMENT', 'ATTRIBUTE', 'TEXT', 'CDATA_SECTION', 'ENTITY_REFERENCE', 'ENTITY', 'PROCESSING_INSTRUCTION', 'COMMENT', 'DOCUMENT',
         'DOCUMENT_TYPE', 'DOCUMENT_FRAGMENT', 'NOTATION'].forEach(function (name, index) { nodeConstant(name + '_NODE', index + 1); });
        define(nodePrototype, 'compareDocumentPosition', function (other) {
            if (this === other) return 0;
            var mine = [];
            for (var node = this; node; node = node.parentNode) mine.push(node);
            var theirs = [];
            for (node = other; node; node = node.parentNode) theirs.push(node);
            if (mine[mine.length - 1] !== theirs[theirs.length - 1]) return 1 | 32 | 4;
            if (theirs.length < mine.length && mine[mine.length - theirs.length] === other) return 8 | 2;
            if (mine.length < theirs.length && theirs[theirs.length - mine.length] === this) return 16 | 4;
            // Walk down from the shared root to where the chains part, then order those siblings.
            var at = 1;
            while (mine[mine.length - 1 - at] === theirs[theirs.length - 1 - at]) at++;
            var left = mine[mine.length - 1 - at];
            var right = theirs[theirs.length - 1 - at];
            for (var sibling = left.nextSibling; sibling; sibling = sibling.nextSibling) {
                if (sibling === right) return 4;
            }
            return 2;
        });
        // CustomEvent: an Event (native, so dispatch and listeners treat it as one) with a
        // detail. document.createEvent('Event' | 'CustomEvent' | 'HTMLEvents' | ...) is the
        // old spelling of the same, initialised later with initEvent/initCustomEvent.
        var EventConstructor = global.Event;
        var CustomEventConstructor = function CustomEvent(type, init) {
            var event = new EventConstructor(type, init);
            Object.setPrototypeOf(event, CustomEventConstructor.prototype);
            Object.defineProperty(event, 'detail', { value: init && init.detail !== undefined ? init.detail : null, writable: true, configurable: true });
            return event;
        };
        CustomEventConstructor.prototype = Object.create(EventConstructor.prototype, {
            constructor: { value: CustomEventConstructor, writable: true, configurable: true },
            initCustomEvent: { value: function (type, bubbles, cancelable, detail) { this.initEvent(type, bubbles, cancelable); this.detail = detail; },
                               writable: true, configurable: true }
        });
        define(global, 'CustomEvent', CustomEventConstructor);
        define(documentPrototype, 'createEvent', function (kind) {
            return /^customevents?$/i.test(String(kind)) ? new CustomEventConstructor('') : new EventConstructor('');
        });
        // UIEvent and its family: native Events (dispatch treats them as any other) with the
        // init dictionary's fields as own properties. The runner builds KeyboardEvent for every
        // TodoMVC Enter (keyCode/which/key) and MouseEvent/WheelEvent for the chart and editor
        // steps. Fields only: no default actions (a synthetic keypress types nothing, as in
        // other browsers).
        // Built on first use of any of them (measured: eagerly they cost ~150 us per page,
        // logs/*-measure-prelude-m8-split2.log).
        var eventClasses = null;
        var buildEventClasses = function () {
            if (eventClasses) return eventClasses;
            eventClasses = {};
            var modifierFields = { ctrlKey: false, shiftKey: false, altKey: false, metaKey: false };
            var eventClass = function (name, parent, fields) {
                var constructor = function (type, init) {
                    if (!new.target) throw new TypeError("Failed to construct '" + name + "': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
                    if (arguments.length < 1) throw new TypeError(name + ': 1 argument required');
                    var event = new EventConstructor(type, init);
                    Object.setPrototypeOf(event, constructor.prototype);
                    for (var key in fields) {
                        var value = init && init[key] !== undefined ? init[key] : fields[key];
                        Object.defineProperty(event, key, { value: value, writable: true, enumerable: true, configurable: true });
                    }
                    return event;
                };
                Object.defineProperty(constructor, 'name', { value: name });
                constructor.prototype = Object.create(parent.prototype, { constructor: { value: constructor, writable: true, configurable: true } });
                // "[object MessageEvent]" and the like, as browsers say (#83: worker tests check it).
                Object.defineProperty(constructor.prototype, Symbol.toStringTag, { value: name, configurable: true });
                constructor.fields = parent.fields ? Object.assign({}, parent.fields, fields) : fields;
                fields = constructor.fields;
                eventClasses[name] = constructor;
                return constructor;
            };
            var ui = eventClass('UIEvent', EventConstructor, { view: null, detail: 0, which: 0 });
            var mouse = eventClass('MouseEvent', ui, Object.assign({
                screenX: 0, screenY: 0, clientX: 0, clientY: 0, pageX: 0, pageY: 0, offsetX: 0, offsetY: 0, movementX: 0, movementY: 0,
                button: 0, buttons: 0, relatedTarget: null }, modifierFields));
            eventClass('WheelEvent', mouse, { deltaX: 0, deltaY: 0, deltaZ: 0, deltaMode: 0 });
            eventClass('PointerEvent', mouse, { pointerId: 0, width: 1, height: 1, pressure: 0, tiltX: 0, tiltY: 0, pointerType: '', isPrimary: false });
            eventClass('KeyboardEvent', ui, Object.assign({ key: '', code: '', location: 0, repeat: false, isComposing: false, keyCode: 0, charCode: 0 },
                                                          modifierFields));
            eventClass('InputEvent', ui, { data: null, inputType: '', isComposing: false, dataTransfer: null });
            eventClass('FocusEvent', ui, { relatedTarget: null });
            eventClass('CompositionEvent', ui, { data: '' });
            eventClass('MessageEvent', EventConstructor, { data: null, origin: '', lastEventId: '', source: null, ports: Object.freeze([]) });
            eventClass('ProgressEvent', EventConstructor, { lengthComputable: false, loaded: 0, total: 0 });
            // The rest of the families Chrome exposes (#74): pages test them with instanceof in
            // their handlers. Only hashchange is dispatched as its own class here so far; the
            // others exist for instanceof and for pages that construct them.
            eventClass('DragEvent', mouse, { dataTransfer: null });
            var noTouches = Object.freeze([]);
            eventClass('TouchEvent', ui, Object.assign({ touches: noTouches, targetTouches: noTouches, changedTouches: noTouches }, modifierFields));
            eventClass('ErrorEvent', EventConstructor, { message: '', filename: '', lineno: 0, colno: 0, error: null });
            eventClass('PromiseRejectionEvent', EventConstructor, { promise: null, reason: undefined });
            eventClass('PopStateEvent', EventConstructor, { state: null, hasUAVisualTransition: false });
            eventClass('HashChangeEvent', EventConstructor, { oldURL: '', newURL: '' });
            eventClass('PageTransitionEvent', EventConstructor, { persisted: false });
            eventClass('StorageEvent', EventConstructor, { key: null, oldValue: null, newValue: null, url: '', storageArea: null });
            eventClass('SubmitEvent', EventConstructor, { submitter: null });
            eventClass('AnimationEvent', EventConstructor, { animationName: '', elapsedTime: 0, pseudoElement: '' });
            eventClass('TransitionEvent', EventConstructor, { propertyName: '', elapsedTime: 0, pseudoElement: '' });
            eventClass('ClipboardEvent', EventConstructor, { clipboardData: null });
            eventClass('CloseEvent', EventConstructor, { wasClean: false, code: 0, reason: '' });
            eventClass('ToggleEvent', EventConstructor, { oldState: '', newState: '' });
            return eventClasses;
        };
        ['UIEvent', 'MouseEvent', 'WheelEvent', 'PointerEvent', 'KeyboardEvent', 'InputEvent', 'FocusEvent', 'CompositionEvent',
         'MessageEvent', 'ProgressEvent', 'DragEvent', 'TouchEvent', 'ErrorEvent', 'PromiseRejectionEvent', 'PopStateEvent', 'HashChangeEvent',
         'PageTransitionEvent', 'StorageEvent', 'SubmitEvent', 'AnimationEvent', 'TransitionEvent', 'ClipboardEvent', 'CloseEvent',
         'ToggleEvent'].forEach(function (name) {
            lazy(global, name, function () { return buildEventClasses()[name]; });
        });
        // FormData: ordered name/value entries (strings, or Files for blobs). new FormData(form)
        // reads the form's successful controls the way submission does (checked boxes and
        // radios, selected options, everything with a name that is not disabled; file inputs
        // contribute nothing here). net.js sends it as multipart/form-data.
        lazy(global, 'FormData', function () {
            var entryValue = function (value, filename) {
                var File = global.File;
                if (global.Blob && value instanceof global.Blob) {
                    if (!(value instanceof File) || filename !== undefined)
                        return new File([value], filename !== undefined ? String(filename) : (value instanceof File ? value.name : 'blob'), { type: value.type });
                    return value;
                }
                return String(value);
            };
            var FormData = function FormData(form, submitter) {
                if (!new.target) throw new TypeError("Failed to construct 'FormData': Please use the 'new' operator");
                Object.defineProperty(this, '_entries', { value: [] });
                if (form === undefined || form === null) return;
                if (!(form instanceof global.HTMLFormElement)) throw new TypeError("Failed to construct 'FormData': parameter 1 is not of type 'HTMLFormElement'");
                var controls = form.querySelectorAll('input, select, textarea, button');
                for (var index = 0; index < controls.length; index++) {
                    var control = controls[index];
                    var name = control.getAttribute('name');
                    if (!name || control.disabled || control.closest('fieldset[disabled]')) continue;
                    var tag = control.localName;
                    var type = (control.getAttribute('type') || '').toLowerCase();
                    if (tag === 'button' || type === 'submit' || type === 'image' || type === 'reset' || type === 'button') {
                        if (control === submitter) this._entries.push([name, control.value]);
                        continue;
                    }
                    if ((type === 'checkbox' || type === 'radio') && !control.checked) continue;
                    if (type === 'file') continue;
                    if (tag === 'select') {
                        var options = control.querySelectorAll('option');
                        for (var option = 0; option < options.length; option++) {
                            if (options[option].selected) this._entries.push([name, options[option].value]);
                        }
                        continue;
                    }
                    this._entries.push([name, type === 'checkbox' || type === 'radio' ? (control.getAttribute('value') || 'on') : control.value]);
                }
            };
            var proto = FormData.prototype;
            proto.append = function (name, value, filename) { this._entries.push([String(name), entryValue(value, filename)]); };
            proto['delete'] = function (name) {
                name = String(name);
                for (var index = this._entries.length - 1; index >= 0; index--) if (this._entries[index][0] === name) this._entries.splice(index, 1);
            };
            proto.get = function (name) {
                name = String(name);
                for (var index = 0; index < this._entries.length; index++) if (this._entries[index][0] === name) return this._entries[index][1];
                return null;
            };
            proto.getAll = function (name) {
                name = String(name);
                return this._entries.filter(function (entry) { return entry[0] === name; }).map(function (entry) { return entry[1]; });
            };
            proto.has = function (name) { return this.get(name) !== null; };
            proto.set = function (name, value, filename) {
                name = String(name);
                var replaced = false;
                var kept = [];
                var made = [name, entryValue(value, filename)];
                for (var index = 0; index < this._entries.length; index++) {
                    if (this._entries[index][0] !== name) kept.push(this._entries[index]);
                    else if (!replaced) { kept.push(made); replaced = true; }
                }
                if (!replaced) kept.push(made);
                this._entries.length = 0;
                Array.prototype.push.apply(this._entries, kept);
            };
            proto.entries = function () { return this._entries.map(function (entry) { return [entry[0], entry[1]]; })[Symbol.iterator](); };
            proto.keys = function () { return this._entries.map(function (entry) { return entry[0]; })[Symbol.iterator](); };
            proto.values = function () { return this._entries.map(function (entry) { return entry[1]; })[Symbol.iterator](); };
            proto.forEach = function (callback, thisArgument) {
                var self = this;
                this._entries.slice().forEach(function (entry) { callback.call(thisArgument, entry[1], entry[0], self); });
            };
            proto[Symbol.iterator] = proto.entries;
            Object.defineProperty(proto, Symbol.toStringTag, { value: 'FormData', configurable: true });
            return FormData;
        });
        // setHTMLUnsafe: innerHTML without the declarative shadow DOM it would also honour.
        define(elementPrototype, 'setHTMLUnsafe', function (html) { this.innerHTML = String(html); });
        // MessageChannel/MessagePort live in messaging.js, read into a page on first use.
        var messagePorts = null;
        var buildMessagePorts = function () {
            if (!messagePorts)
                messagePorts = native.module('messaging')(native, { global: global, MessageEvent: buildEventClasses().MessageEvent, reportError: reportError, intrinsics: intrinsics });
            return messagePorts;
        };
        lazy(global, 'MessageChannel', function () { return buildMessagePorts().MessageChannel; });
        lazy(global, 'MessagePort', function () { return buildMessagePorts().MessagePort; });
        lazy(global, 'BroadcastChannel', function () { return buildMessagePorts().BroadcastChannel; });
        // window.postMessage (HTML; #87): the message is cloned from the calling realm into this one,
        // the event is trusted and says who sent it (origin and source are the caller's: a frame
        // posting to its parent, the parent to a frame, or this window itself), and targetOrigin
        // is checked against this window when the task runs. Cloudflare Turnstile's api.js drops
        // a message that fails any of these. native.incumbent and native.windowClone must be
        // called from here directly: they find the caller as the next function after this one.
        define(global, 'postMessage', function postMessage(message, targetOrigin, transfer) {
            if (arguments.length < 1) throw new TypeError("Failed to execute 'postMessage' on 'Window': 1 argument required, but only 0 present.");
            var caller = native.incumbent();
            var options = targetOrigin !== null && typeof targetOrigin === 'object' ? targetOrigin : null;
            var target = options ? (options.targetOrigin === undefined ? '/' : String(options.targetOrigin)) : arguments.length < 2 ? '/' : String(targetOrigin);
            var list = options ? options.transfer : transfer;
            if (list !== undefined && list !== null) {
                list = Array.from(list);
                if (list.some(function (item) { return item === null || (typeof item !== 'object' && typeof item !== 'function'); }))
                    throw new TypeError("Failed to execute 'postMessage' on 'Window': Value in the transfer list is not an object.");
            } else {
                list = undefined;
            }
            var URLConstructor = urlModule().URL;
            var callerOrigin = 'null';
            try {
                callerOrigin = new URLConstructor(caller[1]).origin;
            } catch (error) {
                callerOrigin = 'null';
            }
            if (target === '/') {
                target = callerOrigin;
            } else if (target !== '*') {
                try {
                    target = new URLConstructor(target).origin;  // no base: a relative one is an error
                } catch (error) {
                    throw domError('SyntaxError', "Failed to execute 'postMessage' on 'Window': Invalid target origin '" + target + "' in a call to 'postMessage'.");
                }
            }
            var data = native.windowClone(message, list);
            intrinsics.setTimeout(function () {
                if (target !== '*' && target !== global.location.origin)
                    return;
                var event = new (buildEventClasses().MessageEvent)('message', { origin: callerOrigin, source: caller[0] });
                Object.defineProperty(event, 'data', { value: data, writable: true, enumerable: true, configurable: true });
                native.trustEvent(event);
                global.dispatchEvent(event);
            }, 0);
        });
        // <a download href="blob:...">: there is no download manager, so the bytes, type and
        // file name go to the shell (native.download), which saves them and opens the share
        // sheet. A window listener added before any page script: page listeners on the
        // link run first and can still preventDefault. Other download links navigate.
        global.addEventListener('click', function (event) {
            if (event.defaultPrevented || !blobExports) return;
            var target = event.target;
            var anchor = target && target.closest ? target.closest('a[download]') : null;
            var href = anchor ? anchor.getAttribute('href') || '' : '';
            var blob = href.slice(0, 5) === 'blob:' ? blobExports.objectUrlBlob(href) : null;
            if (!blob) return;
            event.preventDefault();
            var name = anchor.getAttribute('download') || href.slice(href.lastIndexOf('/') + 1) || 'download';
            native.download(name, blob.type || 'application/octet-stream', blob._bytes);
        });
        // on<event> handler properties: C accessors (js_dom.c install_handlers).
        // DOMParser for text/html: a detached document (implementation.createHTMLDocument) with
        // the markup as its body. Markup with its own <head> loses the head's elements (innerHTML
        // on a body drops them); XML types are parsed as HTML.
        lazy(global, 'DOMParser', function () {
            var DOMParserConstructor = function DOMParser() {
                if (!(this instanceof DOMParserConstructor)) throw new TypeError("Failed to construct 'DOMParser'");
            };
            DOMParserConstructor.prototype.parseFromString = function (markup, type) {
                var parsed = global.document.implementation.createHTMLDocument('');
                parsed.body.innerHTML = String(markup);
                return parsed;
            };
            return DOMParserConstructor;
        });
        // XMLSerializer (DOM Parsing, "XML serialization", require well-formed false): Google's
        // custom search serializes nodes with it (#113). An element says its namespace when it
        // differs from its parent's (so a lone HTML element carries xmlns), void HTML elements
        // close with " /", other empty foreign elements with "/". Prefixed namespaces are written
        // as the names already are; no prefixes are invented.
        lazy(global, 'XMLSerializer', function () {
            var XHTML = 'http://www.w3.org/1999/xhtml';
            var voidElements = /^(area|base|basefont|bgsound|br|col|embed|frame|hr|img|input|keygen|link|meta|param|source|track|wbr)$/;
            var escapeText = function (text) {
                return String(text).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
            };
            var escapeAttribute = function (text) {
                return String(text).replace(/&/g, '&amp;').replace(/"/g, '&quot;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
            };
            var serialize = function (node, inherited, out) {
                var child;
                switch (node.nodeType) {
                case 1: {
                    var namespace = node.namespaceURI;
                    var name = namespace === XHTML ? node.localName : node.nodeName;
                    var text = '<' + name;
                    var declared = !node.prefix && namespace !== inherited;
                    if (declared)
                        text += ' xmlns="' + escapeAttribute(namespace || '') + '"';
                    for (var index = 0; index < node.attributes.length; index++) {
                        var attribute = node.attributes[index];
                        if (declared && attribute.name === 'xmlns')
                            continue;
                        text += ' ' + attribute.name + '="' + escapeAttribute(attribute.value) + '"';
                    }
                    var holder = namespace === XHTML && node.localName === 'template' ? node.content : node;
                    if (!holder.firstChild && namespace === XHTML && voidElements.test(name)) {
                        out.push(text + ' />');
                        return;
                    }
                    if (!holder.firstChild && namespace !== XHTML) {
                        out.push(text + '/>');
                        return;
                    }
                    out.push(text + '>');
                    for (child = holder.firstChild; child; child = child.nextSibling)
                        serialize(child, namespace, out);
                    out.push('</' + name + '>');
                    return;
                }
                case 3:
                    out.push(escapeText(node.data));
                    return;
                case 4:
                    out.push('<![CDATA[' + node.data + ']]>');
                    return;
                case 7:
                    out.push('<?' + node.target + ' ' + node.data + '?>');
                    return;
                case 8:
                    out.push('<!--' + node.data + '-->');
                    return;
                case 10:
                    out.push('<!DOCTYPE ' + node.name + (node.publicId ? ' PUBLIC "' + node.publicId + '"' : (node.systemId ? ' SYSTEM' : '')) +
                             (node.systemId ? ' "' + node.systemId + '"' : '') + '>');
                    return;
                default:  // documents and fragments: their children
                    for (child = node.firstChild; child; child = child.nextSibling)
                        serialize(child, inherited, out);
                }
            };
            var XMLSerializerConstructor = function XMLSerializer() {
                if (!(this instanceof XMLSerializerConstructor)) throw new TypeError("Failed to construct 'XMLSerializer'");
            };
            XMLSerializerConstructor.prototype.serializeToString = function serializeToString(root) {
                if (!root || typeof root.nodeType !== 'number')
                    throw new TypeError("Failed to execute 'serializeToString' on 'XMLSerializer': parameter 1 is not of type 'Node'.");
                var out = [];
                serialize(root, null, out);
                return out.join('');
            };
            return XMLSerializerConstructor;
        });
        define(documentPrototype, 'elementFromPoint', function (x, y) {
            x = Number(x);
            y = Number(y);
            var viewport = native.viewport();
            if (!(x >= 0 && y >= 0 && x <= viewport[0] && y <= viewport[1])) return null;
            var node = native.hitTest(x + viewport[2], y + viewport[3]);
            while (node && node.nodeType !== 1) node = node.parentNode;
            return node || this.documentElement;
        });
        Object.defineProperty(documentPrototype, 'defaultView', {
            get: function () { return this === global.document ? global : null; }, configurable: true
        });
        // Reflected attributes (a.href, script.src, el.hidden, ...) are C getters on the
        // element prototype (js_dom.c reflected[]); URL ones resolve through hooks.resolveUrl.
        // input.type: C reads it (the control kind); setting it is setting the attribute
        // (jQuery's support checks do `input.type = "checkbox"`).
        var typeDescriptor = Object.getOwnPropertyDescriptor(elementPrototype, 'type');
        if (typeDescriptor && typeDescriptor.get && !typeDescriptor.set) {
            Object.defineProperty(elementPrototype, 'type', {
                get: typeDescriptor.get,
                set: function (value) { this.setAttribute('type', String(value)); },
                configurable: true
            });
        }
        // element.dataset: a DOMStringMap, data-* attributes by their camelCase names, through
        // a Proxy over the element. One per element ([SameObject]: facebook reads it several
        // times per tag), kept in a WeakMap made on first use; it holds nothing but the element.
        // A name with no attribute falls through to DOMStringMap.prototype, so constructor,
        // toString and the toStringTag answer as in browsers.
        var dataName = function (property) { return 'data-' + String(property).replace(/[A-Z]/g, function (letter) { return '-' + letter.toLowerCase(); }); };
        var camelName = function (attribute) { return attribute.slice(5).replace(/-([a-z])/g, function (match, letter) { return letter.toUpperCase(); }); };
        var datasets = null;
        Object.defineProperty(elementPrototype, 'dataset', {
            get: function () {
                if (!datasets) datasets = new WeakMap();
                var made = datasets.get(this);
                if (made) return made;
                var element = this;
                var names = function () {
                    var found = [];
                    var attributes = element.getAttributeNames ? element.getAttributeNames() : [];
                    attributes.forEach(function (name) { if (name.indexOf('data-') === 0) found.push(camelName(name)); });
                    return found;
                };
                made = new Proxy(Object.create(interfacePrototype('DOMStringMap')), {
                    get: function (target, property, receiver) {
                        if (typeof property === 'string') {
                            var value = element.getAttribute(dataName(property));
                            if (value !== null) return value;
                        }
                        return Reflect.get(target, property, receiver);
                    },
                    set: function (target, property, value) { element.setAttribute(dataName(property), String(value)); return true; },
                    has: function (target, property) { return (typeof property === 'string' && element.hasAttribute(dataName(property))) || property in target; },
                    deleteProperty: function (target, property) { element.removeAttribute(dataName(property)); return true; },
                    ownKeys: function () { return names(); },
                    getOwnPropertyDescriptor: function (target, property) {
                        var value = element.getAttribute(dataName(property));
                        return value === null ? undefined : { value: value, writable: true, enumerable: true, configurable: true };
                    }
                });
                datasets.set(this, made);
                return made;
            },
            configurable: true
        });
        // DOMImplementation (m10): real documents in this realm (native.createDocument makes a
        // page for each, sharing this context). Their nodes move into this document when
        // inserted here (adoption keeps the wrappers). They live as long as this page.
        var doctypeIds = new WeakMap();
        var implementation = {
            hasFeature: function () { return true; },
            createHTMLDocument: function (title) {
                return native.createDocument(1, title === undefined ? undefined : String(title));
            },
            createDocument: function (namespace, qualifiedName, doctype) {
                var made = native.createDocument(0);
                xmlDocuments.add(made);
                Object.setPrototypeOf(made, xmlDocumentPrototype());
                if (doctype) made.appendChild(doctype);
                if (qualifiedName !== null && qualifiedName !== undefined && String(qualifiedName) !== '')
                    made.appendChild(made.createElementNS(namespace === undefined ? null : namespace, String(qualifiedName)));
                return made;
            },
            createDocumentType: function (name, publicId, systemId) {
                if (arguments.length < 3) throw new TypeError("Failed to execute 'createDocumentType': 3 arguments required");
                var node = native.createDocumentType(String(name));
                Object.setPrototypeOf(node, doctypePrototype);
                doctypeIds.set(node, [String(publicId), String(systemId)]);
                return node;
            }
        };
        var DocumentConstructor = function Document() {
            if (!new.target) throw new TypeError("Failed to construct 'Document': Please use the 'new' operator");
            var made = native.createDocument(0);
            xmlDocuments.add(made);
            return made;
        };
        // XMLDocument: what createDocument makes; nothing of its own over Document.
        var xmlPrototype = null;
        var xmlDocumentPrototype = function () {
            if (!xmlPrototype) {
                xmlPrototype = Object.create(documentPrototype);
                illegalConstructor('XMLDocument', xmlPrototype, true);
            }
            return xmlPrototype;
        };
        lazy(global, 'XMLDocument', function () { xmlDocumentPrototype(); return global.XMLDocument; });
        DocumentConstructor.prototype = documentPrototype;
        define(global, 'Document', DocumentConstructor);
        var nativeCloneNode = nodePrototype.cloneNode;
        define(nodePrototype, 'cloneNode', function (deep) {
            if (this.nodeType === 9) return native.cloneDocument(this, !!deep);
            return nativeCloneNode.call(this, deep);
        });
        define(documentPrototype, 'implementation', Object.setPrototypeOf(implementation, interfacePrototype('DOMImplementation')));
        // document.fonts: web fonts are not loaded here (text is drawn with the system faces),
        // so every font is "loaded" and load() resolves at once with nothing (google.com's
        // first inline script calls document.fonts.load().catch()).
        var nothing = function () {};
        var fontSet = {
            status: 'loaded', size: 0, onloading: null, onloadingdone: null, onloadingerror: null,
            load: function () { return Promise.resolve([]); },
            check: function () { return true; },
            ready: Promise.resolve(),
            add: function () { return fontSet; }, 'delete': function () { return false; }, clear: nothing, has: function () { return false; },
            forEach: nothing, values: function () { return [][Symbol.iterator](); },
            addEventListener: nothing, removeEventListener: nothing, dispatchEvent: function () { return true; }
        };
        fontSet.ready = Promise.resolve(fontSet);
        define(documentPrototype, 'fonts', fontSet);
        define(global, 'FontFace', function FontFace(family, source, descriptors) {
            this.family = String(family);
            this.status = 'loaded';
            this.style = descriptors && descriptors.style || 'normal';
            this.weight = descriptors && descriptors.weight || 'normal';
            this.loaded = Promise.resolve(this);
            this.load = function () { return this.loaded; };
        });
        define(documentPrototype, 'getElementsByTagName', getElementsByTagName);
        define(elementPrototype, 'getElementsByTagName', getElementsByTagName);
        define(documentPrototype, 'getElementsByClassName', getElementsByClassName);
        // document.doctype; document.readyState and readystatechange, driven by the two
        // load events (scripts here run after the whole parse, so "loading" is what they see).
        Object.defineProperty(documentPrototype, 'doctype', {
            get: function () {
                for (var node = this.firstChild; node; node = node.nextSibling) {
                    if (node.nodeType === 10) {
                        // Parsed doctypes of script-made documents meet their interface here.
                        if (Object.getPrototypeOf(node) !== doctypePrototype) Object.setPrototypeOf(node, doctypePrototype);
                        return node;
                    }
                }
                return null;
            }, configurable: true, enumerable: true
        });
        // DocumentType: the parsed doctype's wrapper gets its own prototype (name; the
        // identifiers read "" -- the parser keeps them, nothing exposes them yet).
        var doctypePrototype = Object.create(nodePrototype);
        illegalConstructor('DocumentType', doctypePrototype, true);
        Object.keys(childNodeMethods).forEach(function (name) { define(doctypePrototype, name, childNodeMethods[name]); });
        Object.defineProperty(doctypePrototype, 'name', { get: function () { return this.nodeName; }, configurable: true, enumerable: true });
        Object.defineProperty(doctypePrototype, 'publicId', { get: function () { var ids = doctypeIds.get(this); return ids ? ids[0] : ''; }, configurable: true, enumerable: true });
        Object.defineProperty(doctypePrototype, 'systemId', { get: function () { var ids = doctypeIds.get(this); return ids ? ids[1] : ''; }, configurable: true, enumerable: true });
        if (global.document.doctype) Object.setPrototypeOf(global.document.doctype, doctypePrototype);
        var readyState = 'loading';
        Object.defineProperty(documentPrototype, 'readyState', { get: function () { return readyState; }, configurable: true, enumerable: true });
        var setReadyState = function (state) {
            readyState = state;
            global.document.dispatchEvent(new global.Event('readystatechange'));
        };
        // document.write while a page script runs (m10). The whole page is parsed before any
        // script runs here, so the markup cannot go into the parser's input stream: each
        // write is parsed as a fragment in the script's parent and placed after the script
        // (after the previous write's nodes), and inline scripts in it run (global scope).
        // A write split across calls ("<div>" then "</div>") gets each half closed on its
        // own; a write after the page loaded is dropped (document.open is not modelled).
        var writePoints = new WeakMap();
        var documentWrite = function (document, markup) {
            var script = document === global.document ? document.currentScript : null;
            if (!script || readyState !== 'loading' || !script.parentNode) return;
            var parent = script.parentNode;
            var after = writePoints.get(script) || script;
            if (after.parentNode !== parent) after = script;
            var holder = document.createElement(parent.nodeType === 1 ? parent.localName : 'body');
            holder.innerHTML = markup;
            var inserted = [];
            while (holder.firstChild) {
                var node = holder.firstChild;
                parent.insertBefore(node, after.nextSibling);
                after = node;
                inserted.push(node);
            }
            writePoints.set(script, after);
            inserted.forEach(function (node) {
                var scripts = node.nodeType === 1 ? (node.localName === 'script' ? [node] : Array.prototype.slice.call(node.querySelectorAll('script'))) : [];
                scripts.forEach(function (written) {
                    if (written.hasAttribute('src')) return;
                    // Only a classic script runs: a template (type="text/html") or JSON block is
                    // data, and its '<' threw a SyntaxError here (#113 (7)). Written modules and
                    // src scripts are not run (a known gap).
                    var type = written.getAttribute('type');
                    var language = type === null || type.trim() === '' ? '' : type.trim().toLowerCase();
                    if (language !== '' && javascriptTypes.indexOf(language) < 0) return;
                    try {
                        (0, eval)(written.textContent);
                    } catch (error) {
                        reportError(error);
                    }
                });
            });
        };
        define(documentPrototype, 'write', function () { documentWrite(this, Array.prototype.join.call(arguments, '')); });
        define(documentPrototype, 'writeln', function () { documentWrite(this, Array.prototype.join.call(arguments, '') + '\n'); });
        define(documentPrototype, 'open', function () { return this; });
        define(documentPrototype, 'close', function () {});
        global.document.addEventListener('DOMContentLoaded', function () { setReadyState('interactive'); }, true);
        // The parser's stylesheet links were fetched and applied before any script ran:
        // their load events fire once the document is parsed (a failed fetch is not
        // told apart here; it fires load too).
        global.document.addEventListener('DOMContentLoaded', function () {
            var links = global.document.querySelectorAll('link[href]');
            for (var index = 0; index < links.length; index++) {
                var rel = ' ' + String(links[index].getAttribute('rel') || '').toLowerCase().replace(/[ \t\n\f\r]+/g, ' ') + ' ';
                if (rel.indexOf(' stylesheet ') >= 0 && !linkLoadHandled.has(links[index])) {
                    linkLoadHandled.add(links[index]);
                    links[index].dispatchEvent(new global.Event('load'));
                }
            }
        }, true);
        global.addEventListener('load', function () { setReadyState('complete'); }, true);
        // getElementsByName: HTML elements whose name attribute is exactly the value (a
        // snapshot, like the others).
        define(documentPrototype, 'getElementsByName', function (name) {
            name = String(name);
            return this.querySelectorAll('[name]').filter(function (element) {
                return element.getAttribute('name') === name && element.namespaceURI === 'http://www.w3.org/1999/xhtml';
            });
        });
        define(elementPrototype, 'getElementsByClassName', getElementsByClassName);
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
        // One rect per element (layout keeps no per-line fragments), none when not rendered.
        define(elementPrototype, 'getClientRects', function () {
            var rects = native.box(this) ? [this.getBoundingClientRect()] : [];
            Object.defineProperty(rects, 'item', { value: function (index) { return rects[index] || null; } });
            return rects;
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
        // The left and top border widths (no scrollbars here to add).
        [['clientLeft', 'border-left-width'], ['clientTop', 'border-top-width']].forEach(function (pair) {
            Object.defineProperty(elementPrototype, pair[0], {
                get: function () { return Math.round(parseFloat(native.computed(this, pair[1])) || 0); }, configurable: true
            });
        });
        // Element scrolling is not modelled (overflow boxes do not scroll; the page scrolls as
        // a whole): the methods do nothing and every element sits at scroll position 0.
        var noScroll = function () {};
        ['scrollTo', 'scroll', 'scrollBy', 'scrollIntoView'].forEach(function (name) { define(elementPrototype, name, noScroll); });
        ['scrollTop', 'scrollLeft'].forEach(function (name) {
            Object.defineProperty(elementPrototype, name, { get: function () { return 0; }, set: noScroll, configurable: true });
        });
        Object.defineProperty(elementPrototype, 'scrollWidth', { get: function () { return this.clientWidth; }, configurable: true });
        Object.defineProperty(elementPrototype, 'scrollHeight', { get: function () { return this.clientHeight; }, configurable: true });
        // replaceChild(new, old): insertBefore + removeChild, so mutation records come as two.
        define(nodePrototype, 'replaceChild', function (node, child) {
            if (!child || child.parentNode !== this) {
                throw domError('NotFoundError', "Failed to execute 'replaceChild' on 'Node': The node to be replaced is not a child of this node.");
            }
            if (node !== child) {
                this.insertBefore(node, child);
                this.removeChild(child);
            }
            return child;
        });
        // Attr (m10): one object per element and attribute name (so getAttributeNode gives
        // the same object twice), reading and writing the element's attribute live. A
        // detached Attr (createAttribute, or removed) keeps its own value. Attrs are not
        // C nodes: Node methods called on one throw, and inserting one is a
        // HierarchyRequestError (checked in the prelude's insertion wrappers below).
        // element.attributes is a snapshot array of them with item() and getNamedItem().
        var attrSlots = new WeakMap();      // Attr -> {owner, name, value}
        var attrsByElement = new WeakMap(); // element -> Map(name -> Attr)
        var attrPrototype = Object.create(nodePrototype);
        illegalConstructor('Attr', attrPrototype, true);
        var attrSlot = function (attribute) {
            var slot = attrSlots.get(attribute);
            if (!slot) throw new TypeError('Illegal invocation');
            return slot;
        };
        var makeAttr = function (owner, name, value) {
            var attribute = Object.create(attrPrototype);
            attrSlots.set(attribute, { owner: owner, name: name, value: value, document: owner ? owner.ownerDocument : global.document });
            return attribute;
        };
        var attrFor = function (element, name) {
            var map = attrsByElement.get(element);
            if (!map) attrsByElement.set(element, map = new Map());
            var attribute = map.get(name);
            if (!attribute || attrSlot(attribute).owner !== element) {
                attribute = makeAttr(element, name, null);
                map.set(name, attribute);
            }
            return attribute;
        };
        var attrValue = function () {
            var slot = attrSlot(this);
            if (slot.owner) {
                var live = slot.owner.getAttribute(slot.name);
                return live === null ? (slot.value || '') : live;
            }
            return slot.value || '';
        };
        var setAttrValue = function (value) {
            var slot = attrSlot(this);
            value = value === null ? '' : String(value);
            if (slot.owner) slot.owner.setAttribute(slot.name, value);
            else slot.value = value;
        };
        [['name', function () { return attrSlot(this).name; }], ['localName', function () { return attrSlot(this).name; }],
         ['nodeName', function () { return attrSlot(this).name; }], ['namespaceURI', function () { return null; }],
         ['prefix', function () { return null; }], ['specified', function () { return true; }],
         ['nodeType', function () { return 2; }], ['ownerElement', function () { return attrSlot(this).owner; }],
         ['ownerDocument', function () { return attrSlot(this).document; }], ['parentNode', function () { return null; }],
         ['firstChild', function () { return null; }], ['lastChild', function () { return null; }],
         ['previousSibling', function () { return null; }], ['nextSibling', function () { return null; }],
         ['childNodes', function () { return []; }], ['isConnected', function () { return false; }]].forEach(function (entry) {
            Object.defineProperty(attrPrototype, entry[0], { get: entry[1], configurable: true, enumerable: true });
        });
        ['value', 'nodeValue', 'textContent'].forEach(function (name) {
            Object.defineProperty(attrPrototype, name, { get: attrValue, set: setAttrValue, configurable: true, enumerable: true });
        });
        define(attrPrototype, 'hasChildNodes', function () { return false; });
        define(attrPrototype, 'cloneNode', function () { return makeAttr(null, attrSlot(this).name, attrValue.call(this)); });
        define(attrPrototype, 'isEqualNode', function (other) {
            return other != null && other.nodeType === 2 && other.name === this.name && other.value === this.value;
        });
        define(attrPrototype, 'isSameNode', function (other) { return this === other; });
        Object.defineProperty(elementPrototype, 'attributes', {
            get: function () {
                var element = this;
                var list = this.getAttributeNames().map(function (name) { return attrFor(element, name); });
                Object.defineProperty(list, 'item', { value: function (index) { return list[index] || null; } });
                Object.defineProperty(list, 'getNamedItem', { value: function (name) {
                    name = String(name);
                    if (element.namespaceURI === 'http://www.w3.org/1999/xhtml') name = name.toLowerCase();
                    return element.hasAttribute(name) ? attrFor(element, name) : null;
                } });
                Object.defineProperty(list, 'getNamedItemNS', { value: function (space, name) {
                    return list.getNamedItem(name);
                } });
                Object.defineProperty(list, 'removeNamedItem', { value: function (name) {
                    var found = list.getNamedItem(name);
                    if (!found) throw domError('NotFoundError', "Failed to execute 'removeNamedItem': no attribute named '" + name + "'.");
                    return element.removeAttributeNode(found);
                } });
                Object.defineProperty(list, 'setNamedItem', { value: function (attribute) { return element.setAttributeNode(attribute); } });
                return list;
            },
            configurable: true
        });
        define(elementPrototype, 'getAttributeNode', function (name) { return this.attributes.getNamedItem(name); });
        define(elementPrototype, 'getAttributeNodeNS', function (space, name) { return this.getAttributeNode(name); });
        define(elementPrototype, 'removeAttributeNode', function (attribute) {
            var slot = attribute && attrSlots.get(attribute);
            if (!slot || slot.owner !== this || !this.hasAttribute(slot.name)) {
                throw domError('NotFoundError', "Failed to execute 'removeAttributeNode' on 'Element': The node provided is owned by another element.");
            }
            slot.value = this.getAttribute(slot.name);
            this.removeAttribute(slot.name);
            slot.owner = null;
            return attribute;
        });
        var setAttributeNode = function (attribute) {
            var slot = attribute && attrSlots.get(attribute);
            if (!slot) {
                // A plain {name, value} record (what older code builds): set as an attribute.
                if (attribute && typeof attribute === 'object' && 'name' in attribute) {
                    var previous = this.hasAttribute(attribute.name) ? this.getAttributeNode(attribute.name) : null;
                    this.setAttribute(attribute.name, attribute.value);
                    return previous;
                }
                throw new TypeError("Failed to execute 'setAttributeNode' on 'Element': parameter 1 is not of type 'Attr'.");
            }
            if (slot.owner && slot.owner !== this)
                throw domError('InUseAttributeError', "Failed to execute 'setAttributeNode' on 'Element': The node provided is an attribute node that is already an attribute of another Element.");
            if (slot.owner === this) return attribute;
            var old = this.hasAttribute(slot.name) ? this.getAttributeNode(slot.name) : null;
            var value = slot.value || '';
            if (old) {
                var oldSlot = attrSlot(old);
                oldSlot.value = this.getAttribute(slot.name);
                oldSlot.owner = null;
            }
            this.setAttribute(slot.name, value);
            slot.owner = this;
            var map = attrsByElement.get(this);
            if (!map) attrsByElement.set(this, map = new Map());
            map.set(slot.name, attribute);
            return old;
        };
        define(elementPrototype, 'setAttributeNode', setAttributeNode);
        define(elementPrototype, 'setAttributeNodeNS', setAttributeNode);
        var createAttribute = function (name) {
            name = String(name);
            if (name === '' || /[\t\n\f\r \/>=\0]/.test(name))
                throw domError('InvalidCharacterError', "Failed to execute 'createAttribute' on 'Document': The localName provided ('" + name + "') contains an invalid character.");
            if (!xmlDocuments.has(this)) name = name.toLowerCase();
            var attribute = makeAttr(null, name, '');
            attrSlot(attribute).document = this;
            return attribute;
        };
        define(documentPrototype, 'createAttribute', createAttribute);
        define(documentPrototype, 'createAttributeNS', function (space, name) {
            var attribute = createAttribute.call(xmlDocuments.has(this) ? this : global.document, String(name).split(':').pop());
            attrSlot(attribute).document = this;
            return attribute;
        });
        // Inserting an Attr is a HierarchyRequestError (it is a Node, but never a child).
        ['appendChild', 'insertBefore', 'replaceChild'].forEach(function (name) {
            var original = nodePrototype[name];
            define(nodePrototype, name, function (node) {
                if (node && attrSlots.has(node))
                    throw domError('HierarchyRequestError', "Failed to execute '" + name + "' on 'Node': Attr nodes cannot be children.");
                return original.apply(this, arguments);
            });
        });
        // HTMLCollection.namedItem: the first element whose id, or (for HTML elements) whose
        // name attribute, is the key. The collections are arrays sharing one prototype.
        var listPrototype = Object.getPrototypeOf(global.document.getElementsByTagName('html'));
        define(listPrototype, 'namedItem', function (key) {
            key = String(key);
            if (key === '') return null;
            for (var index = 0; index < this.length; index++) {
                var element = this[index];
                if (element && element.nodeType === 1 && (element.id === key || element.getAttribute('name') === key)) return element;
            }
            return null;
        });
        // Namespace lookups: HTML elements live in the XHTML namespace with no prefixes.
        var XHTML = 'http://www.w3.org/1999/xhtml';
        define(nodePrototype, 'lookupNamespaceURI', function (prefix) {
            if (prefix === 'xml') return 'http://www.w3.org/XML/1998/namespace';
            if (prefix === 'xmlns') return 'http://www.w3.org/2000/xmlns/';
            var element = this.nodeType === 9 ? this.documentElement : this.nodeType === 1 ? this : this.parentElement;
            if (!element || (prefix !== null && prefix !== undefined && prefix !== '')) return null;
            return element.namespaceURI;
        });
        define(nodePrototype, 'isDefaultNamespace', function (space) {
            if (space === '') space = null;
            return this.lookupNamespaceURI(null) === space;
        });
        define(nodePrototype, 'lookupPrefix', function () { return null; });
        // getElementsByTagNameNS: by namespace ('*' any) and local name ('*' any).
        var byTagNameNS = function (space, localName) {
            space = space === '' || space === undefined ? null : space;
            localName = String(localName);
            var all = this.getElementsByTagName('*');
            var matches = Array.prototype.filter.call(all, function (element) {
                return (space === '*' || element.namespaceURI === space) && (localName === '*' || element.localName === localName);
            });
            Object.setPrototypeOf(matches, listPrototype);
            return matches;
        };
        define(elementPrototype, 'getElementsByTagNameNS', byTagNameNS);
        define(documentPrototype, 'getElementsByTagNameNS', byTagNameNS);
        // DOMTokenList extras over the C core (add/remove/toggle/contains/value/length).
        var tokenListPrototype = Object.getPrototypeOf(global.document.createElement('div').classList);
        var tokensOf = function (list) { return String(list.value).split(/[ \t\n\f\r]+/).filter(Boolean); };
        define(tokenListPrototype, 'item', function (index) {
            var tokens = tokensOf(this);
            index = index >>> 0;
            return index < tokens.length ? tokens[index] : null;
        });
        define(tokenListPrototype, 'replace', function (token, replacement) {
            token = String(token);
            replacement = String(replacement);
            if (token === '' || replacement === '') throw domError('SyntaxError', "Failed to execute 'replace' on 'DOMTokenList': The token provided must not be empty.");
            if (/[ \t\n\f\r]/.test(token) || /[ \t\n\f\r]/.test(replacement))
                throw domError('InvalidCharacterError', "Failed to execute 'replace' on 'DOMTokenList': The token provided contains HTML space characters.");
            if (!this.contains(token)) return false;
            var tokens = tokensOf(this);
            var result = [];
            tokens.forEach(function (current) {
                var next = current === token ? replacement : current;
                if (result.indexOf(next) < 0) result.push(next);
            });
            this.value = result.join(' ');
            return true;
        });
        define(tokenListPrototype, 'supports', function () {
            throw new TypeError("Failed to execute 'supports' on 'DOMTokenList': DOMTokenList has no supported tokens.");
        });
        define(tokenListPrototype, 'forEach', function (callback, thisArgument) {
            var tokens = tokensOf(this);
            for (var index = 0; index < tokens.length; index++) callback.call(thisArgument, tokens[index], index, this);
        });
        define(tokenListPrototype, 'keys', function () { return tokensOf(this).keys(); });
        define(tokenListPrototype, 'values', function () { return tokensOf(this).values(); });
        define(tokenListPrototype, 'entries', function () { return tokensOf(this).entries(); });
        define(tokenListPrototype, Symbol.iterator, function () { return tokensOf(this).values(); });
        // isEqualNode: same type, name, attributes (any order), data and children, recursively.
        var nodesEqual = function (left, right) {
            if (left.nodeType !== right.nodeType || left.nodeName !== right.nodeName) return false;
            // nodeName is the target of a processing instruction, so data is all that is left.
            if (left.nodeType === 3 || left.nodeType === 8 || left.nodeType === 4 || left.nodeType === 7) return left.data === right.data;
            if (left.nodeType === 10)
                return left.publicId === right.publicId && left.systemId === right.systemId;
            if (left.nodeType === 1) {
                var names = left.getAttributeNames();
                if (names.length !== right.getAttributeNames().length) return false;
                for (var index = 0; index < names.length; index++) {
                    if (right.getAttribute(names[index]) !== left.getAttribute(names[index])) return false;
                }
            }
            var leftChild = left.firstChild;
            var rightChild = right.firstChild;
            while (leftChild && rightChild) {
                if (!nodesEqual(leftChild, rightChild)) return false;
                leftChild = leftChild.nextSibling;
                rightChild = rightChild.nextSibling;
            }
            return leftChild === null && rightChild === null;
        };
        define(nodePrototype, 'isEqualNode', function (other) { return other != null && nodesEqual(this, other); });
        define(nodePrototype, 'isSameNode', function (other) { return this === other; });
        // Constraint validation, input/textarea selection, <dialog> and new Option():
        // forms.js, read on first use; the members here forward to it.
        var formsExports = null;
        var formsModule = function () {
            if (!formsExports) formsExports = native.module('forms')(native, { global: global, domError: domError, intrinsics: intrinsics });
            return formsExports;
        };
        var forward = function (prototype, group, names) {
            names.forEach(function (name) {
                var method = ['checkValidity', 'reportValidity', 'setCustomValidity', 'setSelectionRange', 'select', 'setRangeText', 'show',
                              'showModal', 'close', 'requestClose'].indexOf(name) >= 0;
                if (method) {
                    define(prototype, name, function () {
                        var entry = formsModule()[group][name];
                        return entry.value.apply(this, arguments);
                    });
                } else {
                    Object.defineProperty(prototype, name, {
                        get: function () { return formsModule()[group][name].get.call(this); },
                        set: function (value) {
                            var entry = formsModule()[group][name];
                            if (entry.set) entry.set.call(this, value);
                        },
                        configurable: true, enumerable: true
                    });
                }
            });
        };
        var validationNames = ['willValidate', 'validity', 'validationMessage', 'checkValidity', 'reportValidity', 'setCustomValidity'];
        ['HTMLInputElement', 'HTMLSelectElement', 'HTMLTextAreaElement', 'HTMLButtonElement', 'HTMLFieldSetElement', 'HTMLOutputElement',
         'HTMLObjectElement'].forEach(function (name) {
            if (global[name]) forward(global[name].prototype, 'validation', validationNames);
        });
        if (global.HTMLFormElement) forward(global.HTMLFormElement.prototype, 'validation', ['checkValidity', 'reportValidity']);
        ['HTMLInputElement', 'HTMLTextAreaElement'].forEach(function (name) {
            if (global[name]) forward(global[name].prototype, 'selection', ['selectionStart', 'selectionEnd', 'selectionDirection', 'setSelectionRange', 'select', 'setRangeText']);
        });
        if (global.HTMLDialogElement) forward(global.HTMLDialogElement.prototype, 'dialog', ['returnValue', 'show', 'showModal', 'close', 'requestClose']);
        lazy(global, 'Option', function () { return formsModule().Option; });
        if (global.HTMLOptionElement) {
            // text: the option's text with whitespace collapsed (script elements' text left
            // out, a rare case not handled); defaultSelected reflects the selected attribute.
            Object.defineProperty(global.HTMLOptionElement.prototype, 'text', {
                get: function () { return this.textContent.replace(/[ \t\n\f\r]+/g, ' ').trim(); },
                set: function (value) { this.textContent = value; },
                configurable: true, enumerable: true
            });
            Object.defineProperty(global.HTMLOptionElement.prototype, 'defaultSelected', {
                get: function () { return this.hasAttribute('selected'); },
                set: function (value) { if (value) this.setAttribute('selected', ''); else this.removeAttribute('selected'); },
                configurable: true, enumerable: true
            });
        }
        lazy(global, 'ValidityState', function () { return formsModule().ValidityState; });
        // innerText / outerText (m10): the standard's rendered-text steps over computed
        // display and white-space. Approximations: no text-transform, a dir=auto-free world,
        // and the line breaking of the layout is not consulted (only required line breaks:
        // blocks, <br>, <p>, table rows and cells). An element that is not rendered gives
        // its textContent.
        var BLOCK_DISPLAYS = ['block', 'flex', 'grid', 'list-item', 'table', 'table-caption', 'flow-root', 'table-row-group'];
        var renderedText = function (root) {
            var items = [];  // strings, or numbers (required line break counts)
            var visit = function (node, whiteSpace) {
                if (node.nodeType === 3) {
                    var text = node.data;
                    if (whiteSpace === 'pre' || whiteSpace === 'pre-wrap') {
                        items.push(text.replace(/\r\n?/g, '\n'));
                    } else if (whiteSpace === 'pre-line') {
                        items.push(text.replace(/[ \t]+/g, ' ').replace(/ ?\n ?/g, '\n'));
                    } else {
                        items.push(text.replace(/[ \t\n\r\f]+/g, ' '));
                    }
                    return;
                }
                if (node.nodeType !== 1) return;
                var display = native.computed(node, 'display') || native.display(node);
                if (display === 'none' || node.localName === 'script' || node.localName === 'style' || node.localName === 'template' ||
                    node.localName === 'head' || node.localName === 'title') return;
                var space = native.computed(node, 'white-space') || whiteSpace;
                if (node.localName === 'br') {
                    items.push('\n');
                    return;
                }
                var isBlock = BLOCK_DISPLAYS.indexOf(display) >= 0;
                var isParagraph = node.localName === 'p';
                if (isParagraph) items.push(2);
                else if (isBlock) items.push(1);
                for (var child = node.firstChild; child; child = child.nextSibling) visit(child, space);
                if (display === 'table-cell') {
                    var nextCell = node.nextElementSibling;
                    while (nextCell && native.computed(nextCell, 'display') !== 'table-cell') nextCell = nextCell.nextElementSibling;
                    if (nextCell) items.push('\t');
                } else if (display === 'table-row') {
                    items.push(1);
                }
                if (isParagraph) items.push(2);
                else if (isBlock) items.push(1);
            };
            for (var child = root.firstChild; child; child = child.nextSibling)
                visit(child, native.computed(root, 'white-space') || 'normal');
            // Collapse spaces across text items, drop spaces next to line breaks, then turn
            // runs of required line breaks into the largest count of newlines.
            var output = '';
            var pendingBreak = 0;
            for (var index = 0; index < items.length; index++) {
                var item = items[index];
                if (typeof item === 'number') {
                    if (output !== '') pendingBreak = Math.max(pendingBreak, item);
                    continue;
                }
                if (item === '') continue;
                if (pendingBreak) {
                    output = output.replace(/ +$/, '');
                    item = item.replace(/^ +/, '');
                    if (item === '') continue;
                    output += '\n'.repeat(pendingBreak);
                    pendingBreak = 0;
                }
                if ((output === '' || /[ \n]$/.test(output)) && item[0] === ' ' && !/\n$/.test(output)) item = item.slice(1);
                else if (output === '' && item[0] === ' ') item = item.slice(1);
                if (/\n$/.test(output) && item[0] === ' ') item = item.replace(/^ +/, '');
                output += item;
            }
            return output.replace(/ +$/, '').replace(/ +\n/g, '\n').replace(/\n +/g, '\n');
        };
        var setTextWithBreaks = function (target, value) {
            var fragment = target.ownerDocument.createDocumentFragment();
            var lines = String(value).replace(/\r\n?/g, '\n').split('\n');
            lines.forEach(function (line, index) {
                if (index > 0) fragment.appendChild(target.ownerDocument.createElement('br'));
                if (line !== '') fragment.appendChild(target.ownerDocument.createTextNode(line));
            });
            return fragment;
        };
        Object.defineProperty(elementPrototype, 'innerText', {
            get: function () {
                if (!this.isConnected || (native.computed(this, 'display') || native.display(this)) === 'none') return this.textContent;
                return renderedText(this);
            },
            set: function (value) {
                while (this.firstChild) this.removeChild(this.firstChild);
                this.appendChild(setTextWithBreaks(this, value === null ? '' : value));
            },
            configurable: true, enumerable: true
        });
        Object.defineProperty(elementPrototype, 'outerText', {
            get: function () { return this.innerText; },
            set: function (value) {
                if (!this.parentNode) throw domError('NoModificationAllowedError', "Failed to set the 'outerText' property on 'HTMLElement': The element has no parent.");
                var parent = this.parentNode;
                var next = this.nextSibling;
                var previous = this.previousSibling;
                parent.replaceChild(setTextWithBreaks(this, value === null ? '' : value), this);
                // Adjacent text nodes merge, as the standard's steps do.
                [previous, next].forEach(function (edge) {
                    if (edge && edge.nodeType === 3 && edge.parentNode === parent) {
                        if (edge.nextSibling && edge.nextSibling.nodeType === 3) {
                            edge.data += edge.nextSibling.data;
                            parent.removeChild(edge.nextSibling);
                        }
                    }
                });
            },
            configurable: true, enumerable: true
        });
        // translate: the attribute, else the parent's, else yes.
        Object.defineProperty(elementPrototype, 'translate', {
            get: function () {
                for (var node = this; node && node.nodeType === 1; node = node.parentNode) {
                    var value = node.getAttribute('translate');
                    if (value !== null) {
                        value = value.toLowerCase();
                        if (value === '' || value === 'yes') return true;
                        if (value === 'no') return false;
                    }
                }
                return true;
            },
            set: function (value) { this.setAttribute('translate', value ? 'yes' : 'no'); },
            configurable: true, enumerable: true
        });
        // Slots (m10): which of a host's children each <slot> in its shadow root gets, by
        // the standard's named assignment (or slot.assign() when the root was attached with
        // slotAssignment: 'manual'). Script-visible only: layout does not distribute light
        // children into slots yet. No slotchange events.
        var manualRoots = new WeakSet();
        var manualAssigned = new WeakMap();  // slot -> nodes given to assign()
        var nativeAttachShadow = elementPrototype.attachShadow;
        define(elementPrototype, 'attachShadow', function (init) {
            var root = nativeAttachShadow.call(this, init);
            if (init && init.slotAssignment === 'manual') manualRoots.add(root);
            return root;
        });
        var slotName = function (slot) { return slot.getAttribute('name') || ''; };
        var slottableName = function (node) { return node.nodeType === 1 ? node.getAttribute('slot') || '' : ''; };
        var shadowRootOf = function (node) {
            var root = node.getRootNode ? node.getRootNode() : null;
            return root && root.nodeType === 11 && root.host ? root : null;
        };
        var assignedTo = function (slot) {
            var root = shadowRootOf(slot);
            if (!root) return [];
            var host = root.host;
            var children = Array.prototype.filter.call(host.childNodes, function (child) { return child.nodeType === 1 || child.nodeType === 3; });
            if (manualRoots.has(root)) {
                var given = manualAssigned.get(slot) || [];
                return given.filter(function (node) { return node.parentNode === host && findSlot(node) === slot; });
            }
            var name = slotName(slot);
            var first = Array.prototype.find.call(root.querySelectorAll('slot'), function (candidate) { return slotName(candidate) === name; });
            if (first !== slot) return [];
            return children.filter(function (child) { return slottableName(child) === name; });
        };
        var findSlot = function (node) {
            var host = node.parentNode;
            var root = host && host.nodeType === 1 ? host.shadowRoot || native.shadowRoot(host) : null;
            if (!root) return null;
            var slots = root.querySelectorAll('slot');
            if (manualRoots.has(root)) {
                for (var index = 0; index < slots.length; index++) {
                    if ((manualAssigned.get(slots[index]) || []).indexOf(node) >= 0) return slots[index];
                }
                return null;
            }
            var name = slottableName(node);
            for (var at = 0; at < slots.length; at++) if (slotName(slots[at]) === name) return slots[at];
            return null;
        };
        var flattened = function (slot) {
            var nodes = assignedTo(slot);
            if (nodes.length === 0) nodes = Array.prototype.filter.call(slot.childNodes, function (child) { return child.nodeType === 1 || child.nodeType === 3; });
            var result = [];
            nodes.forEach(function (node) {
                if (node.nodeType === 1 && node.localName === 'slot' && shadowRootOf(node)) result.push.apply(result, flattened(node));
                else result.push(node);
            });
            return result;
        };
        if (global.HTMLSlotElement) {
            var slotPrototype = global.HTMLSlotElement.prototype;
            define(slotPrototype, 'assignedNodes', function (options) {
                return options && options.flatten ? (shadowRootOf(this) ? flattened(this) : []) : assignedTo(this);
            });
            define(slotPrototype, 'assignedElements', function (options) {
                return this.assignedNodes(options).filter(function (node) { return node.nodeType === 1; });
            });
            define(slotPrototype, 'assign', function () {
                var nodes = Array.prototype.slice.call(arguments);
                var self = this;
                // A node goes to one slot only: assigning it here takes it from any other.
                nodes.forEach(function (node) {
                    var previous = findSlot(node);
                    if (previous && previous !== self) {
                        manualAssigned.set(previous, (manualAssigned.get(previous) || []).filter(function (other) { return other !== node; }));
                    }
                });
                manualAssigned.set(this, nodes.filter(function (node, index) { return nodes.indexOf(node) === index; }));
            });
            Object.defineProperty(slotPrototype, 'name', {
                get: function () { return slotName(this); },
                set: function (value) { this.setAttribute('name', value); },
                configurable: true, enumerable: true
            });
        }
        var assignedSlot = {
            get: function () {
                var slot = findSlot(this);
                if (!slot) return null;
                var root = shadowRootOf(slot);
                return root && root.mode === 'closed' ? null : slot;
            },
            configurable: true, enumerable: true
        };
        Object.defineProperty(elementPrototype, 'assignedSlot', assignedSlot);
        Object.defineProperty(Object.getPrototypeOf(global.document.createTextNode('')), 'assignedSlot', assignedSlot);
        Object.defineProperty(elementPrototype, 'slot', {
            get: function () { return this.getAttribute('slot') || ''; },
            set: function (value) { this.setAttribute('slot', value); },
            configurable: true, enumerable: true
        });
        // Named access on window (window.foo / bare foo for <div id=foo>): a getter per id
        // in the parsed document that no global already has, looked up live. Ids that
        // script adds later are not covered (the global object here is not exotic).
        // A page assigning the name replaces the getter with its value.
        var parsedIds = global.document.querySelectorAll('[id]');
        for (var named = 0; named < parsedIds.length; named++) {
            (function (id) {
                if (id === '' || id in global) return;
                Object.defineProperty(global, id, {
                    get: function () { return global.document.getElementById(id) || undefined; },
                    set: function (value) { Object.defineProperty(global, id, { value: value, writable: true, configurable: true, enumerable: true }); },
                    configurable: true, enumerable: false
                });
            })(parsedIds[named].id);
        }
    }

    // ---- console commands (INBOX 17:45 (5)) --------------------------------------------
    // The shell's console offers ls and cookies when the page has no global of that name.
    // Their code sits under a registered symbol, so no page name can collide with it.
    var preludeGlobals = new Set(Object.getOwnPropertyNames(global));
    Object.defineProperty(global, Symbol.for('dev.meliksah.browser.console'), {
        value: Object.freeze({
            ls: function () {
                var added = Object.getOwnPropertyNames(global).filter(function (name) { return !preludeGlobals.has(name); }).sort();
                return added.length ? added.join(' ') : '(no globals added by the page)';
            },
            cookies: function () {
                var list = String(global.document ? global.document.cookie : '').split('; ').filter(Boolean).map(function (pair) {
                    var equals = pair.indexOf('=');
                    var value = equals < 0 ? '' : pair.slice(equals + 1);
                    return (equals < 0 ? pair : pair.slice(0, equals)) + '=' + (value.length > 12 ? value.slice(0, 12) + '…' : value);
                });
                return list.length ? list.join('\n') : '(no cookies script can read here; HttpOnly ones are hidden)';
            }
        })
    });

    // ---- script-inserted scripts (hooks.scriptInserted) ------------------------------------

    // The JavaScript MIME types a type attribute may name (the standard's list).
    var javascriptTypes = ['application/ecmascript', 'application/javascript', 'application/x-ecmascript', 'application/x-javascript',
        'text/ecmascript', 'text/javascript', 'text/javascript1.0', 'text/javascript1.1', 'text/javascript1.2', 'text/javascript1.3',
        'text/javascript1.4', 'text/javascript1.5', 'text/jscript', 'text/livescript', 'text/x-ecmascript', 'text/x-javascript'];
    // Scripts whose async was set false before insertion run in insertion order.
    var orderedScripts = new WeakSet();
    var orderedChain = Promise.resolve();
    var queueTask = function (callback) { intrinsics.setTimeout(callback, 0); };
    // A classic script's text, in global scope, as document.currentScript: errors go to
    // the window's error event, as an uncaught error in a parsed script does. url names it in
    // stack traces and the error log: the script's own, or the document's for inline text.
    var runInsertedClassic = function (script, text, url) {
        var previous = global.document.currentScript;
        native.setCurrentScript(script);
        try {
            native.evalScript(text, url);
        } catch (error) {
            reportError(error);
        } finally {
            native.setCurrentScript(previous);
        }
    };
    // An inline module: its text as a data: module (imports resolve against the page only
    // when absolute, a known gap).
    var importInline = function (script) {
        import('data:text/javascript,' + encodeURIComponent(script.text)).catch(reportError);
    };
    // A script-inserted <link rel=stylesheet href>: fetched (no-cors, as a browser fetches
    // style), applied as that element's sheet, then load; error when the fetch fails.
    // Other rels (preload, icon...) are not fetched; they get nothing, as before.
    var linkLoadHandled = new WeakSet();  // links whose load/error is someone else's to fire
    var linkInserted = function (link) {
        var rel = ' ' + String(link.getAttribute('rel') || '').toLowerCase().replace(/[ \t\n\f\r]+/g, ' ') + ' ';
        if (rel.indexOf(' stylesheet ') < 0 || rel.indexOf(' alternate ') >= 0 || !link.hasAttribute('href')) return;
        native.scriptStarted(link);
        linkLoadHandled.add(link);
        var fire = function (name) { link.dispatchEvent(new global.Event(name)); };
        var url = link.href;
        var arrived = url.slice(0, 5).toLowerCase() === 'data:'
            ? global.fetch(url).then(function (response) { return response.text(); })
            : netModule().fetchScriptText(url);
        arrived.then(function (text) {
            if (link.isConnected) native.setElementSheet(link, text);
            fire('load');
        }, function () { fire('error'); });
    };
    if (global.HTMLScriptElement) {
        // text: the script's child text (textContent of its Text children only).
        if (!Object.getOwnPropertyDescriptor(global.HTMLScriptElement.prototype, 'text')) {
            Object.defineProperty(global.HTMLScriptElement.prototype, 'text', {
                get: function () {
                    var text = '';
                    for (var child = this.firstChild; child; child = child.nextSibling) if (child.nodeType === 3) text += child.data;
                    return text;
                },
                set: function (value) { this.textContent = value; },
                configurable: true, enumerable: true
            });
        }
        var asyncDescriptor = Object.getOwnPropertyDescriptor(global.HTMLScriptElement.prototype, 'async') ||
            Object.getOwnPropertyDescriptor(Object.getPrototypeOf(global.HTMLScriptElement.prototype), 'async');
        Object.defineProperty(global.HTMLScriptElement.prototype, 'async', {
            get: function () { return asyncDescriptor && asyncDescriptor.get ? asyncDescriptor.get.call(this) : this.hasAttribute('async'); },
            set: function (value) {
                if (value) orderedScripts.delete(this); else orderedScripts.add(this);
                if (asyncDescriptor && asyncDescriptor.set) asyncDescriptor.set.call(this, value);
                else if (value) this.setAttribute('async', ''); else this.removeAttribute('async');
            },
            configurable: true, enumerable: true
        });
    }

    // ---- what C calls back ----------------------------------------------------------------

    return {
        // HTML "report an exception" (#139): js_report_exception (js_seam.c) hands every uncaught
        // error of this realm here first. An ErrorEvent goes to the window; window.onerror
        // sees its five values through the handler slot (js_dom.c handler_listener). Returns
        // true when a handler cancelled it, and C then leaves it off the console and the error
        // log. filename/lineno/colno: the first frame with a URL in the error's stack, else the
        // document. (The worker scope has its own copy in workerscope.js: another realm.)
        reportException: function (error) {
            var message;
            try {
                message = 'Uncaught ' + String(error);
            } catch (failure) {
                message = 'Uncaught exception';
            }
            var filename = global.location ? global.location.href : '';
            var lineno = 0;
            var colno = 0;
            var stack = null;
            try {
                stack = error && typeof error === 'object' && typeof error.stack === 'string' ? error.stack : null;
            } catch (failure) {
                stack = null;
            }
            var lines = stack ? stack.split('\n') : [];
            for (var index = 0; index < lines.length; index++) {
                var match = /\((.*):(\d+):(\d+)\)\s*$/.exec(lines[index]) || /at (\S+):(\d+):(\d+)\s*$/.exec(lines[index]);
                if (match && /^[a-z][a-z0-9+.\-]*:/i.test(match[1])) {
                    filename = match[1];
                    lineno = +match[2];
                    colno = +match[3];
                    break;
                }
            }
            var event = new (buildEventClasses().ErrorEvent)('error', { message: message, filename: filename, lineno: lineno, colno: colno,
                                                                         error: error, cancelable: true });
            native.trustEvent(event);
            return !global.dispatchEvent(event);
        },
        // ShadowRoot.adoptedStyleSheets (a C accessor): get with one argument, set with two.
        adoptedStyleSheets: function (root, sheets) {
            if (arguments.length < 2)
                return getAdopted(root);
            setAdopted(root, sheets);
        },
        // js_dom.c's reflected URL attributes (href, src, action...): resolved against the page.
        resolveUrl: function (value) {
            try { return new (urlModule().URL)(value, native.url()).href; } catch (error) { return value; }
        },
        // The media core's tasks for script (#89): play() promises to settle, MediaSource and
        // SourceBuffer events. They exist only once media.js was loaded.
        media: function (kind, target, a, b) {
            if (mediaExports)
                mediaExports.hook(kind, target, a, b);
        },
        // An answer from the shell for a fetch/XMLHttpRequest (js_tab_net_done). The module
        // is loaded whenever a request exists.
        netDone: function (id, status, url, headers, body, error) {
            if (netExports)
                netExports.done(id, status, url, headers, body, error);
        },
        // A piece of a streamed answer (EventSource, js_tab_net_chunk); netDone ends it.
        netChunk: function (id, status, url, headers, body) {
            if (netExports)
                netExports.chunk(id, status, url, headers, body);
        },
        // A WebSocket's open, message, close or error (js_tab_ws_event). The module exists
        // whenever a socket does.
        wsEvent: function (id, kind, number, flag, bytes) {
            if (netExports)
                netExports.wsEvent(id, kind, number, flag, bytes);
        },
        // What a dedicated worker posted (js_worker.c): an event on its Worker object.
        worker: function (id, kind, a, b, c, d) {
            return workerExports ? workerExports.event(id, kind, a, b, c, d) : false;
        },
        // A createElement'd <script> was connected (js_dom.c): run it as the standard's
        // "prepare the script element" does for script-inserted scripts. Inline classic
        // ones run now; src ones are fetched and run when they arrive (in insertion order
        // when async was set false, else as they come), then load or error fires. Modules
        // go through import(). nomodule and unknown types do not run.
        scriptInserted: function (script) {
            if (script.localName === 'link') {
                linkInserted(script);
                return;
            }
            var type = script.getAttribute('type');
            var language = type === null || type.trim() === '' ? 'classic' : type.trim().toLowerCase();
            if (language !== 'classic' && language !== 'module' && javascriptTypes.indexOf(language) < 0)
                return;
            var module = language === 'module';
            if (!module && script.hasAttribute('nomodule'))
                return;
            var hasSource = script.hasAttribute('src');
            if (!hasSource && script.text === '')
                return;  // runs when it gets text and is inserted again (not modelled further)
            native.scriptStarted(script);
            var fire = function (name) { script.dispatchEvent(new global.Event(name)); };
            if (!hasSource) {
                if (module) {
                    importInline(script);
                    return;
                }
                runInsertedClassic(script, script.text, global.document.URL);
                return;
            }
            var url = script.src;
            // An empty src attribute is an error event (HTML "prepare the script element"), not a
            // fetch of the document's own URL, which is what script.src resolves '' to.
            if (url === '' || script.getAttribute('src') === '') {
                queueTask(function () { fire('error'); });
                return;
            }
            if (module) {
                import(url).then(function () { fire('load'); }, function (error) { reportError(error); fire('error'); });
                return;
            }
            var arrived = url.slice(0, 5).toLowerCase() === 'data:'
                ? global.fetch(url).then(function (response) { return response.text(); })
                : netModule().fetchScriptText(url, function (essence) { return javascriptTypes.indexOf(essence) >= 0; });
            var settle = function (text) {
                runInsertedClassic(script, text, url);
                fire('load');
            };
            var failed = function () { fire('error'); };
            if (orderedScripts.has(script)) {
                orderedChain = orderedChain.then(function () { return arrived.then(settle, failed); });
                return;
            }
            arrived.then(settle, failed);
        },
        // C calls this only while observers exist, so the module is already loaded then.
        mutation: function (type, target, name, oldValue, added, removed, previous, next) {
            if (customElementsExports)
                customElementsExports.mutation(type, target, name, oldValue, added, removed);
            if (observerExports)
                observerExports.mutation(type, target, name, oldValue, added, removed, previous, next);
        },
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
            if (observerExports)
                observerExports.checkIntersections(timestamp);
            return frameCallbacks.size > 0;
        },
    };
})
