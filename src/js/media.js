// The media elements' IDL and Media Source Extensions (#89), read into a page the first time it
// touches a media member or MediaSource (native.module). Called with (native, shared); returns
// the members the prelude forwards to and the interfaces it exposes lazily.
//
// The state is C's (media_player.c): every getter asks it, every method tells it, so a page
// without JavaScript plays the same way and about:media sees what script sees. What lives here:
// argument checks and the exceptions the IDL throws, play() promises (C says when to settle
// them, in order with the events), and MediaSource / SourceBuffer / SourceBufferList objects,
// whose events C queues and this file fires.
//
// Sharp edges: no text, audio or video track lists beyond empty ones (textTracks.length is 0,
// addTextTrack throws NotSupportedError); srcObject takes a MediaSource or null (no MediaStream,
// no Blob); fastSeek seeks exactly; preservesPitch is stored and does nothing (playbackRate other
// than 1 plays no audio yet).
(function (native, shared) {
    'use strict';
    var global = shared.global;
    var domError = shared.domError;
    var define = shared.define;
    var M = native.mediaNatives();

    var NETWORK_STATE = 0, READY_STATE = 1, PAUSED = 2, ENDED = 3, SEEKING = 4, CURRENT_TIME = 5, DURATION = 6, VOLUME = 7, MUTED = 8,
        RATE = 9, DEFAULT_RATE = 10, ERROR_CODE = 11, ERROR_MESSAGE = 12, VIDEO_WIDTH = 13, VIDEO_HEIGHT = 14, CURRENT_SRC = 15,
        FRAMES_TOTAL = 16, FRAMES_DROPPED = 17;

    function illegal() { throw new TypeError('Illegal constructor'); }
    function fail(name, message) {
        if (name === 'TypeError') return new TypeError(message);
        return domError(name, message);
    }

    // ---- TimeRanges, MediaError ---------------------------------------------------------------

    function TimeRanges() { illegal(); }
    function timeRanges(flat) {
        var ranges = Object.create(TimeRanges.prototype);
        Object.defineProperty(ranges, '_flat', { value: flat });
        return ranges;
    }
    // buffered gives the same object back while the ranges are the same (pages compare them).
    var lastRanges = new WeakMap();  // owner -> { which -> TimeRanges }
    function sameRanges(owner, which, flat) {
        var known = lastRanges.get(owner);
        if (!known) {
            known = {};
            lastRanges.set(owner, known);
        }
        var previous = known[which];
        if (previous && previous._flat.length === flat.length && previous._flat.every(function (value, index) { return value === flat[index]; }))
            return previous;
        known[which] = timeRanges(flat);
        return known[which];
    }
    Object.defineProperty(TimeRanges.prototype, 'length', { get: function () { return this._flat.length / 2; }, configurable: true, enumerable: true });
    function rangeIndex(ranges, index, what) {
        index = Number(index) >>> 0;
        if (index >= ranges._flat.length / 2)
            throw domError('IndexSizeError', "Failed to execute '" + what + "' on 'TimeRanges': The index provided (" + index + ') is greater than or equal to the maximum bound (' + ranges._flat.length / 2 + ').');
        return index;
    }
    define(TimeRanges.prototype, 'start', function (index) { return this._flat[rangeIndex(this, index, 'start') * 2]; });
    define(TimeRanges.prototype, 'end', function (index) { return this._flat[rangeIndex(this, index, 'end') * 2 + 1]; });
    Object.defineProperty(TimeRanges.prototype, Symbol.toStringTag, { value: 'TimeRanges', configurable: true });

    function MediaError() { illegal(); }
    var errorConstants = { MEDIA_ERR_ABORTED: 1, MEDIA_ERR_NETWORK: 2, MEDIA_ERR_DECODE: 3, MEDIA_ERR_SRC_NOT_SUPPORTED: 4 };
    Object.keys(errorConstants).forEach(function (name) {
        Object.defineProperty(MediaError, name, { value: errorConstants[name], enumerable: true });
        Object.defineProperty(MediaError.prototype, name, { value: errorConstants[name], enumerable: true });
    });
    Object.defineProperty(MediaError.prototype, Symbol.toStringTag, { value: 'MediaError', configurable: true });
    // The same object while the element keeps the same error (a page compares them).
    var errorObjects = new WeakMap();
    function mediaError(element) {
        var code = M.get(element, ERROR_CODE);
        if (!code) return null;
        var known = errorObjects.get(element);
        if (known && known.code === code) return known;
        var error = Object.create(MediaError.prototype);
        Object.defineProperty(error, 'code', { value: code, enumerable: true });
        Object.defineProperty(error, 'message', { value: M.get(element, ERROR_MESSAGE), enumerable: true });
        errorObjects.set(element, error);
        return error;
    }

    // Empty track lists: the lists exist (players add listeners to them), nothing is in them.
    function emptyList(name) {
        var list = new global.EventTarget();
        Object.defineProperty(list, 'length', { value: 0, enumerable: true });
        define(list, 'getTrackById', function () { return null; });
        Object.defineProperty(list, Symbol.toStringTag, { value: name, configurable: true });
        ['onchange', 'onaddtrack', 'onremovetrack'].forEach(function (handler) { list[handler] = null; });
        return list;
    }
    var trackLists = new WeakMap();
    function listsOf(element) {
        var lists = trackLists.get(element);
        if (!lists) {
            lists = { text: emptyList('TextTrackList'), audio: emptyList('AudioTrackList'), video: emptyList('VideoTrackList') };
            trackLists.set(element, lists);
        }
        return lists;
    }

    // ---- HTMLMediaElement --------------------------------------------------------------------

    var pending = new WeakMap();  // element -> [{ resolve, reject }] in the order play() was called
    var sourceObjects = new WeakMap();  // element -> the MediaSource set as srcObject

    function reflectBoolean(name) {
        return {
            get: function () { return this.hasAttribute(name); },
            set: function (value) { if (value) this.setAttribute(name, ''); else this.removeAttribute(name); }
        };
    }
    function reflectEnumerated(name, keywords, missing, invalid) {
        return {
            get: function () {
                var value = this.getAttribute(name);
                if (value === null) return missing;
                value = value.toLowerCase();
                return keywords.indexOf(value) >= 0 ? value : invalid;
            },
            set: function (value) { this.setAttribute(name, String(value)); }
        };
    }
    function reflectUrl(name) {
        return {
            get: function () {
                var value = this.getAttribute(name);
                if (value === null) return '';
                try { return new global.URL(value, global.document.baseURI || global.location.href).href; } catch (error) { return value; }
            },
            set: function (value) { this.setAttribute(name, String(value)); }
        };
    }
    function number(value, what) {
        value = Number(value);
        if (!isFinite(value)) throw new TypeError("Failed to set the '" + what + "' property on 'HTMLMediaElement': The provided double value is non-finite.");
        return value;
    }
    function setChecked(element, field, value) {
        var failure = M.set(element, field, value);
        if (failure) throw fail(failure, 'The value provided (' + value + ') is outside the range [0, 1].');
    }

    var element = {
        error: { get: function () { return mediaError(this); } },
        src: reflectUrl('src'),
        srcObject: {
            get: function () { var source = sourceObjects.get(this); return source === undefined ? null : source; },
            set: function (value) {
                if (value !== null && !(value instanceof MediaSource))
                    throw new TypeError("Failed to set the 'srcObject' property on 'HTMLMediaElement': only a MediaSource or null is supported here.");
                if (value === null) {
                    sourceObjects.delete(this);
                    M.load(this);
                    return;
                }
                sourceObjects.set(this, value);
                // A MediaSource as srcObject attaches like its object URL does.
                this.setAttribute('src', createObjectURL(value));
            }
        },
        currentSrc: { get: function () { return M.get(this, CURRENT_SRC); } },
        crossOrigin: {
            get: function () {
                var value = this.getAttribute('crossorigin');
                if (value === null) return null;
                return value.toLowerCase() === 'use-credentials' ? 'use-credentials' : 'anonymous';
            },
            set: function (value) { if (value === null) this.removeAttribute('crossorigin'); else this.setAttribute('crossorigin', String(value)); }
        },
        networkState: { get: function () { return M.get(this, NETWORK_STATE); } },
        preload: reflectEnumerated('preload', ['none', 'metadata', 'auto'], 'metadata', 'auto'),
        buffered: { get: function () { return sameRanges(this, 'buffered', M.ranges(this, 0)); } },
        load: { value: function () { M.load(this); } },
        canPlayType: { value: function (type) { return M.canPlayType(String(type)); } },
        readyState: { get: function () { return M.get(this, READY_STATE); } },
        seeking: { get: function () { return M.get(this, SEEKING); } },
        currentTime: {
            get: function () { return M.get(this, CURRENT_TIME); },
            set: function (value) { M.set(this, CURRENT_TIME, number(value, 'currentTime')); }
        },
        fastSeek: { value: function (time) { M.set(this, CURRENT_TIME, number(time, 'fastSeek')); } },
        duration: { get: function () { return M.get(this, DURATION); } },
        getStartDate: { value: function () { return new Date(NaN); } },
        paused: { get: function () { return M.get(this, PAUSED); } },
        defaultPlaybackRate: {
            get: function () { return M.get(this, DEFAULT_RATE); },
            set: function (value) {
                var failure = M.set(this, DEFAULT_RATE, number(value, 'defaultPlaybackRate'));
                if (failure) throw fail(failure, 'The provided playback rate is not supported.');
            }
        },
        playbackRate: {
            get: function () { return M.get(this, RATE); },
            set: function (value) {
                var failure = M.set(this, RATE, number(value, 'playbackRate'));
                if (failure) throw fail(failure, 'The provided playback rate is not supported.');
            }
        },
        preservesPitch: {
            get: function () { return this._preservesPitch !== false; },
            set: function (value) { Object.defineProperty(this, '_preservesPitch', { value: !!value, writable: true, configurable: true }); }
        },
        played: { get: function () { return timeRanges(M.ranges(this, 2)); } },
        seekable: { get: function () { return timeRanges(M.ranges(this, 1)); } },
        ended: { get: function () { return M.get(this, ENDED); } },
        autoplay: reflectBoolean('autoplay'),
        loop: reflectBoolean('loop'),
        play: {
            value: function () {
                var media = this;
                return new Promise(function (resolve, reject) {
                    var failure = M.play(media);
                    if (failure) {
                        var messages = {
                            NotAllowedError: "play() failed because the user didn't interact with the document first.",
                            NotSupportedError: 'The element has no supported sources.'
                        };
                        reject(domError(failure, messages[failure] || failure));
                        return;
                    }
                    var list = pending.get(media);
                    if (!list) {
                        list = [];
                        pending.set(media, list);
                    }
                    list.push({ resolve: resolve, reject: reject });
                });
            }
        },
        pause: { value: function () { M.pause(this); } },
        controls: reflectBoolean('controls'),
        volume: {
            get: function () { return M.get(this, VOLUME); },
            set: function (value) { setChecked(this, VOLUME, number(value, 'volume')); }
        },
        muted: {
            get: function () { return M.get(this, MUTED); },
            set: function (value) { M.set(this, MUTED, !!value); }
        },
        defaultMuted: reflectBoolean('muted'),
        textTracks: { get: function () { return listsOf(this).text; } },
        audioTracks: { get: function () { return listsOf(this).audio; } },
        videoTracks: { get: function () { return listsOf(this).video; } },
        addTextTrack: { value: function () { throw domError('NotSupportedError', 'Text tracks are not supported here yet.'); } },
        setSinkId: { value: function () { return Promise.reject(domError('NotSupportedError', 'Audio output devices are not selectable here.')); } },
        sinkId: { get: function () { return ''; } },
    };

    function VideoPlaybackQuality() { illegal(); }
    var video = {
        width: {
            get: function () { var value = parseInt(this.getAttribute('width'), 10); return value >= 0 ? value : 0; },
            set: function (value) { this.setAttribute('width', String(Number(value) >>> 0)); }
        },
        height: {
            get: function () { var value = parseInt(this.getAttribute('height'), 10); return value >= 0 ? value : 0; },
            set: function (value) { this.setAttribute('height', String(Number(value) >>> 0)); }
        },
        videoWidth: { get: function () { return M.get(this, VIDEO_WIDTH); } },
        videoHeight: { get: function () { return M.get(this, VIDEO_HEIGHT); } },
        poster: reflectUrl('poster'),
        playsInline: reflectBoolean('playsinline'),
        disablePictureInPicture: reflectBoolean('disablepictureinpicture'),
        getVideoPlaybackQuality: {
            value: function () {
                var quality = Object.create(VideoPlaybackQuality.prototype);
                quality.creationTime = global.performance.now();
                quality.totalVideoFrames = M.get(this, FRAMES_TOTAL);
                quality.droppedVideoFrames = M.get(this, FRAMES_DROPPED);
                quality.corruptedVideoFrames = 0;
                return quality;
            }
        },
    };

    // new Audio(src): <audio preload=auto [src]>.
    function Audio(src) {
        if (!new.target) throw new TypeError("Failed to construct 'Audio': Please use the 'new' operator.");
        var audio = global.document.createElement('audio');
        audio.setAttribute('preload', 'auto');
        if (src !== undefined) audio.setAttribute('src', String(src));
        return audio;
    }
    Audio.prototype = global.HTMLAudioElement.prototype;

    // ---- Media Source Extensions -----------------------------------------------------------------

    var sources = new Map();  // id -> MediaSource
    var buffers = new Map();  // id -> SourceBuffer
    var readyStates = ['closed', 'open', 'ended'];

    function handlers(prototype, names) {
        names.forEach(function (name) {
            Object.defineProperty(prototype, 'on' + name, {
                get: function () { var handler = this['_on' + name]; return handler === undefined ? null : handler; },
                set: function (value) {
                    Object.defineProperty(this, '_on' + name, { value: typeof value === 'function' ? value : null, writable: true, configurable: true });
                },
                configurable: true, enumerable: true
            });
        });
    }
    function fire(target, type) {
        var event = new global.Event(type);
        var handler = target['_on' + type];
        if (typeof handler === 'function') {
            try { handler.call(target, event); } catch (error) { shared.reportError(error); }
        }
        target.dispatchEvent(event);
    }

    function SourceBufferList() { illegal(); }
    function makeList(source, active) {
        var list = Object.create(SourceBufferList.prototype);
        global.EventTarget.call(list);
        Object.defineProperty(list, '_source', { value: source });
        Object.defineProperty(list, '_active', { value: active });
        return list;
    }
    function listItems(list) {
        var state = M.sourceState(list._source._id);
        var ids = (list._active ? state[3] : state[2]) || [];
        var items = [];
        for (var index = 0; index < ids.length; index++) {
            var buffer = buffers.get(ids[index]);
            if (buffer) items.push(buffer);
        }
        return items;
    }
    Object.defineProperty(SourceBufferList.prototype, 'length', { get: function () { return listItems(this).length; }, configurable: true, enumerable: true });
    // Indexed access through a proxy would cost every read; the list is short, so the indices
    // are kept as own getters refreshed on every add and remove.
    function refreshIndices(list) {
        var items = listItems(list);
        for (var index = 0; index < 8; index++) {
            (function (at) {
                Object.defineProperty(list, at, { get: function () { return listItems(list)[at]; }, configurable: true, enumerable: at < items.length });
            })(index);
        }
    }
    SourceBufferList.prototype[Symbol.iterator] = function () { return listItems(this)[Symbol.iterator](); };
    handlers(SourceBufferList.prototype, ['addsourcebuffer', 'removesourcebuffer']);
    Object.defineProperty(SourceBufferList.prototype, Symbol.toStringTag, { value: 'SourceBufferList', configurable: true });

    function MediaSource() {
        if (!new.target) throw new TypeError("Failed to construct 'MediaSource': Please use the 'new' operator.");
        global.EventTarget.call(this);
        var id = M.sourceCreate();
        if (typeof id === 'string') throw domError(id, 'Too many MediaSource objects on this page.');
        Object.defineProperty(this, '_id', { value: id });
        Object.defineProperty(this, '_lists', { value: { all: makeList(this, false), active: makeList(this, true) } });
        sources.set(id, this);
    }
    Object.defineProperty(MediaSource.prototype, 'sourceBuffers', { get: function () { return this._lists.all; }, configurable: true, enumerable: true });
    Object.defineProperty(MediaSource.prototype, 'activeSourceBuffers', { get: function () { return this._lists.active; }, configurable: true, enumerable: true });
    Object.defineProperty(MediaSource.prototype, 'readyState', { get: function () { return readyStates[M.sourceState(this._id)[0]]; }, configurable: true, enumerable: true });
    Object.defineProperty(MediaSource.prototype, 'duration', {
        get: function () { return M.sourceState(this._id)[1]; },
        set: function (value) {
            var failure = M.sourceSetDuration(this._id, Number(value));
            if (failure) throw fail(failure, "Failed to set the 'duration' property on 'MediaSource': " + (failure === 'TypeError' ? 'The value provided (' + value + ') is negative or NaN.' : 'The MediaSource\'s readyState is not \'open\', a SourceBuffer is updating, or the value is below what is buffered.'));
        },
        configurable: true, enumerable: true
    });
    define(MediaSource.prototype, 'addSourceBuffer', function (type) {
        var result = M.sourceAdd(this._id, String(type));
        if (typeof result === 'string') {
            var messages = { TypeError: 'The type provided is empty.', NotSupportedError: "The type provided ('" + type + "') is unsupported.",
                             InvalidStateError: "The MediaSource's readyState is not 'open'.", QuotaExceededError: 'This MediaSource has reached the limit of SourceBuffer objects it can handle.' };
            throw fail(result, "Failed to execute 'addSourceBuffer' on 'MediaSource': " + (messages[result] || result));
        }
        var buffer = Object.create(SourceBuffer.prototype);
        global.EventTarget.call(buffer);
        Object.defineProperty(buffer, '_id', { value: result });
        Object.defineProperty(buffer, '_source', { value: this });
        buffers.set(result, buffer);
        refreshIndices(this._lists.all);
        refreshIndices(this._lists.active);
        return buffer;
    });
    define(MediaSource.prototype, 'removeSourceBuffer', function (buffer) {
        if (!(buffer instanceof SourceBuffer)) throw new TypeError("Failed to execute 'removeSourceBuffer' on 'MediaSource': parameter 1 is not of type 'SourceBuffer'.");
        var failure = M.sourceRemove(this._id, buffer._id);
        if (failure) throw domError(failure, "Failed to execute 'removeSourceBuffer' on 'MediaSource': The SourceBuffer provided is not contained in this MediaSource.");
        refreshIndices(this._lists.all);
        refreshIndices(this._lists.active);
    });
    define(MediaSource.prototype, 'endOfStream', function (error) {
        var reason = error === undefined ? '' : String(error);
        if (error !== undefined && reason !== 'network' && reason !== 'decode')
            throw new TypeError("Failed to execute 'endOfStream' on 'MediaSource': The provided value '" + reason + "' is not a valid enum value of type EndOfStreamError.");
        var failure = M.sourceEnd(this._id, reason);
        if (failure) throw domError(failure, "Failed to execute 'endOfStream' on 'MediaSource': The MediaSource's readyState is not 'open', or a SourceBuffer is updating.");
    });
    define(MediaSource.prototype, 'setLiveSeekableRange', function (start, end) {
        var failure = M.sourceLive(this._id, Number(start), Number(end));
        if (failure) throw fail(failure, "Failed to execute 'setLiveSeekableRange' on 'MediaSource': " + (failure === 'TypeError' ? 'The range is not valid.' : "The MediaSource's readyState is not 'open'."));
    });
    define(MediaSource.prototype, 'clearLiveSeekableRange', function () {
        var failure = M.sourceLive(this._id);
        if (failure) throw domError(failure, "Failed to execute 'clearLiveSeekableRange' on 'MediaSource': The MediaSource's readyState is not 'open'.");
    });
    define(MediaSource, 'isTypeSupported', function (type) { return M.isTypeSupported(String(type)); });
    Object.defineProperty(MediaSource, 'canConstructInDedicatedWorker', { value: false, enumerable: true });
    handlers(MediaSource.prototype, ['sourceopen', 'sourceended', 'sourceclose']);
    Object.defineProperty(MediaSource.prototype, Symbol.toStringTag, { value: 'MediaSource', configurable: true });

    function SourceBuffer() { illegal(); }
    var UPDATING = 0, MODE = 1, OFFSET = 2, WINDOW_START = 3, WINDOW_END = 4;
    function bufferState(buffer) { return M.bufferGet(buffer._id); }
    function bufferSet(buffer, field, value, what) {
        var failure = M.bufferSet(buffer._id, field, value);
        if (failure) throw fail(failure, "Failed to set the '" + what + "' property on 'SourceBuffer': " + (failure === 'TypeError' ? 'The value provided is out of range.' : 'This SourceBuffer has been removed from its MediaSource, or is updating.'));
    }
    Object.defineProperty(SourceBuffer.prototype, 'mode', {
        get: function () { return bufferState(this)[MODE]; },
        set: function (value) {
            value = String(value);
            if (value !== 'segments' && value !== 'sequence') return;
            bufferSet(this, MODE, value, 'mode');
        },
        configurable: true, enumerable: true
    });
    Object.defineProperty(SourceBuffer.prototype, 'updating', { get: function () { return bufferState(this)[UPDATING]; }, configurable: true, enumerable: true });
    Object.defineProperty(SourceBuffer.prototype, 'buffered', {
        get: function () {
            if (bufferState(this)[5]) throw domError('InvalidStateError', "Failed to read the 'buffered' property from 'SourceBuffer': This SourceBuffer has been removed from the parent media source.");
            return sameRanges(this, 'buffered', M.bufferRanges(this._id));
        },
        configurable: true, enumerable: true
    });
    Object.defineProperty(SourceBuffer.prototype, 'timestampOffset', {
        get: function () { return bufferState(this)[OFFSET]; },
        set: function (value) { bufferSet(this, OFFSET, number(value, 'timestampOffset'), 'timestampOffset'); },
        configurable: true, enumerable: true
    });
    Object.defineProperty(SourceBuffer.prototype, 'appendWindowStart', {
        get: function () { return bufferState(this)[WINDOW_START]; },
        set: function (value) { bufferSet(this, WINDOW_START, Number(value), 'appendWindowStart'); },
        configurable: true, enumerable: true
    });
    Object.defineProperty(SourceBuffer.prototype, 'appendWindowEnd', {
        get: function () { return bufferState(this)[WINDOW_END]; },
        set: function (value) { bufferSet(this, WINDOW_END, Number(value), 'appendWindowEnd'); },
        configurable: true, enumerable: true
    });
    ['audioTracks', 'videoTracks', 'textTracks'].forEach(function (name) {
        Object.defineProperty(SourceBuffer.prototype, name, {
            get: function () {
                if (!this['_' + name]) Object.defineProperty(this, '_' + name, { value: emptyList(name.charAt(0).toUpperCase() + name.slice(1, -6) + 'TrackList') });
                return this['_' + name];
            },
            configurable: true, enumerable: true
        });
    });
    define(SourceBuffer.prototype, 'appendBuffer', function (data) {
        if (!(data instanceof ArrayBuffer) && !ArrayBuffer.isView(data))
            throw new TypeError("Failed to execute 'appendBuffer' on 'SourceBuffer': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");
        // A detached buffer (transferred away) appends nothing, as a zero-length one does.
        var failure = M.bufferAppend(this._id, data.byteLength === 0 ? new ArrayBuffer(0) : data);
        if (failure) {
            var messages = { InvalidStateError: 'This SourceBuffer has been removed from the parent media source, or is still processing an append or remove.',
                             QuotaExceededError: 'The SourceBuffer is full, and cannot free space to append additional buffers.' };
            throw fail(failure, "Failed to execute 'appendBuffer' on 'SourceBuffer': " + (messages[failure] || failure));
        }
    });
    define(SourceBuffer.prototype, 'abort', function () {
        var failure = M.bufferAbort(this._id);
        if (failure) throw domError(failure, "Failed to execute 'abort' on 'SourceBuffer': This SourceBuffer has been removed from the parent media source, its MediaSource is not open, or a remove is in progress.");
    });
    define(SourceBuffer.prototype, 'remove', function (start, end) {
        var failure = M.bufferRemove(this._id, Number(start), Number(end));
        if (failure) throw fail(failure, "Failed to execute 'remove' on 'SourceBuffer': " + (failure === 'TypeError' ? 'The start or end provided is out of range.' : 'This SourceBuffer has been removed from the parent media source, or is updating.'));
    });
    define(SourceBuffer.prototype, 'changeType', function (type) {
        var failure = M.bufferChangeType(this._id, String(type));
        if (failure) throw fail(failure, "Failed to execute 'changeType' on 'SourceBuffer': " + (failure === 'NotSupportedError' ? "The type provided ('" + type + "') is not supported." : failure === 'TypeError' ? 'The type provided is empty.' : 'This SourceBuffer has been removed, or is updating.'));
    });
    handlers(SourceBuffer.prototype, ['updatestart', 'update', 'updateend', 'error', 'abort']);
    Object.defineProperty(SourceBuffer.prototype, Symbol.toStringTag, { value: 'SourceBuffer', configurable: true });

    [MediaSource, SourceBuffer, SourceBufferList].forEach(function (constructor) {
        if (Object.getPrototypeOf(constructor.prototype) === Object.prototype)
            Object.setPrototypeOf(constructor.prototype, global.EventTarget.prototype);
    });

    function createObjectURL(source) {
        var url = 'blob:' + global.location.origin + '/' + global.crypto.randomUUID();
        M.urlRegister(source._id, url);
        return url;
    }

    // ---- what C calls: hooks.media ---------------------------------------------------------------

    function hook(kind, target, a, b) {
        if (kind === 'play') {
            // Settle the first `a` pending play() promises (C took them in order).
            var list = pending.get(target) || [];
            var taken = list.splice(0, a);
            taken.forEach(function (entry) {
                if (b === null) entry.resolve();
                else entry.reject(domError(b, b === 'AbortError' ? 'The play() request was interrupted by a call to pause() or a new load.' :
                                               b === 'NotSupportedError' ? 'The element has no supported sources.' : b));
            });
            return;
        }
        if (kind === 'source') {
            var source = sources.get(target);
            if (source) fire(source, a);
            return;
        }
        if (kind === 'buffer') {
            var buffer = buffers.get(target);
            if (buffer) fire(buffer, a);
            return;
        }
        if (kind === 'list') {
            // b: 0 sourceBuffers, 1 activeSourceBuffers.
            var owner = sources.get(target);
            if (!owner) return;
            var list = b ? owner._lists.active : owner._lists.all;
            refreshIndices(list);
            fire(list, a);
        }
    }

    return {
        element: element, video: video, Audio: Audio, TimeRanges: TimeRanges, MediaError: MediaError, MediaSource: MediaSource,
        SourceBuffer: SourceBuffer, SourceBufferList: SourceBufferList, VideoPlaybackQuality: VideoPlaybackQuality, hook: hook,
        createObjectURL: createObjectURL, isMediaSource: function (value) { return value instanceof MediaSource; },
        revokeObjectURL: function (url) { M.urlRevoke(String(url)); }
    };
})
