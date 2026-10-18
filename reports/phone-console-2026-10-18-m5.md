# Phone console, browser-m5, 2026-10-18 ~19:05 TRT (owner's paste, summarised)

Sites: m.facebook.com, google.com/search, duckduckgo.com, kagi.com,
account.kagi.com, accounts.google.com. Errors, grouped by cause:

- `navigator is not defined` — google search (inline 4:11:447, 5:1:156), duckduckgo (inline 4:2:4447, 6:1:3842), facebook (inline 13:1:244).
- `cannot read property 'origin'/'search' of undefined` — `location` / `document.location` / `window.location` missing (facebook inline 2, 9; duckduckgo getSettingFromQueryString).
- `cannot read property 'parentElement' of undefined` — `document.currentScript` missing (duckduckgo inline 7:1:19, account.kagi.com inline 2:7:22).
- `MutationObserver is not defined` — facebook inline 4:5:976.
- `URLSearchParams is not defined` — duckduckgo inline 17; `URL is not defined` — duckduckgo turbopack chunks.
- `not a function` — kagi marketing-header.js:16 is `window.matchMedia('(max-width: 991px)')`; testimonials-scroll.js:74 is `window.requestAnimationFrame(...)` (checked with curl). Facebook's `not a function` inside loadResources/enableBootload is unidentified.
- Follow-on errors (`MPageLoadClientMetrics is not defined`, `isMobileDevice of undefined`, `pixel not found`) come from earlier scripts failing.
- Console: the owner typed `clear` and `reset` expecting console commands. Facebook's ErrorUtils dumps multi-KB JSON stack objects repeatedly.
