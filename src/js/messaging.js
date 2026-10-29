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
    return { MessageChannel: MessageChannelConstructor, MessagePort: MessagePortConstructor };
})
