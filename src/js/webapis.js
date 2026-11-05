// Standard APIs that a real browser has even on a machine without the hardware behind them,
// read into a page the first time it names one (native.module). Called with (native, shared);
// returns the interface objects and the singletons.
//
// The rule for everything here: say what a standards browser with no camera, no GPU, no
// gamepad and no permission granted says, and nothing more. No device is ever listed, no
// permission is ever granted that was not, no reading is made up. Chrome-only extras
// (NetworkInformation, NavigatorUAData, performance.memory, Keyboard, GPU, getBattery) are
// absent on purpose: Firefox and Safari lack them, so a page cannot depend on them.
(function (native, shared) {
    'use strict';
    var global = shared.global;
    var domError = shared.domError;

    // An interface object whose instances only this module makes. The prototype is a platform
    // prototype, so structuredClone refuses its instances as it does a browser's.
    function makeInterface(name, parentPrototype) {
        var constructor = function () { throw new TypeError('Illegal constructor'); };
        Object.defineProperty(constructor, 'name', { value: name });
        var prototype = Object.create(parentPrototype || Object.prototype);
        Object.defineProperty(prototype, Symbol.toStringTag, { value: name, configurable: true });
        Object.defineProperty(prototype, 'constructor', { value: constructor, writable: true, configurable: true });
        constructor.prototype = prototype;
        native.platformPrototype(prototype);
        return constructor;
    }
    function method(constructor, name, body) {
        Object.defineProperty(constructor.prototype, name, { value: body, writable: true, configurable: true, enumerable: true });
    }
    // on<event> attributes of objects that never fire the event: they store what the page sets.
    function handlerAttribute(constructor, name) {
        var stored = new WeakMap();
        Object.defineProperty(constructor.prototype, name, {
            get: function () { return stored.has(this) ? stored.get(this) : null; },
            set: function (value) { stored.set(this, typeof value === 'function' ? value : null); },
            configurable: true, enumerable: true
        });
    }
    function eventTargetPrototype() { return global.EventTarget.prototype; }

    // ---- Permissions ---------------------------------------------------------------------
    // Nothing was ever granted and no prompt can be shown, so a permission that exists is
    // "prompt". The two clipboard ones answer what navigator.clipboard here really does.
    var permissionStates = {
        'geolocation': 'prompt', 'notifications': 'prompt', 'camera': 'prompt', 'microphone': 'prompt', 'push': 'prompt',
        'persistent-storage': 'prompt', 'clipboard-read': 'denied', 'clipboard-write': 'granted'
    };
    var Permissions = makeInterface('Permissions');
    var PermissionStatus = makeInterface('PermissionStatus', eventTargetPrototype());
    var statusRecords = new WeakMap();
    function statusOf(object) {
        var record = statusRecords.get(object);
        if (!record) throw new TypeError('Illegal invocation');
        return record;
    }
    Object.defineProperty(PermissionStatus.prototype, 'state', { get: function () { return statusOf(this).state; }, configurable: true, enumerable: true });
    Object.defineProperty(PermissionStatus.prototype, 'name', { get: function () { return statusOf(this).name; }, configurable: true, enumerable: true });
    handlerAttribute(PermissionStatus, 'onchange');
    method(Permissions, 'query', function query(descriptor) {
        if (arguments.length < 1)
            return Promise.reject(new TypeError("Failed to execute 'query' on 'Permissions': 1 argument required, but only 0 present."));
        if (descriptor === null || typeof descriptor !== 'object')
            return Promise.reject(new TypeError("Failed to execute 'query' on 'Permissions': parameter 1 is not of type 'object'."));
        var name = String(descriptor.name);
        if (!Object.prototype.hasOwnProperty.call(permissionStates, name))
            return Promise.reject(new TypeError("Failed to execute 'query' on 'Permissions': Failed to read the 'name' property from 'PermissionDescriptor': The provided value '" + name + "' is not a valid enum value of type PermissionName."));
        var status = Object.create(PermissionStatus.prototype);
        statusRecords.set(status, { name: name, state: permissionStates[name] });
        return Promise.resolve(status);
    });
    var permissions = Object.create(Permissions.prototype);

    // ---- MediaDevices --------------------------------------------------------------------
    // [SecureContext]; the prelude only hands it out on secure pages. No capture device: the
    // list is empty, a request finds none (NotFoundError, what Chrome says with no camera
    // and no microphone), and getDisplayMedia is not offered at all.
    var MediaDevices = makeInterface('MediaDevices', eventTargetPrototype());
    method(MediaDevices, 'enumerateDevices', function enumerateDevices() { return Promise.resolve([]); });
    method(MediaDevices, 'getSupportedConstraints', function getSupportedConstraints() { return {}; });
    method(MediaDevices, 'getUserMedia', function getUserMedia(constraints) {
        var wanted = constraints !== null && typeof constraints === 'object' && (constraints.audio || constraints.video);
        if (!wanted)
            return Promise.reject(new TypeError("Failed to execute 'getUserMedia' on 'MediaDevices': At least one of audio and video must be requested"));
        return Promise.reject(domError('NotFoundError', 'Requested device not found'));
    });
    handlerAttribute(MediaDevices, 'ondevicechange');
    var mediaDevices = Object.create(MediaDevices.prototype);

    // ---- WebGL ---------------------------------------------------------------------------
    // The interface objects exist, as in a browser with no GPU; getContext('webgl') answers
    // null (prelude.js), which is what such a browser answers. Constants and the rest of the
    // interface are not defined: no instance can exist to use them.
    var WebGLRenderingContext = makeInterface('WebGLRenderingContext');
    var WebGL2RenderingContext = makeInterface('WebGL2RenderingContext');

    return {
        Permissions: Permissions, PermissionStatus: PermissionStatus, permissions: permissions,
        MediaDevices: MediaDevices, mediaDevices: mediaDevices,
        WebGLRenderingContext: WebGLRenderingContext, WebGL2RenderingContext: WebGL2RenderingContext
    };
})
