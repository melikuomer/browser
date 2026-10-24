// Form control behaviour that is all script and no layout (m10), read into a page the
// first time it touches one of these members (native.module): constraint validation
// (validity, checkValidity, setCustomValidity...), the text selection of inputs and
// textareas (selectionStart, setSelectionRange, setRangeText, select), <dialog>'s
// show/showModal/close, and new Option(). Called with (native, shared); returns the
// members the prelude installs as forwarding stubs.
//
// Sharp edges: tooLong/tooShort and badInput are never set (they need a user edit, and
// there is no typing into a page here); the selection is bookkeeping only (nothing draws
// it); showModal does not make the rest of the page inert and Escape does not cancel.
(function (native, shared) {
    'use strict';
    var global = shared.global;
    var domError = shared.domError;

    // ---- constraint validation ------------------------------------------------------------

    var customMessages = new WeakMap();   // element -> setCustomValidity's message
    var validityObjects = new WeakMap();  // element -> its ValidityState (one per element)

    function inputType(element) {
        return element.localName === 'input' ? String(element.type || 'text').toLowerCase() : null;
    }
    function inDatalist(element) {
        for (var node = element.parentNode; node; node = node.parentNode) if (node.localName === 'datalist') return true;
        return false;
    }
    function disabled(element) {
        if (element.hasAttribute('disabled')) return true;
        // A disabled fieldset disables what is inside it, except in its first legend.
        for (var node = element.parentNode; node && node.nodeType === 1; node = node.parentNode) {
            if (node.localName === 'fieldset' && node.hasAttribute('disabled')) {
                var legend = node.querySelector(':scope > legend');
                if (!legend || !legend.contains(element)) return true;
            }
        }
        return false;
    }
    var BARRED_TYPES = ['hidden', 'reset', 'button'];
    var READONLY_TYPES = ['text', 'search', 'url', 'tel', 'email', 'password', 'date', 'month', 'week', 'time', 'datetime-local', 'number'];
    function willValidate(element) {
        var name = element.localName;
        if (name === 'input') {
            var type = inputType(element);
            if (BARRED_TYPES.indexOf(type) >= 0) return false;
            if (element.hasAttribute('readonly') && READONLY_TYPES.indexOf(type) >= 0) return false;
        } else if (name === 'textarea') {
            if (element.hasAttribute('readonly')) return false;
        } else if (name === 'button') {
            var buttonType = String(element.getAttribute('type') || 'submit').toLowerCase();
            if (buttonType === 'reset' || buttonType === 'button') return false;
        } else if (name !== 'select') {
            return false;  // fieldset, output, object: never candidates
        }
        return !disabled(element) && !inDatalist(element);
    }

    var EMAIL = /^[a-zA-Z0-9.!#$%&'*+\/=?^_`{|}~-]+@[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?(?:\.[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?)*$/;
    function typeMismatch(element, type, value) {
        if (value === '') return false;
        if (type === 'email') {
            var parts = element.hasAttribute('multiple') ? value.split(',').map(function (part) { return part.trim(); }) : [value];
            return parts.some(function (part) { return !EMAIL.test(part); });
        }
        if (type === 'url') {
            try { new global.URL(value); return false; } catch (error) { return true; }
        }
        return false;
    }
    function patternMismatch(element, value) {
        if (value === '' || !element.hasAttribute('pattern')) return false;
        var expression;
        try {
            expression = new RegExp('^(?:' + element.getAttribute('pattern') + ')$', 'v');
        } catch (error) {
            return false;  // an invalid pattern is ignored
        }
        var values = element.hasAttribute('multiple') && inputType(element) === 'email' ? value.split(',') : [value];
        return values.some(function (part) { return !expression.test(part.trim()); });
    }
    // Numbers of number/range inputs; dates as ms or months; null when not parsable.
    function numericValue(type, text) {
        if (text === '' || text === null) return null;
        if (type === 'number' || type === 'range') {
            if (!/^-?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][-+]?\d+)?$/.test(text)) return null;
            return parseFloat(text);
        }
        var match;
        if (type === 'date' && (match = /^(\d{4,})-(\d\d)-(\d\d)$/.exec(text))) return Date.UTC(+match[1], +match[2] - 1, +match[3]);
        if (type === 'month' && (match = /^(\d{4,})-(\d\d)$/.exec(text))) return (+match[1] - 1970) * 12 + (+match[2] - 1);
        if (type === 'time' && (match = /^(\d\d):(\d\d)(?::(\d\d)(?:\.(\d{1,3}))?)?$/.exec(text)))
            return ((+match[1] * 60 + +match[2]) * 60 + +(match[3] || 0)) * 1000 + +((match[4] || '0') + '00').slice(0, 3);
        if (type === 'datetime-local' && (match = /^(\d{4,})-(\d\d)-(\d\d)[T ](\d\d):(\d\d)(?::(\d\d)(?:\.(\d{1,3}))?)?$/.exec(text)))
            return Date.UTC(+match[1], +match[2] - 1, +match[3], +match[4], +match[5], +(match[6] || 0), +((match[7] || '0') + '00').slice(0, 3));
        if (type === 'week' && (match = /^(\d{4,})-W(\d\d)$/.exec(text))) return (+match[1]) * 100 + +match[2];
        return null;
    }
    var RANGED_TYPES = ['number', 'range', 'date', 'month', 'week', 'time', 'datetime-local'];
    var DEFAULT_STEPS = { number: 1, range: 1, date: 86400000, month: 1, week: 1, time: 60000, 'datetime-local': 60000 };
    var STEP_SCALES = { number: 1, range: 1, date: 86400000, month: 1, week: 1, time: 1000, 'datetime-local': 1000 };
    function stepMismatch(element, type, number) {
        var step = element.getAttribute('step');
        if (step !== null && step.toLowerCase() === 'any') return false;
        var parsed = step === null ? NaN : parseFloat(step);
        var size = parsed > 0 ? parsed * STEP_SCALES[type] : DEFAULT_STEPS[type];
        var base = numericValue(type, element.getAttribute('min'));
        if (base === null) base = numericValue(type, element.getAttribute('value'));
        if (base === null) base = 0;
        var steps = (number - base) / size;
        return Math.abs(steps - Math.round(steps)) > 1e-9;
    }
    function radioGroupChecked(element) {
        var name = element.getAttribute('name');
        if (!name) return element.checked;
        var scope = element.form || element.getRootNode();
        var radios = scope.querySelectorAll ? scope.querySelectorAll('input[type=radio]') : [];
        for (var index = 0; index < radios.length; index++) {
            var radio = radios[index];
            if (radio.getAttribute('name') === name && radio.form === element.form && radio.checked) return true;
        }
        return false;
    }
    function selectValueMissing(element) {
        if (!element.hasAttribute('required')) return false;
        var options = element.options || element.querySelectorAll('option');
        var selected = [];
        for (var index = 0; index < options.length; index++) if (options[index].selected) selected.push(options[index]);
        if (selected.length === 0) return true;
        // The placeholder label option: first option, empty value, in a single select of
        // display size 1, not inside an optgroup.
        var size = parseInt(element.getAttribute('size'), 10) || 1;
        var first = options[0];
        var placeholder = !element.multiple && size === 1 && first && first.value === '' && first.parentNode === element;
        return selected.every(function (option) { return placeholder && option === first; });
    }

    // The flags, computed when read.
    function flags(element) {
        var result = { valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false, tooShort: false,
                       rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false, customError: false };
        result.customError = !!customMessages.get(element);
        if (!willValidate(element))
            return result;  // barred: only a custom error is reported
        var name = element.localName;
        if (name === 'select') {
            result.valueMissing = selectValueMissing(element);
            return result;
        }
        if (name === 'textarea') {
            result.valueMissing = element.hasAttribute('required') && element.value === '';
            return result;
        }
        if (name !== 'input') return result;
        var type = inputType(element);
        var value = element.value;
        var required = element.hasAttribute('required');
        if (type === 'checkbox') result.valueMissing = required && !element.checked;
        else if (type === 'radio') result.valueMissing = required && !radioGroupChecked(element);
        else if (type === 'file') result.valueMissing = required && !(element.files && element.files.length);
        else if (['submit', 'image', 'color', 'range'].indexOf(type) < 0) result.valueMissing = required && value === '';
        if (['text', 'search', 'url', 'tel', 'email', 'password'].indexOf(type) >= 0) {
            result.typeMismatch = typeMismatch(element, type, value);
            result.patternMismatch = patternMismatch(element, value);
        }
        if (RANGED_TYPES.indexOf(type) >= 0) {
            var number = numericValue(type, value);
            if (number !== null) {
                var minimum = numericValue(type, element.getAttribute('min'));
                var maximum = numericValue(type, element.getAttribute('max'));
                var reversed = type === 'time' && minimum !== null && maximum !== null && minimum > maximum;
                if (!reversed) {
                    result.rangeUnderflow = minimum !== null && number < minimum;
                    result.rangeOverflow = maximum !== null && number > maximum;
                } else {
                    result.rangeUnderflow = result.rangeOverflow = number > maximum && number < minimum;
                }
                result.stepMismatch = stepMismatch(element, type, number);
            }
        }
        return result;
    }
    function valid(element) {
        var current = flags(element);
        for (var key in current) if (current[key]) return false;
        return true;
    }

    function ValidityState() { throw new TypeError('Illegal constructor'); }
    var validityPrototype = ValidityState.prototype;
    ['valueMissing', 'typeMismatch', 'patternMismatch', 'tooLong', 'tooShort', 'rangeUnderflow', 'rangeOverflow', 'stepMismatch',
     'badInput', 'customError'].forEach(function (key) {
        Object.defineProperty(validityPrototype, key, { get: function () { return flags(owners.get(this))[key]; }, configurable: true, enumerable: true });
    });
    Object.defineProperty(validityPrototype, 'valid', { get: function () { return valid(owners.get(this)); }, configurable: true, enumerable: true });
    Object.defineProperty(validityPrototype, Symbol.toStringTag, { value: 'ValidityState', configurable: true });
    var owners = new WeakMap();  // ValidityState -> element

    function check(element) {
        if (!willValidate(element) || valid(element)) return true;
        element.dispatchEvent(new global.Event('invalid', { cancelable: true }));
        return false;
    }
    function listed(form) {
        return Array.prototype.filter.call(form.elements || [], function (element) { return element.localName !== 'fieldset'; });
    }
    function formCheck(form) {
        var result = true;
        listed(form).forEach(function (element) { if (!check(element)) result = false; });
        return result;
    }
    var MESSAGES = { valueMissing: 'Please fill out this field.', typeMismatch: 'Please enter a valid value.',
                     patternMismatch: 'Please match the requested format.', rangeUnderflow: 'Value is too low.',
                     rangeOverflow: 'Value is too high.', stepMismatch: 'Please enter a valid value.' };

    var validation = {
        willValidate: { get: function () { return willValidate(this); } },
        validity: { get: function () {
            var state = validityObjects.get(this);
            if (!state) {
                state = Object.create(validityPrototype);
                owners.set(state, this);
                validityObjects.set(this, state);
            }
            return state;
        } },
        validationMessage: { get: function () {
            if (!willValidate(this)) return '';
            var custom = customMessages.get(this);
            if (custom) return custom;
            var current = flags(this);
            for (var key in MESSAGES) if (current[key]) return MESSAGES[key];
            return '';
        } },
        checkValidity: { value: function () { return this.localName === 'form' ? formCheck(this) : check(this); } },
        reportValidity: { value: function () { return this.localName === 'form' ? formCheck(this) : check(this); } },
        setCustomValidity: { value: function (message) {
            if (arguments.length < 1) throw new TypeError("Failed to execute 'setCustomValidity': 1 argument required");
            customMessages.set(this, String(message));
        } }
    };

    // ---- text selection of inputs and textareas ---------------------------------------------

    var SELECTABLE = ['text', 'search', 'url', 'tel', 'password'];
    var selections = new WeakMap();  // element -> {start, end, direction, value}
    function selectable(element) {
        return element.localName === 'textarea' || SELECTABLE.indexOf(inputType(element)) >= 0;
    }
    // The selection, moved to the end of the value when script changed the value since
    // (a programmatic value change puts the cursor at the end).
    function selectionOf(element) {
        var value = String(element.value);
        var state = selections.get(element);
        if (!state || state.value !== value) {
            var end = value.length;
            state = { start: end, end: end, direction: 'none', value: value };
            selections.set(element, state);
        }
        return state;
    }
    function setSelection(element, start, end, direction) {
        var state = selectionOf(element);
        var length = state.value.length;
        end = Math.min(end, length);
        start = Math.min(start, end);
        var changed = start !== state.start || end !== state.end;
        state.start = start;
        state.end = end;
        state.direction = direction === 'forward' || direction === 'backward' ? direction : 'none';
        if (changed) {
            shared.intrinsics.setTimeout(function () { element.dispatchEvent(new global.Event('select', { bubbles: true })); }, 0);
        }
    }
    function refuse(element, what) {
        if (!selectable(element))
            throw domError('InvalidStateError', "Failed to execute '" + what + "': the input element's type ('" + inputType(element) + "') does not support selection.");
    }
    function toOffset(value) { return value >>> 0; }

    var selection = {
        selectionStart: {
            get: function () { return selectable(this) ? selectionOf(this).start : null; },
            set: function (value) {
                refuse(this, 'selectionStart');
                var state = selectionOf(this);
                var start = toOffset(value);
                setSelection(this, start, Math.max(start, state.end), state.direction);
            }
        },
        selectionEnd: {
            get: function () { return selectable(this) ? selectionOf(this).end : null; },
            set: function (value) {
                refuse(this, 'selectionEnd');
                var state = selectionOf(this);
                setSelection(this, state.start, toOffset(value), state.direction);
            }
        },
        selectionDirection: {
            get: function () { return selectable(this) ? selectionOf(this).direction : null; },
            set: function (value) {
                refuse(this, 'selectionDirection');
                var state = selectionOf(this);
                setSelection(this, state.start, state.end, String(value));
            }
        },
        setSelectionRange: { value: function (start, end, direction) {
            refuse(this, 'setSelectionRange');
            setSelection(this, toOffset(start), toOffset(end), direction === undefined ? 'none' : String(direction));
        } },
        select: { value: function () {
            if (!selectable(this) && this.localName === 'input') return;
            setSelection(this, 0, String(this.value).length, 'none');
        } },
        setRangeText: { value: function (replacement, start, end, mode) {
            refuse(this, 'setRangeText');
            if (arguments.length < 1) throw new TypeError("Failed to execute 'setRangeText': 1 argument required");
            replacement = String(replacement);
            var state = selectionOf(this);
            if (arguments.length < 3) {
                start = state.start;
                end = state.end;
            } else {
                start = toOffset(start);
                end = toOffset(end);
                if (start > end) throw domError('IndexSizeError', "Failed to execute 'setRangeText': the start is after the end.");
            }
            var value = String(this.value);
            start = Math.min(start, value.length);
            end = Math.min(end, value.length);
            var selectionStart = state.start;
            var selectionEnd = state.end;
            this.value = value.slice(0, start) + replacement + value.slice(end);
            var newEnd = start + replacement.length;
            mode = mode === undefined ? 'preserve' : String(mode);
            if (mode === 'select') {
                selectionStart = start;
                selectionEnd = newEnd;
            } else if (mode === 'start') {
                selectionStart = selectionEnd = start;
            } else if (mode === 'end') {
                selectionStart = selectionEnd = newEnd;
            } else {
                var delta = replacement.length - (end - start);
                if (selectionStart > end) selectionStart += delta;
                else if (selectionStart > start) selectionStart = start;
                if (selectionEnd > end) selectionEnd += delta;
                else if (selectionEnd > start) selectionEnd = newEnd;
            }
            var fresh = selectionOf(this);  // the value changed: reset, then place
            fresh.start = Math.min(selectionStart, selectionEnd);
            fresh.end = selectionEnd;
            fresh.direction = 'none';
        } }
    };

    // ---- <dialog> ---------------------------------------------------------------------------

    var returnValues = new WeakMap();
    var modal = new WeakSet();
    var dialog = {
        returnValue: {
            get: function () { return returnValues.has(this) ? returnValues.get(this) : ''; },
            set: function (value) { returnValues.set(this, String(value)); }
        },
        show: { value: function () {
            if (this.hasAttribute('open')) {
                if (modal.has(this)) throw domError('InvalidStateError', "Failed to execute 'show' on 'HTMLDialogElement': the dialog is already open as a modal.");
                return;
            }
            this.setAttribute('open', '');
        } },
        showModal: { value: function () {
            if (this.hasAttribute('open')) {
                if (modal.has(this)) return;
                throw domError('InvalidStateError', "Failed to execute 'showModal' on 'HTMLDialogElement': the dialog is already open as a non-modal dialog.");
            }
            if (!this.isConnected) throw domError('InvalidStateError', "Failed to execute 'showModal' on 'HTMLDialogElement': the element is not in a document.");
            if (this.matches(':popover-open')) throw domError('InvalidStateError', "Failed to execute 'showModal' on 'HTMLDialogElement': the element is a popover that is open.");
            this.setAttribute('open', '');
            modal.add(this);
        } },
        close: { value: function (value) {
            if (!this.hasAttribute('open')) return;
            this.removeAttribute('open');
            modal.delete(this);
            if (value !== undefined) returnValues.set(this, String(value));
            var self = this;
            shared.intrinsics.setTimeout(function () { self.dispatchEvent(new global.Event('close')); }, 0);
        } },
        requestClose: { value: function (value) {
            if (!this.hasAttribute('open')) return;
            var proceed = this.dispatchEvent(new global.Event('cancel', { cancelable: true }));
            if (proceed) dialog.close.value.call(this, value);
        } }
    };

    // ---- new Option(text, value, defaultSelected, selected) ---------------------------------

    function Option(text, value, defaultSelected, selected) {
        if (!new.target) throw new TypeError("Failed to construct 'Option': Please use the 'new' operator");
        var option = global.document.createElement('option');
        if (text !== undefined && String(text) !== '') option.appendChild(global.document.createTextNode(String(text)));
        if (value !== undefined) option.setAttribute('value', String(value));
        if (defaultSelected) option.setAttribute('selected', '');
        if (selected) option.selected = true;
        return option;
    }
    Option.prototype = global.HTMLOptionElement.prototype;

    return { validation: validation, selection: selection, dialog: dialog, Option: Option, ValidityState: ValidityState };
})
