// Logs a media element's events in order into window.log (#89 tests). timeupdate and progress
// repeat many times: a run of them is logged once.
window.log = window.log || [];
window.watch = function (element, prefix) {
    var types = ['loadstart', 'progress', 'suspend', 'abort', 'error', 'emptied', 'stalled', 'loadedmetadata', 'loadeddata', 'canplay',
                 'canplaythrough', 'playing', 'waiting', 'seeking', 'seeked', 'ended', 'durationchange', 'timeupdate', 'play', 'pause',
                 'ratechange', 'resize', 'volumechange'];
    types.forEach(function (type) {
        element.addEventListener(type, function () {
            var entry = (prefix || '') + type;
            if ((type === 'timeupdate' || type === 'progress' || type === 'suspend') && window.log[window.log.length - 1] === entry) return;
            window.log.push(entry);
        });
    });
};
// The log without progress/suspend (their count depends on how the bytes arrived).
window.events = function () {
    return window.log.filter(function (entry) { return !/progress|suspend/.test(entry); }).join(',');
};
