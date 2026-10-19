// CSSStyleSheet as script builds it (new CSSStyleSheet + replaceSync / replace / insertRule),
// read into a page the first time it names CSSStyleSheet. Called with (native, shared);
// returns the constructor.
//
// A sheet is its text. cssRules splits it at top-level braces into { cssText } objects
// (selectorText and style for plain style rules); nothing else of CSSOM is modelled.
// replace() applies at once and resolves (a browser applies it a task later). Sheets
// adopted by shadow roots or the document tell shared.changed(sheet) when their text
// changes, so the owner can hand the new text to the style system.
(function (native, shared) {
    'use strict';
    function splitRules(text) {
        var rules = [];
        var depth = 0;
        var start = 0;
        var quote = '';
        for (var index = 0; index < text.length; index++) {
            var character = text.charAt(index);
            if (quote) {
                if (character === '\\')
                    index++;
                else if (character === quote)
                    quote = '';
                continue;
            }
            if (character === '"' || character === "'") {
                quote = character;
            } else if (character === '/' && text.charAt(index + 1) === '*') {
                var end = text.indexOf('*/', index + 2);
                index = end < 0 ? text.length : end + 1;
            } else if (character === '{') {
                depth++;
            } else if (character === '}') {
                depth--;
                if (depth === 0) {
                    rules.push(text.slice(start, index + 1).trim());
                    start = index + 1;
                }
            } else if (character === ';' && depth === 0) {
                // @import / @charset statements
                rules.push(text.slice(start, index + 1).trim());
                start = index + 1;
            }
        }
        return rules.filter(function (rule) { return rule.length > 0; });
    }
    function ruleObject(cssText) {
        var brace = cssText.indexOf('{');
        var rule = { cssText: cssText, type: cssText.charAt(0) === '@' ? 0 : 1 };
        if (rule.type === 1 && brace > 0) {
            rule.selectorText = cssText.slice(0, brace).trim();
            rule.style = { cssText: cssText.slice(brace + 1, cssText.lastIndexOf('}')).trim() };
        }
        return rule;
    }
    function CSSStyleSheet(options) {
        if (!(this instanceof CSSStyleSheet))
            throw new TypeError("Failed to construct 'CSSStyleSheet': Please use the 'new' operator");
        Object.defineProperty(this, '_rules', { value: [], writable: true });
        this.disabled = !!(options && options.disabled);
        this.media = { mediaText: options && options.media ? String(options.media) : '' };
    }
    function setRules(sheet, rules) {
        sheet._rules = rules;
        shared.changed(sheet);
    }
    CSSStyleSheet.prototype.replaceSync = function (text) { setRules(this, splitRules(String(text))); };
    CSSStyleSheet.prototype.replace = function (text) {
        try {
            this.replaceSync(text);
            return Promise.resolve(this);
        } catch (error) {
            return Promise.reject(error);
        }
    };
    CSSStyleSheet.prototype.insertRule = function (rule, index) {
        index = index === undefined ? 0 : index >>> 0;
        if (index > this._rules.length)
            throw Object.assign(new Error('The index provided is larger than the number of rules'), { name: 'IndexSizeError' });
        var rules = this._rules.slice();
        rules.splice(index, 0, String(rule).trim());
        setRules(this, rules);
        return index;
    };
    CSSStyleSheet.prototype.deleteRule = function (index) {
        index = index >>> 0;
        if (index >= this._rules.length)
            throw Object.assign(new Error('The index provided is out of range'), { name: 'IndexSizeError' });
        var rules = this._rules.slice();
        rules.splice(index, 1);
        setRules(this, rules);
    };
    CSSStyleSheet.prototype.addRule = function (selector, style, index) {
        return this.insertRule(selector + ' { ' + style + ' }', index === undefined ? this._rules.length : index);
    };
    Object.defineProperty(CSSStyleSheet.prototype, 'cssRules', {
        get: function () { return this._rules.map(ruleObject); }, configurable: true
    });
    Object.defineProperty(CSSStyleSheet.prototype, 'rules', {
        get: function () { return this.cssRules; }, configurable: true
    });
    // The whole sheet as text, for the style system.
    CSSStyleSheet.prototype._text = function () { return this._rules.join('\n'); };
    return CSSStyleSheet;
})
