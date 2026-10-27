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
