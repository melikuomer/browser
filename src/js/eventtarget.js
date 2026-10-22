// EventTarget as a constructible base class for plain JS objects (Lit's todo store extends
// it), read into a page the first time it names EventTarget. Called with (native, shared);
// returns the constructor, and puts its prototype under Node.prototype and Window.prototype
// so `node instanceof EventTarget` holds (their own add/remove/dispatch, in C, come first).
//
// Dispatch on a plain object has one target and no path: listeners run in order, once and
// handleEvent are honoured, the event's target/currentTarget/eventPhase are shadowed by own
// properties on the event (the native getters only know DOM dispatches).
// stopImmediatePropagation is not seen here: the flag lives in C.
(function (native, shared) {
    'use strict';
    function EventTarget() {
        if (!(this instanceof EventTarget))
            throw new TypeError("Failed to construct 'EventTarget': Please use the 'new' operator");
        Object.defineProperty(this, '_listeners', { value: new Map() });
    }
    function listenersOf(target) {
        if (!target._listeners)
            Object.defineProperty(target, '_listeners', { value: new Map() });
        return target._listeners;
    }
    function captureOf(options) {
        return typeof options === 'boolean' ? options : !!(options && options.capture);
    }
    EventTarget.prototype.addEventListener = function (type, listener, options) {
        if (listener === null || listener === undefined)
            return;
        var list = listenersOf(this).get(String(type));
        if (!list) {
            list = [];
            this._listeners.set(String(type), list);
        }
        var capture = captureOf(options);
        for (var index = 0; index < list.length; index++) {
            if (list[index].listener === listener && list[index].capture === capture)
                return;
        }
        list.push({ listener: listener, capture: capture, once: !!(options && options.once), removed: false });
    };
    EventTarget.prototype.removeEventListener = function (type, listener, options) {
        var list = listenersOf(this).get(String(type));
        if (!list)
            return;
        var capture = captureOf(options);
        for (var index = 0; index < list.length; index++) {
            if (list[index].listener === listener && list[index].capture === capture) {
                list[index].removed = true;
                list.splice(index, 1);
                return;
            }
        }
    };
    EventTarget.prototype.dispatchEvent = function (event) {
        if (!event || typeof event.type !== 'string')
            throw new TypeError("Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
        var list = listenersOf(this).get(event.type);
        Object.defineProperty(event, 'target', { value: this, configurable: true });
        Object.defineProperty(event, 'currentTarget', { value: this, configurable: true });
        Object.defineProperty(event, 'eventPhase', { value: 2, configurable: true });
        if (list) {
            var snapshot = list.slice();
            for (var index = 0; index < snapshot.length; index++) {
                var entry = snapshot[index];
                if (entry.removed)
                    continue;
                if (entry.once)
                    this.removeEventListener(event.type, entry.listener, entry.capture);
                try {
                    if (typeof entry.listener === 'function')
                        entry.listener.call(this, event);
                    else if (typeof entry.listener.handleEvent === 'function')
                        entry.listener.handleEvent(event);
                } catch (error) {
                    shared.reportError(error);
                }
            }
        }
        Object.defineProperty(event, 'currentTarget', { value: null, configurable: true });
        Object.defineProperty(event, 'eventPhase', { value: 0, configurable: true });
        return !event.defaultPrevented;
    };
    if (shared.nodePrototype)
        Object.setPrototypeOf(shared.nodePrototype, EventTarget.prototype);
    Object.setPrototypeOf(shared.windowPrototype || shared.global, EventTarget.prototype);
    return EventTarget;
})
