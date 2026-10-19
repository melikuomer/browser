// TreeWalker, NodeIterator and NodeFilter, read into a page the first time it creates a
// walker or names NodeFilter (native.module). Called with (native, shared); returns the
// three. Lit stamps every template with a TreeWalker; Angular walks with one too.
//
// Plain JS over the DOM's own firstChild/nextSibling/parentNode getters: one native call
// per step. The NodeIterator does not track removals of its reference node (the spec's
// "pre-removing steps"); a page that removes nodes while iterating may see one twice.
(function (native, shared) {
    'use strict';
    var NodeFilter = Object.freeze({
        FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3,
        SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 0x1, SHOW_ATTRIBUTE: 0x2, SHOW_TEXT: 0x4, SHOW_CDATA_SECTION: 0x8,
        SHOW_ENTITY_REFERENCE: 0x10, SHOW_ENTITY: 0x20, SHOW_PROCESSING_INSTRUCTION: 0x40, SHOW_COMMENT: 0x80,
        SHOW_DOCUMENT: 0x100, SHOW_DOCUMENT_TYPE: 0x200, SHOW_DOCUMENT_FRAGMENT: 0x400, SHOW_NOTATION: 0x800
    });
    var ACCEPT = 1;
    var REJECT = 2;
    var SKIP = 3;

    function filterNode(walker, node) {
        if (walker._active)
            throw Object.assign(new Error('Filter is already running'), { name: 'InvalidStateError' });
        if (!((1 << (node.nodeType - 1)) & walker.whatToShow))
            return SKIP;
        var filter = walker.filter;
        if (filter === null)
            return ACCEPT;
        walker._active = true;
        try {
            var result = typeof filter === 'function' ? filter(node) : filter.acceptNode(node);
            return Number(result);
        } finally {
            walker._active = false;
        }
    }

    function setup(object, root, whatToShow, filter) {
        if (!root || typeof root.nodeType !== 'number')
            throw new TypeError("Failed to execute 'createTreeWalker' on 'Document': parameter 1 is not of type 'Node'.");
        Object.defineProperty(object, 'root', { value: root, enumerable: true });
        Object.defineProperty(object, 'whatToShow', { value: whatToShow === undefined ? 0xFFFFFFFF : whatToShow >>> 0, enumerable: true });
        Object.defineProperty(object, 'filter', { value: filter === undefined ? null : filter, enumerable: true });
        Object.defineProperty(object, '_active', { value: false, writable: true });
    }

    function TreeWalker() {
        throw new TypeError('Illegal constructor');
    }
    function createTreeWalker(root, whatToShow, filter) {
        var walker = Object.create(TreeWalker.prototype);
        setup(walker, root, whatToShow, filter);
        walker.currentNode = root;
        return walker;
    }
    TreeWalker.prototype.parentNode = function () {
        var node = this.currentNode;
        while (node !== null && node !== this.root) {
            node = node.parentNode;
            if (node !== null && filterNode(this, node) === ACCEPT) {
                this.currentNode = node;
                return node;
            }
        }
        return null;
    };
    // firstChild/lastChild (first = true/false), the spec's "traverse children".
    function traverseChildren(walker, first) {
        var node = first ? walker.currentNode.firstChild : walker.currentNode.lastChild;
        while (node !== null) {
            var result = filterNode(walker, node);
            if (result === ACCEPT) {
                walker.currentNode = node;
                return node;
            }
            if (result === SKIP) {
                var child = first ? node.firstChild : node.lastChild;
                if (child !== null) {
                    node = child;
                    continue;
                }
            }
            while (node !== null) {
                var sibling = first ? node.nextSibling : node.previousSibling;
                if (sibling !== null) {
                    node = sibling;
                    break;
                }
                var parent = node.parentNode;
                if (parent === null || parent === walker.root || parent === walker.currentNode)
                    return null;
                node = parent;
            }
        }
        return null;
    }
    TreeWalker.prototype.firstChild = function () { return traverseChildren(this, true); };
    TreeWalker.prototype.lastChild = function () { return traverseChildren(this, false); };
    function traverseSiblings(walker, next) {
        var node = walker.currentNode;
        if (node === walker.root)
            return null;
        while (true) {
            var sibling = next ? node.nextSibling : node.previousSibling;
            while (sibling !== null) {
                node = sibling;
                var result = filterNode(walker, node);
                if (result === ACCEPT) {
                    walker.currentNode = node;
                    return node;
                }
                sibling = next ? node.firstChild : node.lastChild;
                if (result === REJECT || sibling === null)
                    sibling = next ? node.nextSibling : node.previousSibling;
            }
            node = node.parentNode;
            if (node === null || node === walker.root)
                return null;
            if (filterNode(walker, node) === ACCEPT)
                return null;
        }
    }
    TreeWalker.prototype.nextSibling = function () { return traverseSiblings(this, true); };
    TreeWalker.prototype.previousSibling = function () { return traverseSiblings(this, false); };
    TreeWalker.prototype.previousNode = function () {
        var node = this.currentNode;
        while (node !== this.root) {
            var sibling = node.previousSibling;
            while (sibling !== null) {
                node = sibling;
                var result = filterNode(this, node);
                while (result !== REJECT && node.lastChild !== null) {
                    node = node.lastChild;
                    result = filterNode(this, node);
                }
                if (result === ACCEPT) {
                    this.currentNode = node;
                    return node;
                }
                sibling = node.previousSibling;
            }
            if (node === this.root || node.parentNode === null)
                return null;
            node = node.parentNode;
            if (filterNode(this, node) === ACCEPT) {
                this.currentNode = node;
                return node;
            }
        }
        return null;
    };
    // currentNode may be outside root (Lit points it at a detached fragment): the walk then
    // runs to the end of that tree, as in browsers.
    TreeWalker.prototype.nextNode = function () {
        var node = this.currentNode;
        var result = ACCEPT;
        while (true) {
            while (result !== REJECT && node.firstChild !== null) {
                node = node.firstChild;
                result = filterNode(this, node);
                if (result === ACCEPT) {
                    this.currentNode = node;
                    return node;
                }
            }
            var sibling = null;
            var temporary = node;
            while (temporary !== null) {
                if (temporary === this.root)
                    return null;
                sibling = temporary.nextSibling;
                if (sibling !== null) {
                    node = sibling;
                    break;
                }
                temporary = temporary.parentNode;
            }
            if (temporary === null)
                return null;
            result = filterNode(this, node);
            if (result === ACCEPT) {
                this.currentNode = node;
                return node;
            }
        }
    };

    // Tree order following node, inside root; null past the end.
    function following(node, root) {
        if (node.firstChild !== null)
            return node.firstChild;
        while (node !== null && node !== root) {
            if (node.nextSibling !== null)
                return node.nextSibling;
            node = node.parentNode;
        }
        return null;
    }
    function preceding(node, root) {
        if (node === root)
            return null;
        var sibling = node.previousSibling;
        if (sibling === null)
            return node.parentNode;
        while (sibling.lastChild !== null)
            sibling = sibling.lastChild;
        return sibling;
    }
    function NodeIterator() {
        throw new TypeError('Illegal constructor');
    }
    function createNodeIterator(root, whatToShow, filter) {
        var iterator = Object.create(NodeIterator.prototype);
        setup(iterator, root, whatToShow, filter);
        Object.defineProperty(iterator, 'referenceNode', { value: root, writable: true, enumerable: true });
        Object.defineProperty(iterator, 'pointerBeforeReferenceNode', { value: true, writable: true, enumerable: true });
        return iterator;
    }
    function traverse(iterator, forward) {
        var node = iterator.referenceNode;
        var before = iterator.pointerBeforeReferenceNode;
        while (true) {
            if (forward) {
                if (!before) {
                    node = following(node, iterator.root);
                    if (node === null)
                        return null;
                }
                before = false;
            } else {
                if (before) {
                    node = preceding(node, iterator.root);
                    if (node === null)
                        return null;
                }
                before = true;
            }
            if (filterNode(iterator, node) === ACCEPT)
                break;
        }
        iterator.referenceNode = node;
        iterator.pointerBeforeReferenceNode = before;
        return node;
    }
    NodeIterator.prototype.nextNode = function () { return traverse(this, true); };
    NodeIterator.prototype.previousNode = function () { return traverse(this, false); };
    NodeIterator.prototype.detach = function () {};

    return {
        NodeFilter: NodeFilter, TreeWalker: TreeWalker, NodeIterator: NodeIterator,
        createTreeWalker: createTreeWalker, createNodeIterator: createNodeIterator
    };
})
