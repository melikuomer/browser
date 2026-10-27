# Sites listed on open-slum.org (#126)

Source: https://open-slum.org/ fetched 2026-10-28 (HTTP 200, 116134 B; saved as
logs/*-126-open-slum-snapshot.html), plus its per-group pages (annas.html, libgen.html, ...)
for the protection type. 6 groups, 32 domains, plus one footer link
(https://github.com/BrianZbr/flatmonitor, the monitor's source; not a listed site, not tested).

open-slum's statuses, in its own words: UP = loaded and expected content matched;
PROTECTED = alive behind a bot challenge (Cloudflare, DDoS-Guard, DiamWall), content not
verified; DOWN = repeated failures or timeouts.

| group | url | open-slum status (2026-10-28) | protection |
|---|---|---|---|
| annas | https://annas-archive.gl | PROTECTED | DDoS-Guard |
| annas | https://annas-archive.pk | PROTECTED | DDoS-Guard |
| annas | https://annas-archive.gd | PROTECTED | DDoS-Guard |
| annas | https://software.annas-archive.gl | PROTECTED | DDoS-Guard |
| annas | https://yqrii5.org | UP (download endpoint; 403 "Link expired or invalid" is its healthy answer) | - |
| annas | https://wbsg8v.xyz | UP (download endpoint, same) | - |
| libgen | https://libgen.bz | UP | - |
| libgen | https://libgen.gl | PROTECTED | Cloudflare |
| libgen | https://libgen.la | PROTECTED | Cloudflare |
| libgen | https://libgen.vg | UP | - |
| libgen | https://libgen.li | UP | - |
| zlibrary | https://z-library.sk | PROTECTED | DiamWall |
| zlibrary | https://z-lib.sk | PROTECTED | DiamWall |
| zlibrary | https://1lib.sk | PROTECTED | DiamWall |
| zlibrary | https://z-lib.gl | PROTECTED | Cloudflare |
| zlibrary | https://z-lib.gd | PROTECTED | Cloudflare |
| zlibrary | https://go-to-library.sk | PROTECTED | DiamWall |
| zlibrary | https://library-access.sk | PROTECTED | Cloudflare |
| scihub | https://sci-hub.ru | PROTECTED | DDoS-Guard |
| scihub | https://sci-hub.su | PROTECTED | DDoS-Guard |
| scihub | https://sci-hub.st | PROTECTED | DDoS-Guard |
| scihub | https://sci-hub.red | DOWN (HTTP 502 since 2026-10-27 19:20Z) | - |
| scihub | https://sci-hub.box | PROTECTED | DDoS-Guard |
| scihub | https://sci-net.xyz | PROTECTED | DDoS-Guard |
| Randombook | https://libgen.pw | UP | - |
| Randombook | https://libgen.me | UP | - |
| Randombook | https://libgen.xyz | UP | - |
| Randombook | https://Randombook.org | UP | - |
| other | https://welib.org | PROTECTED | Cloudflare |
| other | https://fmhy.net | PROTECTED | Cloudflare |
| other | https://liber3.eth.limo | UP | - |
| other | https://library.memoryoftheworld.org | UP | - |

## Results on the Linux build (branch slum = main f8d58f2 + oom #124 + wiki #125)

Rows are appended as each site is tested. Columns: front page loads / renders / JS errors /
search, with the log that shows it.

### Front pages, before fixes (02:24-02:45, binary out/browser-dev-linux d15fbbb0 built from c27de7b, log logs/022331-126-fronts-before.log)

Per site: logs/126-sites/<host>-front.{txt,console.txt,trace.log,png}. Reference statuses with curl and with
`openssl s_client -alpn http/1.1` (the Linux skin's TLS shape): logs/022258-126-curl-reference.log. No host refused the
ALPN-http/1.1 handshake this time, so no row is "TLS-refused on Linux".

| url | loads | renders | JS errors | notes |
|---|---|---|---|---|
| annas-archive.gl | yes, 200, 20 s | yes: header, cards, sidebar, search boxes | 0 | DDoS-Guard let the page through (curl gets it too) |
| annas-archive.pk | yes, 200 | same page as .gl | 0 | |
| annas-archive.gd | yes, 200 | same page as .gl | 0 | |
| software.annas-archive.gl | yes, 302 -> GitLab project page | header, banner, project info; the file tree stays empty | 1: `SyntaxError: unsupported selector` in querySelectorAll (main.02b8bf31.chunk.js:32:29675) | |
| yqrii5.org | yes, 403 (expected: download endpoint, open-slum says 403 is healthy) | 403 text | 0 | not a browser problem |
| wbsg8v.xyz | yes, 403 (same) | 403 text | 0 | not a browser problem |
| libgen.bz | yes, 200 | yes; nav words broken mid-word ("NEW/S", "FORU/M", "DMC/A"); search button blank; the three toggles (Show covers, Google mode, ...) not drawn as switches | 2: popper.min.js:4 `unsupported keyword: export` (the site loads popper 1.12.5's ESM build as a classic script; Chrome fails the same way), dark-mode-switch.js:36 `removeAttribute of undefined` (`document.forms["formlibgen"]`, named access on document.forms) | |
| libgen.gl | yes, 200 (Cloudflare let it through) | same as libgen.bz | same 2 | |
| libgen.la | yes, 200 | same | same 2 | |
| libgen.vg | yes, 200 | same | same 2 | |
| libgen.li | yes, 200 | same | same 2 | |
| z-library.sk | challenge only | "Verifying your browser / DiamWall", blank, never proceeds | 0 uncaught; console `[HTTP 513 ...]`, `[script not loaded: .../cdn-cgi/mitigation/v2/chl/chlb.lib...: HTTP 513]` | DiamWall challenge |
| z-lib.sk | challenge only | same | same | DiamWall |
| 1lib.sk | challenge only | same | same | DiamWall |
| z-lib.gl | yes (503 Cloudflare challenge, then the page) | yes: header, search, Most Popular; language list overlaps itself | 0 | challenge passed |
| z-lib.gd | yes (503 challenge, then the page) | same as z-lib.gl | 0 | challenge passed |
| go-to-library.sk | challenge only | same as z-library.sk | same | DiamWall |
| library-access.sk | yes (503 challenge, then the page) | yes; download-card icons missing | 0 | challenge passed |
| sci-hub.ru | yes, 302 -> sci-hub.ist | yes; logo/images as "image" boxes (SVG) | 0 | |
| sci-hub.su | yes, 303 -> sci-hub.ist | same | 0 | |
| sci-hub.st | yes, 302 -> sci-hub.ist | same | 0 | |
| sci-hub.red | 502 Bad Gateway | the 502 page | 0 | **down upstream** (open-slum: DOWN, HTTP 502) |
| sci-hub.box | yes, 302 -> sci-hub.ist | same as sci-hub.ru | 0 | |
| sci-net.xyz | yes, 200 | yes | 0 | |
| libgen.pw | yes, 200 (Nuxt SPA) | yes; "Sci-hub" tab label wraps inside its box; logo as "logo" alt box | 0 | |
| libgen.me | yes, 200 | same as libgen.pw | 0 | |
| libgen.xyz | yes, 200 | same | 0 | |
| Randombook.org | loads HTML, 200 | **blank page** | 0 | the URL as listed has an upper-case host; the browser sends `Randombook.org` unchanged and the Nuxt app never mounts. `https://randombook.org/` renders like libgen.pw (logs/126-sites/rb-lower check in /tmp, see PROGRESS) |
| welib.org | yes, 200 | yes; some icons as black squares | 0 | |
| fmhy.net | yes, 200 (VitePress) | yes, mostly; nav buttons boxed | 2: `ReferenceError: SVGAnimatedString is not defined` (framework.7uceoOMG.js:20:29699) + missing web API line | |
| liber3.eth.limo | yes, 200, 36 s | header and search; "Books Being Recommended" stays empty | console: `[setTimeout 2 ran past the 20000 ms timer budget and was stopped]` | |
| library.memoryoftheworld.org | yes, 200 | partly: book list loads (48 of 179766), but the grid draws over black boxes, covers missing, the counter line twice | 0 | |
