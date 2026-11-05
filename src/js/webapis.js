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
    // "prompt" (notifications: "denied", what Notification.permission says; pages compare the two). The two clipboard ones answer what navigator.clipboard here really does.
    var permissionStates = {
        'geolocation': 'prompt', 'notifications': 'denied', 'camera': 'prompt', 'microphone': 'prompt', 'push': 'prompt',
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

    // ---- StorageManager ------------------------------------------------------------------
    // [SecureContext] (the prelude only hands it out on secure pages). The only per-origin data
    // this browser keeps under a limit is Web Storage, and it is in memory: usage is its bytes
    // for this origin (key + value, local and session, the sum storage_set in js_web.c weighs),
    // quota the two caps it enforces (STORAGE_ORIGIN_QUOTA, 5 MiB, per area). Nothing survives a
    // restart and nothing is exempt from eviction, so persisted() and persist() say no.
    var STORAGE_USAGE = 6;
    var STORAGE_ORIGIN_QUOTA = 5 << 20;
    var StorageManager = makeInterface('StorageManager');
    function requireStorageManager(object, name) {
        if (object !== storage)
            throw new TypeError("Failed to execute '" + name + "' on 'StorageManager': Illegal invocation");
    }
    method(StorageManager, 'estimate', function estimate() {
        try {
            requireStorageManager(this, 'estimate');
        } catch (error) {
            return Promise.reject(error);
        }
        var origin = global.location.origin;
        var usage = native.storage(0, STORAGE_USAGE, origin, '', '') + native.storage(1, STORAGE_USAGE, origin, '', '');
        return Promise.resolve({ usage: usage, quota: 2 * STORAGE_ORIGIN_QUOTA });
    });
    ['persisted', 'persist'].forEach(function (name) {
        method(StorageManager, name, function () {
            try {
                requireStorageManager(this, name);
            } catch (error) {
                return Promise.reject(error);
            }
            return Promise.resolve(false);
        });
    });
    var storage = Object.create(StorageManager.prototype);

    // ---- Notification --------------------------------------------------------------------
    // The interface exists and nothing can be shown, which is what a browser says that has the
    // API but no way to ask: permission is "denied", a request resolves "denied" (also through the
    // legacy callback), construction throws a TypeError (Chrome on Android, which has no
    // Notification constructor for pages, does the same). Not in workers.
    var Notification = makeInterface('Notification', eventTargetPrototype());
    Object.defineProperty(Notification, 'permission', { get: function () { return 'denied'; }, configurable: true, enumerable: true });
    Object.defineProperty(Notification, 'requestPermission', {
        value: function requestPermission(callback) {
            var answer = Promise.resolve('denied');
            if (typeof callback === 'function')
                answer.then(function (permission) { callback(permission); });
            return answer;
        },
        writable: true, configurable: true, enumerable: true
    });

    // ---- WebGL ---------------------------------------------------------------------------
    // The interface objects exist, as in a browser with no GPU; getContext('webgl') answers
    // null (prelude.js), which is what such a browser answers. Constants and the rest of the
    // interface are not defined: no instance can exist to use them.
    var WebGLRenderingContext = makeInterface('WebGLRenderingContext');
    var WebGL2RenderingContext = makeInterface('WebGL2RenderingContext');

    // ---- Trusted Types -------------------------------------------------------------------
    // The W3C spec's factory, policies and wrapper types. A wrapper is a platform object
    // holding one string, and every DOM sink here already turns its argument into a string, so
    // a TrustedHTML goes into innerHTML as its value. Not done: enforcement. No CSP directive
    // (require-trusted-types-for, trusted-types) is read, so createPolicy accepts any name any
    // number of times (except a second "default"), sinks accept plain strings, the default
    // policy is never consulted by a sink. eval takes a TrustedScript for its text (the engine's
    // eval hook, js_web_eval_object_hook; Cloudflare's widget evals policy.createScript(source) and
    // needs what that source declares); Function, Worker and the DOM sinks stringify it. A page that
    // depends on enforcement gets none; one that only builds policies and passes the results along
    // works.
    var wrapperValues = new WeakMap();
    var wrapperNames = ['TrustedHTML', 'TrustedScript', 'TrustedScriptURL'];
    var wrapperTypes = {};
    wrapperNames.forEach(function (name) {
        var type = makeInterface(name);
        wrapperTypes[name] = type;
        method(type, 'toString', function toString() {
            var record = wrapperValues.get(this);
            if (!record || record.type !== name) throw new TypeError('Illegal invocation');
            return record.value;
        });
        method(type, 'toJSON', type.prototype.toString);
    });
    native.setTrustedScriptPrototype(wrapperTypes.TrustedScript.prototype);
    function wrap(name, value) {
        var wrapper = Object.create(wrapperTypes[name].prototype);
        wrapperValues.set(wrapper, { type: name, value: value });
        return Object.freeze(wrapper);
    }
    function isWrapper(name, value) {
        var record = value !== null && typeof value === 'object' ? wrapperValues.get(value) : undefined;
        return record !== undefined && record.type === name;
    }

    var TrustedTypePolicy = makeInterface('TrustedTypePolicy');
    var TrustedTypePolicyFactory = makeInterface('TrustedTypePolicyFactory');
    var policyRecords = new WeakMap();
    Object.defineProperty(TrustedTypePolicy.prototype, 'name', {
        get: function () {
            var record = policyRecords.get(this);
            if (!record) throw new TypeError('Illegal invocation');
            return record.name;
        },
        configurable: true, enumerable: true
    });
    wrapperNames.forEach(function (name) {
        var methodName = 'create' + name.slice('Trusted'.length);
        method(TrustedTypePolicy, methodName, function (input) {
            var record = policyRecords.get(this);
            if (!record) throw new TypeError('Illegal invocation');
            if (arguments.length < 1)
                throw new TypeError("Failed to execute '" + methodName + "' on 'TrustedTypePolicy': 1 argument required, but only 0 present.");
            var callback = record.callbacks[methodName];
            if (!callback)
                throw new TypeError("Policy " + record.name + "'s TrustedType creation callback for " + methodName + ' is not defined.');
            var result = callback.apply(record.rules, [String(input)].concat(Array.prototype.slice.call(arguments, 1)));
            // The callback may answer null; the spec returns that as it is rather than wrapping "null".
            if (result === null || result === undefined) return null;
            return wrap(name, String(result));
        });
    });
    var defaultPolicy = null;
    method(TrustedTypePolicyFactory, 'createPolicy', function createPolicy(name, rules) {
        if (arguments.length < 1)
            throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': 1 argument required, but only 0 present.");
        var policyName = String(name);
        var options = rules === undefined || rules === null ? {} : rules;
        if (typeof options !== 'object' && typeof options !== 'function')
            throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': parameter 2 is not of type 'TrustedTypePolicyOptions'.");
        if (policyName === 'default' && defaultPolicy !== null)
            throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy with name \"default\" already exists.");
        var callbacks = {};
        ['createHTML', 'createScript', 'createScriptURL'].forEach(function (methodName) {
            var callback = options[methodName];
            if (callback === undefined || callback === null) return;
            if (typeof callback !== 'function')
                throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Failed to read the '" + methodName + "' property from 'TrustedTypePolicyOptions': The provided callback is not a function.");
            callbacks[methodName] = callback;
        });
        var policy = Object.create(TrustedTypePolicy.prototype);
        policyRecords.set(policy, { name: policyName, callbacks: callbacks, rules: options });
        Object.freeze(policy);
        if (policyName === 'default') defaultPolicy = policy;
        return policy;
    });
    Object.defineProperty(TrustedTypePolicyFactory.prototype, 'defaultPolicy', { get: function () { return defaultPolicy; }, configurable: true, enumerable: true });
    var emptyHTML = wrap('TrustedHTML', '');
    var emptyScript = wrap('TrustedScript', '');
    Object.defineProperty(TrustedTypePolicyFactory.prototype, 'emptyHTML', { get: function () { return emptyHTML; }, configurable: true, enumerable: true });
    Object.defineProperty(TrustedTypePolicyFactory.prototype, 'emptyScript', { get: function () { return emptyScript; }, configurable: true, enumerable: true });
    method(TrustedTypePolicyFactory, 'isHTML', function isHTML(value) { return isWrapper('TrustedHTML', value); });
    method(TrustedTypePolicyFactory, 'isScript', function isScript(value) { return isWrapper('TrustedScript', value); });
    method(TrustedTypePolicyFactory, 'isScriptURL', function isScriptURL(value) { return isWrapper('TrustedScriptURL', value); });

    // The sinks the spec's "Default Tree" names that this engine has: which wrapper type an
    // element property or attribute takes, or null for a plain string.
    var htmlNamespace = 'http://www.w3.org/1999/xhtml';
    function sinkType(tagName, name, elementNamespace, isAttribute) {
        var tag = String(tagName).toLowerCase();
        var member = isAttribute ? String(name).toLowerCase() : String(name);
        var namespace = elementNamespace === null || elementNamespace === undefined || elementNamespace === '' ? htmlNamespace : String(elementNamespace);
        if (namespace !== htmlNamespace) return null;
        if (isAttribute && member.slice(0, 2) === 'on') return 'TrustedScript';
        if (!isAttribute && (member === 'innerHTML' || member === 'outerHTML')) return 'TrustedHTML';
        if (tag === 'iframe' && member === 'srcdoc') return 'TrustedHTML';
        if (tag === 'script') {
            if (member === 'src') return 'TrustedScriptURL';
            if (!isAttribute && (member === 'text' || member === 'innerText' || member === 'textContent')) return 'TrustedScript';
        }
        if (tag === 'embed' && member === 'src') return 'TrustedScriptURL';
        if (tag === 'object' && (member === 'data' || member === (isAttribute ? 'codebase' : 'codeBase'))) return 'TrustedScriptURL';
        return null;
    }
    method(TrustedTypePolicyFactory, 'getAttributeType', function getAttributeType(tagName, attribute, elementNamespace, attributeNamespace) {
        if (arguments.length < 2)
            throw new TypeError("Failed to execute 'getAttributeType' on 'TrustedTypePolicyFactory': 2 arguments required, but only " + arguments.length + ' present.');
        if (attributeNamespace !== null && attributeNamespace !== undefined && attributeNamespace !== '') return null;
        return sinkType(tagName, attribute, elementNamespace, true);
    });
    method(TrustedTypePolicyFactory, 'getPropertyType', function getPropertyType(tagName, property, elementNamespace) {
        if (arguments.length < 2)
            throw new TypeError("Failed to execute 'getPropertyType' on 'TrustedTypePolicyFactory': 2 arguments required, but only " + arguments.length + ' present.');
        return sinkType(tagName, property, elementNamespace, false);
    });
    var trustedTypes = Object.create(TrustedTypePolicyFactory.prototype);

    return {
        TrustedHTML: wrapperTypes.TrustedHTML, TrustedScript: wrapperTypes.TrustedScript, TrustedScriptURL: wrapperTypes.TrustedScriptURL,
        TrustedTypePolicy: TrustedTypePolicy, TrustedTypePolicyFactory: TrustedTypePolicyFactory, trustedTypes: trustedTypes,
        Permissions: Permissions, PermissionStatus: PermissionStatus, permissions: permissions,
        MediaDevices: MediaDevices, mediaDevices: mediaDevices, StorageManager: StorageManager, storage: storage,
        Notification: Notification,
        WebGLRenderingContext: WebGLRenderingContext, WebGL2RenderingContext: WebGL2RenderingContext
    };
})
