// A DOM written in JavaScript, just big enough for the TodoMVC ES5 workload
// (tests/fixtures/speedometer/.../javascript-es5/dist). Its only job is to let
// the same workload code run under QuickJS and under node so the two engines
// can be compared on identical work. Everything here is JS, so in this bench
// "DOM work" is JS work too: the ratio it gives is an engine ratio, not a
// browser ratio. No layout, no style, no rendering.
(function (global) {
    "use strict";

    var VOID = { input: true, br: true, img: true, meta: true, link: true, hr: true };

    function NodeList(items) {
        this.items = items;
        this.length = items.length;
        for (var index = 0; index < items.length; index++)
            this[index] = items[index];
    }
    NodeList.prototype.item = function (index) { return this.items[index] || null; };
    NodeList.prototype[Symbol.iterator] = function () { return this.items[Symbol.iterator](); };

    function Node(type) {
        this.nodeType = type;
        this.parentNode = null;
        this.childNodes = [];
        this.listeners = null;
    }
    Node.prototype.appendChild = function (child) {
        if (child.parentNode)
            child.parentNode.removeChild(child);
        child.parentNode = this;
        this.childNodes.push(child);
        return child;
    };
    Node.prototype.removeChild = function (child) {
        var index = this.childNodes.indexOf(child);
        if (index < 0)
            throw new Error("removeChild: not a child");
        this.childNodes.splice(index, 1);
        child.parentNode = null;
        return child;
    };
    Node.prototype.replaceChildren = function () {
        for (var index = 0; index < this.childNodes.length; index++)
            this.childNodes[index].parentNode = null;
        this.childNodes = [];
        for (var argument = 0; argument < arguments.length; argument++)
            this.appendChild(arguments[argument]);
    };
    Object.defineProperty(Node.prototype, "textContent", {
        get: function () {
            if (this.nodeType === 3)
                return this.data;
            var text = "";
            for (var index = 0; index < this.childNodes.length; index++)
                text += this.childNodes[index].textContent;
            return text;
        },
        set: function (value) {
            if (this.nodeType === 3) {
                this.data = String(value);
                return;
            }
            this.replaceChildren();
            if (value !== "")
                this.appendChild(new Text(String(value)));
        },
    });
    Node.prototype.addEventListener = function (type, callback, capture) {
        if (!this.listeners)
            this.listeners = [];
        this.listeners.push({ type: type, callback: callback, capture: !!capture });
    };
    Node.prototype.removeEventListener = function () {};
    function invoke(node, event, capture) {
        if (!node.listeners)
            return;
        event.currentTarget = node;
        for (var index = 0; index < node.listeners.length; index++) {
            var listener = node.listeners[index];
            if (listener.type === event.type && (listener.capture === capture || node === event.target))
                listener.callback.call(node, event);
        }
    }
    // Capture down the ancestor path, then target, then bubble (when the event bubbles).
    Node.prototype.dispatchEvent = function (event) {
        event.target = this;
        var path = [];
        for (var node = this.parentNode; node; node = node.parentNode)
            path.push(node);
        if (this.ownerDocumentIsDocument !== false)
            path.push(global);
        for (var down = path.length - 1; down >= 0; down--)
            invoke(path[down], event, true);
        invoke(this, event, false);
        if (event.bubbles) {
            for (var up = 0; up < path.length; up++)
                invoke(path[up], event, false);
        }
        return !event.defaultPrevented;
    };

    function Text(data) {
        Node.call(this, 3);
        this.data = data;
    }
    Text.prototype = Object.create(Node.prototype);

    function Element(tagName) {
        Node.call(this, 1);
        this.tagName = tagName.toUpperCase();
        this.attributes = {};
        this.style = {};
        this.value = "";
        this.checked = false;
        var element = this;
        this.dataset = new Proxy({}, {
            get: function (target, key) { return element.attributes["data-" + String(key)]; },
            set: function (target, key, value) { element.attributes["data-" + String(key)] = String(value); return true; },
        });
    }
    Element.prototype = Object.create(Node.prototype);
    Element.prototype.getAttribute = function (name) {
        return Object.prototype.hasOwnProperty.call(this.attributes, name) ? this.attributes[name] : null;
    };
    Element.prototype.setAttribute = function (name, value) {
        this.attributes[name] = String(value);
        if (name === "checked")
            this.checked = true;
        if (name === "value")
            this.value = String(value);
    };
    Object.defineProperty(Element.prototype, "className", {
        get: function () { return this.attributes["class"] || ""; },
        set: function (value) { this.attributes["class"] = String(value); },
    });
    Element.prototype.focus = function () { global.document.activeElement = this; };
    Element.prototype.blur = function () {
        if (global.document.activeElement === this)
            global.document.activeElement = null;
        this.dispatchEvent(new Event("blur", {}));
    };
    Element.prototype.click = function () {
        if (this.tagName === "INPUT" && this.attributes.type === "checkbox")
            this.checked = !this.checked;
        this.dispatchEvent(new Event("click", { bubbles: true }));
    };

    // Selectors: compound parts (tag, .class, [attr], [attr="value"]) joined by
    // descendant combinators, comma lists not needed by the workload.
    function parseCompound(text) {
        var compound = { tag: null, classes: [], attributes: [] };
        var pattern = /([a-zA-Z][a-zA-Z0-9-]*)|\.([a-zA-Z0-9_-]+)|\[([a-zA-Z-]+)(?:="([^"]*)")?\]/g;
        var match;
        while ((match = pattern.exec(text)) !== null) {
            if (match[1])
                compound.tag = match[1].toUpperCase();
            else if (match[2])
                compound.classes.push(match[2]);
            else
                compound.attributes.push({ name: match[3], value: match[4] });
        }
        return compound;
    }
    var selectorCache = new Map();
    function parseSelector(selector) {
        var parsed = selectorCache.get(selector);
        if (parsed)
            return parsed;
        parsed = selector.trim().replace(/\[[^\]]*\]/g, function (part) { return part.replace(/ /g, "\u0000"); })
            .split(/\s+/).map(function (part) { return parseCompound(part.replace(/\u0000/g, " ")); });
        selectorCache.set(selector, parsed);
        return parsed;
    }
    function matchesCompound(element, compound) {
        if (compound.tag && element.tagName !== compound.tag)
            return false;
        if (compound.classes.length) {
            var classes = " " + element.className + " ";
            for (var index = 0; index < compound.classes.length; index++) {
                if (classes.indexOf(" " + compound.classes[index] + " ") < 0)
                    return false;
            }
        }
        for (var attribute = 0; attribute < compound.attributes.length; attribute++) {
            var wanted = compound.attributes[attribute];
            var actual = element.getAttribute(wanted.name);
            if (actual === null || (wanted.value !== undefined && actual !== wanted.value))
                return false;
        }
        return true;
    }
    function matchesSelector(element, parts, scope) {
        if (!matchesCompound(element, parts[parts.length - 1]))
            return false;
        var index = parts.length - 2;
        for (var node = element.parentNode; index >= 0 && node && node !== scope; node = node.parentNode) {
            if (node.nodeType === 1 && matchesCompound(node, parts[index]))
                index--;
        }
        return index < 0;
    }
    function collect(root, parts, results, first) {
        for (var index = 0; index < root.childNodes.length; index++) {
            var child = root.childNodes[index];
            if (child.nodeType !== 1)
                continue;
            if (matchesSelector(child, parts, root === global.document ? null : undefined)) {
                results.push(child);
                if (first)
                    return true;
            }
            if (collect(child, parts, results, first) && first)
                return true;
        }
        return false;
    }
    Node.prototype.querySelector = function (selector) {
        var results = [];
        collect(this, parseSelector(selector), results, true);
        return results.length ? results[0] : null;
    };
    Node.prototype.querySelectorAll = function (selector) {
        var results = [];
        collect(this, parseSelector(selector), results, false);
        return new NodeList(results);
    };

    // HTML: tags with quoted or bare attributes, text, &-entities for the five escapes.
    function decode(text) {
        return text.replace(/&(amp|lt|gt|quot|#x27|#x60);/g, function (all, name) {
            return { amp: "&", lt: "<", gt: ">", quot: "\"", "#x27": "'", "#x60": "`" }[name];
        });
    }
    function parseHtml(html, root) {
        var stack = [root];
        var pattern = /<\/([a-zA-Z0-9]+)\s*>|<([a-zA-Z0-9]+)((?:\s+[^\s=>\/]+(?:="[^"]*"|=[^\s>]+)?)*)\s*\/?>|([^<]+)/g;
        var match;
        while ((match = pattern.exec(html)) !== null) {
            var top = stack[stack.length - 1];
            if (match[1]) {
                if (stack.length > 1)
                    stack.pop();
            } else if (match[2]) {
                var element = new Element(match[2]);
                var attributePattern = /([^\s=>\/]+)(?:="([^"]*)"|=([^\s>]+))?/g;
                var attribute;
                while ((attribute = attributePattern.exec(match[3])) !== null)
                    element.setAttribute(attribute[1], decode(attribute[2] !== undefined ? attribute[2] : (attribute[3] || "")));
                top.appendChild(element);
                if (!VOID[match[2].toLowerCase()])
                    stack.push(element);
            } else if (match[4].trim() !== "" || top !== root) {
                top.appendChild(new Text(decode(match[4])));
            }
        }
    }

    function Event(type, init) {
        this.type = type;
        this.bubbles = !!(init && init.bubbles);
        this.cancelable = !!(init && init.cancelable);
        this.defaultPrevented = false;
        this.target = null;
        this.currentTarget = null;
        if (init) {
            for (var key in init) {
                if (!(key in this))
                    this[key] = init[key];
            }
        }
    }
    Event.prototype.preventDefault = function () { this.defaultPrevented = true; };
    Event.prototype.stopPropagation = function () {};
    function KeyboardEvent(type, init) { Event.call(this, type, init); }
    KeyboardEvent.prototype = Object.create(Event.prototype);

    function DOMParser() {}
    DOMParser.prototype.parseFromString = function (html) {
        var body = new Element("body");
        parseHtml(html, body);
        return { body: body };
    };

    var document = new Node(9);
    document.location = { hash: "" };
    document.activeElement = null;
    document.createElement = function (tagName) { return new Element(tagName); };
    document.body = new Element("body");
    document.appendChild(document.body);

    global.window = global;
    global.document = document;
    global.NodeList = NodeList;
    global.Event = Event;
    global.KeyboardEvent = KeyboardEvent;
    global.DOMParser = DOMParser;
    global.fakeDom = {
        parseHtml: parseHtml,
        reset: function (bodyHtml) {
            document.body.replaceChildren();
            parseHtml(bodyHtml, document.body);
            global.listeners = null;
        },
    };
    global.addEventListener = function (type, callback, capture) { Node.prototype.addEventListener.call(global, type, callback, capture); };
    global.dispatchWindowEvent = function (type) { invoke(global, new Event(type, {}), false); };
})(globalThis);
