// WHATWG Streams (#75): ReadableStream (default reader and controller, tee, pipes, async
// iteration, ReadableStream.from), WritableStream, TransformStream, the two queuing strategies,
// TextEncoderStream and TextDecoderStream. Read into a page the first time it names one of
// them, or when a Response body is first touched as a stream (net.js). Called with (native,
// shared); shared.intrinsics are Promise and friends as the prelude found them, before any page
// script could patch them (pages patch Promise.prototype.then, and the standard says the
// streams machinery must not see that).
//
// The algorithms are the standard's, step for step and under its names (minus the "Readable"
// / "Writable" prefixes where the section makes it obvious), so a failing WPT subtest maps
// back to a numbered step. Internal state lives in a plain record per object, reached through
// a symbol-keyed slot; records point at records, the public object is record.object. All of it
// is page heap: chunks queued in a stream die with the page like any other JS value.
//
// Left out, on purpose (each costs more than real pages ask of it today):
//   - byte streams: new ReadableStream({type: 'bytes'}) gets a default controller instead (a
//     page that only enqueues Uint8Arrays works; controller.byobRequest and getReader({mode:
//     'byob'}) do not exist, the latter is a TypeError as for any non-byte stream);
//   - transferring streams with postMessage;
//   - TextDecoderStream decodes what TextDecoder does: UTF-8 only.
(function (native, shared) {
    'use strict';
    var intrinsics = shared.intrinsics;
    var IntrinsicPromise = intrinsics.Promise;
    var promiseThen = intrinsics.then;
    var promiseResolve = intrinsics.resolve;
    var promiseReject = intrinsics.reject;
    var SLOT = Symbol('[[streams]]');

    // ---- promises the way the standard says them --------------------------------------------

    // WebIDL's "a promise resolved with": always a new promise, so a promise passed in is
    // adopted two jobs later rather than handed back as it is (PromiseResolve would). Stream
    // start-up order depends on those two jobs (TransformStream's start vs an early cancel).
    function resolvedWith(value) {
        if (value === null || (typeof value !== 'object' && typeof value !== 'function'))
            return promiseResolve.call(IntrinsicPromise, value);
        return new IntrinsicPromise(function (resolve) {
            resolve(value);
        });
    }
    function rejectedWith(reason) {
        return promiseReject.call(IntrinsicPromise, reason);
    }
    function then(promise, onFulfilled, onRejected) {
        return promiseThen.call(promise, onFulfilled, onRejected);
    }
    function ignore() {
    }
    // [[PromiseIsHandled]] = true: nobody is told about this rejection.
    function markHandled(promise) {
        promiseThen.call(promise, undefined, ignore);
    }
    // "Upon fulfillment / rejection of p": a reaction whose own result nobody reads.
    function upon(promise, onFulfilled, onRejected) {
        markHandled(promiseThen.call(promise, onFulfilled, onRejected));
    }
    // A promise with its resolving functions and whether it settled (the standard asks "is
    // this promise still pending" in a few places).
    function deferred() {
        var record = { promise: undefined, resolveFunction: undefined, rejectFunction: undefined, state: 'pending' };
        record.promise = new IntrinsicPromise(function (resolve, reject) {
            record.resolveFunction = resolve;
            record.rejectFunction = reject;
        });
        return record;
    }
    function deferredResolved(value) {
        return { promise: resolvedWith(value), resolveFunction: ignore, rejectFunction: ignore, state: 'fulfilled' };
    }
    function deferredRejected(reason) {
        return { promise: rejectedWith(reason), resolveFunction: ignore, rejectFunction: ignore, state: 'rejected' };
    }
    function settle(record, value) {
        if (record.state !== 'pending')
            return;
        record.state = 'fulfilled';
        record.resolveFunction(value);
    }
    function fail(record, reason) {
        if (record.state !== 'pending')
            return;
        record.state = 'rejected';
        record.rejectFunction(reason);
    }
    function returnUndefined() {
        return undefined;
    }
    function resolvedUndefined() {
        return resolvedWith(undefined);
    }
    function sizeOne() {
        return 1;
    }
    // A callback the page gave, called the way WebIDL calls a promise-returning one: a throw
    // becomes a rejected promise.
    function invokeForPromise(callback, thisArgument, argumentList) {
        try {
            return resolvedWith(intrinsics.apply(callback, thisArgument, argumentList));
        } catch (error) {
            return rejectedWith(error);
        }
    }
    function iteratorResult(value, done) {
        return { value: value, done: done };
    }
    function queueMicrotaskSteps(steps) {
        promiseThen.call(resolvedWith(undefined), steps);
    }

    // ---- slots, brand checks, WebIDL-shaped interfaces -----------------------------------------

    function attach(object, record) {
        Object.defineProperty(object, SLOT, { value: record });
        record.object = object;
        return record;
    }
    function recordOf(object, kind) {
        if (object === null || (typeof object !== 'object' && typeof object !== 'function'))
            return undefined;
        var record = object[SLOT];
        if (record === undefined || record.kind !== kind || record.object !== object)
            return undefined;
        return record;
    }
    function illegal(interfaceName, member) {
        return new TypeError("Failed to execute '" + member + "' on '" + interfaceName + "': Illegal invocation");
    }
    function thisRecord(object, kind, member) {
        var record = recordOf(object, kind);
        if (record === undefined)
            throw illegal(kind, member);
        return record;
    }
    // Operations and attributes are enumerable on WebIDL prototypes; the members object uses
    // method and accessor syntax so names, lengths and constructibility come out right.
    function defineInterface(constructor, members, tag) {
        var prototype = constructor.prototype;
        Object.getOwnPropertyNames(members).forEach(function (name) {
            var descriptor = Object.getOwnPropertyDescriptor(members, name);
            descriptor.enumerable = true;
            descriptor.configurable = true;
            if ('value' in descriptor)
                descriptor.writable = true;
            Object.defineProperty(prototype, name, descriptor);
        });
        Object.defineProperty(prototype, Symbol.toStringTag, { value: tag, configurable: true });
        Object.defineProperty(constructor, 'prototype', { writable: false, enumerable: false, configurable: false });
    }
    function isObject(value) {
        return value !== null && (typeof value === 'object' || typeof value === 'function');
    }
    // A dictionary argument: undefined and null are the empty dictionary, other non-objects a TypeError.
    function dictionary(value, context) {
        if (value === undefined || value === null)
            return null;
        if (!isObject(value))
            throw new TypeError(context + ': the argument is not an object.');
        return value;
    }
    function callbackMember(source, name, context) {
        var value = source[name];
        if (value === undefined)
            return undefined;
        if (typeof value !== 'function')
            throw new TypeError(context + ": member '" + name + "' is not a function.");
        return value;
    }

    // ---- queue-with-sizes ----------------------------------------------------------------------

    function resetQueue(container) {
        container.queue = [];
        container.queueHead = 0;
        container.queueTotalSize = 0;
    }
    function queueLength(container) {
        return container.queue.length - container.queueHead;
    }
    function enqueueValueWithSize(container, value, size) {
        if (typeof size !== 'number' || size !== size || size < 0)
            throw new RangeError('The return value of a queuing strategy size function must be a non-negative, non-NaN number.');
        if (size === Infinity)
            throw new RangeError('The return value of a queuing strategy size function must be finite.');
        container.queue.push({ value: value, size: size });
        container.queueTotalSize += size;
    }
    function dequeueValue(container) {
        var pair = container.queue[container.queueHead];
        container.queue[container.queueHead] = undefined;
        container.queueHead++;
        if (container.queueHead === container.queue.length) {
            container.queue = [];
            container.queueHead = 0;
        } else if (container.queueHead > 1024 && container.queueHead * 2 > container.queue.length) {
            // Taken from the front by index; compact now and then so a long-lived queue does
            // not keep its consumed half alive.
            container.queue = container.queue.slice(container.queueHead);
            container.queueHead = 0;
        }
        container.queueTotalSize -= pair.size;
        if (container.queueTotalSize < 0)
            container.queueTotalSize = 0;  // floating-point drift (floating-point-total-queue-size tests)
        return pair.value;
    }
    function peekQueueValue(container) {
        return container.queue[container.queueHead].value;
    }

    // ---- queuing strategies --------------------------------------------------------------------

    // QueuingStrategy, converted at the IDL layer: highWaterMark read and made a number before
    // size is read.
    function convertStrategy(strategy, context) {
        var converted = { highWaterMark: undefined, size: undefined };
        var source = dictionary(strategy, context);
        if (source === null)
            return converted;
        var highWaterMark = source.highWaterMark;
        if (highWaterMark !== undefined)
            converted.highWaterMark = +highWaterMark;
        converted.size = callbackMember(source, 'size', context);
        return converted;
    }
    function extractHighWaterMark(strategy, defaultHighWaterMark) {
        if (strategy.highWaterMark === undefined)
            return defaultHighWaterMark;
        var highWaterMark = strategy.highWaterMark;
        if (highWaterMark !== highWaterMark || highWaterMark < 0)
            throw new RangeError('Invalid highWaterMark');
        return highWaterMark;
    }
    function extractSizeAlgorithm(strategy) {
        var size = strategy.size;
        if (size === undefined)
            return sizeOne;
        return function (chunk) {
            return +intrinsics.apply(size, undefined, [chunk]);
        };
    }

    // The size functions are one per realm and not constructors (method syntax).
    var byteLengthSize = ({ size(chunk) { return chunk.byteLength; } }).size;
    var countSize = ({ size() { return 1; } }).size;

    function convertStrategyInit(init, context) {
        if (!isObject(init))
            throw new TypeError(context + ": parameter 1 is not an object (QueuingStrategyInit).");
        var highWaterMark = init.highWaterMark;
        if (highWaterMark === undefined)
            throw new TypeError(context + ": required member highWaterMark is undefined.");
        return +highWaterMark;
    }
    function ByteLengthQueuingStrategy(init) {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'ByteLengthQueuingStrategy': Please use the 'new' operator");
        var highWaterMark = convertStrategyInit(init, "Failed to construct 'ByteLengthQueuingStrategy'");
        attach(this, { kind: 'ByteLengthQueuingStrategy', object: undefined, highWaterMark: highWaterMark });
    }
    defineInterface(ByteLengthQueuingStrategy, {
        get highWaterMark() { return thisRecord(this, 'ByteLengthQueuingStrategy', 'highWaterMark').highWaterMark; },
        get size() {
            thisRecord(this, 'ByteLengthQueuingStrategy', 'size');
            return byteLengthSize;
        }
    }, 'ByteLengthQueuingStrategy');
    function CountQueuingStrategy(init) {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'CountQueuingStrategy': Please use the 'new' operator");
        var highWaterMark = convertStrategyInit(init, "Failed to construct 'CountQueuingStrategy'");
        attach(this, { kind: 'CountQueuingStrategy', object: undefined, highWaterMark: highWaterMark });
    }
    defineInterface(CountQueuingStrategy, {
        get highWaterMark() { return thisRecord(this, 'CountQueuingStrategy', 'highWaterMark').highWaterMark; },
        get size() {
            thisRecord(this, 'CountQueuingStrategy', 'size');
            return countSize;
        }
    }, 'CountQueuingStrategy');

    // ==== ReadableStream ==========================================================================

    function ReadableStream(underlyingSource = undefined, strategy = undefined) {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'ReadableStream': Please use the 'new' operator");
        var context = "Failed to construct 'ReadableStream'";
        if (underlyingSource !== undefined && !isObject(underlyingSource))
            throw new TypeError(context + ': parameter 1 is not an object.');
        var convertedStrategy = convertStrategy(strategy, context);
        if (underlyingSource === undefined)
            underlyingSource = null;
        var source = { cancel: undefined, pull: undefined, start: undefined, type: undefined };
        if (underlyingSource !== null) {
            var chunkSize = underlyingSource.autoAllocateChunkSize;
            if (chunkSize !== undefined) {
                chunkSize = +chunkSize;
                if (!isFinite(chunkSize) || Math.trunc(chunkSize) < 0 || Math.trunc(chunkSize) > Number.MAX_SAFE_INTEGER)
                    throw new TypeError(context + ': autoAllocateChunkSize is outside the accepted range.');
            }
            source.cancel = callbackMember(underlyingSource, 'cancel', context);
            source.pull = callbackMember(underlyingSource, 'pull', context);
            source.start = callbackMember(underlyingSource, 'start', context);
            var type = underlyingSource.type;
            if (type !== undefined) {
                type = `${type}`;
                if (type !== 'bytes')
                    throw new TypeError(context + ": The provided value '" + type + "' is not a valid enum value of type ReadableStreamType.");
                source.type = type;
            }
        }
        var stream = initializeReadableStream(this);
        if (source.type === 'bytes') {
            // Byte streams are left out (top of file): a default controller, with the byte
            // stream's strategy rules.
            if (convertedStrategy.size !== undefined)
                throw new RangeError('The strategy for a byte stream cannot have a size function');
            setUpReadableStreamDefaultControllerFromUnderlyingSource(stream, underlyingSource, source, extractHighWaterMark(convertedStrategy, 0), sizeOne);
            return;
        }
        var sizeAlgorithm = extractSizeAlgorithm(convertedStrategy);
        var highWaterMark = extractHighWaterMark(convertedStrategy, 1);
        setUpReadableStreamDefaultControllerFromUnderlyingSource(stream, underlyingSource, source, highWaterMark, sizeAlgorithm);
    }

    function initializeReadableStream(object) {
        return attach(object, { kind: 'ReadableStream', object: undefined, state: 'readable', reader: undefined, storedError: undefined,
                                disturbed: false, controller: undefined });
    }

    function createReadableStream(startAlgorithm, pullAlgorithm, cancelAlgorithm, highWaterMark, sizeAlgorithm) {
        var stream = initializeReadableStream(Object.create(ReadableStream.prototype));
        var controller = newReadableStreamDefaultController();
        setUpReadableStreamDefaultController(stream, controller, startAlgorithm, pullAlgorithm, cancelAlgorithm,
                                             highWaterMark === undefined ? 1 : highWaterMark, sizeAlgorithm === undefined ? sizeOne : sizeAlgorithm);
        return stream;
    }

    function readableStreamLocked(stream) {
        return stream.reader !== undefined;
    }

    function readableStreamCancel(stream, reason) {
        stream.disturbed = true;
        if (stream.state === 'closed')
            return resolvedWith(undefined);
        if (stream.state === 'errored')
            return rejectedWith(stream.storedError);
        readableStreamClose(stream);
        var sourceCancelPromise = readableStreamDefaultControllerCancelSteps(stream.controller, reason);
        return then(sourceCancelPromise, returnUndefined);
    }

    function readableStreamClose(stream) {
        stream.state = 'closed';
        var reader = stream.reader;
        if (reader === undefined)
            return;
        settle(reader.closed, undefined);
        var readRequests = reader.readRequests;
        reader.readRequests = [];
        for (var index = 0; index < readRequests.length; index++)
            readRequests[index].closeSteps();
    }

    function readableStreamError(stream, error) {
        stream.state = 'errored';
        stream.storedError = error;
        var reader = stream.reader;
        if (reader === undefined)
            return;
        fail(reader.closed, error);
        markHandled(reader.closed.promise);
        readableStreamDefaultReaderErrorReadRequests(reader, error);
    }

    function readableStreamFulfillReadRequest(stream, chunk, done) {
        var reader = stream.reader;
        var readRequest = reader.readRequests.shift();
        if (done)
            readRequest.closeSteps();
        else
            readRequest.chunkSteps(chunk);
    }

    function readableStreamGetNumReadRequests(stream) {
        return stream.reader.readRequests.length;
    }

    // ---- ReadableStreamDefaultReader -----------------------------------------------------------

    function ReadableStreamDefaultReader(stream) {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': Please use the 'new' operator");
        var streamRecord = recordOf(stream, 'ReadableStream');
        if (streamRecord === undefined)
            throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': parameter 1 is not of type 'ReadableStream'.");
        setUpReadableStreamDefaultReader(newReaderRecord(this), streamRecord);
    }
    function newReaderRecord(object) {
        return attach(object, { kind: 'ReadableStreamDefaultReader', object: undefined, stream: undefined, closed: undefined, readRequests: [] });
    }

    function acquireReadableStreamDefaultReader(stream) {
        var reader = newReaderRecord(Object.create(ReadableStreamDefaultReader.prototype));
        setUpReadableStreamDefaultReader(reader, stream);
        return reader;
    }

    function setUpReadableStreamDefaultReader(reader, stream) {
        if (readableStreamLocked(stream))
            throw new TypeError('This stream has already been locked for exclusive reading by another reader');
        readableStreamReaderGenericInitialize(reader, stream);
        reader.readRequests = [];
    }

    function readableStreamReaderGenericInitialize(reader, stream) {
        reader.stream = stream;
        stream.reader = reader;
        if (stream.state === 'readable') {
            reader.closed = deferred();
        } else if (stream.state === 'closed') {
            reader.closed = deferredResolved(undefined);
        } else {
            reader.closed = deferredRejected(stream.storedError);
            markHandled(reader.closed.promise);
        }
    }

    function readableStreamReaderGenericCancel(reader, reason) {
        return readableStreamCancel(reader.stream, reason);
    }

    function readableStreamReaderGenericRelease(reader) {
        var stream = reader.stream;
        var error = new TypeError('Releasing the reader: the stream is no longer locked to it');
        if (stream.state === 'readable')
            fail(reader.closed, error);
        else
            reader.closed = deferredRejected(error);
        markHandled(reader.closed.promise);
        stream.reader = undefined;
        reader.stream = undefined;
    }

    function readableStreamDefaultReaderRelease(reader) {
        readableStreamReaderGenericRelease(reader);
        readableStreamDefaultReaderErrorReadRequests(reader, new TypeError('The reader was released'));
    }

    function readableStreamDefaultReaderErrorReadRequests(reader, error) {
        var readRequests = reader.readRequests;
        reader.readRequests = [];
        for (var index = 0; index < readRequests.length; index++)
            readRequests[index].errorSteps(error);
    }

    // readRequest: { chunkSteps(chunk), closeSteps(), errorSteps(error) }.
    function readableStreamDefaultReaderRead(reader, readRequest) {
        var stream = reader.stream;
        stream.disturbed = true;
        if (stream.state === 'closed')
            readRequest.closeSteps();
        else if (stream.state === 'errored')
            readRequest.errorSteps(stream.storedError);
        else
            readableStreamDefaultControllerPullSteps(stream.controller, readRequest);
    }

    defineInterface(ReadableStreamDefaultReader, {
        get closed() {
            var reader = recordOf(this, 'ReadableStreamDefaultReader');
            if (reader === undefined)
                return rejectedWith(illegal('ReadableStreamDefaultReader', 'closed'));
            return reader.closed.promise;
        },
        cancel(reason = undefined) {
            var reader = recordOf(this, 'ReadableStreamDefaultReader');
            if (reader === undefined)
                return rejectedWith(illegal('ReadableStreamDefaultReader', 'cancel'));
            if (reader.stream === undefined)
                return rejectedWith(new TypeError('This readable stream reader has been released and cannot be used to cancel its previous owner stream'));
            return readableStreamReaderGenericCancel(reader, reason);
        },
        read() {
            var reader = recordOf(this, 'ReadableStreamDefaultReader');
            if (reader === undefined)
                return rejectedWith(illegal('ReadableStreamDefaultReader', 'read'));
            if (reader.stream === undefined)
                return rejectedWith(new TypeError('This readable stream reader has been released and cannot be used to read from its previous owner stream'));
            var promise = deferred();
            readableStreamDefaultReaderRead(reader, {
                chunkSteps: function (chunk) { settle(promise, iteratorResult(chunk, false)); },
                closeSteps: function () { settle(promise, iteratorResult(undefined, true)); },
                errorSteps: function (error) { fail(promise, error); }
            });
            return promise.promise;
        },
        releaseLock() {
            var reader = thisRecord(this, 'ReadableStreamDefaultReader', 'releaseLock');
            if (reader.stream === undefined)
                return;
            readableStreamDefaultReaderRelease(reader);
        }
    }, 'ReadableStreamDefaultReader');

    // ---- ReadableStreamDefaultController -------------------------------------------------------

    function ReadableStreamDefaultController() {
        throw new TypeError('Illegal constructor');
    }
    function newReadableStreamDefaultController() {
        var controller = attach(Object.create(ReadableStreamDefaultController.prototype), {
            kind: 'ReadableStreamDefaultController', object: undefined, stream: undefined, queue: undefined, queueHead: 0, queueTotalSize: 0,
            started: false, closeRequested: false, pullAgain: false, pulling: false, strategySizeAlgorithm: undefined,
            strategyHighWaterMark: 0, pullAlgorithm: undefined, cancelAlgorithm: undefined
        });
        resetQueue(controller);
        return controller;
    }

    function setUpReadableStreamDefaultControllerFromUnderlyingSource(stream, underlyingSource, source, highWaterMark, sizeAlgorithm) {
        var controller = newReadableStreamDefaultController();
        var startAlgorithm = returnUndefined;
        var pullAlgorithm = resolvedUndefined;
        var cancelAlgorithm = resolvedUndefined;
        if (source.start !== undefined) {
            var start = source.start;
            startAlgorithm = function () { return intrinsics.apply(start, underlyingSource, [controller.object]); };
        }
        if (source.pull !== undefined) {
            var pull = source.pull;
            pullAlgorithm = function () { return invokeForPromise(pull, underlyingSource, [controller.object]); };
        }
        if (source.cancel !== undefined) {
            var cancel = source.cancel;
            cancelAlgorithm = function (reason) { return invokeForPromise(cancel, underlyingSource, [reason]); };
        }
        setUpReadableStreamDefaultController(stream, controller, startAlgorithm, pullAlgorithm, cancelAlgorithm, highWaterMark, sizeAlgorithm);
    }

    function setUpReadableStreamDefaultController(stream, controller, startAlgorithm, pullAlgorithm, cancelAlgorithm, highWaterMark, sizeAlgorithm) {
        controller.stream = stream;
        resetQueue(controller);
        controller.started = false;
        controller.closeRequested = false;
        controller.pullAgain = false;
        controller.pulling = false;
        controller.strategySizeAlgorithm = sizeAlgorithm;
        controller.strategyHighWaterMark = highWaterMark;
        controller.pullAlgorithm = pullAlgorithm;
        controller.cancelAlgorithm = cancelAlgorithm;
        stream.controller = controller;
        var startResult = startAlgorithm();
        var startPromise = resolvedWith(startResult);
        upon(startPromise, function () {
            controller.started = true;
            readableStreamDefaultControllerCallPullIfNeeded(controller);
        }, function (reason) {
            readableStreamDefaultControllerError(controller, reason);
        });
    }

    function readableStreamDefaultControllerCallPullIfNeeded(controller) {
        if (!readableStreamDefaultControllerShouldCallPull(controller))
            return;
        if (controller.pulling) {
            controller.pullAgain = true;
            return;
        }
        controller.pulling = true;
        var pullPromise = controller.pullAlgorithm();
        upon(pullPromise, function () {
            controller.pulling = false;
            if (controller.pullAgain) {
                controller.pullAgain = false;
                readableStreamDefaultControllerCallPullIfNeeded(controller);
            }
        }, function (error) {
            readableStreamDefaultControllerError(controller, error);
        });
    }

    function readableStreamDefaultControllerShouldCallPull(controller) {
        var stream = controller.stream;
        if (!readableStreamDefaultControllerCanCloseOrEnqueue(controller))
            return false;
        if (!controller.started)
            return false;
        if (readableStreamLocked(stream) && readableStreamGetNumReadRequests(stream) > 0)
            return true;
        return readableStreamDefaultControllerGetDesiredSize(controller) > 0;
    }

    function readableStreamDefaultControllerClearAlgorithms(controller) {
        controller.pullAlgorithm = undefined;
        controller.cancelAlgorithm = undefined;
        controller.strategySizeAlgorithm = undefined;
    }

    function readableStreamDefaultControllerClose(controller) {
        if (!readableStreamDefaultControllerCanCloseOrEnqueue(controller))
            return;
        var stream = controller.stream;
        controller.closeRequested = true;
        if (queueLength(controller) === 0) {
            readableStreamDefaultControllerClearAlgorithms(controller);
            readableStreamClose(stream);
        }
    }

    function readableStreamDefaultControllerEnqueue(controller, chunk) {
        if (!readableStreamDefaultControllerCanCloseOrEnqueue(controller))
            return;
        var stream = controller.stream;
        if (readableStreamLocked(stream) && readableStreamGetNumReadRequests(stream) > 0) {
            readableStreamFulfillReadRequest(stream, chunk, false);
        } else {
            var chunkSize;
            try {
                chunkSize = controller.strategySizeAlgorithm(chunk);
            } catch (error) {
                readableStreamDefaultControllerError(controller, error);
                throw error;
            }
            try {
                enqueueValueWithSize(controller, chunk, chunkSize);
            } catch (error) {
                readableStreamDefaultControllerError(controller, error);
                throw error;
            }
        }
        readableStreamDefaultControllerCallPullIfNeeded(controller);
    }

    function readableStreamDefaultControllerError(controller, error) {
        var stream = controller.stream;
        if (stream.state !== 'readable')
            return;
        resetQueue(controller);
        readableStreamDefaultControllerClearAlgorithms(controller);
        readableStreamError(stream, error);
    }

    function readableStreamDefaultControllerGetDesiredSize(controller) {
        var state = controller.stream.state;
        if (state === 'errored')
            return null;
        if (state === 'closed')
            return 0;
        return controller.strategyHighWaterMark - controller.queueTotalSize;
    }

    function readableStreamDefaultControllerHasBackpressure(controller) {
        return !readableStreamDefaultControllerShouldCallPull(controller);
    }

    function readableStreamDefaultControllerCanCloseOrEnqueue(controller) {
        return !controller.closeRequested && controller.stream.state === 'readable';
    }

    function readableStreamDefaultControllerCancelSteps(controller, reason) {
        resetQueue(controller);
        var result = controller.cancelAlgorithm(reason);
        readableStreamDefaultControllerClearAlgorithms(controller);
        return result;
    }

    function readableStreamDefaultControllerPullSteps(controller, readRequest) {
        var stream = controller.stream;
        if (queueLength(controller) > 0) {
            var chunk = dequeueValue(controller);
            if (controller.closeRequested && queueLength(controller) === 0) {
                readableStreamDefaultControllerClearAlgorithms(controller);
                readableStreamClose(stream);
            } else {
                readableStreamDefaultControllerCallPullIfNeeded(controller);
            }
            readRequest.chunkSteps(chunk);
        } else {
            stream.reader.readRequests.push(readRequest);
            readableStreamDefaultControllerCallPullIfNeeded(controller);
        }
    }

    defineInterface(ReadableStreamDefaultController, {
        get desiredSize() {
            return readableStreamDefaultControllerGetDesiredSize(thisRecord(this, 'ReadableStreamDefaultController', 'desiredSize'));
        },
        close() {
            var controller = thisRecord(this, 'ReadableStreamDefaultController', 'close');
            if (!readableStreamDefaultControllerCanCloseOrEnqueue(controller))
                throw new TypeError('The stream is not in a state that permits close');
            readableStreamDefaultControllerClose(controller);
        },
        enqueue(chunk = undefined) {
            var controller = thisRecord(this, 'ReadableStreamDefaultController', 'enqueue');
            if (!readableStreamDefaultControllerCanCloseOrEnqueue(controller))
                throw new TypeError('The stream is not in a state that permits enqueue');
            readableStreamDefaultControllerEnqueue(controller, chunk);
        },
        error(error = undefined) {
            readableStreamDefaultControllerError(thisRecord(this, 'ReadableStreamDefaultController', 'error'), error);
        }
    }, 'ReadableStreamDefaultController');

    // ---- tee -----------------------------------------------------------------------------------

    function readableStreamDefaultTee(stream) {
        var reader = acquireReadableStreamDefaultReader(stream);
        var reading = false;
        var readAgain = false;
        var canceled1 = false;
        var canceled2 = false;
        var reason1;
        var reason2;
        var branch1;
        var branch2;
        var cancelPromise = deferred();
        function pullAlgorithm() {
            if (reading) {
                readAgain = true;
                return resolvedWith(undefined);
            }
            reading = true;
            readableStreamDefaultReaderRead(reader, {
                chunkSteps: function (chunk) {
                    // A microtask later, so an error that comes right after the chunk is seen
                    // before the chunk goes on.
                    queueMicrotaskSteps(function () {
                        readAgain = false;
                        if (!canceled1)
                            readableStreamDefaultControllerEnqueue(branch1.controller, chunk);
                        if (!canceled2)
                            readableStreamDefaultControllerEnqueue(branch2.controller, chunk);
                        reading = false;
                        if (readAgain)
                            pullAlgorithm();
                    });
                },
                closeSteps: function () {
                    reading = false;
                    if (!canceled1)
                        readableStreamDefaultControllerClose(branch1.controller);
                    if (!canceled2)
                        readableStreamDefaultControllerClose(branch2.controller);
                    if (!canceled1 || !canceled2)
                        settle(cancelPromise, undefined);
                },
                errorSteps: function () {
                    reading = false;
                }
            });
            return resolvedWith(undefined);
        }
        function cancel1Algorithm(reason) {
            canceled1 = true;
            reason1 = reason;
            if (canceled2) {
                var cancelResult = readableStreamCancel(stream, [reason1, reason2]);
                settle(cancelPromise, cancelResult);
            }
            return cancelPromise.promise;
        }
        function cancel2Algorithm(reason) {
            canceled2 = true;
            reason2 = reason;
            if (canceled1) {
                var cancelResult = readableStreamCancel(stream, [reason1, reason2]);
                settle(cancelPromise, cancelResult);
            }
            return cancelPromise.promise;
        }
        branch1 = createReadableStream(returnUndefined, pullAlgorithm, cancel1Algorithm);
        branch2 = createReadableStream(returnUndefined, pullAlgorithm, cancel2Algorithm);
        upon(reader.closed.promise, undefined, function (error) {
            readableStreamDefaultControllerError(branch1.controller, error);
            readableStreamDefaultControllerError(branch2.controller, error);
            if (!canceled1 || !canceled2)
                settle(cancelPromise, undefined);
        });
        return [branch1, branch2];
    }

    // ---- pipeTo --------------------------------------------------------------------------------

    function readableStreamPipeTo(source, destination, preventClose, preventAbort, preventCancel, signal) {
        var reader = acquireReadableStreamDefaultReader(source);
        var writer = acquireWritableStreamDefaultWriter(destination);
        source.disturbed = true;
        var shuttingDown = false;
        var currentWrite = resolvedWith(undefined);
        var result = deferred();
        var abortAlgorithm;

        function finalize(isError, error) {
            writableStreamDefaultWriterRelease(writer);
            readableStreamDefaultReaderRelease(reader);
            if (signal !== undefined)
                signal.removeEventListener('abort', abortAlgorithm);
            if (isError)
                fail(result, error);
            else
                settle(result, undefined);
            return null;
        }
        function waitForWritesToFinish() {
            // Another write may have started while this one was awaited: wait for that too.
            var oldCurrentWrite = currentWrite;
            return then(currentWrite, function () {
                return oldCurrentWrite !== currentWrite ? waitForWritesToFinish() : undefined;
            });
        }
        function shutdownWithAnAction(action, originalIsError, originalError) {
            if (shuttingDown)
                return;
            shuttingDown = true;
            function doTheRest() {
                upon(action(), function () {
                    return finalize(originalIsError, originalError);
                }, function (newError) {
                    return finalize(true, newError);
                });
                return null;
            }
            if (destination.state === 'writable' && !writableStreamCloseQueuedOrInFlight(destination))
                upon(waitForWritesToFinish(), doTheRest);
            else
                doTheRest();
        }
        function shutdown(isError, error) {
            if (shuttingDown)
                return;
            shuttingDown = true;
            if (destination.state === 'writable' && !writableStreamCloseQueuedOrInFlight(destination)) {
                upon(waitForWritesToFinish(), function () {
                    return finalize(isError, error);
                });
            } else {
                finalize(isError, error);
            }
        }

        if (signal !== undefined) {
            abortAlgorithm = function () {
                var error = signal.reason;
                var actions = [];
                if (!preventAbort) {
                    actions.push(function () {
                        if (destination.state === 'writable')
                            return writableStreamAbort(destination, error);
                        return resolvedWith(undefined);
                    });
                }
                if (!preventCancel) {
                    actions.push(function () {
                        if (source.state === 'readable')
                            return readableStreamCancel(source, error);
                        return resolvedWith(undefined);
                    });
                }
                shutdownWithAnAction(function () {
                    return waitForAll(actions.map(function (action) { return action(); }));
                }, true, error);
            };
            if (signal.aborted) {
                abortAlgorithm();
                return result.promise;
            }
            signal.addEventListener('abort', abortAlgorithm);
        }

        function pipeStep() {
            if (shuttingDown)
                return resolvedWith(true);
            return then(writer.ready.promise, function () {
                if (shuttingDown)
                    return true;
                var read = deferred();
                readableStreamDefaultReaderRead(reader, {
                    chunkSteps: function (chunk) {
                        // A microtask later: an enqueue() that fulfils this read must not run
                        // the sink's write() inside the enqueue call.
                        queueMicrotaskSteps(function () {
                            currentWrite = then(writableStreamDefaultWriterWrite(writer, chunk), undefined, ignore);
                            settle(read, false);
                        });
                    },
                    closeSteps: function () { settle(read, true); },
                    errorSteps: function (error) { fail(read, error); }
                });
                return read.promise;
            });
        }
        function pipeLoop() {
            var loop = deferred();
            function next(done) {
                if (done)
                    settle(loop, undefined);
                else
                    promiseThen.call(pipeStep(), next, function (error) { fail(loop, error); });
            }
            next(false);
            return loop.promise;
        }

        // Errors must be propagated forward.
        if (source.state === 'errored') {
            if (!preventAbort)
                shutdownWithAnAction(function () { return writableStreamAbort(destination, source.storedError); }, true, source.storedError);
            else
                shutdown(true, source.storedError);
        } else {
            upon(reader.closed.promise, undefined, function (storedError) {
                if (!preventAbort)
                    shutdownWithAnAction(function () { return writableStreamAbort(destination, storedError); }, true, storedError);
                else
                    shutdown(true, storedError);
                return null;
            });
        }
        // Errors must be propagated backward.
        if (destination.state === 'errored') {
            if (!preventCancel)
                shutdownWithAnAction(function () { return readableStreamCancel(source, destination.storedError); }, true, destination.storedError);
            else
                shutdown(true, destination.storedError);
        } else {
            upon(writer.closed.promise, undefined, function (storedError) {
                if (!preventCancel)
                    shutdownWithAnAction(function () { return readableStreamCancel(source, storedError); }, true, storedError);
                else
                    shutdown(true, storedError);
                return null;
            });
        }
        // Closing must be propagated forward.
        if (source.state === 'closed') {
            if (!preventClose)
                shutdownWithAnAction(function () { return writableStreamDefaultWriterCloseWithErrorPropagation(writer); });
            else
                shutdown();
        } else {
            upon(reader.closed.promise, function () {
                if (!preventClose)
                    shutdownWithAnAction(function () { return writableStreamDefaultWriterCloseWithErrorPropagation(writer); });
                else
                    shutdown();
                return null;
            });
        }
        // Closing must be propagated backward.
        if (writableStreamCloseQueuedOrInFlight(destination) || destination.state === 'closed') {
            var destinationClosed = new TypeError('the destination writable stream closed before all data could be piped to it');
            if (!preventCancel)
                shutdownWithAnAction(function () { return readableStreamCancel(source, destinationClosed); }, true, destinationClosed);
            else
                shutdown(true, destinationClosed);
        }
        markHandled(pipeLoop());
        return result.promise;
    }

    // Promise.all over intrinsic promises, without the page's Promise.all or then.
    function waitForAll(promises) {
        var all = deferred();
        var remaining = promises.length;
        var values = new Array(promises.length);
        if (remaining === 0) {
            settle(all, values);
            return all.promise;
        }
        promises.forEach(function (promise, index) {
            promiseThen.call(promise, function (value) {
                values[index] = value;
                remaining--;
                if (remaining === 0)
                    settle(all, values);
            }, function (reason) {
                fail(all, reason);
            });
        });
        return all.promise;
    }

    // ---- async iteration -----------------------------------------------------------------------

    var END_OF_ITERATION = {};
    var AsyncIteratorPrototype = Object.getPrototypeOf(Object.getPrototypeOf(async function* () {}).prototype);
    var ReadableStreamAsyncIteratorPrototype = Object.create(AsyncIteratorPrototype);

    function asyncIteratorGetNext(iterator) {
        var reader = iterator.reader;
        var promise = deferred();
        readableStreamDefaultReaderRead(reader, {
            chunkSteps: function (chunk) { settle(promise, chunk); },
            closeSteps: function () {
                readableStreamDefaultReaderRelease(reader);
                settle(promise, END_OF_ITERATION);
            },
            errorSteps: function (error) {
                readableStreamDefaultReaderRelease(reader);
                fail(promise, error);
            }
        });
        return promise.promise;
    }
    function asyncIteratorReturn(iterator, value) {
        var reader = iterator.reader;
        if (!iterator.preventCancel) {
            var result = readableStreamReaderGenericCancel(reader, value);
            readableStreamDefaultReaderRelease(reader);
            return result;
        }
        readableStreamDefaultReaderRelease(reader);
        return resolvedWith(undefined);
    }

    var iteratorMembers = {
        next() {
            var iterator = recordOf(this, 'ReadableStreamAsyncIterator');
            if (iterator === undefined)
                return rejectedWith(new TypeError("next() called on an object that is not a ReadableStream async iterator"));
            function nextSteps() {
                if (iterator.finished)
                    return resolvedWith(iteratorResult(undefined, true));
                return then(asyncIteratorGetNext(iterator), function (next) {
                    iterator.ongoing = null;
                    if (next === END_OF_ITERATION) {
                        iterator.finished = true;
                        return iteratorResult(undefined, true);
                    }
                    return iteratorResult(next, false);
                }, function (reason) {
                    iterator.ongoing = null;
                    iterator.finished = true;
                    throw reason;
                });
            }
            var ongoing = iterator.ongoing;
            var after = ongoing !== null ? then(ongoing, nextSteps, nextSteps) : nextSteps();
            iterator.ongoing = after;
            return after;
        },
        return(value) {
            var iterator = recordOf(this, 'ReadableStreamAsyncIterator');
            if (iterator === undefined)
                return rejectedWith(new TypeError("return() called on an object that is not a ReadableStream async iterator"));
            function returnSteps() {
                if (iterator.finished)
                    return resolvedWith(iteratorResult(value, true));
                iterator.finished = true;
                return asyncIteratorReturn(iterator, value);
            }
            var ongoing = iterator.ongoing;
            iterator.ongoing = ongoing !== null ? then(ongoing, returnSteps, returnSteps) : returnSteps();
            return then(iterator.ongoing, function () { return iteratorResult(value, true); });
        }
    };
    Object.getOwnPropertyNames(iteratorMembers).forEach(function (name) {
        Object.defineProperty(ReadableStreamAsyncIteratorPrototype, name,
                              { value: iteratorMembers[name], writable: true, enumerable: true, configurable: true });
    });
    Object.defineProperty(ReadableStreamAsyncIteratorPrototype, Symbol.toStringTag, { value: 'ReadableStream AsyncIterator', configurable: true });

    // ---- ReadableStream.from -------------------------------------------------------------------

    function readableStreamFromIterable(asyncIterable) {
        var stream;
        var iterator;
        var nextMethod;
        // async iterable<any> at the IDL layer: a primitive (a string too) is a TypeError.
        if (!isObject(asyncIterable))
            throw new TypeError("Failed to execute 'from' on 'ReadableStream': The provided value is not an object.");
        var method = asyncIterable[Symbol.asyncIterator];
        if (method === undefined || method === null) {
            var syncMethod = asyncIterable[Symbol.iterator];
            if (syncMethod === undefined || syncMethod === null)
                throw new TypeError('ReadableStream.from: the argument is not async iterable');
            if (typeof syncMethod !== 'function')
                throw new TypeError('ReadableStream.from: Symbol.iterator is not a function');
            var syncIterator = intrinsics.apply(syncMethod, asyncIterable, []);
            if (!isObject(syncIterator))
                throw new TypeError('ReadableStream.from: the iterator is not an object');
            var syncNext = syncIterator.next;
            iterator = asyncFromSyncIterator(syncIterator, syncNext);
            nextMethod = iterator.next;
        } else {
            if (typeof method !== 'function')
                throw new TypeError('ReadableStream.from: Symbol.asyncIterator is not a function');
            iterator = intrinsics.apply(method, asyncIterable, []);
            if (!isObject(iterator))
                throw new TypeError('ReadableStream.from: the iterator is not an object');
            nextMethod = iterator.next;
        }
        function pullAlgorithm() {
            var nextResult;
            try {
                nextResult = intrinsics.apply(nextMethod, iterator, []);
            } catch (error) {
                return rejectedWith(error);
            }
            var nextPromise = resolvedWith(nextResult);
            return then(nextPromise, function (iterationResult) {
                if (!isObject(iterationResult))
                    throw new TypeError('The promise returned by the iterator.next() method must fulfill with an object');
                if (iterationResult.done) {
                    readableStreamDefaultControllerClose(stream.controller);
                } else {
                    readableStreamDefaultControllerEnqueue(stream.controller, iterationResult.value);
                }
            });
        }
        function cancelAlgorithm(reason) {
            var returnMethod;
            try {
                returnMethod = iterator['return'];
                if (returnMethod !== undefined && returnMethod !== null && typeof returnMethod !== 'function')
                    throw new TypeError('iterator.return is not a function');
            } catch (error) {
                return rejectedWith(error);
            }
            if (returnMethod === undefined || returnMethod === null)
                return resolvedWith(undefined);
            var returnResult;
            try {
                returnResult = intrinsics.apply(returnMethod, iterator, [reason]);
            } catch (error) {
                return rejectedWith(error);
            }
            return then(resolvedWith(returnResult), function (iterationResult) {
                if (!isObject(iterationResult))
                    throw new TypeError('The promise returned by the iterator.return() method must fulfill with an object');
                return undefined;
            });
        }
        stream = createReadableStream(returnUndefined, pullAlgorithm, cancelAlgorithm, 0);
        return stream;
    }
    // CreateAsyncFromSyncIterator, as far as ReadableStream.from reads it.
    function asyncFromSyncIterator(syncIterator, syncNext) {
        function unwrap(result) {
            if (!isObject(result))
                return rejectedWith(new TypeError('iterator result is not an object'));
            var done = !!result.done;
            return then(resolvedWith(result.value), function (value) { return iteratorResult(value, done); });
        }
        return {
            next: function () {
                try {
                    return unwrap(intrinsics.apply(syncNext, syncIterator, []));
                } catch (error) {
                    return rejectedWith(error);
                }
            },
            'return': function (value) {
                try {
                    var returnMethod = syncIterator['return'];
                    if (returnMethod === undefined || returnMethod === null)
                        return resolvedWith(iteratorResult(value, true));
                    return unwrap(intrinsics.apply(returnMethod, syncIterator, [value]));
                } catch (error) {
                    return rejectedWith(error);
                }
            }
        };
    }

    // ---- ReadableStream's own members ------------------------------------------------------------

    function convertPipeOptions(options, context) {
        var converted = { preventAbort: false, preventCancel: false, preventClose: false, signal: undefined };
        var source = dictionary(options, context);
        if (source === null)
            return converted;
        converted.preventAbort = !!source.preventAbort;
        converted.preventCancel = !!source.preventCancel;
        converted.preventClose = !!source.preventClose;
        var signal = source.signal;
        if (signal !== undefined) {
            if (!shared.isAbortSignal(signal))
                throw new TypeError(context + ": member signal is not of type 'AbortSignal'.");
            converted.signal = signal;
        }
        return converted;
    }

    defineInterface(ReadableStream, {
        get locked() {
            return readableStreamLocked(thisRecord(this, 'ReadableStream', 'locked'));
        },
        cancel(reason = undefined) {
            var stream = recordOf(this, 'ReadableStream');
            if (stream === undefined)
                return rejectedWith(illegal('ReadableStream', 'cancel'));
            if (readableStreamLocked(stream))
                return rejectedWith(new TypeError('Cannot cancel a stream that already has a reader'));
            return readableStreamCancel(stream, reason);
        },
        getReader(options = undefined) {
            var stream = thisRecord(this, 'ReadableStream', 'getReader');
            var source = dictionary(options, "Failed to execute 'getReader' on 'ReadableStream'");
            var mode;
            if (source !== null) {
                mode = source.mode;
                if (mode !== undefined) {
                    mode = `${mode}`;
                    if (mode !== 'byob')
                        throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': The provided value '" + mode + "' is not a valid enum value of type ReadableStreamReaderMode.");
                }
            }
            if (mode === undefined)
                return acquireReadableStreamDefaultReader(stream).object;
            throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': Cannot use a BYOB reader with a non-byte stream");
        },
        pipeThrough(transform, options = undefined) {
            var stream = thisRecord(this, 'ReadableStream', 'pipeThrough');
            var context = "Failed to execute 'pipeThrough' on 'ReadableStream'";
            var pair = dictionary(transform, context);
            var readableValue = pair === null ? undefined : pair.readable;
            if (readableValue === undefined)
                throw new TypeError(context + ': required member readable is undefined.');
            var readable = recordOf(readableValue, 'ReadableStream');
            if (readable === undefined)
                throw new TypeError(context + ": member readable is not of type 'ReadableStream'.");
            var writableValue = pair.writable;
            if (writableValue === undefined)
                throw new TypeError(context + ': required member writable is undefined.');
            var writable = recordOf(writableValue, 'WritableStream');
            if (writable === undefined)
                throw new TypeError(context + ": member writable is not of type 'WritableStream'.");
            var converted = convertPipeOptions(options, context);
            if (readableStreamLocked(stream))
                throw new TypeError(context + ': A stream that is locked cannot be piped through');
            if (writableStreamLocked(writable))
                throw new TypeError(context + ': A locked WritableStream cannot be piped through');
            var promise = readableStreamPipeTo(stream, writable, converted.preventClose, converted.preventAbort, converted.preventCancel, converted.signal);
            markHandled(promise);
            return readable.object;
        },
        pipeTo(destination, options = undefined) {
            var stream = recordOf(this, 'ReadableStream');
            if (stream === undefined)
                return rejectedWith(illegal('ReadableStream', 'pipeTo'));
            var context = "Failed to execute 'pipeTo' on 'ReadableStream'";
            var writable = recordOf(destination, 'WritableStream');
            if (writable === undefined)
                return rejectedWith(new TypeError(context + ": parameter 1 is not of type 'WritableStream'."));
            var converted;
            try {
                converted = convertPipeOptions(options, context);
            } catch (error) {
                return rejectedWith(error);
            }
            if (readableStreamLocked(stream))
                return rejectedWith(new TypeError(context + ': Cannot pipe a locked stream'));
            if (writableStreamLocked(writable))
                return rejectedWith(new TypeError(context + ': Cannot pipe to a locked stream'));
            return readableStreamPipeTo(stream, writable, converted.preventClose, converted.preventAbort, converted.preventCancel, converted.signal);
        },
        tee() {
            var branches = readableStreamDefaultTee(thisRecord(this, 'ReadableStream', 'tee'));
            return [branches[0].object, branches[1].object];
        },
        values(options = undefined) {
            var stream = thisRecord(this, 'ReadableStream', 'values');
            var source = dictionary(options, "Failed to execute 'values' on 'ReadableStream'");
            var preventCancel = source === null ? false : !!source.preventCancel;
            var reader = acquireReadableStreamDefaultReader(stream);
            var iterator = Object.create(ReadableStreamAsyncIteratorPrototype);
            attach(iterator, { kind: 'ReadableStreamAsyncIterator', object: undefined, reader: reader, preventCancel: preventCancel, ongoing: null,
                               finished: false });
            return iterator;
        }
    }, 'ReadableStream');
    Object.defineProperty(ReadableStream.prototype, Symbol.asyncIterator,
                          { value: ReadableStream.prototype.values, writable: true, enumerable: false, configurable: true });
    Object.defineProperty(ReadableStream, 'from', {
        value: ({ from(asyncIterable) { return readableStreamFromIterable(asyncIterable).object; } }).from,
        writable: true, enumerable: true, configurable: true
    });

    // ==== WritableStream ==========================================================================

    function WritableStream(underlyingSink = undefined, strategy = undefined) {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'WritableStream': Please use the 'new' operator");
        var context = "Failed to construct 'WritableStream'";
        if (underlyingSink !== undefined && !isObject(underlyingSink))
            throw new TypeError(context + ': parameter 1 is not an object.');
        var convertedStrategy = convertStrategy(strategy, context);
        if (underlyingSink === undefined)
            underlyingSink = null;
        var sink = { abort: undefined, close: undefined, start: undefined, write: undefined };
        if (underlyingSink !== null) {
            sink.abort = callbackMember(underlyingSink, 'abort', context);
            sink.close = callbackMember(underlyingSink, 'close', context);
            sink.start = callbackMember(underlyingSink, 'start', context);
            var type = underlyingSink.type;
            sink.write = callbackMember(underlyingSink, 'write', context);
            if (type !== undefined)
                throw new RangeError(context + ': Invalid type is specified');
        }
        var stream = initializeWritableStream(this);
        var sizeAlgorithm = extractSizeAlgorithm(convertedStrategy);
        var highWaterMark = extractHighWaterMark(convertedStrategy, 1);
        setUpWritableStreamDefaultControllerFromUnderlyingSink(stream, underlyingSink, sink, highWaterMark, sizeAlgorithm);
    }

    function initializeWritableStream(object) {
        return attach(object, { kind: 'WritableStream', object: undefined, state: 'writable', storedError: undefined, writer: undefined,
                                controller: undefined, inFlightWriteRequest: undefined, closeRequest: undefined, inFlightCloseRequest: undefined,
                                pendingAbortRequest: undefined, writeRequests: [], backpressure: false });
    }

    function createWritableStream(startAlgorithm, writeAlgorithm, closeAlgorithm, abortAlgorithm, highWaterMark, sizeAlgorithm) {
        var stream = initializeWritableStream(Object.create(WritableStream.prototype));
        var controller = newWritableStreamDefaultController();
        setUpWritableStreamDefaultController(stream, controller, startAlgorithm, writeAlgorithm, closeAlgorithm, abortAlgorithm, highWaterMark,
                                             sizeAlgorithm);
        return stream;
    }

    function writableStreamLocked(stream) {
        return stream.writer !== undefined;
    }

    function writableStreamAbort(stream, reason) {
        if (stream.state === 'closed' || stream.state === 'errored')
            return resolvedWith(undefined);
        writableStreamDefaultControllerSignalAbort(stream.controller, reason);
        var state = stream.state;
        if (state === 'closed' || state === 'errored')
            return resolvedWith(undefined);
        if (stream.pendingAbortRequest !== undefined)
            return stream.pendingAbortRequest.promise.promise;
        var wasAlreadyErroring = false;
        if (state === 'erroring') {
            wasAlreadyErroring = true;
            reason = undefined;
        }
        var promise = deferred();
        stream.pendingAbortRequest = { promise: promise, reason: reason, wasAlreadyErroring: wasAlreadyErroring };
        if (!wasAlreadyErroring)
            writableStreamStartErroring(stream, reason);
        return promise.promise;
    }

    function writableStreamClose(stream) {
        var state = stream.state;
        if (state === 'closed' || state === 'errored')
            return rejectedWith(new TypeError('The stream is not in the writable state and cannot be closed'));
        var promise = deferred();
        stream.closeRequest = promise;
        var writer = stream.writer;
        if (writer !== undefined && stream.backpressure && state === 'writable')
            settle(writer.ready, undefined);
        writableStreamDefaultControllerClose(stream.controller);
        return promise.promise;
    }

    function writableStreamAddWriteRequest(stream) {
        var promise = deferred();
        stream.writeRequests.push(promise);
        return promise.promise;
    }

    function writableStreamCloseQueuedOrInFlight(stream) {
        return stream.closeRequest !== undefined || stream.inFlightCloseRequest !== undefined;
    }

    function writableStreamDealWithRejection(stream, error) {
        if (stream.state === 'writable') {
            writableStreamStartErroring(stream, error);
            return;
        }
        writableStreamFinishErroring(stream);
    }

    function writableStreamFinishErroring(stream) {
        stream.state = 'errored';
        writableStreamDefaultControllerErrorSteps(stream.controller);
        var storedError = stream.storedError;
        var writeRequests = stream.writeRequests;
        stream.writeRequests = [];
        for (var index = 0; index < writeRequests.length; index++)
            fail(writeRequests[index], storedError);
        if (stream.pendingAbortRequest === undefined) {
            writableStreamRejectCloseAndClosedPromiseIfNeeded(stream);
            return;
        }
        var abortRequest = stream.pendingAbortRequest;
        stream.pendingAbortRequest = undefined;
        if (abortRequest.wasAlreadyErroring) {
            fail(abortRequest.promise, storedError);
            writableStreamRejectCloseAndClosedPromiseIfNeeded(stream);
            return;
        }
        var promise = writableStreamDefaultControllerAbortSteps(stream.controller, abortRequest.reason);
        upon(promise, function () {
            settle(abortRequest.promise, undefined);
            writableStreamRejectCloseAndClosedPromiseIfNeeded(stream);
        }, function (reason) {
            fail(abortRequest.promise, reason);
            writableStreamRejectCloseAndClosedPromiseIfNeeded(stream);
        });
    }

    function writableStreamFinishInFlightClose(stream) {
        settle(stream.inFlightCloseRequest, undefined);
        stream.inFlightCloseRequest = undefined;
        if (stream.state === 'erroring') {
            stream.storedError = undefined;
            if (stream.pendingAbortRequest !== undefined) {
                settle(stream.pendingAbortRequest.promise, undefined);
                stream.pendingAbortRequest = undefined;
            }
        }
        stream.state = 'closed';
        var writer = stream.writer;
        if (writer !== undefined)
            settle(writer.closed, undefined);
    }

    function writableStreamFinishInFlightCloseWithError(stream, error) {
        fail(stream.inFlightCloseRequest, error);
        stream.inFlightCloseRequest = undefined;
        if (stream.pendingAbortRequest !== undefined) {
            fail(stream.pendingAbortRequest.promise, error);
            stream.pendingAbortRequest = undefined;
        }
        writableStreamDealWithRejection(stream, error);
    }

    function writableStreamFinishInFlightWrite(stream) {
        settle(stream.inFlightWriteRequest, undefined);
        stream.inFlightWriteRequest = undefined;
    }

    function writableStreamFinishInFlightWriteWithError(stream, error) {
        fail(stream.inFlightWriteRequest, error);
        stream.inFlightWriteRequest = undefined;
        writableStreamDealWithRejection(stream, error);
    }

    function writableStreamHasOperationMarkedInFlight(stream) {
        return stream.inFlightWriteRequest !== undefined || stream.inFlightCloseRequest !== undefined;
    }

    function writableStreamMarkCloseRequestInFlight(stream) {
        stream.inFlightCloseRequest = stream.closeRequest;
        stream.closeRequest = undefined;
    }

    function writableStreamMarkFirstWriteRequestInFlight(stream) {
        stream.inFlightWriteRequest = stream.writeRequests.shift();
    }

    function writableStreamRejectCloseAndClosedPromiseIfNeeded(stream) {
        if (stream.closeRequest !== undefined) {
            fail(stream.closeRequest, stream.storedError);
            stream.closeRequest = undefined;
        }
        var writer = stream.writer;
        if (writer !== undefined) {
            fail(writer.closed, stream.storedError);
            markHandled(writer.closed.promise);
        }
    }

    function writableStreamStartErroring(stream, reason) {
        var controller = stream.controller;
        stream.state = 'erroring';
        stream.storedError = reason;
        var writer = stream.writer;
        if (writer !== undefined)
            writableStreamDefaultWriterEnsureReadyPromiseRejected(writer, reason);
        if (!writableStreamHasOperationMarkedInFlight(stream) && controller.started)
            writableStreamFinishErroring(stream);
    }

    function writableStreamUpdateBackpressure(stream, backpressure) {
        var writer = stream.writer;
        if (writer !== undefined && backpressure !== stream.backpressure) {
            if (backpressure)
                writer.ready = deferred();
            else
                settle(writer.ready, undefined);
        }
        stream.backpressure = backpressure;
    }

    defineInterface(WritableStream, {
        get locked() {
            return writableStreamLocked(thisRecord(this, 'WritableStream', 'locked'));
        },
        abort(reason = undefined) {
            var stream = recordOf(this, 'WritableStream');
            if (stream === undefined)
                return rejectedWith(illegal('WritableStream', 'abort'));
            if (writableStreamLocked(stream))
                return rejectedWith(new TypeError('Cannot abort a stream that already has a writer'));
            return writableStreamAbort(stream, reason);
        },
        close() {
            var stream = recordOf(this, 'WritableStream');
            if (stream === undefined)
                return rejectedWith(illegal('WritableStream', 'close'));
            if (writableStreamLocked(stream))
                return rejectedWith(new TypeError('Cannot close a stream that already has a writer'));
            if (writableStreamCloseQueuedOrInFlight(stream))
                return rejectedWith(new TypeError('Cannot close an already-closing stream'));
            return writableStreamClose(stream);
        },
        getWriter() {
            return acquireWritableStreamDefaultWriter(thisRecord(this, 'WritableStream', 'getWriter')).object;
        }
    }, 'WritableStream');

    // ---- WritableStreamDefaultWriter -----------------------------------------------------------

    function WritableStreamDefaultWriter(stream) {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'WritableStreamDefaultWriter': Please use the 'new' operator");
        var streamRecord = recordOf(stream, 'WritableStream');
        if (streamRecord === undefined)
            throw new TypeError("Failed to construct 'WritableStreamDefaultWriter': parameter 1 is not of type 'WritableStream'.");
        setUpWritableStreamDefaultWriter(newWriterRecord(this), streamRecord);
    }
    function newWriterRecord(object) {
        return attach(object, { kind: 'WritableStreamDefaultWriter', object: undefined, stream: undefined, closed: undefined, ready: undefined });
    }

    function acquireWritableStreamDefaultWriter(stream) {
        var writer = newWriterRecord(Object.create(WritableStreamDefaultWriter.prototype));
        setUpWritableStreamDefaultWriter(writer, stream);
        return writer;
    }

    function setUpWritableStreamDefaultWriter(writer, stream) {
        if (writableStreamLocked(stream))
            throw new TypeError('This stream has already been locked for exclusive writing by another writer');
        writer.stream = stream;
        stream.writer = writer;
        var state = stream.state;
        if (state === 'writable') {
            if (!writableStreamCloseQueuedOrInFlight(stream) && stream.backpressure)
                writer.ready = deferred();
            else
                writer.ready = deferredResolved(undefined);
            writer.closed = deferred();
        } else if (state === 'erroring') {
            writer.ready = deferredRejected(stream.storedError);
            markHandled(writer.ready.promise);
            writer.closed = deferred();
        } else if (state === 'closed') {
            writer.ready = deferredResolved(undefined);
            writer.closed = deferredResolved(undefined);
        } else {
            writer.ready = deferredRejected(stream.storedError);
            markHandled(writer.ready.promise);
            writer.closed = deferredRejected(stream.storedError);
            markHandled(writer.closed.promise);
        }
    }

    function writableStreamDefaultWriterCloseWithErrorPropagation(writer) {
        var stream = writer.stream;
        var state = stream.state;
        if (writableStreamCloseQueuedOrInFlight(stream) || state === 'closed')
            return resolvedWith(undefined);
        if (state === 'errored')
            return rejectedWith(stream.storedError);
        return writableStreamClose(stream);
    }

    function writableStreamDefaultWriterEnsureClosedPromiseRejected(writer, error) {
        if (writer.closed.state === 'pending')
            fail(writer.closed, error);
        else
            writer.closed = deferredRejected(error);
        markHandled(writer.closed.promise);
    }

    function writableStreamDefaultWriterEnsureReadyPromiseRejected(writer, error) {
        if (writer.ready.state === 'pending')
            fail(writer.ready, error);
        else
            writer.ready = deferredRejected(error);
        markHandled(writer.ready.promise);
    }

    function writableStreamDefaultWriterGetDesiredSize(writer) {
        var stream = writer.stream;
        var state = stream.state;
        if (state === 'errored' || state === 'erroring')
            return null;
        if (state === 'closed')
            return 0;
        return writableStreamDefaultControllerGetDesiredSize(stream.controller);
    }

    function writableStreamDefaultWriterRelease(writer) {
        var stream = writer.stream;
        var releasedError = new TypeError('Writer was released and can no longer be used to monitor the stream\'s closedness');
        writableStreamDefaultWriterEnsureReadyPromiseRejected(writer, releasedError);
        writableStreamDefaultWriterEnsureClosedPromiseRejected(writer, releasedError);
        stream.writer = undefined;
        writer.stream = undefined;
    }

    function writableStreamDefaultWriterWrite(writer, chunk) {
        var stream = writer.stream;
        var controller = stream.controller;
        var chunkSize = writableStreamDefaultControllerGetChunkSize(controller, chunk);
        if (stream !== writer.stream)
            return rejectedWith(new TypeError('The writer was released while the chunk size was computed'));
        var state = stream.state;
        if (state === 'errored')
            return rejectedWith(stream.storedError);
        if (writableStreamCloseQueuedOrInFlight(stream) || state === 'closed')
            return rejectedWith(new TypeError('The stream is closing or closed and cannot be written to'));
        if (state === 'erroring')
            return rejectedWith(stream.storedError);
        var promise = writableStreamAddWriteRequest(stream);
        writableStreamDefaultControllerWrite(controller, chunk, chunkSize);
        return promise;
    }

    defineInterface(WritableStreamDefaultWriter, {
        get closed() {
            var writer = recordOf(this, 'WritableStreamDefaultWriter');
            if (writer === undefined)
                return rejectedWith(illegal('WritableStreamDefaultWriter', 'closed'));
            return writer.closed.promise;
        },
        get desiredSize() {
            var writer = thisRecord(this, 'WritableStreamDefaultWriter', 'desiredSize');
            if (writer.stream === undefined)
                throw new TypeError('The writer has been released');
            return writableStreamDefaultWriterGetDesiredSize(writer);
        },
        get ready() {
            var writer = recordOf(this, 'WritableStreamDefaultWriter');
            if (writer === undefined)
                return rejectedWith(illegal('WritableStreamDefaultWriter', 'ready'));
            return writer.ready.promise;
        },
        abort(reason = undefined) {
            var writer = recordOf(this, 'WritableStreamDefaultWriter');
            if (writer === undefined)
                return rejectedWith(illegal('WritableStreamDefaultWriter', 'abort'));
            if (writer.stream === undefined)
                return rejectedWith(new TypeError('The writer has been released'));
            return writableStreamAbort(writer.stream, reason);
        },
        close() {
            var writer = recordOf(this, 'WritableStreamDefaultWriter');
            if (writer === undefined)
                return rejectedWith(illegal('WritableStreamDefaultWriter', 'close'));
            var stream = writer.stream;
            if (stream === undefined)
                return rejectedWith(new TypeError('The writer has been released'));
            if (writableStreamCloseQueuedOrInFlight(stream))
                return rejectedWith(new TypeError('Cannot close an already-closing stream'));
            return writableStreamClose(stream);
        },
        releaseLock() {
            var writer = thisRecord(this, 'WritableStreamDefaultWriter', 'releaseLock');
            if (writer.stream === undefined)
                return;
            writableStreamDefaultWriterRelease(writer);
        },
        write(chunk = undefined) {
            var writer = recordOf(this, 'WritableStreamDefaultWriter');
            if (writer === undefined)
                return rejectedWith(illegal('WritableStreamDefaultWriter', 'write'));
            if (writer.stream === undefined)
                return rejectedWith(new TypeError('The writer has been released'));
            return writableStreamDefaultWriterWrite(writer, chunk);
        }
    }, 'WritableStreamDefaultWriter');

    // ---- WritableStreamDefaultController -------------------------------------------------------

    var CLOSE_SENTINEL = {};

    function WritableStreamDefaultController() {
        throw new TypeError('Illegal constructor');
    }
    function newWritableStreamDefaultController() {
        var controller = attach(Object.create(WritableStreamDefaultController.prototype), {
            kind: 'WritableStreamDefaultController', object: undefined, stream: undefined, queue: undefined, queueHead: 0, queueTotalSize: 0,
            signal: undefined, aborted: false, abortReason: undefined, started: false, strategySizeAlgorithm: undefined, strategyHighWaterMark: 0,
            writeAlgorithm: undefined, closeAlgorithm: undefined, abortAlgorithm: undefined
        });
        resetQueue(controller);
        return controller;
    }

    // The controller's AbortController is made when a page first asks for controller.signal
    // (only the underlying sink can see it, most never look): an abort before that is
    // remembered and the signal comes out already aborted.
    function writableStreamDefaultControllerSignalAbort(controller, reason) {
        if (controller.aborted)
            return;
        controller.aborted = true;
        controller.abortReason = reason;
        if (controller.signal !== undefined)
            controller.signal.abort(reason);
    }

    function setUpWritableStreamDefaultControllerFromUnderlyingSink(stream, underlyingSink, sink, highWaterMark, sizeAlgorithm) {
        var controller = newWritableStreamDefaultController();
        var startAlgorithm = returnUndefined;
        var writeAlgorithm = resolvedUndefined;
        var closeAlgorithm = resolvedUndefined;
        var abortAlgorithm = resolvedUndefined;
        if (sink.start !== undefined) {
            var start = sink.start;
            startAlgorithm = function () { return intrinsics.apply(start, underlyingSink, [controller.object]); };
        }
        if (sink.write !== undefined) {
            var write = sink.write;
            writeAlgorithm = function (chunk) { return invokeForPromise(write, underlyingSink, [chunk, controller.object]); };
        }
        if (sink.close !== undefined) {
            var close = sink.close;
            closeAlgorithm = function () { return invokeForPromise(close, underlyingSink, []); };
        }
        if (sink.abort !== undefined) {
            var abort = sink.abort;
            abortAlgorithm = function (reason) { return invokeForPromise(abort, underlyingSink, [reason]); };
        }
        setUpWritableStreamDefaultController(stream, controller, startAlgorithm, writeAlgorithm, closeAlgorithm, abortAlgorithm, highWaterMark,
                                             sizeAlgorithm);
    }

    function setUpWritableStreamDefaultController(stream, controller, startAlgorithm, writeAlgorithm, closeAlgorithm, abortAlgorithm, highWaterMark,
                                                  sizeAlgorithm) {
        controller.stream = stream;
        stream.controller = controller;
        resetQueue(controller);
        controller.started = false;
        controller.strategySizeAlgorithm = sizeAlgorithm;
        controller.strategyHighWaterMark = highWaterMark;
        controller.writeAlgorithm = writeAlgorithm;
        controller.closeAlgorithm = closeAlgorithm;
        controller.abortAlgorithm = abortAlgorithm;
        var backpressure = writableStreamDefaultControllerGetBackpressure(controller);
        writableStreamUpdateBackpressure(stream, backpressure);
        var startResult = startAlgorithm();
        var startPromise = resolvedWith(startResult);
        upon(startPromise, function () {
            controller.started = true;
            writableStreamDefaultControllerAdvanceQueueIfNeeded(controller);
        }, function (reason) {
            controller.started = true;
            writableStreamDealWithRejection(stream, reason);
        });
    }

    function writableStreamDefaultControllerAdvanceQueueIfNeeded(controller) {
        var stream = controller.stream;
        if (!controller.started)
            return;
        if (stream.inFlightWriteRequest !== undefined)
            return;
        var state = stream.state;
        if (state === 'erroring') {
            writableStreamFinishErroring(stream);
            return;
        }
        if (queueLength(controller) === 0)
            return;
        var value = peekQueueValue(controller);
        if (value === CLOSE_SENTINEL)
            writableStreamDefaultControllerProcessClose(controller);
        else
            writableStreamDefaultControllerProcessWrite(controller, value);
    }

    function writableStreamDefaultControllerClearAlgorithms(controller) {
        controller.writeAlgorithm = undefined;
        controller.closeAlgorithm = undefined;
        controller.abortAlgorithm = undefined;
        controller.strategySizeAlgorithm = undefined;
    }

    function writableStreamDefaultControllerClose(controller) {
        enqueueValueWithSize(controller, CLOSE_SENTINEL, 0);
        writableStreamDefaultControllerAdvanceQueueIfNeeded(controller);
    }

    function writableStreamDefaultControllerErrorIfNeeded(controller, error) {
        if (controller.stream.state === 'writable')
            writableStreamDefaultControllerError(controller, error);
    }

    function writableStreamDefaultControllerGetBackpressure(controller) {
        return writableStreamDefaultControllerGetDesiredSize(controller) <= 0;
    }

    function writableStreamDefaultControllerGetChunkSize(controller, chunk) {
        if (controller.strategySizeAlgorithm === undefined)
            return 1;
        try {
            return controller.strategySizeAlgorithm(chunk);
        } catch (error) {
            writableStreamDefaultControllerErrorIfNeeded(controller, error);
            return 1;
        }
    }

    function writableStreamDefaultControllerGetDesiredSize(controller) {
        return controller.strategyHighWaterMark - controller.queueTotalSize;
    }

    function writableStreamDefaultControllerProcessClose(controller) {
        var stream = controller.stream;
        writableStreamMarkCloseRequestInFlight(stream);
        dequeueValue(controller);
        var sinkClosePromise = controller.closeAlgorithm();
        writableStreamDefaultControllerClearAlgorithms(controller);
        upon(sinkClosePromise, function () {
            writableStreamFinishInFlightClose(stream);
        }, function (reason) {
            writableStreamFinishInFlightCloseWithError(stream, reason);
        });
    }

    function writableStreamDefaultControllerProcessWrite(controller, chunk) {
        var stream = controller.stream;
        writableStreamMarkFirstWriteRequestInFlight(stream);
        var sinkWritePromise = controller.writeAlgorithm(chunk);
        upon(sinkWritePromise, function () {
            writableStreamFinishInFlightWrite(stream);
            var state = stream.state;
            dequeueValue(controller);
            if (!writableStreamCloseQueuedOrInFlight(stream) && state === 'writable') {
                var backpressure = writableStreamDefaultControllerGetBackpressure(controller);
                writableStreamUpdateBackpressure(stream, backpressure);
            }
            writableStreamDefaultControllerAdvanceQueueIfNeeded(controller);
        }, function (reason) {
            if (stream.state === 'writable')
                writableStreamDefaultControllerClearAlgorithms(controller);
            writableStreamFinishInFlightWriteWithError(stream, reason);
        });
    }

    function writableStreamDefaultControllerWrite(controller, chunk, chunkSize) {
        try {
            enqueueValueWithSize(controller, chunk, chunkSize);
        } catch (error) {
            writableStreamDefaultControllerErrorIfNeeded(controller, error);
            return;
        }
        var stream = controller.stream;
        if (!writableStreamCloseQueuedOrInFlight(stream) && stream.state === 'writable') {
            var backpressure = writableStreamDefaultControllerGetBackpressure(controller);
            writableStreamUpdateBackpressure(stream, backpressure);
        }
        writableStreamDefaultControllerAdvanceQueueIfNeeded(controller);
    }

    function writableStreamDefaultControllerError(controller, error) {
        var stream = controller.stream;
        writableStreamDefaultControllerClearAlgorithms(controller);
        writableStreamStartErroring(stream, error);
    }

    function writableStreamDefaultControllerAbortSteps(controller, reason) {
        var result = controller.abortAlgorithm(reason);
        writableStreamDefaultControllerClearAlgorithms(controller);
        return result;
    }

    function writableStreamDefaultControllerErrorSteps(controller) {
        resetQueue(controller);
    }

    defineInterface(WritableStreamDefaultController, {
        get signal() {
            var controller = thisRecord(this, 'WritableStreamDefaultController', 'signal');
            if (controller.signal === undefined) {
                var abortController = shared.abortController();
                if (controller.aborted)
                    abortController.abort(controller.abortReason);
                controller.signal = { abort: function (reason) { abortController.abort(reason); }, object: abortController.signal };
            }
            return controller.signal.object;
        },
        error(error = undefined) {
            var controller = thisRecord(this, 'WritableStreamDefaultController', 'error');
            if (controller.stream.state !== 'writable')
                return;
            writableStreamDefaultControllerError(controller, error);
        }
    }, 'WritableStreamDefaultController');

    // ==== TransformStream =========================================================================

    function TransformStream(transformer = undefined, writableStrategy = undefined, readableStrategy = undefined) {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'TransformStream': Please use the 'new' operator");
        var context = "Failed to construct 'TransformStream'";
        if (transformer !== undefined && !isObject(transformer))
            throw new TypeError(context + ': parameter 1 is not an object.');
        var convertedWritable = convertStrategy(writableStrategy, context);
        var convertedReadable = convertStrategy(readableStrategy, context);
        if (transformer === undefined)
            transformer = null;
        var members = { cancel: undefined, flush: undefined, start: undefined, transform: undefined };
        if (transformer !== null) {
            members.cancel = callbackMember(transformer, 'cancel', context);
            members.flush = callbackMember(transformer, 'flush', context);
            var readableType = transformer.readableType;
            members.start = callbackMember(transformer, 'start', context);
            members.transform = callbackMember(transformer, 'transform', context);
            var writableType = transformer.writableType;
            if (readableType !== undefined)
                throw new RangeError(context + ': Invalid readableType specified');
            if (writableType !== undefined)
                throw new RangeError(context + ': Invalid writableType specified');
        }
        var readableHighWaterMark = extractHighWaterMark(convertedReadable, 0);
        var readableSizeAlgorithm = extractSizeAlgorithm(convertedReadable);
        var writableHighWaterMark = extractHighWaterMark(convertedWritable, 1);
        var writableSizeAlgorithm = extractSizeAlgorithm(convertedWritable);
        var startPromise = deferred();
        var stream = newTransformStreamRecord(this, 'TransformStream');
        initializeTransformStream(stream, startPromise.promise, writableHighWaterMark, writableSizeAlgorithm, readableHighWaterMark, readableSizeAlgorithm);
        setUpTransformStreamDefaultControllerFromTransformer(stream, transformer, members);
        if (members.start !== undefined)
            startPromise.resolveFunction(intrinsics.apply(members.start, transformer, [stream.controller.object]));
        else
            startPromise.resolveFunction(undefined);
    }
    // TextEncoderStream and TextDecoderStream are transform streams inside but not
    // TransformStreams to brand checks: kind tells them apart.
    function newTransformStreamRecord(object, kind) {
        return attach(object, { kind: kind, object: undefined, readable: undefined, writable: undefined, backpressure: undefined,
                                backpressureChangePromise: undefined, controller: undefined });
    }

    function initializeTransformStream(stream, startPromise, writableHighWaterMark, writableSizeAlgorithm, readableHighWaterMark, readableSizeAlgorithm) {
        function startAlgorithm() {
            return startPromise;
        }
        stream.writable = createWritableStream(startAlgorithm, function (chunk) {
            return transformStreamDefaultSinkWriteAlgorithm(stream, chunk);
        }, function () {
            return transformStreamDefaultSinkCloseAlgorithm(stream);
        }, function (reason) {
            return transformStreamDefaultSinkAbortAlgorithm(stream, reason);
        }, writableHighWaterMark, writableSizeAlgorithm);
        stream.readable = createReadableStream(startAlgorithm, function () {
            return transformStreamDefaultSourcePullAlgorithm(stream);
        }, function (reason) {
            return transformStreamDefaultSourceCancelAlgorithm(stream, reason);
        }, readableHighWaterMark, readableSizeAlgorithm);
        stream.backpressure = undefined;
        stream.backpressureChangePromise = undefined;
        transformStreamSetBackpressure(stream, true);
        stream.controller = undefined;
    }

    function transformStreamError(stream, error) {
        readableStreamDefaultControllerError(stream.readable.controller, error);
        transformStreamErrorWritableAndUnblockWrite(stream, error);
    }

    function transformStreamErrorWritableAndUnblockWrite(stream, error) {
        transformStreamDefaultControllerClearAlgorithms(stream.controller);
        writableStreamDefaultControllerErrorIfNeeded(stream.writable.controller, error);
        transformStreamUnblockWrite(stream);
    }

    function transformStreamSetBackpressure(stream, backpressure) {
        if (stream.backpressureChangePromise !== undefined)
            settle(stream.backpressureChangePromise, undefined);
        stream.backpressureChangePromise = deferred();
        stream.backpressure = backpressure;
    }

    function transformStreamUnblockWrite(stream) {
        if (stream.backpressure)
            transformStreamSetBackpressure(stream, false);
    }

    defineInterface(TransformStream, {
        get readable() {
            return thisRecord(this, 'TransformStream', 'readable').readable.object;
        },
        get writable() {
            return thisRecord(this, 'TransformStream', 'writable').writable.object;
        }
    }, 'TransformStream');

    // ---- TransformStreamDefaultController ------------------------------------------------------

    function TransformStreamDefaultController() {
        throw new TypeError('Illegal constructor');
    }
    function newTransformStreamDefaultController() {
        return attach(Object.create(TransformStreamDefaultController.prototype), {
            kind: 'TransformStreamDefaultController', object: undefined, stream: undefined, transformAlgorithm: undefined, flushAlgorithm: undefined,
            cancelAlgorithm: undefined, finishPromise: undefined
        });
    }

    function setUpTransformStreamDefaultController(stream, controller, transformAlgorithm, flushAlgorithm, cancelAlgorithm) {
        controller.stream = stream;
        stream.controller = controller;
        controller.transformAlgorithm = transformAlgorithm;
        controller.flushAlgorithm = flushAlgorithm;
        controller.cancelAlgorithm = cancelAlgorithm;
    }

    function setUpTransformStreamDefaultControllerFromTransformer(stream, transformer, members) {
        var controller = newTransformStreamDefaultController();
        var transformAlgorithm = function (chunk) {
            try {
                transformStreamDefaultControllerEnqueue(controller, chunk);
                return resolvedWith(undefined);
            } catch (error) {
                return rejectedWith(error);
            }
        };
        var flushAlgorithm = resolvedUndefined;
        var cancelAlgorithm = resolvedUndefined;
        if (members.transform !== undefined) {
            var transform = members.transform;
            transformAlgorithm = function (chunk) { return invokeForPromise(transform, transformer, [chunk, controller.object]); };
        }
        if (members.flush !== undefined) {
            var flush = members.flush;
            flushAlgorithm = function () { return invokeForPromise(flush, transformer, [controller.object]); };
        }
        if (members.cancel !== undefined) {
            var cancel = members.cancel;
            cancelAlgorithm = function (reason) { return invokeForPromise(cancel, transformer, [reason]); };
        }
        setUpTransformStreamDefaultController(stream, controller, transformAlgorithm, flushAlgorithm, cancelAlgorithm);
    }

    function transformStreamDefaultControllerClearAlgorithms(controller) {
        controller.transformAlgorithm = undefined;
        controller.flushAlgorithm = undefined;
        controller.cancelAlgorithm = undefined;
    }

    function transformStreamDefaultControllerEnqueue(controller, chunk) {
        var stream = controller.stream;
        var readableController = stream.readable.controller;
        if (!readableStreamDefaultControllerCanCloseOrEnqueue(readableController))
            throw new TypeError('Readable side is not in a state that permits enqueue');
        try {
            readableStreamDefaultControllerEnqueue(readableController, chunk);
        } catch (error) {
            transformStreamErrorWritableAndUnblockWrite(stream, error);
            throw stream.readable.storedError;
        }
        var backpressure = readableStreamDefaultControllerHasBackpressure(readableController);
        if (backpressure !== stream.backpressure)
            transformStreamSetBackpressure(stream, true);
    }

    function transformStreamDefaultControllerError(controller, error) {
        transformStreamError(controller.stream, error);
    }

    function transformStreamDefaultControllerPerformTransform(controller, chunk) {
        var transformPromise = controller.transformAlgorithm(chunk);
        return then(transformPromise, undefined, function (reason) {
            transformStreamError(controller.stream, reason);
            throw reason;
        });
    }

    function transformStreamDefaultControllerTerminate(controller) {
        var stream = controller.stream;
        var readableController = stream.readable.controller;
        readableStreamDefaultControllerClose(readableController);
        var error = new TypeError('TransformStream terminated');
        transformStreamErrorWritableAndUnblockWrite(stream, error);
    }

    function transformStreamDefaultSinkWriteAlgorithm(stream, chunk) {
        var controller = stream.controller;
        if (stream.backpressure) {
            var backpressureChangePromise = stream.backpressureChangePromise.promise;
            return then(backpressureChangePromise, function () {
                var writable = stream.writable;
                if (writable.state === 'erroring')
                    throw writable.storedError;
                return transformStreamDefaultControllerPerformTransform(controller, chunk);
            });
        }
        return transformStreamDefaultControllerPerformTransform(controller, chunk);
    }

    function transformStreamDefaultSinkAbortAlgorithm(stream, reason) {
        var controller = stream.controller;
        if (controller.finishPromise !== undefined)
            return controller.finishPromise.promise;
        var readable = stream.readable;
        controller.finishPromise = deferred();
        var cancelPromise = controller.cancelAlgorithm(reason);
        transformStreamDefaultControllerClearAlgorithms(controller);
        upon(cancelPromise, function () {
            if (readable.state === 'errored') {
                fail(controller.finishPromise, readable.storedError);
            } else {
                readableStreamDefaultControllerError(readable.controller, reason);
                settle(controller.finishPromise, undefined);
            }
        }, function (error) {
            readableStreamDefaultControllerError(readable.controller, error);
            fail(controller.finishPromise, error);
        });
        return controller.finishPromise.promise;
    }

    function transformStreamDefaultSinkCloseAlgorithm(stream) {
        var controller = stream.controller;
        if (controller.finishPromise !== undefined)
            return controller.finishPromise.promise;
        var readable = stream.readable;
        controller.finishPromise = deferred();
        var flushPromise = controller.flushAlgorithm();
        transformStreamDefaultControllerClearAlgorithms(controller);
        upon(flushPromise, function () {
            if (readable.state === 'errored') {
                fail(controller.finishPromise, readable.storedError);
            } else {
                readableStreamDefaultControllerClose(readable.controller);
                settle(controller.finishPromise, undefined);
            }
        }, function (error) {
            readableStreamDefaultControllerError(readable.controller, error);
            fail(controller.finishPromise, error);
        });
        return controller.finishPromise.promise;
    }

    function transformStreamDefaultSourceCancelAlgorithm(stream, reason) {
        var controller = stream.controller;
        if (controller.finishPromise !== undefined)
            return controller.finishPromise.promise;
        var writable = stream.writable;
        controller.finishPromise = deferred();
        var cancelPromise = controller.cancelAlgorithm(reason);
        transformStreamDefaultControllerClearAlgorithms(controller);
        upon(cancelPromise, function () {
            if (writable.state === 'errored') {
                fail(controller.finishPromise, writable.storedError);
            } else {
                writableStreamDefaultControllerErrorIfNeeded(writable.controller, reason);
                transformStreamUnblockWrite(stream);
                settle(controller.finishPromise, undefined);
            }
        }, function (error) {
            writableStreamDefaultControllerErrorIfNeeded(writable.controller, error);
            transformStreamUnblockWrite(stream);
            fail(controller.finishPromise, error);
        });
        return controller.finishPromise.promise;
    }

    function transformStreamDefaultSourcePullAlgorithm(stream) {
        transformStreamSetBackpressure(stream, false);
        return stream.backpressureChangePromise.promise;
    }

    defineInterface(TransformStreamDefaultController, {
        get desiredSize() {
            var controller = thisRecord(this, 'TransformStreamDefaultController', 'desiredSize');
            return readableStreamDefaultControllerGetDesiredSize(controller.stream.readable.controller);
        },
        enqueue(chunk = undefined) {
            transformStreamDefaultControllerEnqueue(thisRecord(this, 'TransformStreamDefaultController', 'enqueue'), chunk);
        },
        error(reason = undefined) {
            transformStreamDefaultControllerError(thisRecord(this, 'TransformStreamDefaultController', 'error'), reason);
        },
        terminate() {
            transformStreamDefaultControllerTerminate(thisRecord(this, 'TransformStreamDefaultController', 'terminate'));
        }
    }, 'TransformStreamDefaultController');

    // "Set up a TransformStream" for platform objects (TextEncoderStream, TextDecoderStream):
    // the algorithms may throw instead of returning a rejected promise.
    function setUpTransformStream(object, kind, transformAlgorithm, flushAlgorithm) {
        var stream = newTransformStreamRecord(object, kind);
        initializeTransformStream(stream, resolvedWith(undefined), 1, sizeOne, 0, sizeOne);
        var controller = newTransformStreamDefaultController();
        function transformWrapper(chunk) {
            try {
                transformAlgorithm(chunk, controller);
                return resolvedWith(undefined);
            } catch (error) {
                return rejectedWith(error);
            }
        }
        function flushWrapper() {
            try {
                flushAlgorithm(controller);
                return resolvedWith(undefined);
            } catch (error) {
                return rejectedWith(error);
            }
        }
        setUpTransformStreamDefaultController(stream, controller, transformWrapper, flushWrapper, resolvedUndefined);
        return stream;
    }

    // ==== TextEncoderStream, TextDecoderStream (Encoding standard) ====================================

    function TextEncoderStream() {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'TextEncoderStream': Please use the 'new' operator");
        var encoder = new (shared.TextEncoder())();
        // A high surrogate at the end of one chunk waits for the low one at the start of the next.
        var pendingHighSurrogate = '';
        var stream = setUpTransformStream(this, 'TextEncoderStream', function (chunk, controller) {
            var text = pendingHighSurrogate + `${chunk}`;
            pendingHighSurrogate = '';
            var last = text.length > 0 ? text.charCodeAt(text.length - 1) : 0;
            if (last >= 0xD800 && last <= 0xDBFF) {
                pendingHighSurrogate = text.slice(-1);
                text = text.slice(0, -1);
            }
            if (text !== '')
                transformStreamDefaultControllerEnqueue(controller, encoder.encode(text));
        }, function (controller) {
            if (pendingHighSurrogate !== '')
                transformStreamDefaultControllerEnqueue(controller, new Uint8Array([0xEF, 0xBF, 0xBD]));
        });
        stream.encoding = 'utf-8';
    }
    defineInterface(TextEncoderStream, {
        get encoding() {
            return thisRecord(this, 'TextEncoderStream', 'encoding').encoding;
        },
        get readable() {
            return thisRecord(this, 'TextEncoderStream', 'readable').readable.object;
        },
        get writable() {
            return thisRecord(this, 'TextEncoderStream', 'writable').writable.object;
        }
    }, 'TextEncoderStream');

    function TextDecoderStream(label = undefined, options = undefined) {
        if (new.target === undefined)
            throw new TypeError("Failed to construct 'TextDecoderStream': Please use the 'new' operator");
        var source = dictionary(options, "Failed to construct 'TextDecoderStream'");
        var decoderOptions = { fatal: source === null ? false : !!source.fatal, ignoreBOM: source === null ? false : !!source.ignoreBOM };
        // TextDecoder checks the label (RangeError) and does the streaming decode.
        var decoder = new (shared.TextDecoder())(label === undefined ? 'utf-8' : label, decoderOptions);
        var streaming = { stream: true };
        var stream = setUpTransformStream(this, 'TextDecoderStream', function (chunk, controller) {
            if (!(chunk instanceof ArrayBuffer) && !ArrayBuffer.isView(chunk) && !isSharedArrayBuffer(chunk))
                throw new TypeError("Failed to execute 'decode' on 'TextDecoderStream': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'");
            var text = decoder.decode(chunk, streaming);
            if (text !== '')
                transformStreamDefaultControllerEnqueue(controller, text);
        }, function (controller) {
            var text = decoder.decode();
            if (text !== '')
                transformStreamDefaultControllerEnqueue(controller, text);
        });
        stream.encoding = decoder.encoding;
        stream.fatal = decoder.fatal;
        stream.ignoreBOM = decoder.ignoreBOM;
    }
    function isSharedArrayBuffer(value) {
        return typeof SharedArrayBuffer !== 'undefined' && value instanceof SharedArrayBuffer;
    }
    defineInterface(TextDecoderStream, {
        get encoding() {
            return thisRecord(this, 'TextDecoderStream', 'encoding').encoding;
        },
        get fatal() {
            return thisRecord(this, 'TextDecoderStream', 'fatal').fatal;
        },
        get ignoreBOM() {
            return thisRecord(this, 'TextDecoderStream', 'ignoreBOM').ignoreBOM;
        },
        get readable() {
            return thisRecord(this, 'TextDecoderStream', 'readable').readable.object;
        },
        get writable() {
            return thisRecord(this, 'TextDecoderStream', 'writable').writable.object;
        }
    }, 'TextDecoderStream');

    // ==== what net.js builds bodies with ===========================================================

    // A stream over a source that hands out chunks when asked (pull) and is told to stop
    // (cancel): Response bodies. High-water mark 0, so nothing is pulled before a read asks
    // for it and a chunk sits in one place only: the source's list or the reader's hands.
    function streamFromSource(pull, cancel) {
        var stream = createReadableStream(returnUndefined, function () {
            try {
                return resolvedWith(pull(stream.controller));
            } catch (error) {
                return rejectedWith(error);
            }
        }, function (reason) {
            try {
                return resolvedWith(cancel(reason));
            } catch (error) {
                return rejectedWith(error);
            }
        }, 0, sizeOne);
        return stream.object;
    }
    // All of a body stream's bytes, one Uint8Array to success(bytes), or failure(error) (a
    // TypeError for a chunk that is not a Uint8Array). Locks the stream for good, as "fully read
    // a body" does. Callbacks, not a promise: resolving a promise with the bytes would ask them
    // for a then() a page can plant on Object.prototype (WPT response-stream-with-broken-then).
    function readAllBytes(object, success, failure) {
        var stream = recordOf(object, 'ReadableStream');
        var reader = acquireReadableStreamDefaultReader(stream);
        var chunks = [];
        var total = 0;
        var result = { state: 'pending', resolveFunction: success, rejectFunction: failure };
        function readLoop() {
            readableStreamDefaultReaderRead(reader, {
                chunkSteps: function (chunk) {
                    if (!(chunk instanceof Uint8Array)) {
                        var error = new TypeError('Received non-Uint8Array chunk');
                        fail(result, error);
                        readableStreamReaderGenericCancel(reader, error);
                        return;
                    }
                    chunks.push(chunk);
                    total += chunk.byteLength;
                    // Through a microtask, not a loop: a stream whose chunks are all queued
                    // already would otherwise recurse once per chunk.
                    queueMicrotaskSteps(readLoop);
                },
                closeSteps: function () {
                    var bytes = new Uint8Array(total);
                    var at = 0;
                    for (var index = 0; index < chunks.length; index++) {
                        bytes.set(chunks[index], at);
                        at += chunks[index].byteLength;
                    }
                    settle(result, bytes);
                },
                errorSteps: function (error) { fail(result, error); }
            });
        }
        readLoop();
    }
    function controllerEnqueue(controller, chunk) {
        readableStreamDefaultControllerEnqueue(controller, chunk);
    }
    function controllerClose(controller) {
        readableStreamDefaultControllerClose(controller);
    }
    function controllerError(controller, error) {
        readableStreamDefaultControllerError(controller, error);
    }
    function isReadableStream(object) {
        return recordOf(object, 'ReadableStream') !== undefined;
    }
    function streamLocked(object) {
        return readableStreamLocked(recordOf(object, 'ReadableStream'));
    }
    function streamDisturbed(object) {
        return recordOf(object, 'ReadableStream').disturbed;
    }
    function streamTee(object) {
        var branches = readableStreamDefaultTee(recordOf(object, 'ReadableStream'));
        return [branches[0].object, branches[1].object];
    }
    // A body already read some other way (text() before .body was asked for): a closed,
    // disturbed stream, locked to a reader nobody holds.
    function consumedStream() {
        var stream = createReadableStream(returnUndefined, resolvedUndefined, resolvedUndefined, 0, sizeOne);
        acquireReadableStreamDefaultReader(stream);
        stream.disturbed = true;
        readableStreamDefaultControllerClose(stream.controller);
        return stream.object;
    }

    return {
        ReadableStream: ReadableStream, ReadableStreamDefaultReader: ReadableStreamDefaultReader,
        ReadableStreamDefaultController: ReadableStreamDefaultController, WritableStream: WritableStream,
        WritableStreamDefaultWriter: WritableStreamDefaultWriter, WritableStreamDefaultController: WritableStreamDefaultController,
        TransformStream: TransformStream, TransformStreamDefaultController: TransformStreamDefaultController,
        ByteLengthQueuingStrategy: ByteLengthQueuingStrategy, CountQueuingStrategy: CountQueuingStrategy,
        TextEncoderStream: TextEncoderStream, TextDecoderStream: TextDecoderStream,
        internal: {
            streamFromSource: streamFromSource, readAllBytes: readAllBytes, enqueue: controllerEnqueue, close: controllerClose,
            error: controllerError, isReadableStream: isReadableStream, locked: streamLocked, disturbed: streamDisturbed, tee: streamTee,
            consumedStream: consumedStream
        }
    };
})
