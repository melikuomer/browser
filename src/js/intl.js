// A minimal Intl (m7.3, #40 (4)): QuickJS-ng ships none, and page scripts (m.youtube.com
// first) construct Intl objects at startup and die on "Intl is not defined". Loaded on first
// use; called with (native, shared) and returns the Intl namespace.
//
// What it does: NumberFormat with grouping and decimal separators for the locale's
// language (en-style "1,234.5" or de/tr-style "1.234,5"), fraction digits, percent and a
// currency code prefix; DateTimeFormat as numeric month/day/year (en-US order, day-first
// elsewhere) and hour:minute when asked, in UTC or the device's zone; PluralRules one/other
// (English rules for every language); Collator by code point (with numeric option);
// Locale parsing; RelativeTimeFormat in English. What it does not: CLDR data (month names,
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

    function RelativeTimeFormat(locales) {
        if (!(this instanceof RelativeTimeFormat)) throw new TypeError("RelativeTimeFormat requires 'new'");
        this._locale = pickLocale(locales);
    }
    RelativeTimeFormat.prototype.format = function (value, unit) {
        var number = Number(value);
        var name = String(unit).replace(/s$/, '');
        var amount = Math.abs(number) + ' ' + name + (Math.abs(number) === 1 ? '' : 's');
        return number < 0 ? amount + ' ago' : 'in ' + amount;
    };

    return {
        NumberFormat: NumberFormat, DateTimeFormat: DateTimeFormat, PluralRules: PluralRules, Collator: Collator, Locale: Locale,
        RelativeTimeFormat: RelativeTimeFormat,
        getCanonicalLocales: function (locales) { return (Array.isArray(locales) ? locales : locales === undefined ? [] : [locales]).map(String); },
        supportedValuesOf: function () { return []; }
    };
})
