// MutationObserver and minimal IntersectionObserver and ResizeObserver, split out of prelude.js and read into
// a page the first time it names either (measured: PROGRESS.md "Milestone 5.2"). Called with
// (native, shared); returns the constructors and the two hooks the prelude forwards to.
(function (native, shared) {
    'use strict';
    var define = shared.define;
    var reportError = shared.reportError;
    var REQUEST_FRAME = 7;
    // ---- MutationObserver ---------------------------------------------------------------
    //
    // C calls hooks.mutation from the DOM bindings, but only while at least one observer is
    // connected (native.observing tells it), so pages without observers pay nothing.
    // Records are delivered in a microtask, as in browsers.

    var observers = [];
    var deliveryQueued = false;
    function connectedCount() {
        var count = 0;
        for (var index = 0; index < observers.length; index++)
            count += observers[index]._targets.length > 0 ? 1 : 0;
        return count;
    }
    function MutationObserver(callback) {
        if (!(this instanceof MutationObserver))
            throw new TypeError("Constructor MutationObserver requires 'new'");
        if (typeof callback !== 'function')
            throw new TypeError('MutationObserver: callback is not a function');
        this._callback = callback;
        this._targets = [];
        this._records = [];
    }
    define(MutationObserver.prototype, 'observe', function (target, options) {
        options = options || {};
        var attributes = options.attributes;
        if (attributes === undefined && (options.attributeOldValue !== undefined || options.attributeFilter !== undefined))
            attributes = true;
        var characterData = options.characterData;
        if (characterData === undefined && options.characterDataOldValue !== undefined)
            characterData = true;
        if (!options.childList && !attributes && !characterData)
            throw new TypeError("MutationObserver.observe: one of childList, attributes or characterData must be true");
        var entry = {
            target: target, childList: !!options.childList, attributes: !!attributes, characterData: !!characterData,
            subtree: !!options.subtree, attributeOldValue: !!options.attributeOldValue,
            characterDataOldValue: !!options.characterDataOldValue,
            attributeFilter: options.attributeFilter ? Array.from(options.attributeFilter, String) : null,
        };
        this._targets = this._targets.filter(function (existing) { return existing.target !== target; });
        this._targets.push(entry);
        if (observers.indexOf(this) < 0)
            observers.push(this);
        native.observing(connectedCount());
    });
    define(MutationObserver.prototype, 'disconnect', function () {
        this._targets = [];
        this._records = [];
        native.observing(connectedCount());
    });
    define(MutationObserver.prototype, 'takeRecords', function () {
        var records = this._records;
        this._records = [];
        return records;
    });
    function deliverMutations() {
        deliveryQueued = false;
        var pending = observers.slice();
        for (var index = 0; index < pending.length; index++) {
            var observer = pending[index];
            var records = observer._records;
            if (records.length === 0)
                continue;
            observer._records = [];
            try {
                observer._callback.call(observer, records, observer);
            } catch (error) {
                reportError(error);
            }
        }
    }
    function interested(entry, record) {
        if (entry.target !== record.target && !(entry.subtree && entry.target.contains && entry.target.contains(record.target)))
            return false;
        if (record.type === 'childList')
            return entry.childList;
        if (record.type === 'characterData')
            return entry.characterData;
        if (!entry.attributes)
            return false;
        return !entry.attributeFilter || entry.attributeFilter.indexOf(record.attributeName) >= 0;
    }
    function mutation(type, target, name, oldValue, added, removed, previous, next) {
        for (var index = 0; index < observers.length; index++) {
            var observer = observers[index];
            for (var position = 0; position < observer._targets.length; position++) {
                var entry = observer._targets[position];
                if (!interested(entry, { type: type, target: target, attributeName: name }))
                    continue;
                var keepOld = type === 'attributes' ? entry.attributeOldValue : type === 'characterData' ? entry.characterDataOldValue : false;
                observer._records.push({
                    type: type, target: target,
                    addedNodes: added || [], removedNodes: removed || [],
                    previousSibling: previous || null, nextSibling: next || null,
                    attributeName: type === 'attributes' ? name : null, attributeNamespace: null,
                    oldValue: keepOld ? oldValue : null,
                });
                break;
            }
        }
        if (!deliveryQueued) {
            deliveryQueued = true;
            Promise.resolve().then(deliverMutations);
        }
    }

    // ---- IntersectionObserver (minimal) ---------------------------------------------------
    //
    // isIntersecting from layout against the viewport, checked once per frame; an entry goes
    // out when the answer changes (and once right after observe). Thresholds, root and
    // rootMargin are accepted and ignored: the answer is "any part on screen or not".

    var intersectionObservers = [];
    function IntersectionObserver(callback, options) {
        if (!(this instanceof IntersectionObserver))
            throw new TypeError("Constructor IntersectionObserver requires 'new'");
        if (typeof callback !== 'function')
            throw new TypeError('IntersectionObserver: callback is not a function');
        options = options || {};
        this._callback = callback;
        this._targets = [];
        this.root = options.root || null;
        this.rootMargin = options.rootMargin || '0px 0px 0px 0px';
        this.thresholds = Array.isArray(options.threshold) ? options.threshold.slice() : [options.threshold || 0];
    }
    define(IntersectionObserver.prototype, 'observe', function (target) {
        if (this._targets.some(function (entry) { return entry.target === target; }))
            return;
        this._targets.push({ target: target, last: null });
        if (intersectionObservers.indexOf(this) < 0)
            intersectionObservers.push(this);
        native.request(REQUEST_FRAME, undefined, 0, 0);
    });
    define(IntersectionObserver.prototype, 'unobserve', function (target) {
        this._targets = this._targets.filter(function (entry) { return entry.target !== target; });
    });
    define(IntersectionObserver.prototype, 'disconnect', function () {
        this._targets = [];
        var self = this;
        intersectionObservers = intersectionObservers.filter(function (observer) { return observer !== self; });
    });
    define(IntersectionObserver.prototype, 'takeRecords', function () { return []; });
    function checkIntersections(timestamp) {
        var viewport = native.viewport();
        var top = viewport[3];
        var bottom = top + viewport[1];
        for (var index = 0; index < intersectionObservers.length; index++) {
            var observer = intersectionObservers[index];
            var entries = [];
            for (var position = 0; position < observer._targets.length; position++) {
                var entry = observer._targets[position];
                var box = native.box(entry.target);
                var intersecting = !!box && box[1] < bottom && box[1] + box[3] > top && box[3] >= 0;
                if (entry.last === intersecting)
                    continue;
                entry.last = intersecting;
                var rectangle = box ? { x: box[0], y: box[1] - top, left: box[0], top: box[1] - top, width: box[2], height: box[3],
                                        right: box[0] + box[2], bottom: box[1] - top + box[3] }
                                    : { x: 0, y: 0, left: 0, top: 0, width: 0, height: 0, right: 0, bottom: 0 };
                entries.push({
                    target: entry.target, isIntersecting: intersecting, intersectionRatio: intersecting ? 1 : 0, time: timestamp,
                    boundingClientRect: rectangle, intersectionRect: intersecting ? rectangle : { x: 0, y: 0, width: 0, height: 0, top: 0, left: 0, right: 0, bottom: 0 },
                    rootBounds: { x: 0, y: 0, left: 0, top: 0, width: viewport[0], height: viewport[1], right: viewport[0], bottom: viewport[1] },
                });
            }
            if (entries.length) {
                try {
                    observer._callback.call(observer, entries, observer);
                } catch (error) {
                    reportError(error);
                }
            }
        }
    }


    // ---- ResizeObserver (minimal) -------------------------------------------------------
    //
    // Checked once per frame, like IntersectionObserver: a target's first check reports its
    // size, later ones only a change. Sizes are the layout box (border box); padding is not
    // subtracted for contentRect. Observing asks for one frame; a size change from style or
    // content is seen at whatever frame the shell runs next.

    var resizeObservers = [];
    function ResizeObserver(callback) {
        if (!(this instanceof ResizeObserver))
            throw new TypeError("Constructor ResizeObserver requires 'new'");
        if (typeof callback !== 'function')
            throw new TypeError('ResizeObserver: callback is not a function');
        this._callback = callback;
        this._targets = [];
    }
    define(ResizeObserver.prototype, 'observe', function (target) {
        if (this._targets.some(function (entry) { return entry.target === target; }))
            return;
        this._targets.push({ target: target, width: -1, height: -1 });
        if (resizeObservers.indexOf(this) < 0)
            resizeObservers.push(this);
        native.request(REQUEST_FRAME, undefined, 0, 0);
    });
    define(ResizeObserver.prototype, 'unobserve', function (target) {
        this._targets = this._targets.filter(function (entry) { return entry.target !== target; });
    });
    define(ResizeObserver.prototype, 'disconnect', function () {
        this._targets = [];
        var self = this;
        resizeObservers = resizeObservers.filter(function (observer) { return observer !== self; });
    });
    function checkResizes() {
        for (var index = 0; index < resizeObservers.length; index++) {
            var observer = resizeObservers[index];
            var entries = [];
            for (var position = 0; position < observer._targets.length; position++) {
                var entry = observer._targets[position];
                var box = native.box(entry.target);
                var width = box ? box[2] : 0;
                var height = box ? box[3] : 0;
                if (width === entry.width && height === entry.height)
                    continue;
                entry.width = width;
                entry.height = height;
                var size = [{ inlineSize: width, blockSize: height }];
                entries.push({
                    target: entry.target,
                    contentRect: { x: 0, y: 0, left: 0, top: 0, width: width, height: height, right: width, bottom: height },
                    borderBoxSize: size, contentBoxSize: size, devicePixelContentBoxSize: size
                });
            }
            if (entries.length) {
                try {
                    observer._callback.call(observer, entries, observer);
                } catch (error) {
                    reportError(error);
                }
            }
        }
    }

    return {
        MutationObserver: MutationObserver,
        IntersectionObserver: IntersectionObserver,
        ResizeObserver: ResizeObserver,
        mutation: mutation,
        // Once per frame (the prelude's frame hook), after animation callbacks.
        checkIntersections: function (timestamp) {
            if (intersectionObservers.length)
                checkIntersections(timestamp);
            if (resizeObservers.length)
                checkResizes();
        },
    };
})
