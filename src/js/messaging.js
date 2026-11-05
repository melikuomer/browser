// MessageChannel and MessagePort, split out of prelude.js and read into a page the first
// time it names either (the prelude's per-page cost is measured; PROGRESS.md milestone 8).
// Called with (native, shared); returns the two constructors.
//
// A message is a task: a 0 ms timer delivers whatever is queued at that moment, in order,
// after the poster's script and its microtasks (React's scheduler yields to the event loop
// this way). Data is passed by reference, not structured-cloned: a receiver that mutates
// it changes the sender's object. Fine for the same-realm uses here; a page that relies
// on the copy breaks.
(function (native, shared) {
    'use strict';
    var MessageEventConstructor = shared.MessageEvent;
    var global = shared.global;
    var MessagePortConstructor = function MessagePort() { throw new TypeError('Illegal constructor'); };
    var deliver = function (port) {
        port._scheduled = false;
        var due = port._queue;
        port._queue = [];
        for (var index = 0; index < due.length && !port._closed; index++) {
            var event = new MessageEventConstructor('message', { data: due[index] });
            Object.defineProperty(event, 'target', { value: port, configurable: true });
            Object.defineProperty(event, 'currentTarget', { value: port, configurable: true });
            var listeners = port._listeners.slice();
            if (typeof port._onmessage === 'function') listeners.push(port._onmessage);
            for (var at = 0; at < listeners.length; at++) {
                try {
                    if (typeof listeners[at] === 'function') listeners[at].call(port, event);
                    else if (listeners[at] && typeof listeners[at].handleEvent === 'function') listeners[at].handleEvent(event);
                } catch (error) {
                    // As an uncaught error in a browser task: reported, the next listener still runs.
                    shared.reportError(error);
                }
            }
        }
    };
    var schedule = function (port) {
        if (!port._started || port._scheduled || port._closed || port._queue.length === 0) return;
        port._scheduled = true;
        shared.intrinsics.setTimeout(deliver, 0, port);
    };
    MessagePortConstructor.prototype = {
        constructor: MessagePortConstructor,
        postMessage: function (data) {
            var target = this._other;
            if (this._closed || !target || target._closed) return;
            target._queue.push(data);
            schedule(target);
        },
        start: function () { this._started = true; schedule(this); },
        close: function () { this._closed = true; this._queue = []; },
        addEventListener: function (type, listener) {
            if (type === 'message' && listener && this._listeners.indexOf(listener) < 0) this._listeners.push(listener);
        },
        removeEventListener: function (type, listener) {
            var index = this._listeners.indexOf(listener);
            if (type === 'message' && index >= 0) this._listeners.splice(index, 1);
        },
        dispatchEvent: function () { return true; }
    };
    // Setting onmessage starts the port; addEventListener alone does not (as specified).
    Object.defineProperty(MessagePortConstructor.prototype, 'onmessage', {
        get: function () { return this._onmessage; },
        set: function (value) { this._onmessage = value; this.start(); },
        configurable: true
    });
    var makePort = function () {
        var port = Object.create(MessagePortConstructor.prototype);
        Object.defineProperties(port, {
            _queue: { value: [], writable: true }, _listeners: { value: [] }, _other: { value: null, writable: true },
            _started: { value: false, writable: true }, _scheduled: { value: false, writable: true },
            _closed: { value: false, writable: true }, _onmessage: { value: null, writable: true }
        });
        return port;
    };
    var MessageChannelConstructor = function MessageChannel() {
        if (!(this instanceof MessageChannelConstructor)) throw new TypeError("Failed to construct 'MessageChannel'");
        var first = makePort();
        var second = makePort();
        first._other = second;
        second._other = first;
        Object.defineProperty(this, 'port1', { value: first, enumerable: true });
        Object.defineProperty(this, 'port2', { value: second, enumerable: true });
    };

    // BroadcastChannel (HTML): channels of one name and one origin hear each other's messages,
    // never their own. The registry is native.realmShared(), the one object every frame of a
    // tab reaches (and no page script does), so the page and its same-origin frames hear each
    // other. Different tabs are different runtimes with no relay between them, so a message
    // never leaves its tab: a page that expects another tab to answer waits for ever.
    // Each receiver clones the data into its own realm and delivers from its own task queue,
    // like a MessagePort; an entry whose frame is gone throws when called and is dropped then.
    var broadcastRecords = new WeakMap();
    var broadcastConstructor = null;
    var broadcastEntries = function () {
        var registry = native.realmShared();
        if (!registry.broadcastChannels) registry.broadcastChannels = [];
        return registry.broadcastChannels;
    };
    var buildBroadcastChannel = function () {
        if (broadcastConstructor) return broadcastConstructor;
        var recordOf = function (channel) {
            var record = broadcastRecords.get(channel);
            if (!record) throw new TypeError('Illegal invocation');
            return record;
        };
        var BroadcastChannel = function BroadcastChannel(name) {
            if (!(this instanceof BroadcastChannel))
                throw new TypeError("Failed to construct 'BroadcastChannel': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
            if (arguments.length < 1)
                throw new TypeError("Failed to construct 'BroadcastChannel': 1 argument required, but only 0 present.");
            var channel = this;
            var record = { name: String(name), origin: global.location.origin, closed: false, handlers: {} };
            record.entry = {
                record: record,
                receive: function (copy, senderOrigin) {
                    var data = native.structuredClone(copy, undefined);
                    shared.intrinsics.setTimeout(function () {
                        if (record.closed) return;
                        var event = new MessageEventConstructor('message', { data: data, origin: senderOrigin });
                        native.trustEvent(event);
                        channel.dispatchEvent(event);
                    }, 0);
                }
            };
            broadcastRecords.set(this, record);
            broadcastEntries().push(record.entry);
        };
        BroadcastChannel.prototype = Object.create(global.EventTarget.prototype);
        Object.defineProperty(BroadcastChannel.prototype, 'constructor', { value: BroadcastChannel, writable: true, configurable: true });
        Object.defineProperty(BroadcastChannel.prototype, Symbol.toStringTag, { value: 'BroadcastChannel', configurable: true });
        Object.defineProperty(BroadcastChannel.prototype, 'name', { get: function () { return recordOf(this).name; }, configurable: true, enumerable: true });
        BroadcastChannel.prototype.postMessage = function postMessage(message) {
            var record = recordOf(this);
            if (arguments.length < 1)
                throw new TypeError("Failed to execute 'postMessage' on 'BroadcastChannel': 1 argument required, but only 0 present.");
            if (record.closed) throw new global.DOMException("Failed to execute 'postMessage' on 'BroadcastChannel': Channel is closed", 'InvalidStateError');
            var copy = native.structuredClone(message, undefined);
            // An opaque origin shares nothing, not even with itself.
            if (record.origin === 'null') return;
            var entries = broadcastEntries().slice();
            for (var index = 0; index < entries.length; index++) {
                var entry = entries[index];
                if (entry === record.entry || entry.record.closed || entry.record.name !== record.name || entry.record.origin !== record.origin) continue;
                try {
                    entry.receive(copy, record.origin);
                } catch (error) {
                    var live = broadcastEntries();
                    var at = live.indexOf(entry);
                    if (at >= 0) live.splice(at, 1);
                }
            }
        };
        BroadcastChannel.prototype.close = function close() {
            var record = recordOf(this);
            record.closed = true;
            var live = broadcastEntries();
            var at = live.indexOf(record.entry);
            if (at >= 0) live.splice(at, 1);
        };
        // onmessage and onmessageerror: one listener per attribute, added when the page first
        // sets it, which is where the attribute's place among addEventListener calls comes from.
        ['message', 'messageerror'].forEach(function (type) {
            Object.defineProperty(BroadcastChannel.prototype, 'on' + type, {
                get: function () { return recordOf(this).handlers[type] || null; },
                set: function (value) {
                    var record = recordOf(this);
                    var first = !('wrapper' + type in record);
                    record.handlers[type] = typeof value === 'function' ? value : null;
                    if (first) {
                        record['wrapper' + type] = function (event) {
                            var handler = record.handlers[type];
                            if (handler) handler.call(this, event);
                        };
                        this.addEventListener(type, record['wrapper' + type]);
                    }
                },
                configurable: true, enumerable: true
            });
        });
        native.platformPrototype(BroadcastChannel.prototype);
        broadcastConstructor = BroadcastChannel;
        return BroadcastChannel;
    };
    return {
        MessageChannel: MessageChannelConstructor, MessagePort: MessagePortConstructor,
        get BroadcastChannel() { return buildBroadcastChannel(); }
    };
})
