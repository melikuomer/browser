// Custom elements (customElements.define and the reactions), read into a page the first
// time it names customElements. Called with (native, shared); returns the registry.
//
// How elements become instances. HTMLElement (prelude) is a constructor that asks
// construct() below: called from a class's super(), it hands back the element being
// upgraded, or a new element of the class's name, with the class's prototype. An element
// is upgraded (its class constructor run on it) when it is
//   - created by document.createElement (wrapped below while definitions exist),
//   - created by the parser or a clone: innerHTML/insertAdjacentHTML report their new
//     nodes through the mutation hook, cloneNode is wrapped below,
//   - in the document (or a shadow tree under it) when its name is defined.
// Reactions (connected/disconnected/attributeChanged) run synchronously from the DOM's
// mutation hook, which C calls while native.customReactions is on: inside the DOM call
// that caused them, as the spec's CEReactions do before the call returns.
//
// Customized built-ins (m10): define(name, class extends HTMLParagraphElement, {extends:
// 'p'}) upgrades <p is="name"> and createElement('p', {is: 'name'}); the is value is kept
// beside the element (isValues), as the spec keeps it outside the attribute list.
// Sharp edges: adoptedCallback never fires (one document per realm); order across several
// names in one subtree is per name, not strict tree order.
(function (native, shared) {
    'use strict';
    var global = shared.global;
    var definitions = new Map();       // name -> definition
    var byConstructor = new Map();     // constructor -> definition
    var upgraded = new WeakSet();      // elements whose constructor ran (or failed)
    var upgrading = [];                // elements whose constructor is running now
    var pending = new Map();           // name -> [resolve] for whenDefined
    var isValues = new WeakMap();      // element -> the "is" value it was created with
    // Selector lists of defined names, 16 per list (the selector engine's cap on a list):
    // ['a-b,c-d,...', ...]. Elements are found list by list, so order across lists is not
    // tree order.
    var names = [];
    var nameCount = 0;

    function isValidName(name) {
        return /^[a-z][-.0-9_a-z·À-￿]*-[-.0-9_a-z·À-￿]*$/.test(name) &&
            ['annotation-xml', 'color-profile', 'font-face', 'font-face-src', 'font-face-uri', 'font-face-format',
             'font-face-name', 'missing-glyph'].indexOf(name) < 0;
    }
    function domError(name, message) {
        var error = new Error(message);
        error.name = name;
        return error;
    }

    // super() inside a custom element class.
    shared.setConstruct(function (newTarget) {
        var definition = byConstructor.get(newTarget);
        if (!definition)
            throw new TypeError('Illegal constructor');
        var element = upgrading.length ? upgrading[upgrading.length - 1] : shared.createElement.call(global.document, definition.localName);
        if (!upgrading.length && definition.localName !== definition.name)
            isValues.set(element, definition.name);
        Object.setPrototypeOf(element, newTarget.prototype);
        upgraded.add(element);
        return element;
    });

    function call(element, callback, argumentsList) {
        if (typeof callback !== 'function')
            return;
        try {
            callback.apply(element, argumentsList || []);
        } catch (error) {
            shared.reportError(error);
        }
    }

    // Runs element's class constructor on it. Returns true when it ran now (then the
    // upgrade has already given it its initial attributeChanged and, if connected, its
    // connectedCallback).
    function upgrade(element) {
        if (upgraded.has(element) || element.nodeType !== 1)
            return false;
        var definition = definitionOf(element);
        if (!definition)
            return false;
        upgraded.add(element);
        upgrading.push(element);
        try {
            var result = new definition.constructor();
            if (result !== element)
                throw new TypeError('A custom element constructor must return the element it upgrades');
        } catch (error) {
            shared.reportError(error);
            return true;
        } finally {
            upgrading.pop();
        }
        for (var index = 0; index < definition.observed.length; index++) {
            var name = definition.observed[index];
            if (element.hasAttribute(name))
                call(element, definition.attributeChanged, [name, null, element.getAttribute(name), null]);
        }
        if (element.isConnected)
            call(element, definition.connected);
        return true;
    }

    // Every element of a defined name in root's subtree and, through hosts, in their shadow
    // trees, root itself first: upgraded, then fn(element, upgradedNow) for each custom one.
    function visitOne(element, fn) {
        var now = upgrade(element);
        if (fn && upgraded.has(element))
            fn(element, now);
        var shadow = native.shadowRoot(element);
        if (shadow)
            visit(shadow, fn);
    }
    function visit(root, fn) {
        if (root.nodeType === 1) {
            if (definitionOf(root))
                visitOne(root, fn);
            else if (native.shadowRoot(root))
                visit(native.shadowRoot(root), fn);
        }
        if (nameCount === 0 || (root.nodeType !== 1 && root.nodeType !== 11 && root.nodeType !== 9))
            return;
        for (var list = 0; list < names.length; list++) {
            var found = root.querySelectorAll(names[list]);
            for (var index = 0; index < found.length; index++)
                visitOne(found[index], fn);
        }
    }

    // An autonomous element's definition is its name's; a customized built-in's is its is
    // value's (from creation, else the attribute), when the definition extends its tag.
    function definitionOf(element) {
        var is = isValues.get(element) || (element.getAttribute && element.getAttribute('is'));
        if (is) {
            var customized = definitions.get(is);
            if (customized && customized.localName === element.localName)
                return customized;
        }
        var definition = definitions.get(element.localName);
        return definition && definition.localName === definition.name ? definition : undefined;
    }

    // The DOM's mutation hook (prelude forwards here while definitions exist).
    function mutation(type, target, name, oldValue, added, removed) {
        if (type === 'attributes') {
            if (!upgraded.has(target))
                return;
            var definition = definitionOf(target);
            if (definition && definition.observed.indexOf(name) >= 0)
                call(target, definition.attributeChanged, [name, oldValue, target.getAttribute(name), null]);
            return;
        }
        if (type !== 'childList')
            return;
        // Template content is inert: nothing in a template is upgraded or connected (its
        // clones are, when imported).
        if (target.localName === 'template' || shared.isTemplateContent(target))
            return;
        var index;
        var wasConnected = target.isConnected;
        for (index = 0; removed && index < removed.length && wasConnected; index++) {
            var gone = removed[index];
            if (gone.isConnected || (gone.nodeType !== 1 && gone.nodeType !== 11))
                continue;  // still in: a move within the document
            visit(gone, function (element, now) {
                if (!now)
                    call(element, (definitionOf(element) || {}).disconnected);
            });
        }
        for (index = 0; added && index < added.length; index++) {
            var node = added[index];
            if (node.nodeType !== 1 && node.nodeType !== 11)
                continue;
            var connected = node.isConnected;
            visit(node, function (element, now) {
                if (connected && !now)
                    call(element, (definitionOf(element) || {}).connected);
            });
        }
    }

    // The registry's methods live on CustomElementRegistry.prototype (prelude exposes it);
    // customElements is the one instance.
    var registryPrototype = {
        define: function (name, constructor, options) {
            name = String(name);
            if (typeof constructor !== 'function')
                throw new TypeError("Failed to execute 'define' on 'CustomElementRegistry': parameter 2 is not a constructor");
            if (!isValidName(name))
                throw domError('SyntaxError', "Failed to execute 'define' on 'CustomElementRegistry': \"" + name + "\" is not a valid custom element name");
            if (definitions.has(name) || byConstructor.has(constructor))
                throw domError('NotSupportedError', "Failed to execute 'define' on 'CustomElementRegistry': the name \"" + name + "\" has already been used with this registry");
            var localName = name;
            if (options && options.extends !== undefined) {
                localName = String(options.extends);
                if (isValidName(localName) || global.document.createElement(localName) instanceof global.HTMLUnknownElement)
                    throw domError('NotSupportedError', "Failed to execute 'define' on 'CustomElementRegistry': \"" + localName + "\" is not a built-in element name");
            }
            var prototype = constructor.prototype;
            var observed = constructor.observedAttributes;
            var definition = {
                name: name, localName: localName, constructor: constructor,
                connected: prototype.connectedCallback, disconnected: prototype.disconnectedCallback,
                attributeChanged: prototype.attributeChangedCallback,
                observed: observed ? Array.prototype.map.call(observed, String) : []
            };
            definitions.set(name, definition);
            byConstructor.set(constructor, definition);
            var selector = localName === name ? name : localName + '[is="' + name + '"]';
            if (nameCount % 16 === 0)
                names.push(selector);
            else
                names[names.length - 1] += ',' + selector;
            nameCount++;
            native.customReactions(1);
            // Upgrade what is already in the document, in its shadow trees too.
            visit(global.document, null);
            var waiting = pending.get(name);
            if (waiting) {
                pending.delete(name);
                waiting.forEach(function (resolve) { resolve(constructor); });
            }
        },
        get: function (name) {
            var definition = definitions.get(String(name));
            return definition ? definition.constructor : undefined;
        },
        getName: function (constructor) {
            var definition = byConstructor.get(constructor);
            return definition ? definition.name : null;
        },
        whenDefined: function (name) {
            name = String(name);
            if (!isValidName(name))
                return Promise.reject(domError('SyntaxError', '"' + name + '" is not a valid custom element name'));
            var definition = definitions.get(name);
            if (definition)
                return Promise.resolve(definition.constructor);
            return new Promise(function (resolve) {
                var list = pending.get(name) || [];
                list.push(resolve);
                pending.set(name, list);
            });
        },
        upgrade: function (root) {
            visit(root, null);
        }
    };
    var registry = Object.create(registryPrototype);

    // createElement and cloneNode make elements without a mutation to hear about.
    var documentPrototype = Object.getPrototypeOf(global.document);
    var nativeCreate = shared.createElement;
    Object.defineProperty(documentPrototype, 'createElement', {
        value: function createElement(name, options) {
            var lowered = String(name).toLowerCase();
            var is = options && typeof options === 'object' && options.is !== undefined ? String(options.is) : null;
            var definition = definitions.get(is !== null ? is : lowered);
            if (definition && definition.localName === lowered && this === global.document)
                return new definition.constructor();
            var element = nativeCreate.call(this, name, options);
            if (is !== null)
                isValues.set(element, is);
            return element;
        },
        writable: true, configurable: true
    });
    var nodePrototype = shared.nodePrototype;
    var nativeClone = nodePrototype.cloneNode;
    Object.defineProperty(nodePrototype, 'cloneNode', {
        value: function cloneNode(deep) {
            var copy = nativeClone.call(this, deep);
            if (definitions.size)
                visit(copy, null);
            return copy;
        },
        writable: true, configurable: true
    });

    return { registry: registry, registryPrototype: registryPrototype, mutation: mutation };
})
