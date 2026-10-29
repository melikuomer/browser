// A minimal Intl (m7.3, #40 (4)): QuickJS-ng ships none, and page scripts (m.youtube.com
// first) construct Intl objects at startup and die on "Intl is not defined". Loaded on first
// use; called with (native, shared) and returns the Intl namespace.
//
// What it does: NumberFormat with grouping and decimal separators for the locale's
// language (en-style "1,234.5" or de/tr-style "1.234,5"), fraction digits, percent and a
// currency code prefix; DateTimeFormat as numeric month/day/year (en-US order, day-first
// elsewhere) and hour:minute when asked, in UTC or the device's zone; PluralRules one/other
// (English rules for every language); Collator by code point (with numeric option);
// Locale parsing; RelativeTimeFormat and ListFormat in English; DisplayNames with no names
// (the codes themselves, as ECMA-402 allows when data is missing). What it does not: CLDR data (month names,
// non-Latin digits, per-region formats), time zones other than UTC and the device's,
// formatToParts beyond literal splitting, compact notation.
(function (native, shared) {
    'use strict';
    function pickLocale(locales) {
        var list = locales === undefined ? shared.languages() : Array.isArray(locales) ? locales : [locales];
        var tag = String(list[0] || 'en-US');
        return /^[A-Za-z]{2,3}(-[A-Za-z0-9]{1,8})*$/.test(tag) ? tag : 'en-US';
    }
    function language(tag) { return tag.split('-')[0].toLowerCase(); }
    var commaDecimal = { de: 1, tr: 1, fr: 1, es: 1, it: 1, pt: 1, nl: 1, ru: 1, pl: 1, sv: 1, da: 1, fi: 1, nb: 1, cs: 1, el: 1, id: 1, uk: 1 };

    function NumberFormat(locales, options) {
        if (!(this instanceof NumberFormat)) return new NumberFormat(locales, options);
        options = options || {};
        this._locale = pickLocale(locales);
        this._style = options.style || 'decimal';
        this._currency = options.currency;
        this._minimum = options.minimumFractionDigits !== undefined ? options.minimumFractionDigits : this._style === 'currency' ? 2 : 0;
        this._maximum = options.maximumFractionDigits !== undefined ? Math.max(options.maximumFractionDigits, this._minimum)
                        : this._style === 'percent' ? Math.max(0, this._minimum) : Math.max(this._minimum, this._style === 'currency' ? 2 : 3);
        this._grouping = options.useGrouping !== false;
    }
    NumberFormat.prototype.format = function (value) {
        var number = Number(value);
        if (this._style === 'percent') number *= 100;
        if (!isFinite(number)) return isNaN(number) ? 'NaN' : (number < 0 ? '-∞' : '∞');
        var negative = number < 0 || Object.is(number, -0);
        var fixed = Math.abs(number).toFixed(this._maximum);
        var parts = fixed.split('.');
        var fraction = (parts[1] || '').replace(/0+$/, '');
        while (fraction.length < this._minimum) fraction += '0';
        var comma = commaDecimal[language(this._locale)];
        var group = comma ? '.' : ',';
        var integer = this._grouping ? parts[0].replace(/\B(?=(\d{3})+(?!\d))/g, group) : parts[0];
        var text = integer + (fraction ? (comma ? ',' : '.') + fraction : '');
        if (this._style === 'percent') text += '%';
        if (this._style === 'currency' && this._currency) text = (this._currency === 'USD' ? '$' : this._currency + ' ') + text;
        return (negative && Number(text.replace(/[^0-9]/g, '')) !== 0 ? '-' : '') + text;
    };
    NumberFormat.prototype.formatToParts = function (value) { return [{ type: 'literal', value: this.format(value) }]; };
    NumberFormat.prototype.resolvedOptions = function () {
        return { locale: this._locale, numberingSystem: 'latn', style: this._style, minimumFractionDigits: this._minimum,
                 maximumFractionDigits: this._maximum, useGrouping: this._grouping };
    };
    NumberFormat.supportedLocalesOf = function (locales) { return (Array.isArray(locales) ? locales : [locales]).filter(Boolean); };

    function pad(value) { return value < 10 ? '0' + value : String(value); }
    function DateTimeFormat(locales, options) {
        if (!(this instanceof DateTimeFormat)) return new DateTimeFormat(locales, options);
        options = options || {};
        this._locale = pickLocale(locales);
        this._utc = options.timeZone === 'UTC' || options.timeZone === 'Etc/UTC';
        this._time = options.hour !== undefined || options.timeStyle !== undefined;
        this._date = !this._time || options.year !== undefined || options.month !== undefined || options.day !== undefined || options.dateStyle !== undefined;
    }
    DateTimeFormat.prototype.format = function (value) {
        var date = value === undefined ? new Date() : new Date(value);
        if (isNaN(date.getTime())) throw new RangeError('Invalid time value');
        var get = this._utc ? { y: date.getUTCFullYear(), m: date.getUTCMonth() + 1, d: date.getUTCDate(), h: date.getUTCHours(), n: date.getUTCMinutes() }
                            : { y: date.getFullYear(), m: date.getMonth() + 1, d: date.getDate(), h: date.getHours(), n: date.getMinutes() };
        var parts = [];
        if (this._date) {
            var us = this._locale === 'en-US' || language(this._locale) === 'en' && /-(US|PH)$/.test(this._locale) || this._locale === 'en';
            parts.push(us ? get.m + '/' + get.d + '/' + get.y : pad(get.d) + '.' + pad(get.m) + '.' + get.y);
        }
        if (this._time) parts.push(pad(get.h) + ':' + pad(get.n));
        return parts.join(', ');
    };
    DateTimeFormat.prototype.formatToParts = function (value) { return [{ type: 'literal', value: this.format(value) }]; };
    DateTimeFormat.prototype.resolvedOptions = function () {
        var zone = this._utc ? 'UTC' : 'UTC';
        try { zone = this._utc ? 'UTC' : (native.timeZone ? native.timeZone() : 'UTC'); } catch (error) { zone = 'UTC'; }
        return { locale: this._locale, calendar: 'gregory', numberingSystem: 'latn', timeZone: zone };
    };
    DateTimeFormat.supportedLocalesOf = NumberFormat.supportedLocalesOf;

    function PluralRules(locales) {
        if (!(this instanceof PluralRules)) throw new TypeError("PluralRules requires 'new'");
        this._locale = pickLocale(locales);
    }
    PluralRules.prototype.select = function (value) { return Number(value) === 1 ? 'one' : 'other'; };
    PluralRules.prototype.resolvedOptions = function () { return { locale: this._locale, type: 'cardinal', pluralCategories: ['one', 'other'] }; };
    PluralRules.supportedLocalesOf = NumberFormat.supportedLocalesOf;

    function Collator(locales, options) {
        if (!(this instanceof Collator)) return new Collator(locales, options);
        this._locale = pickLocale(locales);
        this._numeric = !!(options && options.numeric);
        this._base = !!(options && (options.sensitivity === 'base' || options.sensitivity === 'accent'));
        var self = this;
        this.compare = function (left, right) {
            var a = String(left);
            var b = String(right);
            if (self._base) { a = a.toLowerCase(); b = b.toLowerCase(); }
            if (self._numeric) {
                var split = /(\d+)/;
                var x = a.split(split);
                var y = b.split(split);
                for (var index = 0; index < Math.min(x.length, y.length); index++) {
                    if (x[index] === y[index]) continue;
                    if (index % 2 === 1) return Number(x[index]) < Number(y[index]) ? -1 : 1;
                    return x[index] < y[index] ? -1 : 1;
                }
                return x.length - y.length < 0 ? -1 : x.length === y.length ? 0 : 1;
            }
            return a < b ? -1 : a > b ? 1 : 0;
        };
    }
    Collator.prototype.resolvedOptions = function () { return { locale: this._locale, sensitivity: this._base ? 'base' : 'variant', numeric: this._numeric }; };
    Collator.supportedLocalesOf = NumberFormat.supportedLocalesOf;

    function Locale(tag) {
        if (!(this instanceof Locale)) throw new TypeError("Locale requires 'new'");
        var parts = String(tag).split('-');
        this.language = parts[0].toLowerCase();
        this.script = undefined;
        this.region = undefined;
        for (var index = 1; index < parts.length; index++) {
            if (/^[A-Za-z]{4}$/.test(parts[index])) this.script = parts[index][0].toUpperCase() + parts[index].slice(1).toLowerCase();
            else if (/^([A-Za-z]{2}|\d{3})$/.test(parts[index])) this.region = parts[index].toUpperCase();
        }
        this.baseName = [this.language, this.script, this.region].filter(Boolean).join('-');
    }
    Locale.prototype.toString = function () { return this.baseName; };
    Locale.prototype.maximize = function () { return this; };
    Locale.prototype.minimize = function () { return this; };

    // The formatters below have English data only, so they say so: resolvedOptions().locale is the
    // requested tag when its language is English and "en" otherwise (ECMA-402 ResolveLocale over an
    // available-locales list of English alone), and supportedLocalesOf keeps only English tags.
    // NumberFormat and friends above predate this and still echo the requested tag.
    function englishLocale(locales) {
        var tag = pickLocale(locales);
        return language(tag) === 'en' ? tag : 'en';
    }
    function englishSupportedLocalesOf(locales) {
        var list = locales === undefined ? [] : typeof locales === 'string' ? [locales] : Array.prototype.slice.call(Object(locales));
        return list.map(String).filter(function (tag) { return language(tag) === 'en'; });
    }
    // ECMA-402's GetOptionsObject and GetOption, for string options.
    function optionsObject(options) {
        if (options === undefined) return Object.create(null);
        if (options === null || (typeof options !== 'object' && typeof options !== 'function')) throw new TypeError('options must be an object');
        return options;
    }
    function stringOption(options, name, allowed, fallback) {
        var value = options[name];
        if (value === undefined) return fallback;
        value = String(value);
        if (allowed.indexOf(value) < 0) throw new RangeError('Value ' + value + ' out of range for ' + name);
        return value;
    }
    function tagged(constructor, tag) {
        Object.defineProperty(constructor.prototype, Symbol.toStringTag, { value: tag, configurable: true });
    }

    function RelativeTimeFormat(locales, options) {
        if (!(this instanceof RelativeTimeFormat)) throw new TypeError("RelativeTimeFormat requires 'new'");
        options = optionsObject(options);
        stringOption(options, 'localeMatcher', ['lookup', 'best fit'], 'best fit');
        this._locale = englishLocale(locales);
        this._style = stringOption(options, 'style', ['long', 'short', 'narrow'], 'long');
        this._numeric = stringOption(options, 'numeric', ['always', 'auto'], 'always');
    }
    // Long English forms whatever the style: short ("in 3 hr.") is not done.
    function relativeParts(value, unit) {
        var number = Number(value);
        var name = String(unit).replace(/s$/, '');
        var count = String(Math.abs(number));
        var noun = ' ' + name + (Math.abs(number) === 1 ? '' : 's');
        var integer = { type: 'integer', value: count, unit: name };
        if (number < 0 || Object.is(number, -0))
            return [integer, { type: 'literal', value: noun + ' ago' }];
        return [{ type: 'literal', value: 'in ' }, integer, { type: 'literal', value: noun }];
    }
    RelativeTimeFormat.prototype.format = function (value, unit) {
        return relativeParts(value, unit).map(function (part) { return part.value; }).join('');
    };
    RelativeTimeFormat.prototype.formatToParts = function (value, unit) { return relativeParts(value, unit); };
    RelativeTimeFormat.prototype.resolvedOptions = function () {
        return { locale: this._locale, style: this._style, numeric: this._numeric, numberingSystem: 'latn' };
    };
    RelativeTimeFormat.supportedLocalesOf = englishSupportedLocalesOf;
    tagged(RelativeTimeFormat, 'Intl.RelativeTimeFormat');

    // Intl.ListFormat (ECMA-402) with CLDR's English patterns. pairs: the two-item separator;
    // end: the separator before the last of three or more; the rest are joined by ", ", or by a
    // space for narrow units.
    var listSeparators = {
        conjunction: { long: { pair: ' and ', end: ', and ' }, short: { pair: ' & ', end: ', & ' }, narrow: { pair: ', ', end: ', ' } },
        disjunction: { long: { pair: ' or ', end: ', or ' }, short: { pair: ' or ', end: ', or ' }, narrow: { pair: ' or ', end: ', or ' } },
        unit: { long: { pair: ', ', end: ', ' }, short: { pair: ', ', end: ', ' }, narrow: { pair: ' ', end: ' ' } }
    };
    function ListFormat(locales, options) {
        if (!(this instanceof ListFormat)) throw new TypeError("ListFormat requires 'new'");
        options = optionsObject(options);
        stringOption(options, 'localeMatcher', ['lookup', 'best fit'], 'best fit');
        this._locale = englishLocale(locales);
        this._type = stringOption(options, 'type', ['conjunction', 'disjunction', 'unit'], 'conjunction');
        this._style = stringOption(options, 'style', ['long', 'short', 'narrow'], 'long');
    }
    // ECMA-402's StringListFromIterable: anything but a string is a TypeError, and the
    // iterator is closed when that happens (for...of does it on the throw).
    function stringList(iterable) {
        var list = [];
        if (iterable === undefined) return list;
        for (var item of iterable) {
            if (typeof item !== 'string') throw new TypeError('Iterable yielded ' + String(item) + ' which is not a string');
            list.push(item);
        }
        return list;
    }
    function listParts(format, iterable) {
        var list = stringList(iterable);
        var separators = listSeparators[format._type][format._style];
        var middle = format._type === 'unit' && format._style === 'narrow' ? ' ' : ', ';
        var parts = [];
        for (var index = 0; index < list.length; index++) {
            if (index > 0) {
                var separator = list.length === 2 ? separators.pair : index === list.length - 1 ? separators.end : middle;
                parts.push({ type: 'literal', value: separator });
            }
            parts.push({ type: 'element', value: list[index] });
        }
        return parts;
    }
    ListFormat.prototype.format = function (list) {
        return listParts(this, list).map(function (part) { return part.value; }).join('');
    };
    ListFormat.prototype.formatToParts = function (list) { return listParts(this, list); };
    ListFormat.prototype.resolvedOptions = function () { return { locale: this._locale, type: this._type, style: this._style }; };
    ListFormat.supportedLocalesOf = englishSupportedLocalesOf;
    tagged(ListFormat, 'Intl.ListFormat');

    // Intl.DisplayNames (ECMA-402) without any names: there is no CLDR data here, so of()
    // gives what the standard says when a name is missing, the canonical code (fallback "code")
    // or undefined (fallback "none"). The codes are still checked, so a bad one is a RangeError
    // exactly as in a browser that has names.
    var dateTimeFields = ['era', 'year', 'quarter', 'month', 'weekOfYear', 'weekday', 'day', 'dayPeriod', 'hour', 'minute', 'second', 'timeZoneName'];
    function titleCase(text) { return text.charAt(0).toUpperCase() + text.slice(1).toLowerCase(); }
    // IsStructurallyValidLanguageTag restricted to a unicode_language_id (no extensions), then
    // case-canonicalised: language lower, script title, region upper, variants lower.
    function canonicalLanguage(code) {
        var match = /^([A-Za-z]{2,3}|[A-Za-z]{5,8})(?:-([A-Za-z]{4}))?(?:-([A-Za-z]{2}|\d{3}))?((?:-(?:[A-Za-z0-9]{5,8}|\d[A-Za-z0-9]{3}))*)$/.exec(code);
        if (!match) return null;
        var text = match[1].toLowerCase();
        if (match[2]) text += '-' + titleCase(match[2]);
        if (match[3]) text += '-' + match[3].toUpperCase();
        if (match[4]) text += match[4].toLowerCase();
        return text;
    }
    function canonicalCode(type, code) {
        if (type === 'language') return canonicalLanguage(code);
        if (type === 'region') return /^([A-Za-z]{2}|\d{3})$/.test(code) ? code.toUpperCase() : null;
        if (type === 'script') return /^[A-Za-z]{4}$/.test(code) ? titleCase(code) : null;
        if (type === 'currency') return /^[A-Za-z]{3}$/.test(code) ? code.toUpperCase() : null;
        if (type === 'calendar') return /^[A-Za-z0-9]{3,8}(-[A-Za-z0-9]{3,8})*$/.test(code) ? code.toLowerCase() : null;
        return dateTimeFields.indexOf(code) >= 0 ? code : null;
    }
    function DisplayNames(locales, options) {
        if (!(this instanceof DisplayNames)) throw new TypeError("DisplayNames requires 'new'");
        options = optionsObject(options);
        stringOption(options, 'localeMatcher', ['lookup', 'best fit'], 'best fit');
        this._locale = englishLocale(locales);
        this._style = stringOption(options, 'style', ['narrow', 'short', 'long'], 'long');
        this._type = stringOption(options, 'type', ['language', 'region', 'script', 'currency', 'calendar', 'dateTimeField'], undefined);
        if (this._type === undefined) throw new TypeError('DisplayNames requires a type');
        this._fallback = stringOption(options, 'fallback', ['code', 'none'], 'code');
        this._languageDisplay = stringOption(options, 'languageDisplay', ['dialect', 'standard'], 'dialect');
    }
    DisplayNames.prototype.of = function (code) {
        var canonical = canonicalCode(this._type, String(code));
        if (canonical === null) throw new RangeError('invalid ' + this._type + ' code: ' + String(code));
        return this._fallback === 'code' ? canonical : undefined;
    };
    DisplayNames.prototype.resolvedOptions = function () {
        var options = { locale: this._locale, style: this._style, type: this._type, fallback: this._fallback };
        if (this._type === 'language') options.languageDisplay = this._languageDisplay;
        return options;
    };
    DisplayNames.supportedLocalesOf = englishSupportedLocalesOf;
    tagged(DisplayNames, 'Intl.DisplayNames');

    return {
        NumberFormat: NumberFormat, DateTimeFormat: DateTimeFormat, PluralRules: PluralRules, Collator: Collator, Locale: Locale,
        RelativeTimeFormat: RelativeTimeFormat, ListFormat: ListFormat, DisplayNames: DisplayNames,
        getCanonicalLocales: function (locales) { return (Array.isArray(locales) ? locales : locales === undefined ? [] : [locales]).map(String); },
        supportedValuesOf: function () { return []; }
    };
})
