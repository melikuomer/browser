// The global scope of a dedicated worker (#83). C (src/c/js_worker.c) reads this into each
// worker's own runtime before the worker's script runs, calls it with `native` -- the worker's
// C functions, never put on the global -- and keeps the hooks it returns. Everything made here
// lives in the worker's heap and dies with the worker.
//
// A worker gets: DedicatedWorkerGlobalScope > WorkerGlobalScope > EventTarget on the global;
// self, name, location, navigator, origin; postMessage and close; importScripts; the event
// handler properties; timers (C); queueMicrotask, structuredClone, reportError, atob/btoa,
// crypto, performance; console (C, lines go to the page's console); Event, EventTarget and the
// event classes a worker sees; and the prelude's own modules for fetch, XMLHttpRequest and
// EventSource (net.js), streams, Blob/File/TextEncoder/TextDecoder and object URLs (blob.js),
// URL (url.js), MessageChannel (messaging.js) and Intl. Absent on purpose, as in the page:
// SharedArrayBuffer (no cross-origin isolation), SharedWorker, ServiceWorker, WebSocket,
// IndexedDB, caches. Events here are plain JS (there is no DOM to dispatch through).
(function (native) {
    'use strict';
    var global = globalThis;
    delete global.SharedArrayBuffer;
    // As in the prelude: streams.js must not see a script's patched Promise.prototype.then.
    var intrinsics = {
        Promise: Promise, then: Promise.prototype.then, resolve: Promise.resolve, reject: Promise.reject, apply: Reflect.apply
    };
    var parsedEnvironment = null;
    function env() {
        if (!parsedEnvironment)
            parsedEnvironment = JSON.parse(native.environment);
        return parsedEnvironment;
    }
    function define(object, name, value) {
        Object.defineProperty(object, name, { value: value, writable: true, configurable: true, enumerable: false });
    }
    function lazy(object, name, build) {
        Object.defineProperty(object, name, {
            get: function () {
                var value = build();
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
    function domError(name, message) {
        return new global.DOMException(message, name);
    }
    function illegalConstructor(name) {
        var constructor = function () { throw new TypeError('Illegal constructor'); };
        Object.defineProperty(constructor, 'name', { value: name });
        return constructor;
    }
    function tag(prototype, name) {
        Object.defineProperty(prototype, Symbol.toStringTag, { value: name, configurable: true });
    }

    // ---- Event ---------------------------------------------------------------------------------

    // Each event's state lives in one record behind a symbol: the attributes are getters on the
    // prototypes, as WebIDL has them.
    var STATE = Symbol('event state');
    function stateOf(event) {
        var state = event !== null && typeof event === 'object' ? event[STATE] : undefined;
        if (!state)
            throw new TypeError('Illegal invocation');
        return state;
    }
    function Event(type, init) {
        if (!new.target)
            throw new TypeError("Failed to construct 'Event': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
        if (arguments.length < 1)
            throw new TypeError("Failed to construct 'Event': 1 argument required, but only 0 present.");
        if (init !== undefined && init !== null && typeof init !== 'object' && typeof init !== 'function')
            throw new TypeError("Failed to construct 'Event': The provided value is not of type 'EventInit'.");
        init = init || {};
        Object.defineProperty(this, STATE, {
            value: {
                type: String(type), bubbles: !!init.bubbles, cancelable: !!init.cancelable, composed: !!init.composed, target: null,
                currentTarget: null, phase: 0, stop: false, stopImmediate: false, canceled: false, inPassive: false, dispatching: false,
                initialized: true, trusted: false, timeStamp: native.now(), fields: Object.create(null)
            }
        });
        // [LegacyUnforgeable]: an own accessor on every event.
        Object.defineProperty(this, 'isTrusted', { get: isTrusted, enumerable: true, configurable: false });
    }
    var isTrusted = function () { return stateOf(this).trusted; };
    var eventGetters = {
        type: function (state) { return state.type; },
        target: function (state) { return state.target; },
        srcElement: function (state) { return state.target; },
        currentTarget: function (state) { return state.currentTarget; },
        eventPhase: function (state) { return state.phase; },
        bubbles: function (state) { return state.bubbles; },
        cancelable: function (state) { return state.cancelable; },
        defaultPrevented: function (state) { return state.canceled; },
        composed: function (state) { return state.composed; },
        timeStamp: function (state) { return state.timeStamp; },
    };
    Object.keys(eventGetters).forEach(function (name) {
        Object.defineProperty(Event.prototype, name, {
            get: function () { return eventGetters[name](stateOf(this)); }, enumerable: true, configurable: true
        });
    });
    function cancel(state) {
        if (state.cancelable && !state.inPassive)
            state.canceled = true;
    }
    Object.defineProperty(Event.prototype, 'returnValue', {
        get: function () { return !stateOf(this).canceled; },
        set: function (value) { if (!value) cancel(stateOf(this)); },
        enumerable: true, configurable: true
    });
    Object.defineProperty(Event.prototype, 'cancelBubble', {
        get: function () { return stateOf(this).stop; },
        set: function (value) { if (value) stateOf(this).stop = true; },
        enumerable: true, configurable: true
    });
    define(Event.prototype, 'composedPath', function () {
        var state = stateOf(this);
        return state.dispatching && state.currentTarget ? [state.currentTarget] : [];
    });
    define(Event.prototype, 'stopPropagation', function () { stateOf(this).stop = true; });
    define(Event.prototype, 'stopImmediatePropagation', function () {
        var state = stateOf(this);
        state.stop = true;
        state.stopImmediate = true;
    });
    define(Event.prototype, 'preventDefault', function () { cancel(stateOf(this)); });
    define(Event.prototype, 'initEvent', function (type, bubbles, cancelable) {
        if (arguments.length < 1)
            throw new TypeError("Failed to execute 'initEvent' on 'Event': 1 argument required, but only 0 present.");
        var state = stateOf(this);
        if (state.dispatching)
            return;
        state.initialized = true;
        state.stop = false;
        state.stopImmediate = false;
        state.canceled = false;
        state.trusted = false;
        state.target = null;
        state.type = String(type);
        state.bubbles = !!bubbles;
        state.cancelable = !!cancelable;
    });
    ['NONE', 'CAPTURING_PHASE', 'AT_TARGET', 'BUBBLING_PHASE'].forEach(function (name, value) {
        var constant = { value: value, enumerable: true };
        Object.defineProperty(Event, name, constant);
        Object.defineProperty(Event.prototype, name, constant);
    });
    tag(Event.prototype, 'Event');

    // Event subclasses: the init dictionary's members as getters over the event's state.
    function eventClass(name, parent, fields) {
        var constructor = function (type, init) {
            if (!new.target)
                throw new TypeError("Failed to construct '" + name + "': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
            if (arguments.length < 1)
                throw new TypeError("Failed to construct '" + name + "': 1 argument required, but only 0 present.");
            var event = Reflect.construct(parent, [type, init], new.target);
            var state = event[STATE];
            for (var key in constructor.fields) {
                var given = init !== undefined && init !== null ? init[key] : undefined;
                state.fields[key] = given !== undefined ? given : constructor.fields[key];
            }
            return event;
        };
        Object.defineProperty(constructor, 'name', { value: name });
        constructor.fields = Object.assign({}, parent.fields || {}, fields);
        constructor.prototype = Object.create(parent.prototype, { constructor: { value: constructor, writable: true, configurable: true } });
        Object.keys(fields).forEach(function (key) {
            Object.defineProperty(constructor.prototype, key, {
                get: function () { return stateOf(this).fields[key]; }, enumerable: true, configurable: true
            });
        });
        tag(constructor.prototype, name);
        return constructor;
    }
    var MessageEvent = eventClass('MessageEvent', Event, { data: null, origin: '', lastEventId: '', source: null, ports: [] });
    define(MessageEvent.prototype, 'initMessageEvent', function (type, bubbles, cancelable, data, origin, lastEventId, source, ports) {
        var state = stateOf(this);
        if (state.dispatching)
            return;
        this.initEvent(type, bubbles, cancelable);
        state.fields.data = data === undefined ? null : data;
        state.fields.origin = origin === undefined ? '' : String(origin);
        state.fields.lastEventId = lastEventId === undefined ? '' : String(lastEventId);
        state.fields.source = source === undefined ? null : source;
        state.fields.ports = Object.freeze(ports === undefined ? [] : Array.from(ports));
    });
    var ErrorEvent = eventClass('ErrorEvent', Event, { message: '', filename: '', lineno: 0, colno: 0, error: null });
    var PromiseRejectionEvent = eventClass('PromiseRejectionEvent', Event, { promise: null, reason: undefined });
    var ProgressEvent = eventClass('ProgressEvent', Event, { lengthComputable: false, loaded: 0, total: 0 });
    var CustomEvent = eventClass('CustomEvent', Event, { detail: null });
    var CloseEvent = eventClass('CloseEvent', Event, { wasClean: false, code: 0, reason: '' });

    // ---- EventTarget ---------------------------------------------------------------------------

    var LISTENERS = new WeakMap();  // target -> Map(type -> [entry])
    function listenerList(target, type, make) {
        var types = LISTENERS.get(target);
        if (!types) {
            if (!make)
                return null;
            types = new Map();
            LISTENERS.set(target, types);
        }
        var list = types.get(type);
        if (!list && make) {
            list = [];
            types.set(type, list);
        }
        return list || null;
    }
    // Called as a function (EventSource does EventTarget.call(this)) it only marks nothing:
    // listener lists are made on first use.
    function EventTarget() {
        if (!new.target && (this === undefined || this === null))
            throw new TypeError("Failed to construct 'EventTarget': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
    }
    function targetOf(value) {
        // A bare addEventListener(...) from a script is a call on the global.
        return value === undefined || value === null ? global : Object(value);
    }
    function flatten(options) {
        if (typeof options === 'boolean')
            return { capture: options, once: false, passive: undefined, signal: null };
        if (options === null || typeof options !== 'object')
            return { capture: false, once: false, passive: undefined, signal: null };
        return { capture: !!options.capture, once: !!options.once, passive: options.passive === undefined ? undefined : !!options.passive,
                 signal: options.signal === undefined ? null : options.signal };
    }
    function addListener(target, type, callback, options) {
        var flat = flatten(options);
        if (flat.signal !== null && (typeof flat.signal !== 'object' || !('aborted' in flat.signal)))
            throw new TypeError("Failed to execute 'addEventListener' on 'EventTarget': member signal is not of type 'AbortSignal'.");
        if (flat.signal && flat.signal.aborted)
            return;
        var list = listenerList(target, String(type), true);
        for (var index = 0; index < list.length; index++) {
            if (list[index].callback === callback && list[index].capture === flat.capture)
                return;
        }
        var entry = { callback: callback, capture: flat.capture, once: flat.once, passive: !!flat.passive, removed: false };
        list.push(entry);
        if (flat.signal)
            flat.signal.addEventListener('abort', function () { removeListener(target, String(type), callback, flat.capture); });
    }
    function removeListener(target, type, callback, capture) {
        var list = listenerList(target, type, false);
        if (!list)
            return;
        for (var index = 0; index < list.length; index++) {
            if (list[index].callback === callback && list[index].capture === capture) {
                list[index].removed = true;
                list.splice(index, 1);
                return;
            }
        }
    }
    define(EventTarget.prototype, 'addEventListener', function addEventListener(type, callback, options) {
        if (arguments.length < 2)
            throw new TypeError("Failed to execute 'addEventListener' on 'EventTarget': 2 arguments required, but only " + arguments.length + ' present.');
        if (callback === null || callback === undefined)
            return;
        if (typeof callback !== 'function' && typeof callback !== 'object')
            throw new TypeError("Failed to execute 'addEventListener' on 'EventTarget': parameter 2 is not of type 'Object'.");
        addListener(targetOf(this), type, callback, options);
    });
    define(EventTarget.prototype, 'removeEventListener', function removeEventListener(type, callback, options) {
        if (arguments.length < 2)
            throw new TypeError("Failed to execute 'removeEventListener' on 'EventTarget': 2 arguments required, but only " + arguments.length + ' present.');
        if (callback === null || callback === undefined)
            return;
        removeListener(targetOf(this), String(type), callback, flatten(options).capture);
    });
    define(EventTarget.prototype, 'dispatchEvent', function dispatchEvent(event) {
        var state = event !== null && typeof event === 'object' ? event[STATE] : undefined;
        if (!state)
            throw new TypeError("Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
        if (state.dispatching || !state.initialized)
            throw domError('InvalidStateError', "Failed to execute 'dispatchEvent' on 'EventTarget': The event is already being dispatched.");
        state.trusted = false;
        return dispatch(targetOf(this), event);
    });
    tag(EventTarget.prototype, 'EventTarget');
    function invoke(target, event, state, list, capture) {
        var snapshot = list.slice();
        for (var index = 0; index < snapshot.length; index++) {
            var entry = snapshot[index];
            if (entry.removed || entry.capture !== capture)
                continue;
            if (entry.once)
                removeListener(target, state.type, entry.callback, entry.capture);
            state.inPassive = entry.passive;
            try {
                if (typeof entry.callback === 'function') {
                    entry.callback.call(target, event);
                } else {
                    var handle = entry.callback.handleEvent;
                    if (typeof handle !== 'function')
                        throw new TypeError("'handleEvent' is not a function");
                    handle.call(entry.callback, event);
                }
            } catch (error) {
                reportException(error);
            }
            state.inPassive = false;
            if (state.stopImmediate)
                return;
        }
    }
    // The path is the target alone (no tree here): capturing listeners, then the others.
    function dispatch(target, event) {
        var state = event[STATE];
        state.dispatching = true;
        state.target = target;
        state.currentTarget = target;
        state.phase = 2;
        var list = listenerList(target, state.type, false);
        if (list) {
            invoke(target, event, state, list, true);
            if (!state.stopImmediate)
                invoke(target, event, state, list, false);
        }
        state.dispatching = false;
        state.phase = 0;
        state.currentTarget = null;
        state.stop = false;
        state.stopImmediate = false;
        return !state.canceled;
    }
    function dispatchTrusted(target, event) {
        event[STATE].trusted = true;
        return dispatch(target, event);
    }

    // Event handler properties (onmessage...): the handler's listener is added the first time one
    // is set and calls whatever the property holds then. onerror on the global is the special one:
    // (message, filename, lineno, colno, error), and returning true cancels.
    var HANDLERS = new WeakMap();
    function handlerProperty(object, name, special) {
        Object.defineProperty(object, 'on' + name, {
            get: function () {
                var slots = HANDLERS.get(targetOf(this));
                return slots && slots[name] ? slots[name].value : null;
            },
            set: function (value) {
                var target = targetOf(this);
                var slots = HANDLERS.get(target);
                if (!slots) {
                    slots = Object.create(null);
                    HANDLERS.set(target, slots);
                }
                if (typeof value !== 'function' && (value === null || typeof value !== 'object'))
                    value = null;
                var slot = slots[name];
                if (!slot) {
                    slot = slots[name] = { value: null };
                    addListener(target, name, function (event) {
                        var handler = slot.value;
                        if (typeof handler !== 'function')
                            return;
                        if (special && event instanceof ErrorEvent) {
                            if (handler.call(target, event.message, event.filename, event.lineno, event.colno, event.error) === true)
                                event.preventDefault();
                        } else if (handler.call(target, event) === false) {
                            event.preventDefault();
                        }
                    }, false);
                }
                slot.value = value;
            },
            enumerable: true, configurable: true
        });
    }

    // ---- the global scope ---------------------------------------------------------------------

    var WorkerGlobalScope = illegalConstructor('WorkerGlobalScope');
    WorkerGlobalScope.prototype = Object.create(EventTarget.prototype, { constructor: { value: WorkerGlobalScope, writable: true, configurable: true } });
    tag(WorkerGlobalScope.prototype, 'WorkerGlobalScope');
    var DedicatedWorkerGlobalScope = illegalConstructor('DedicatedWorkerGlobalScope');
    DedicatedWorkerGlobalScope.prototype = Object.create(WorkerGlobalScope.prototype, {
        constructor: { value: DedicatedWorkerGlobalScope, writable: true, configurable: true }
    });
    tag(DedicatedWorkerGlobalScope.prototype, 'DedicatedWorkerGlobalScope');
    Object.setPrototypeOf(global, DedicatedWorkerGlobalScope.prototype);
    // QuickJS tags its global object "global"; a worker's says DedicatedWorkerGlobalScope.
    delete global[Symbol.toStringTag];

    [['EventTarget', EventTarget], ['Event', Event], ['MessageEvent', MessageEvent], ['ErrorEvent', ErrorEvent],
     ['PromiseRejectionEvent', PromiseRejectionEvent], ['ProgressEvent', ProgressEvent], ['CustomEvent', CustomEvent], ['CloseEvent', CloseEvent],
     ['WorkerGlobalScope', WorkerGlobalScope], ['DedicatedWorkerGlobalScope', DedicatedWorkerGlobalScope]].forEach(function (pair) {
        define(global, pair[0], pair[1]);
        native.platformPrototype(pair[1].prototype);
    });

    function replaceable(name, get) {
        Object.defineProperty(global, name, {
            get: get,
            set: function (value) { Object.defineProperty(global, name, { value: value, writable: true, configurable: true, enumerable: true }); },
            enumerable: true, configurable: true
        });
    }
    // self is readonly (not [Replaceable] as a window's is): assigning it does nothing.
    Object.defineProperty(global, 'self', { get: function () { return global; }, enumerable: true, configurable: true });

    // ---- URL, Blob, net, streams, messaging, Intl: the prelude's own modules, on first use -------

    var urlExports = null;
    function urlModule() {
        if (!urlExports)
            urlExports = native.module('url')(native, { define: define });
        return urlExports;
    }
    var blobExports = null;
    function blobModule() {
        if (!blobExports)
            blobExports = native.module('blob')(native, { origin: function () { return locationRecord().origin; } });
        return blobExports;
    }
    ['Blob', 'File', 'TextEncoder', 'TextDecoder'].forEach(function (name) {
        lazy(global, name, function () { return blobModule()[name]; });
    });
    lazy(global, 'URL', function () {
        var URLConstructor = urlModule().URL;
        if (!URLConstructor.createObjectURL) {
            define(URLConstructor, 'createObjectURL', function (blob) { return blobModule().createObjectURL(blob); });
            define(URLConstructor, 'revokeObjectURL', function (url) { blobModule().revokeObjectURL(url); });
        }
        return URLConstructor;
    });
    lazy(global, 'URLSearchParams', function () { return urlModule().URLSearchParams; });
    var netExports = null;
    function netModule() {
        if (!netExports)
            netExports = native.module('net')(native, { define: define, reportError: reportException, streams: streamsModule, blob: blobModule, intrinsics: intrinsics });
        return netExports;
    }
    ['fetch', 'Headers', 'Request', 'Response', 'XMLHttpRequest', 'AbortController', 'AbortSignal', 'EventSource'].forEach(function (name) {
        lazy(global, name, function () { return netModule()[name]; });
    });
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
    var messagePorts = null;
    function buildMessagePorts() {
        if (!messagePorts)
            messagePorts = native.module('messaging')(native, { global: global, MessageEvent: MessageEvent, reportError: reportException, intrinsics: intrinsics });
        return messagePorts;
    }
    // Nested workers: the page's Worker interface (worker.js), in this realm.
    var workerExports = null;
    lazy(global, 'Worker', function () {
        if (!workerExports)
            workerExports = native.module('worker')(native, {
                global: global,
                intrinsics: intrinsics,
                objectUrlBlob: function (url) { return blobExports ? blobExports.objectUrlBlob(url) : null; },
                base: function () { return locationRecord().href; },
                propagate: function (init) {
                    var event = new ErrorEvent('error', init);
                    return !dispatchTrusted(global, event);
                }
            });
        return workerExports.Worker;
    });
    lazy(global, 'MessageChannel', function () { return buildMessagePorts().MessageChannel; });
    lazy(global, 'MessagePort', function () { return buildMessagePorts().MessagePort; });
    if (typeof global.Intl === 'undefined') {
        lazy(global, 'Intl', function () { return native.module('intl')(native, { languages: function () { return env().languages || ['en-US']; } }); });
        Object.defineProperty(Number.prototype, 'toLocaleString', {
            value: function (locales, options) { return new global.Intl.NumberFormat(locales, options).format(this.valueOf()); },
            writable: true, configurable: true
        });
    }
    // FormData without a form (there are none here): ordered name/value entries, strings or Files.
    lazy(global, 'FormData', function () {
        var entryValue = function (value, filename) {
            if (value instanceof global.Blob) {
                if (!(value instanceof global.File) || filename !== undefined)
                    return new global.File([value], filename !== undefined ? String(filename) : (value instanceof global.File ? value.name : 'blob'), { type: value.type });
                return value;
            }
            return String(value);
        };
        var FormData = function FormData() {
            if (!new.target) throw new TypeError("Failed to construct 'FormData': Please use the 'new' operator");
            if (arguments[0] !== undefined) throw new TypeError("Failed to construct 'FormData': parameter 1 is not of type 'HTMLFormElement'.");
            Object.defineProperty(this, '_entries', { value: [] });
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
            var made = [name, entryValue(value, filename)];
            var at = -1;
            for (var index = this._entries.length - 1; index >= 0; index--) {
                if (this._entries[index][0] !== name) continue;
                if (at >= 0) this._entries.splice(at, 1);
                at = index;
            }
            if (at >= 0) this._entries[at] = made;
            else this._entries.push(made);
        };
        proto.entries = function () { return this._entries.map(function (entry) { return [entry[0], entry[1]]; })[Symbol.iterator](); };
        proto.keys = function () { return this._entries.map(function (entry) { return entry[0]; })[Symbol.iterator](); };
        proto.values = function () { return this._entries.map(function (entry) { return entry[1]; })[Symbol.iterator](); };
        proto.forEach = function (callback, thisArgument) {
            var self = this;
            this._entries.slice().forEach(function (entry) { callback.call(thisArgument, entry[1], entry[0], self); });
        };
        proto[Symbol.iterator] = proto.entries;
        tag(proto, 'FormData');
        return FormData;
    });

    // ---- location, navigator, name, origin ------------------------------------------------------

    var parsedLocation = null;
    function locationRecord() {
        if (!parsedLocation) {
            var url = new (urlModule().URL)(native.url);
            parsedLocation = {
                href: url.href, origin: url.origin, protocol: url.protocol, host: url.host, hostname: url.hostname, port: url.port,
                pathname: url.pathname, search: url.search, hash: url.hash
            };
        }
        return parsedLocation;
    }
    var WorkerLocation = illegalConstructor('WorkerLocation');
    ['href', 'origin', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash'].forEach(function (name) {
        Object.defineProperty(WorkerLocation.prototype, name, {
            get: function () { if (this !== location) throw new TypeError('Illegal invocation'); return locationRecord()[name]; },
            enumerable: true, configurable: true
        });
    });
    define(WorkerLocation.prototype, 'toString', function toString() { return locationRecord().href; });
    tag(WorkerLocation.prototype, 'WorkerLocation');
    var location = Object.create(WorkerLocation.prototype);
    native.platformPrototype(WorkerLocation.prototype);
    define(global, 'WorkerLocation', WorkerLocation);
    Object.defineProperty(global, 'location', { get: function () { return location; }, enumerable: true, configurable: true });

    var WorkerNavigator = illegalConstructor('WorkerNavigator');
    tag(WorkerNavigator.prototype, 'WorkerNavigator');
    var navigatorValues = {
        userAgent: function () { return env().userAgent || ''; },
        appVersion: function () { var agent = env().userAgent || ''; return agent.indexOf('Mozilla/') === 0 ? agent.slice(8) : agent; },
        appName: function () { return 'Netscape'; },
        appCodeName: function () { return 'Mozilla'; },
        product: function () { return 'Gecko'; },
        platform: function () { return env().platform || ''; },
        language: function () { return (env().languages || ['en-US'])[0]; },
        languages: function () { return Object.freeze((env().languages || ['en-US']).slice()); },
        hardwareConcurrency: function () { return env().hardwareConcurrency || 4; },
        deviceMemory: function () { return env().deviceMemory || 4; },
        onLine: function () { return true; },
    };
    Object.keys(navigatorValues).forEach(function (name) {
        Object.defineProperty(WorkerNavigator.prototype, name, { get: navigatorValues[name], enumerable: true, configurable: true });
    });
    var navigator = Object.create(WorkerNavigator.prototype);
    native.platformPrototype(WorkerNavigator.prototype);
    define(global, 'WorkerNavigator', WorkerNavigator);
    Object.defineProperty(global, 'navigator', { get: function () { return navigator; }, enumerable: true, configurable: true });
    replaceable('name', function () { return native.name; });
    replaceable('origin', function () { var origin = locationRecord().origin; return origin; });
    Object.defineProperty(global, 'isSecureContext', {
        get: function () { var record = locationRecord(); return record.protocol === 'https:' || record.hostname === 'localhost' || record.hostname === '127.0.0.1'; },
        enumerable: true, configurable: true
    });
    Object.defineProperty(global, 'crossOriginIsolated', { get: function () { return false; }, enumerable: true, configurable: true });

    // ---- messages, errors, closing ---------------------------------------------------------------

    // postMessage's second argument: a sequence of objects (the transfer list) or {transfer}.
    function transferList(argument) {
        if (argument === undefined || argument === null)
            return undefined;
        if (typeof argument !== 'object' && typeof argument !== 'function')
            throw new TypeError("Failed to execute 'postMessage': The provided value cannot be converted to a sequence.");
        var list = typeof argument[Symbol.iterator] === 'function' ? Array.from(argument)
                                                                   : argument.transfer === undefined ? undefined : Array.from(argument.transfer);
        if (list && list.some(function (item) { return item === null || (typeof item !== 'object' && typeof item !== 'function'); }))
            throw new TypeError("Failed to execute 'postMessage': Value in the transfer list is not an object.");
        return list;
    }
    define(global, 'postMessage', function postMessage(message, transfer) {
        if (arguments.length < 1)
            throw new TypeError("Failed to execute 'postMessage' on 'DedicatedWorkerGlobalScope': 1 argument required, but only 0 present.");
        native.post(message, transferList(transfer));
    });
    define(global, 'close', function close() { native.close(); });
    ['message', 'messageerror', 'rejectionhandled', 'unhandledrejection', 'languagechange', 'offline', 'online'].forEach(function (name) {
        handlerProperty(global, name, false);
    });
    handlerProperty(global, 'error', true);

    // Where an error came from, as ErrorEvent says it: the first "file:line:column" of its stack.
    function locate(error) {
        var message;
        try {
            message = 'Uncaught ' + String(error);
        } catch (failure) {
            message = 'Uncaught exception';
        }
        var filename = native.url;
        var lineno = 0;
        var colno = 0;
        var stack = null;
        try {
            stack = error && typeof error === 'object' && typeof error.stack === 'string' ? error.stack : null;
        } catch (failure) {
            stack = null;
        }
        // The first frame in a script with a URL: frames in this scope's own code (named
        // workerscope.js, net.js...) are the machinery, not where the error is.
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
        return { message: message, filename: filename, lineno: lineno, colno: colno };
    }
    // "Report the exception": an ErrorEvent at the global; if no handler cancels it, the page's
    // Worker object hears of it (js_worker.c). An error while reporting goes to the page as is.
    var reporting = false;
    function reportException(error) {
        var where = locate(error);
        if (reporting) {
            native.postError(where.message, where.filename, where.lineno, where.colno);
            return;
        }
        reporting = true;
        try {
            var event = new ErrorEvent('error', { message: where.message, filename: where.filename, lineno: where.lineno, colno: where.colno,
                                                  error: error, cancelable: true });
            if (dispatchTrusted(global, event))
                native.postError(where.message, where.filename, where.lineno, where.colno);
        } finally {
            reporting = false;
        }
    }
    define(global, 'reportError', function reportError(error) {
        if (arguments.length < 1)
            throw new TypeError("Failed to execute 'reportError': 1 argument required, but only 0 present.");
        reportException(error);
    });

    // importScripts(urls...): resolved first (a bad one throws before any runs), then each
    // fetched and run in order on this thread. Module workers have none.
    // The JavaScript MIME type essences (HTML), parameters ignored, case-insensitive.
    var javascriptTypes = /^\s*(application\/(ecma|x-ecma|java|x-java)script|text\/(ecmascript|javascript(1\.[0-5])?|jscript|livescript|x-ecmascript|x-javascript))\s*(;|$)/i;
    // importScripts(urls...): every URL resolved first (a bad one throws before any runs; an object
    // URL is resolved to its blob then, as URL parsing does, so revoking it later in the batch does
    // not matter), then each fetched and run in order on this thread. Module workers have none.
    define(global, 'importScripts', function importScripts() {
        if (native.isModule)
            throw new TypeError("Failed to execute 'importScripts' on 'WorkerGlobalScope': Module scripts don't support importScripts().");
        var URLConstructor = urlModule().URL;
        var scripts = [];
        for (var index = 0; index < arguments.length; index++) {
            var text = String(arguments[index]);
            var url;
            try {
                url = new URLConstructor(text, locationRecord().href).href;
            } catch (error) {
                throw domError('SyntaxError', "Failed to execute 'importScripts' on 'WorkerGlobalScope': The URL '" + text + "' is invalid.");
            }
            // An object URL this worker made is in its own registry, not on the network.
            scripts.push({ url: url, blob: url.slice(0, 5) === 'blob:' && blobExports ? blobExports.objectUrlBlob(url) : null });
        }
        scripts.forEach(function (script) {
            if (script.url.slice(0, 5) !== 'blob:') {
                native.importScript(script.url);
                return;
            }
            if (!script.blob || !javascriptTypes.test(script.blob.type))
                throw domError('NetworkError', "Failed to execute 'importScripts' on 'WorkerGlobalScope': The script at '" + script.url + "' failed to load.");
            native.evalScript(new (blobModule().TextDecoder)().decode(script.blob._bytes), script.url);
        });
    });

    // ---- timers, microtasks, cloning, base64, crypto, performance --------------------------------

    // A string handler is script, compiled when the timer fires (HTML's timer initialization
    // steps); the page's timers take functions only, a worker's take both.
    function timerHandler(handler) {
        if (typeof handler === 'function')
            return handler;
        var source = String(handler);
        return function () { native.evalScript(source, locationRecord().href); };
    }
    define(global, 'setTimeout', function setTimeout(handler, timeout) {
        var parts = Array.prototype.slice.call(arguments);
        parts[0] = timerHandler(handler);
        return native.setTimeout.apply(undefined, parts);
    });
    define(global, 'setInterval', function setInterval(handler, timeout) {
        var parts = Array.prototype.slice.call(arguments);
        parts[0] = timerHandler(handler);
        return native.setInterval.apply(undefined, parts);
    });
    define(global, 'clearTimeout', function clearTimeout(id) { native.clearTimer(id); });
    define(global, 'clearInterval', function clearInterval(id) { native.clearTimer(id); });
    // Kept before the worker's script runs: the scope's internal tasks (port delivery, timeout
    // signals, a failed XHR, a nested worker that cannot start) go through these, never through
    // a setTimeout the script swapped in. Same reason as the prelude's copy.
    intrinsics.setTimeout = global.setTimeout;
    intrinsics.clearTimeout = global.clearTimeout;
    // requestAnimationFrame in a dedicated worker (as Chrome and Firefox have it): there is no
    // display to sync with here, so frames come every 16 ms from a timer, the callbacks of one
    // frame sharing its timestamp.
    var frameCallbacks = new Map();
    var nextFrameId = 1;
    var frameTimer = 0;
    function runFrame() {
        frameTimer = 0;
        var due = frameCallbacks;
        frameCallbacks = new Map();
        var timestamp = native.now();
        due.forEach(function (callback) {
            try {
                callback(timestamp);
            } catch (error) {
                reportException(error);
            }
        });
    }
    define(global, 'requestAnimationFrame', function requestAnimationFrame(callback) {
        if (typeof callback !== 'function')
            throw new TypeError("Failed to execute 'requestAnimationFrame': The callback provided as parameter 1 is not a function.");
        var id = nextFrameId++;
        frameCallbacks.set(id, callback);
        if (!frameTimer)
            frameTimer = native.setTimeout(runFrame, 16);
        return id;
    });
    define(global, 'cancelAnimationFrame', function cancelAnimationFrame(id) { frameCallbacks['delete'](id); });
    define(global, 'queueMicrotask', function queueMicrotask(callback) {
        if (typeof callback !== 'function')
            throw new TypeError("Failed to execute 'queueMicrotask': The callback provided as parameter 1 is not a function.");
        intrinsics.then.call(intrinsics.resolve.call(Promise), function () {
            try {
                callback();
            } catch (error) {
                reportException(error);
            }
        });
    });
    define(global, 'structuredClone', function structuredClone(value, options) {
        if (arguments.length < 1)
            throw new TypeError("Failed to execute 'structuredClone': 1 argument required, but only 0 present.");
        return native.structuredClone(value, options === undefined || options === null ? undefined : transferList({ transfer: options.transfer }));
    });
    var BASE64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
    define(global, 'btoa', function btoa(text) {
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
    define(global, 'atob', function atob(text) {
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
    var Crypto = illegalConstructor('Crypto');
    tag(Crypto.prototype, 'Crypto');
    var crypto = Object.create(Crypto.prototype);
    native.platformPrototype(Crypto.prototype);
    define(crypto, 'getRandomValues', function getRandomValues(array) {
        var integer = array instanceof Int8Array || array instanceof Uint8Array || array instanceof Uint8ClampedArray || array instanceof Int16Array ||
            array instanceof Uint16Array || array instanceof Int32Array || array instanceof Uint32Array ||
            (typeof BigInt64Array !== 'undefined' && (array instanceof BigInt64Array || array instanceof BigUint64Array));
        if (!integer)
            throw domError('TypeMismatchError', 'getRandomValues: an integer typed array is required');
        if (array.byteLength > 65536)
            throw domError('QuotaExceededError', 'getRandomValues: more than 65536 bytes asked for');
        return native.random(array);
    });
    define(crypto, 'randomUUID', function randomUUID() {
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
    // crypto.subtle: src/js/webcrypto.js, read on first use (#148); [SecureContext], as on a page.
    var webcryptoExports = null;
    function webcryptoModule() {
        if (webcryptoExports === null)
            webcryptoExports = native.module('webcrypto')(native, { domError: domError, queueTask: function (task) { intrinsics.setTimeout(task, 0); } });
        return webcryptoExports;
    }
    Object.defineProperty(Crypto.prototype, 'subtle', {
        get: function () {
            if (this !== crypto)
                throw new TypeError('Illegal invocation');
            return global.isSecureContext ? webcryptoModule().subtle : undefined;
        },
        enumerable: true, configurable: true
    });
    lazy(global, 'SubtleCrypto', function () { return webcryptoModule().SubtleCrypto; });
    lazy(global, 'CryptoKey', function () { return webcryptoModule().CryptoKey; });
    define(global, 'Crypto', Crypto);
    Object.defineProperty(global, 'crypto', { get: function () { return crypto; }, enumerable: true, configurable: true });
    var Performance = illegalConstructor('Performance');
    Performance.prototype = Object.create(EventTarget.prototype, { constructor: { value: Performance, writable: true, configurable: true } });
    tag(Performance.prototype, 'Performance');
    var performance = Object.create(Performance.prototype);
    native.platformPrototype(Performance.prototype);
    define(performance, 'now', function now() { return native.now(); });
    Object.defineProperty(performance, 'timeOrigin', { get: function () { return native.timeOrigin; }, enumerable: true, configurable: true });
    // User Timing: marks and measures, the worker's whole performance timeline (no resource
    // entries: fetches are timed by the core, not recorded here).
    var PerformanceEntry = illegalConstructor('PerformanceEntry');
    tag(PerformanceEntry.prototype, 'PerformanceEntry');
    define(PerformanceEntry.prototype, 'toJSON', function toJSON() {
        return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration };
    });
    var PerformanceMark = illegalConstructor('PerformanceMark');
    PerformanceMark.prototype = Object.create(PerformanceEntry.prototype, { constructor: { value: PerformanceMark, writable: true, configurable: true } });
    tag(PerformanceMark.prototype, 'PerformanceMark');
    var PerformanceMeasure = illegalConstructor('PerformanceMeasure');
    PerformanceMeasure.prototype = Object.create(PerformanceEntry.prototype, { constructor: { value: PerformanceMeasure, writable: true, configurable: true } });
    tag(PerformanceMeasure.prototype, 'PerformanceMeasure');
    var timeline = [];
    function timelineEntry(prototype, name, entryType, startTime, duration, detail) {
        var entry = Object.create(prototype);
        ['name', 'entryType', 'startTime', 'duration', 'detail'].forEach(function (key, index) {
            Object.defineProperty(entry, key, { value: [name, entryType, startTime, duration, detail][index], enumerable: true });
        });
        timeline.push(entry);
        return entry;
    }
    function markTime(name) {
        for (var index = timeline.length - 1; index >= 0; index--) {
            if (timeline[index].entryType === 'mark' && timeline[index].name === name)
                return timeline[index].startTime;
        }
        throw domError('SyntaxError', "Failed to execute 'measure' on 'Performance': The mark '" + name + "' does not exist.");
    }
    define(performance, 'mark', function mark(name, options) {
        if (arguments.length < 1)
            throw new TypeError("Failed to execute 'mark' on 'Performance': 1 argument required, but only 0 present.");
        var start = options && options.startTime !== undefined ? +options.startTime : native.now();
        return timelineEntry(PerformanceMark.prototype, String(name), 'mark', start, 0, options && options.detail !== undefined ? options.detail : null);
    });
    define(performance, 'measure', function measure(name, start, end) {
        var options = start !== null && typeof start === 'object' ? start : null;
        var from = options ? (options.start !== undefined ? options.start : 0) : start;
        var to = options ? options.end : end;
        var startTime = from === undefined ? 0 : typeof from === 'number' ? from : markTime(String(from));
        var endTime = to === undefined ? (options && options.duration !== undefined ? startTime + options.duration : native.now())
                                       : typeof to === 'number' ? to : markTime(String(to));
        return timelineEntry(PerformanceMeasure.prototype, String(name), 'measure', startTime, endTime - startTime,
                             options && options.detail !== undefined ? options.detail : null);
    });
    function clearEntries(type) {
        return function (name) {
            timeline = timeline.filter(function (entry) { return entry.entryType !== type || (name !== undefined && entry.name !== String(name)); });
        };
    }
    define(performance, 'clearMarks', clearEntries('mark'));
    define(performance, 'clearMeasures', clearEntries('measure'));
    function sorted(entries) {
        return entries.slice().sort(function (a, b) { return a.startTime - b.startTime; });
    }
    define(performance, 'getEntries', function getEntries() { return sorted(timeline); });
    define(performance, 'getEntriesByType', function getEntriesByType(type) {
        return sorted(timeline.filter(function (entry) { return entry.entryType === String(type); }));
    });
    define(performance, 'getEntriesByName', function getEntriesByName(name, type) {
        return sorted(timeline.filter(function (entry) { return entry.name === String(name) && (type === undefined || entry.entryType === String(type)); }));
    });
    define(performance, 'toJSON', function () { return { timeOrigin: native.timeOrigin }; });
    [['PerformanceEntry', PerformanceEntry], ['PerformanceMark', PerformanceMark], ['PerformanceMeasure', PerformanceMeasure]].forEach(function (pair) {
        define(global, pair[0], pair[1]);
        native.platformPrototype(pair[1].prototype);
    });
    define(global, 'Performance', Performance);
    replaceable('performance', function () { return performance; });

    // ---- what C calls --------------------------------------------------------------------------------

    return {
        // A message from the page, deserialized in this realm (js_worker.c).
        message: function (data) {
            var event = new MessageEvent('message');
            event[STATE].fields.data = data;  // as sent, undefined included
            dispatchTrusted(global, event);
        },
        // A message that could not be deserialized here.
        messageError: function () {
            dispatchTrusted(global, new MessageEvent('messageerror'));
        },
        netDone: function (id, status, url, headers, body, error) {
            if (netExports)
                netExports.done(id, status, url, headers, body, error);
        },
        netChunk: function (id, status, url, headers, body) {
            if (netExports)
                netExports.chunk(id, status, url, headers, body);
        },
        // Whatever a task threw that nothing caught.
        reportException: reportException,
        // What a nested worker posted (js_worker.c): an event on its Worker object.
        worker: function (id, kind, a, b, c, d) {
            return workerExports ? workerExports.event(id, kind, a, b, c, d) : false;
        },
    };
})
