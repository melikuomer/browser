// The Worker interface (#83), read into a page (or a worker: nested workers) the first time it
// names Worker. Called with (native, shared); returns { Worker, event }. The worker itself runs
// on a thread of its own (src/c/js_worker.c, src/js/workerscope.js); this side only starts it,
// posts to it, and turns what it posts back into events on the Worker object.
//   shared.global          the realm's global
//   shared.objectUrlBlob   this realm's object-URL registry
//   shared.base()          the URL a script URL resolves against (a document's base URL, or a
//                          worker's location)
//   shared.propagate(init) an error the Worker's handlers left alone, fired at the realm's global
//                          (window.onerror, or the parent worker's error handling): cancelled?
//
// Scripts: blob: URLs are read here, from this page's object-URL registry, and go to the worker
// with its start; data: URLs and same-origin http(s) URLs are fetched by the worker through the
// browser core like any request of this page. Anything else (another origin, about:, an unknown
// scheme, a revoked blob URL) is the standard's network error: an `error` event, no worker.
(function (native, shared) {
    'use strict';
    var global = shared.global;
    var EventTarget = global.EventTarget;
    var live = new Map();  // id -> Worker, while its worker may still post
    var pendingErrors = new Map();  // id -> the ErrorEvent fired at it, until 'errorcheck'

    // postMessage's second argument: a sequence of objects (the transfer list) or {transfer}.
    function transferList(transfer) {
        if (transfer === undefined || transfer === null)
            return undefined;
        if (typeof transfer !== 'object' && typeof transfer !== 'function')
            throw new TypeError("Failed to execute 'postMessage' on 'Worker': The provided value cannot be converted to a sequence.");
        var list = typeof transfer[Symbol.iterator] === 'function' ? Array.from(transfer)
                                                                   : transfer.transfer === undefined ? undefined : Array.from(transfer.transfer);
        if (list && list.some(function (item) { return item === null || (typeof item !== 'object' && typeof item !== 'function'); }))
            throw new TypeError("Failed to execute 'postMessage' on 'Worker': Value at index of the transfer list is not an object.");
        return list;
    }

    function Worker(scriptURL, options) {
        if (!new.target)
            throw new TypeError("Failed to construct 'Worker': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
        if (arguments.length < 1)
            throw new TypeError("Failed to construct 'Worker': 1 argument required, but only 0 present.");
        // Converted once, before the options as WebIDL orders it: a toString that throws (or
        // recurses into new Worker) does so here, and the error message below must not call it again.
        var text = String(scriptURL);
        if (options !== undefined && options !== null && typeof options !== 'object' && typeof options !== 'function')
            throw new TypeError("Failed to construct 'Worker': The provided value is not of type 'WorkerOptions'.");
        options = options || {};
        var type = options.type === undefined ? 'classic' : String(options.type);
        if (type !== 'classic' && type !== 'module')
            throw new TypeError("Failed to construct 'Worker': The provided value '" + type + "' is not a valid enum value of type WorkerType.");
        var credentials = options.credentials === undefined ? 'same-origin' : String(options.credentials);
        if (credentials !== 'omit' && credentials !== 'same-origin' && credentials !== 'include')
            throw new TypeError("Failed to construct 'Worker': The provided value '" + credentials + "' is not a valid enum value of type RequestCredentials.");
        var name = options.name === undefined ? '' : String(options.name);
        var url;
        try {
            url = new global.URL(text, shared.base());
        } catch (error) {
            throw new global.DOMException("Failed to construct 'Worker': The URL '" + text + "' is invalid.", 'SyntaxError');
        }
        EventTarget.call(this);
        Object.defineProperty(this, '_id', { value: 0, writable: true });
        var scheme = url.protocol;
        var bytes = null;
        var startable = true;
        if (scheme === 'blob:') {
            var blob = shared.objectUrlBlob(url.href);
            if (blob)
                bytes = blob._bytes;
            else
                startable = false;
        } else if (scheme === 'http:' || scheme === 'https:') {
            startable = url.origin === global.location.origin;
        } else if (scheme !== 'data:') {
            startable = false;
        }
        // Classic scripts and their imports go with cookies (same-origin); a module worker's
        // credentials are its own.
        var withCredentials = type === 'classic' || credentials !== 'omit';
        var id = startable ? native.workerStart(url.href, bytes, type === 'module', name, withCredentials) : 0;
        if (id === 0) {
            var self = this;
            shared.intrinsics.setTimeout(function () { self.dispatchEvent(new global.Event('error')); }, 0);
            return;
        }
        this._id = id;
        live.set(id, this);
    }
    Worker.prototype = Object.create(EventTarget.prototype, { constructor: { value: Worker, writable: true, configurable: true } });

    // postMessage(message, transfer) or postMessage(message, {transfer}). The message is
    // serialized now: what cannot be cloned throws here, even for a worker that is gone.
    Worker.prototype.postMessage = function postMessage(message, transfer) {
        if (arguments.length < 1)
            throw new TypeError("Failed to execute 'postMessage' on 'Worker': 1 argument required, but only 0 present.");
        native.workerPost(this._id, message, transferList(transfer));
    };
    Worker.prototype.terminate = function terminate() {
        if (this._id) {
            native.workerTerminate(this._id);
            live['delete'](this._id);
        }
    };
    // Event handler properties: the listener is added when one is first set and calls whatever
    // the property holds then; returning false cancels the event.
    ['message', 'messageerror', 'error'].forEach(function (type) {
        var slotName = '_on' + type;
        Object.defineProperty(Worker.prototype, 'on' + type, {
            get: function () { return this[slotName] || null; },
            set: function (value) {
                if (typeof value !== 'function' && (value === null || typeof value !== 'object'))
                    value = null;
                if (!Object.prototype.hasOwnProperty.call(this, slotName)) {
                    var self = this;
                    Object.defineProperty(this, slotName, { value: null, writable: true });
                    EventTarget.prototype.addEventListener.call(this, type, function (event) {
                        var handler = self[slotName];
                        if (typeof handler === 'function' && handler.call(self, event) === false)
                            event.preventDefault();
                    });
                }
                this[slotName] = value;
            },
            enumerable: true, configurable: true
        });
    });
    Object.defineProperty(Worker.prototype, Symbol.toStringTag, { value: 'Worker', configurable: true });

    // What the worker posted, in order (js_worker.c, hooks.worker). For 'error', whether a
    // handler cancelled it: if not, C reports it as this page's uncaught error.
    function event(id, kind, a, b, c, d) {
        var worker = live.get(id);
        if (!worker)
            return false;
        if (kind === 'message' || kind === 'messageerror') {
            var message = new global.MessageEvent(kind);
            // The value as sent, undefined included (the init dictionary would make that null).
            if (kind === 'message')
                Object.defineProperty(message, 'data', { value: a, writable: true, enumerable: true, configurable: true });
            worker.dispatchEvent(message);
            return false;
        }
        if (kind === 'error') {
            var error = new global.ErrorEvent('error', { message: a, filename: b, lineno: c, colno: d, cancelable: true });
            pendingErrors.set(id, error);
            worker.dispatchEvent(error);
            return false;
        }
        if (kind === 'errorcheck') {
            // After the microtasks of the Worker's listeners (C ran them between the two calls).
            // Not cancelled at the Worker: the error is this realm's, as if its own script had
            // thrown it; not cancelled there either: the caller reports it.
            var fired = pendingErrors.get(id);
            pendingErrors['delete'](id);
            if (!fired || fired.defaultPrevented)
                return true;
            return shared.propagate({ message: fired.message, filename: fired.filename, lineno: fired.lineno, colno: fired.colno, cancelable: true });
        }
        if (kind === 'loadfailed') {
            live['delete'](id);
            worker.dispatchEvent(new global.Event('error'));
            return false;
        }
        if (kind === 'ended')
            live['delete'](id);
        return false;
    }

    return { Worker: Worker, event: event };
})
