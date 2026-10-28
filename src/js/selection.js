// Range and Selection, read into a page the first time it creates a range or asks for the
// selection (native.module). Called with (native, shared); returns the constructors and
// the per-document entry points the prelude forwards to.
//
// What is real: boundary points, comparisons, toString, the selection's anchor/focus and
// direction, selectionchange (coalesced into one task per burst of changes), and the
// content operations (insertNode, deleteContents, extractContents, cloneContents,
// surroundContents) for the shapes editors use. What is approximate: geometry. A range's
// rectangles come from the boxes of the elements its ends are in; inside one text node the
// horizontal extent is measured with the layout's font table at the element's font size,
// assuming the text sits on one line. And ranges are not live: a DOM mutation does not
// move a range's boundary points (the spec's live-range updates), so a range kept across
// mutations may point past the end of a node.
(function (native, shared) {
    'use strict';
    var global = shared.global;

    function isCharacterData(node) {
        return node.nodeType === 3 || node.nodeType === 8 || node.nodeType === 4 || node.nodeType === 7;
    }
    function nodeLength(node) {
        return isCharacterData(node) ? node.data.length : node.childNodes.length;
    }
    function indexOf(node) {
        var index = 0;
        for (var sibling = node.previousSibling; sibling; sibling = sibling.previousSibling)
            index++;
        return index;
    }
    function isInclusiveAncestor(ancestor, node) {
        for (; node; node = node.parentNode) {
            if (node === ancestor)
                return true;
        }
        return false;
    }
    // The next node in tree order, staying inside root (null past its end).
    function following(node, root) {
        if (node.firstChild)
            return node.firstChild;
        for (; node && node !== root; node = node.parentNode) {
            if (node.nextSibling)
                return node.nextSibling;
        }
        return null;
    }
    function domError(name, message) {
        return new globalThis.DOMException(message, name);
    }

    // -1, 0 or 1: boundary point (a, aOffset) before, equal to or after (b, bOffset).
    function compareBoundary(a, aOffset, b, bOffset) {
        if (a === b)
            return aOffset === bOffset ? 0 : aOffset < bOffset ? -1 : 1;
        var position = a.compareDocumentPosition(b);
        if (position & 2)  // b precedes a
            return -compareBoundary(b, bOffset, a, aOffset);
        if (position & 16) {  // b is inside a
            var child = b;
            while (child.parentNode !== a)
                child = child.parentNode;
            return indexOf(child) < aOffset ? 1 : -1;
        }
        return -1;
    }

    function checkPoint(node, offset) {
        if (!node || typeof node.nodeType !== 'number')
            throw new TypeError("Failed to execute on 'Range': parameter 1 is not of type 'Node'.");
        if (node.nodeType === 10)
            throw domError('InvalidNodeTypeError', 'The node provided is a doctype.');
        if (offset > nodeLength(node))
            throw domError('IndexSizeError', 'The offset ' + offset + ' is larger than the node\'s length (' + nodeLength(node) + ').');
    }

    function Range() {
        var document = global.document;
        Object.defineProperties(this, {
            startContainer: { value: document, writable: true, enumerable: true },
            startOffset: { value: 0, writable: true, enumerable: true },
            endContainer: { value: document, writable: true, enumerable: true },
            endOffset: { value: 0, writable: true, enumerable: true }
        });
    }
    Range.START_TO_START = Range.prototype.START_TO_START = 0;
    Range.START_TO_END = Range.prototype.START_TO_END = 1;
    Range.END_TO_END = Range.prototype.END_TO_END = 2;
    Range.END_TO_START = Range.prototype.END_TO_START = 3;
    var prototype = Range.prototype;
    Object.defineProperty(prototype, 'collapsed', {
        get: function () { return this.startContainer === this.endContainer && this.startOffset === this.endOffset; }, configurable: true
    });
    Object.defineProperty(prototype, 'commonAncestorContainer', {
        get: function () {
            var node = this.startContainer;
            while (!isInclusiveAncestor(node, this.endContainer))
                node = node.parentNode;
            return node;
        },
        configurable: true
    });
    function root(node) {
        while (node.parentNode)
            node = node.parentNode;
        return node;
    }
    prototype.setStart = function (node, offset) {
        offset = offset >>> 0;
        checkPoint(node, offset);
        this.startContainer = node;
        this.startOffset = offset;
        if (root(node) !== root(this.endContainer) || compareBoundary(node, offset, this.endContainer, this.endOffset) > 0) {
            this.endContainer = node;
            this.endOffset = offset;
        }
    };
    prototype.setEnd = function (node, offset) {
        offset = offset >>> 0;
        checkPoint(node, offset);
        this.endContainer = node;
        this.endOffset = offset;
        if (root(node) !== root(this.startContainer) || compareBoundary(node, offset, this.startContainer, this.startOffset) < 0) {
            this.startContainer = node;
            this.startOffset = offset;
        }
    };
    function parentOf(node) {
        if (!node.parentNode)
            throw domError('InvalidNodeTypeError', 'the given node has no parent.');
        return node.parentNode;
    }
    prototype.setStartBefore = function (node) { this.setStart(parentOf(node), indexOf(node)); };
    prototype.setStartAfter = function (node) { this.setStart(parentOf(node), indexOf(node) + 1); };
    prototype.setEndBefore = function (node) { this.setEnd(parentOf(node), indexOf(node)); };
    prototype.setEndAfter = function (node) { this.setEnd(parentOf(node), indexOf(node) + 1); };
    prototype.collapse = function (toStart) {
        if (toStart) {
            this.endContainer = this.startContainer;
            this.endOffset = this.startOffset;
        } else {
            this.startContainer = this.endContainer;
            this.startOffset = this.endOffset;
        }
    };
    prototype.selectNode = function (node) {
        var parent = parentOf(node);
        var index = indexOf(node);
        this.startContainer = parent;
        this.startOffset = index;
        this.endContainer = parent;
        this.endOffset = index + 1;
    };
    prototype.selectNodeContents = function (node) {
        checkPoint(node, 0);
        this.startContainer = node;
        this.startOffset = 0;
        this.endContainer = node;
        this.endOffset = nodeLength(node);
    };
    prototype.cloneRange = function () {
        var copy = new Range();
        copy.startContainer = this.startContainer;
        copy.startOffset = this.startOffset;
        copy.endContainer = this.endContainer;
        copy.endOffset = this.endOffset;
        return copy;
    };
    prototype.detach = function () {};
    prototype.compareBoundaryPoints = function (how, source) {
        switch (how) {
        case 0: return compareBoundary(this.startContainer, this.startOffset, source.startContainer, source.startOffset);
        case 1: return compareBoundary(this.endContainer, this.endOffset, source.startContainer, source.startOffset);
        case 2: return compareBoundary(this.endContainer, this.endOffset, source.endContainer, source.endOffset);
        case 3: return compareBoundary(this.startContainer, this.startOffset, source.endContainer, source.endOffset);
        default: throw domError('NotSupportedError', 'The comparison method provided must be one of the Range constants.');
        }
    };
    prototype.comparePoint = function (node, offset) {
        checkPoint(node, offset);
        if (compareBoundary(node, offset, this.startContainer, this.startOffset) < 0)
            return -1;
        if (compareBoundary(node, offset, this.endContainer, this.endOffset) > 0)
            return 1;
        return 0;
    };
    prototype.isPointInRange = function (node, offset) {
        if (root(node) !== root(this.startContainer))
            return false;
        return this.comparePoint(node, offset) === 0;
    };
    prototype.intersectsNode = function (node) {
        var parent = node.parentNode;
        if (!parent)
            return root(node) === root(this.startContainer);
        var offset = indexOf(node);
        return compareBoundary(parent, offset, this.endContainer, this.endOffset) < 0 &&
            compareBoundary(parent, offset + 1, this.startContainer, this.startOffset) > 0;
    };
    prototype.toString = function () {
        var start = this.startContainer;
        var end = this.endContainer;
        if (start === end && isCharacterData(start))
            return start.nodeType === 3 ? start.data.slice(this.startOffset, this.endOffset) : '';
        var text = '';
        if (start.nodeType === 3)
            text += start.data.slice(this.startOffset);
        var stop = end.nodeType === 3 ? end : (end.childNodes[this.endOffset] || null);
        var node = start.nodeType === 3 ? following(start, null) : (start.childNodes[this.startOffset] || following(start, null));
        // Skip over start's own subtree when it is a text node already counted.
        for (; node && node !== stop; node = following(node, null)) {
            if (stop === null && !isInclusiveAncestor(end, node))
                break;
            if (node.nodeType === 3)
                text += node.data;
        }
        if (end.nodeType === 3 && end !== start)
            text += end.data.slice(0, this.endOffset);
        return text;
    };

    // ---- content operations ------------------------------------------------------------

    // Splits text at offset (Text.splitText), returning the new second half.
    function splitText(text, offset) {
        var rest = text.ownerDocument.createTextNode(text.data.slice(offset));
        text.data = text.data.slice(0, offset);
        if (text.parentNode)
            text.parentNode.insertBefore(rest, text.nextSibling);
        return rest;
    }
    prototype.insertNode = function (node) {
        var start = this.startContainer;
        var parent;
        var before;
        if (start.nodeType === 3) {
            parent = start.parentNode;
            before = splitText(start, this.startOffset);
        } else {
            parent = start;
            before = start.childNodes[this.startOffset] || null;
        }
        parent.insertBefore(node, before);
        if (this.collapsed)
            this.setEnd(parent, indexOf(node) + 1);
    };
    // The nodes fully inside the range, outermost first, in tree order.
    function containedNodes(range) {
        var nodes = [];
        var common = range.commonAncestorContainer;
        for (var node = common.firstChild; node; ) {
            var inside = compareBoundary(node.parentNode, indexOf(node), range.startContainer, range.startOffset) >= 0 &&
                compareBoundary(node.parentNode, indexOf(node) + 1, range.endContainer, range.endOffset) <= 0;
            if (inside) {
                nodes.push(node);
                // Not into it: its children are contained too, and go with it.
                while (node && node !== common && !node.nextSibling)
                    node = node.parentNode;
                node = node && node !== common ? node.nextSibling : null;
            } else {
                node = following(node, common);
            }
        }
        return nodes;
    }
    prototype.cloneContents = function () {
        var document = this.startContainer.ownerDocument || this.startContainer;
        var fragment = document.createDocumentFragment();
        var start = this.startContainer;
        var end = this.endContainer;
        if (start === end && isCharacterData(start)) {
            fragment.appendChild(document.createTextNode(start.data.slice(this.startOffset, this.endOffset)));
            return fragment;
        }
        if (start.nodeType === 3)
            fragment.appendChild(document.createTextNode(start.data.slice(this.startOffset)));
        containedNodes(this).forEach(function (node) { fragment.appendChild(node.cloneNode(true)); });
        if (end.nodeType === 3)
            fragment.appendChild(document.createTextNode(end.data.slice(0, this.endOffset)));
        return fragment;
    };
    prototype.deleteContents = function () {
        var start = this.startContainer;
        var end = this.endContainer;
        if (this.collapsed)
            return;
        if (start === end && isCharacterData(start)) {
            start.data = start.data.slice(0, this.startOffset) + start.data.slice(this.endOffset);
            this.collapse(true);
            return;
        }
        var startOffset = this.startOffset;
        var endOffset = this.endOffset;
        var contained = containedNodes(this);
        contained.forEach(function (node) {
            if (node.parentNode)
                node.parentNode.removeChild(node);
        });
        if (start.nodeType === 3)
            start.data = start.data.slice(0, startOffset);
        if (end.nodeType === 3 && end !== start)
            end.data = end.data.slice(endOffset);
        // Removed nodes were all after the start point, so its offset still holds.
        this.startOffset = Math.min(startOffset, nodeLength(start));
        this.collapse(true);
    };
    prototype.extractContents = function () {
        var fragment = this.cloneContents();
        this.deleteContents();
        return fragment;
    };
    prototype.surroundContents = function (parent) {
        var contents = this.extractContents();
        while (parent.firstChild)
            parent.removeChild(parent.firstChild);
        this.insertNode(parent);
        parent.appendChild(contents);
        this.selectNode(parent);
    };
    prototype.createContextualFragment = function (markup) {
        var document = this.startContainer.ownerDocument || global.document;
        var holder = document.createElement('div');
        holder.innerHTML = String(markup);
        var fragment = document.createDocumentFragment();
        while (holder.firstChild)
            fragment.appendChild(holder.firstChild);
        return fragment;
    };

    // ---- geometry (approximate, see the top) -------------------------------------------

    function elementOf(node) {
        return node.nodeType === 1 ? node : node.parentNode && node.parentNode.nodeType === 1 ? node.parentNode : null;
    }
    function rect(x, y, width, height) {
        return { x: x, y: y, left: x, top: y, width: width, height: height, right: x + width, bottom: y + height,
                 toJSON: function () { return { x: x, y: y, width: width, height: height }; } };
    }
    function textMetrics(element) {
        var style = global.getComputedStyle(element);
        var size = parseFloat(style.fontSize) || 16;
        var weight = parseInt(style.fontWeight, 10) || 400;
        var line = parseFloat(style.lineHeight);
        return { size: size, face: weight >= 600 ? 1 : 0, line: line > 0 ? line : size * 1.2 };
    }
    prototype.getClientRects = function () {
        var rects = [];
        var start = this.startContainer;
        var end = this.endContainer;
        var element = elementOf(start);
        if (element && start === end && start.nodeType === 3) {
            var box = element.getBoundingClientRect();
            var metrics = textMetrics(element);
            var before = native.measureText(start.data.slice(0, this.startOffset), metrics.size, metrics.face);
            var width = native.measureText(start.data.slice(this.startOffset, this.endOffset), metrics.size, metrics.face);
            rects.push(rect(box.left + Math.min(before, box.width), box.top, width, metrics.line));
        } else {
            var seen = [];
            [start, end].forEach(function (node) {
                var owner = elementOf(node);
                if (owner && seen.indexOf(owner) < 0) {
                    seen.push(owner);
                    var box = owner.getBoundingClientRect();
                    rects.push(rect(box.left, box.top, box.width, box.height));
                }
            });
        }
        Object.defineProperty(rects, 'item', { value: function (index) { return rects[index] || null; } });
        return rects;
    };
    prototype.getBoundingClientRect = function () {
        var rects = this.getClientRects();
        if (!rects.length)
            return rect(0, 0, 0, 0);
        var left = Infinity, top = Infinity, right = -Infinity, bottom = -Infinity;
        rects.forEach(function (item) {
            left = Math.min(left, item.left);
            top = Math.min(top, item.top);
            right = Math.max(right, item.right);
            bottom = Math.max(bottom, item.bottom);
        });
        return rect(left, top, right - left, bottom - top);
    };

    // ---- Selection ---------------------------------------------------------------------

    function Selection() {
        throw new TypeError('Illegal constructor');
    }
    var selections = new WeakMap();
    var changePending = false;
    function changed(selection) {
        if (changePending)
            return;
        changePending = true;
        shared.intrinsics.setTimeout(function () {
            changePending = false;
            selection._document.dispatchEvent(new global.Event('selectionchange'));
        }, 0);
    }
    function selectionFor(document) {
        var selection = selections.get(document);
        if (!selection) {
            selection = Object.create(Selection.prototype);
            Object.defineProperty(selection, '_document', { value: document });
            Object.defineProperty(selection, '_range', { value: null, writable: true });
            Object.defineProperty(selection, '_backward', { value: false, writable: true });
            selections.set(document, selection);
        }
        return selection;
    }
    var selectionPrototype = Selection.prototype;
    function getter(name, get) {
        Object.defineProperty(selectionPrototype, name, { get: get, configurable: true, enumerable: true });
    }
    getter('rangeCount', function () { return this._range ? 1 : 0; });
    getter('anchorNode', function () { return this._range ? (this._backward ? this._range.endContainer : this._range.startContainer) : null; });
    getter('anchorOffset', function () { return this._range ? (this._backward ? this._range.endOffset : this._range.startOffset) : 0; });
    getter('focusNode', function () { return this._range ? (this._backward ? this._range.startContainer : this._range.endContainer) : null; });
    getter('focusOffset', function () { return this._range ? (this._backward ? this._range.startOffset : this._range.endOffset) : 0; });
    getter('isCollapsed', function () { return !this._range || this._range.collapsed; });
    getter('type', function () { return !this._range ? 'None' : this._range.collapsed ? 'Caret' : 'Range'; });
    getter('direction', function () { return !this._range || this._range.collapsed ? 'none' : this._backward ? 'backward' : 'forward'; });
    selectionPrototype.getRangeAt = function (index) {
        if (!this._range || index !== 0)
            throw domError('IndexSizeError', "Failed to execute 'getRangeAt' on 'Selection': " + index + ' is not a valid index.');
        return this._range;
    };
    selectionPrototype.addRange = function (range) {
        if (this._range)
            return;
        this._range = range;
        this._backward = false;
        changed(this);
    };
    selectionPrototype.removeRange = function (range) {
        if (this._range === range) {
            this._range = null;
            changed(this);
        }
    };
    selectionPrototype.removeAllRanges = function () {
        if (this._range) {
            this._range = null;
            changed(this);
        }
    };
    selectionPrototype.empty = selectionPrototype.removeAllRanges;
    selectionPrototype.collapse = function (node, offset) {
        if (node === null || node === undefined) {
            this.removeAllRanges();
            return;
        }
        var range = new Range();
        range.setStart(node, offset >>> 0);
        this._range = range;
        this._backward = false;
        changed(this);
    };
    selectionPrototype.setPosition = selectionPrototype.collapse;
    selectionPrototype.collapseToStart = function () {
        if (this._range)
            this.collapse(this._range.startContainer, this._range.startOffset);
    };
    selectionPrototype.collapseToEnd = function () {
        if (this._range)
            this.collapse(this._range.endContainer, this._range.endOffset);
    };
    selectionPrototype.setBaseAndExtent = function (anchorNode, anchorOffset, focusNode, focusOffset) {
        anchorOffset = anchorOffset >>> 0;
        focusOffset = focusOffset >>> 0;
        checkPoint(anchorNode, anchorOffset);
        checkPoint(focusNode, focusOffset);
        var range = new Range();
        var backward = compareBoundary(focusNode, focusOffset, anchorNode, anchorOffset) < 0;
        if (backward) {
            range.setStart(focusNode, focusOffset);
            range.setEnd(anchorNode, anchorOffset);
        } else {
            range.setStart(anchorNode, anchorOffset);
            range.setEnd(focusNode, focusOffset);
        }
        this._range = range;
        this._backward = backward;
        changed(this);
    };
    selectionPrototype.extend = function (node, offset) {
        if (!this._range)
            throw domError('InvalidStateError', 'This Selection object doesn\'t have any Ranges.');
        this.setBaseAndExtent(this.anchorNode, this.anchorOffset, node, offset >>> 0);
    };
    selectionPrototype.selectAllChildren = function (node) {
        this.setBaseAndExtent(node, 0, node, nodeLength(node));
    };
    selectionPrototype.containsNode = function (node, partial) {
        if (!this._range)
            return false;
        if (partial)
            return this._range.intersectsNode(node);
        var parent = node.parentNode;
        if (!parent)
            return false;
        var offset = indexOf(node);
        return compareBoundary(parent, offset, this._range.startContainer, this._range.startOffset) >= 0 &&
            compareBoundary(parent, offset + 1, this._range.endContainer, this._range.endOffset) <= 0;
    };
    selectionPrototype.deleteFromDocument = function () {
        if (this._range)
            this._range.deleteContents();
    };
    selectionPrototype.modify = function () {};
    selectionPrototype.getComposedRanges = function () { return this._range ? [this._range] : []; };
    selectionPrototype.toString = function () { return this._range ? this._range.toString() : ''; };

    // caretRangeFromPoint: a collapsed range at the start of the element at (x, y): the
    // character offset under the point is not computed.
    function caretRangeFromPoint(document, x, y) {
        var element = document.elementFromPoint(x, y);
        if (!element)
            return null;
        var range = new Range();
        range.setStart(element, 0);
        return range;
    }

    // document.execCommand('copy') (#133): the 'copy' event goes to the focused element (else the
    // body), and unless a listener took over with clipboardData.setData + preventDefault, the
    // focused field's selected text or the document selection is what is copied. true when text
    // went to the clipboard (clipboard.js and "copy" buttons check it).
    function copyCommand(document) {
        var data = Object.create(null);
        var clipboardData = {
            setData: function (type, value) { data[String(type).toLowerCase()] = String(value); },
            getData: function (type) { var value = data[String(type).toLowerCase()]; return value === undefined ? '' : value; },
            clearData: function (type) { if (type === undefined) data = Object.create(null); else delete data[String(type).toLowerCase()]; },
            get types() { return Object.keys(data); },
            items: [], files: [], dropEffect: 'none', effectAllowed: 'uninitialized'
        };
        var focused = document.activeElement;
        var target = focused && focused !== document.body ? focused : (document.body || document.documentElement);
        var event = new global.ClipboardEvent('copy', { bubbles: true, cancelable: true, composed: true });
        Object.defineProperty(event, 'clipboardData', { value: clipboardData, configurable: true });
        var text;
        if (target && !target.dispatchEvent(event)) {
            text = data['text/plain'] !== undefined ? data['text/plain'] : data.text;
        } else if (focused && (focused.localName === 'textarea' || focused.localName === 'input') && typeof focused.selectionStart === 'number') {
            text = String(focused.value).slice(focused.selectionStart, focused.selectionEnd);
        } else {
            text = selectionFor(document).toString();
        }
        if (!text)
            return false;
        native.clipboardWrite(text);
        return true;
    }

    return { Range: Range, Selection: Selection, selectionFor: selectionFor, caretRangeFromPoint: caretRangeFromPoint, copyCommand: copyCommand };
})
