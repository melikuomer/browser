# WhatsApp Web: what it needs from the browser (queue #114, probe only)

Worker w-a350e3, 2026-10-24 15:31-15:59. No product code: committed are this report, one test fixture
(tests/fixtures/whatsapp/scheduler-deadlock.html) and the logs/*-114-*.log files it cites. Facts are marked as observed (with the
log); readings of minified code and all sizes are marked as mine. Our own file:line references are at this
branch's base, e179a4b (main has moved since: prelude.js lines shift by about 180 there).

**In one paragraph.** The owner's stuck loading screen is our bug, not a missing API. WhatsApp replaces
`window.setTimeout` with its own scheduler-backed one; our MessagePort delivers messages by calling the page's
`window.setTimeout`; React's Scheduler runs its work loop on a MessageChannel. Each waits for the other, nothing
throws, and the app never gets past its first tier. Reproduced live on the m54 Linux build with the owner's own
setting, and on the host; with an experimental four-line change (internal tasks use the native timer captured
before page scripts) the app boots and WhatsApp itself then redirects to
`https://web.whatsapp.com/browsers.html?missing=subtleCrypto,websocket`. Those two are the next hard gate; after
them come IndexedDB, the Cache API, persistent localStorage and the same APIs inside a module worker.
WebAssembly is not needed for the QR screen.

## How it was probed, and what was not

- Requests (all public, logged out, no QR scan): web.whatsapp.com twice per UA (honest, Chrome) [logs/153155-,
  153217-, 153244-114-*.log], its nine external scripts once [logs/153344-114-fetch-js.log], two HEADs for the .wasm
  sizes [logs/154738-114-wasm-head.log], and one live load by our own browser (m54 Linux, about 13 requests)
  [logs/154547-114-linux-run-trace.log]. The host runs read the saved copies (fixtures only, no network).
- The UA: our core's exact request headers (src/c/browser_fetch.c:237-252) with the honest Linux UA and with the
  string `site ... ua chrome` produces (src/linux/linux_platform.c:800). The live run set exactly the owner's line,
  `site web.whatsapp.com ua chrome`, through the browser's own `config.set` command. No other spoofing.
- Positions are `bundle @offset` in the fetched copy: bundle NNN is script NNN of out/whatsapp/scripts-chrome/INDEX.txt
  (008 = static.whatsapp.net/rsrc.php/v4/yU/r/WTkqok0RSi-.js, 012 = .../v4iaEf4/...2svrvSezoP28JeZ.js (6.35 MB),
  015 = .../v4i-zP4/.../RXyNLZj7C3o.js (3.81 MB), 016 = .../v4/yo/r/e6Ob7u_hpSy.js; 13.7 MB decoded in all). Facebook's
  bootloader re-partitions bundles per page load (the live run got other URLs for the same modules), so **module
  names are the stable reference**; offsets point at the copy in out/whatsapp/fetch-js/ (gitignored).
- Not seen: modules outside these nine bundles (loaded later through /ajax/bootloader-endpoint/ and the rsrcMap):
  the worker init scripts, WAGetLiboqsWasm's loader, the media WASM worker bundle, everything after login. Claims about
  those are from their callers and are marked as readings.

## The UA gate (observed)

- Honest UA: HTTP 200, 40789 B, and the HTML itself is the "Browser not supported" landing page (server-side
  sniffing; `vary: User-Agent`). Nothing client-side to fix.
- Chrome's UA with our headers: HTTP 200, 662224 B, the app: a static splash `#wa_web_initial_startup` (logo,
  `<progress value=0>`, "End-to-end encrypted") and 71 scripts. Headers: COOP same-origin + COEP require-corp.
- Chrome's UA *without* Sec-Fetch-* (a bare curl): HTTP 400 "Sorry, something went wrong" (`vary: Sec-Fetch-Site,
  Sec-Fetch-Mode`). Our core sends them since m7.2 (c56247e), so this does not bite us.
- Client-side UA sniffing exists too: `supportsModuleWorker` (012 @796901) says "module worker" for Blink > 80 without
  probing, so under ua=chrome the backend worker is created with `type:"module"`.

## First blocker: the silent wait on the loading screen

Observed, live (m54 Linux, owner's setting, 45 s after navigate; screen: out/whatsapp/linux-t45.png, console empty):
- Title "WhatsApp Web", progress 1.00, no console error. The splash stays; the React mount div exists and is empty.
- `require("__debug").getCounts()`: 7363 modules defined, 308 used. `WAWebCometRoot` (the tier-one entry,
  `["WAWebCometRoot","init",...]` in the page's tier-one payload) has run; `RequireDeferredReference`,
  `WAWebAppInitializer.react`, `WAWebAppBootstrap`, `WAWebMainWrapper` are defined and never used: the tier-two payload
  (`["WAWebAppInitializer.react"]`, index-2.html @321761) never executed. The Bootloader reports 15/15 resources
  loaded, 0 errors, nothing pending.
- `String(setTimeout)` is WhatsApp's (setTimeoutComet). `JSScheduler.scheduleNormalPriCallback` and
  `scheduleUserBlockingPriCallback` callbacks never run. A fresh `new MessageChannel()` with `port1.onmessage` set
  never receives `port2.postMessage(...)` (3 tries, 1 s each). `window.__fbNativeSetTimeout` and
  `__fbNativeRequestAnimationFrame` (WhatsApp's saved natives) fire. Promise jobs and queueMicrotask run.
- The host (site_probe, saved copy) shows the same state, same counts [logs/154445-114-probe-fixture-unpatched.log].

The pieces (positions):
- WhatsApp: `replaceNativeTimer` (008 @286415; the swap `t.setTimeout=r("setTimeout")` at 008 @287173, line 298 col
  759), required by an early page payload (index-2.html @50019). `setTimeoutComet` (008 @233200) schedules through
  JSScheduler, i.e. React's Scheduler (`Scheduler-profiling.classic`, 008 @214992), whose host loop is
  `w=new MessageChannel; w.port1.onmessage=N; M=function(){A.postMessage(null)}` (008 @217228; there is no
  setImmediate here, so MessageChannel is its choice).
- Ours: `MessagePort.postMessage` queues and calls `schedule`, which does `global.setTimeout(deliver, 0, port)`
  (src/js/messaging.js:39): a lookup of the page-writable global, which by then is setTimeoutComet.

Mechanism, my reading of the code: the Scheduler posts to its port; our delivery becomes a Scheduler task; the
Scheduler only runs tasks when its port message arrives; that message is waiting for the task. Tier one ran because
its work started before the swap (the first host message went through the native timer); the first yield after the
swap posts again and the loop never comes back. Same pattern, same risk, elsewhere in the prelude:
`window.postMessage` (src/js/prelude.js:2177), the inserted-script queue `queueTask` (prelude.js:3082), hashchange
(prelude.js:260), PerformanceObserver delivery (prelude.js:548), forms.js:271 and :388, selection.js:395,
worker.js:82. The prelude already keeps Promise intrinsics for this reason (prelude.js:20-24); timers were missed.

Confirmed by experiment, not product code (out/whatsapp/js-patched; diff out/whatsapp/patch-experiment.diff): keep
`global.setTimeout` at prelude start and use it for MessagePort delivery, window.postMessage and queueTask. On the
saved page the app then boots and navigates to `browsers.html?missing=subtleCrypto,websocket`
[logs/154512-114-probe-fixture-patched.log]. Reduced red test, 30 lines:
tests/fixtures/whatsapp/scheduler-deadlock.html: main's prelude -> title stays "FAIL: the scheduler never ran", the
experiment -> "PASS" [logs/155323-114-fixture-deadlock.log]. messaging.js is unchanged since m8 (5eb0f24), so the
owner's Windows m51 runs the same code; that it is the same stall there is my inference (same page, same symptom).

## Second blocker: WhatsApp's own capability gate

`WAWebFeatureDetectionRedirectIfMissingCapabilities` (012 @3562589), run by `WAWebAppInitializer.react` (012 @3564534)
after `bootstrapApp()` resolves. Synchronous check: `crypto.getRandomValues`, `crypto.subtle || crypto.webkitSubtle`,
localStorage, sessionStorage, `URL`, `WebSocket`, `Worker`. Any missing: `location.replace(DYN_ORIGIN +
"browsers.html?missing=<names>")` and an ERROR log "Redirect because missing required browser apis". All present: an
async self-test (`WAWebFeatureDetectionCryptoSupport`, 012 @3559787): HMAC SHA-256 generateKey/sign/verify, and
AES-CBC-256 generateKey + encrypt/decrypt with a random 16-byte iv; a failure redirects with `cryptoSha256` /
`cryptoAesCbc`. Ours today: subtleCrypto and websocket missing (observed in the redirect URL).

## Needs table

"Ours" is the m54 page as observed with `typeof` / `in` from its console (15:41). Hard = the app stops or a core
feature (login, sending, staying logged in) fails without it; optional = guarded with a working fallback or only a
side feature uses it.

| feature | what WhatsApp uses of it | evidence (module, bundle @offset) | hard / optional | ours | when missing |
|---|---|---|---|---|---|
| task loop (MessageChannel, setTimeout) | React Scheduler host loop on MessageChannel; page setTimeout replaced by a scheduler-backed one | Scheduler-profiling.classic 008 @217228; replaceNativeTimer 008 @286415 | hard | present but deadlocks (messaging.js:39) | silent stall on the splash (first blocker) |
| WebSocket | `new WebSocket(url)` without subprotocols, binaryType "arraybuffer", binary frames, close(code, reason), onopen/onmessage/onclose(code, reason, wasClean)/onerror; two URLs raced: `wss://web.whatsapp.com/ws/chat` and `wss://web.whatsapp.com:5222/ws/chat` (optional `?ED=<edge routing>`), loser closed 1000 "loser socket"; retry 1-10 s fibonacci; `online` event + navigator.onLine. Protocol inside: Noise_XX_25519_AESGCM_SHA256 (also IK, XXfallback), prologue "WA",6,dict | WAWebOpenSocket 012 @6323818; WASocketTransport 012 @6293887; WAWebOpenChatSocket 012 @6330564 | hard (gate) | absent (prelude.js:13) | redirect `missing=websocket` |
| crypto.subtle | digest SHA-256 (and SHA-1); HMAC SHA-256/512/1 importKey raw + sign/verify, generateKey; HKDF built on HMAC (WACryptoHkdf); AES-GCM importKey raw + encrypt/decrypt with 12-byte iv, additionalData, tagLength (Noise transport, scheduled messages, opaque data); AES-CBC 256 (Signal message bodies, media, DB column encryption); AES-CTR; PBKDF2 (phone-number linking); RSA-OAEP SHA-1/256 (account linking, X.509 utils); ECDSA P-256 (stickers); X25519 deriveBits and Ed25519 verify **optional**: gkx-gated, NotSupportedError falls back to JS (tweetnacl, asm.js curve25519-donna) | WACryptoSha256 012 @2811203; WACryptoHmac 012 @6225767; WACryptoHkdf 012 @5912982; WANoiseHandshake 012 @6290019; WACryptoAesGcm 016 @2368; WACryptoAesCbc 012 @1513696; WASignalCipher 016 @11222; WAWebDbEncryptionKey 012 @1255165; WACryptoPrimitives 012 @6222641; WAWebCryptoCurve25519 012 @3007751 | hard (gate + self-test) | absent (prelude.js:1443) | redirect `missing=subtleCrypto`; broken HMAC/AES-CBC: `cryptoSha256` / `cryptoAesCbc` |
| crypto.getRandomValues | keys, ivs | gate, 012 @3562589 | hard | present | redirect |
| Worker | backend worker: `new Worker(initScriptURL, {name, type:"module"})` (module because of the UA sniff), init by postMessage `ww-hrp-init`; classic workers through an init script + `sr-init` (importScripts) for FTS search, WebP encode/decode, Opus recorder, media WASM worker | WAWebStartBackendWorker 012 @799328; WebWorkerV4Resource 012 @797700; WorkerBundleResource 010 @237854 | hard (gate) | present (classic + module, #83) | redirect `missing=worker` |
| APIs inside the worker | the backend worker runs storage and, when AB prop `waweb_comms_in_backend_worker` is on, the socket: so subtle, IndexedDB, WebSocket (and the Noise crypto) are needed in worker scope too | WAWebCommsGating 012 @3004930; WAWebStartBackend 012 @857839 | hard | worker scope has none of the three | (my reading) backend start fails; not reached |
| MessagePort transfer to a worker | `worker.postMessage(handshake, [port2])` for the FTS search worker; WebWorker.createMessageChannel for media workers | WAWebBrokerMainConnect 015 @276410; WebWorker 012 @2787509 | hard for search and media workers | throws DataCloneError (#83, by design) | (my reading) search and those workers fail |
| IndexedDB | through dexie-3.2.2 and WhatsApp's schema builder; databases model-storage (schema version 167), signal-storage, jobs-storage, worker-storage, lru-media-storage-idb, fts-storage, offd-storage, status-storage, guest-events-storage, wawc, sw; inline, auto-increment and composite (array) primary keys; plain, unique, multiEntry ("array") and compound indexes (name counts in the bundles, builder included: addIndex 62, addUniqueIndex 5, addArrayIndex 6, addCompositeIndex 11); versionchange upgrades adding/removing stores and indexes; cursors (openCursor, openKeyCursor, continue, continuePrimaryKey, advance); getAll/getAllKeys/count; `indexedDB.databases()`, deleteDatabase, onblocked/onversionchange, durability; ArrayBuffer values (media LRU store); encrypted columns (AES-CBC + HMAC via subtle) | dexie-3.2.2 012 @984605; WAWebStorage 012 @1350179; WAWebStorageMutationBuilder 012 @1342498; WAWebModelStorageVersions 012 @1358915; WAWebSchemaVersions 012 @1327534 | hard | absent | not in the gate; `WAWebIndexedDB` (012 @1320713) is undefined; (my reading) the first Dexie open fails during backend start; what the user sees is not observed |
| Cache API (caches) | a key-value store for user prefs: `caches.open("wa_web_user_prefs_cache_store")`, `match(url, {ignoreSearch, ignoreMethod, ignoreVary})`, `put(url, new Response(JSON))`, `delete`, `caches.delete`; holds the Noise keys NOISE_INFO, NOISE_INFO_IV, WEB_ENC_SALT (also written to localStorage) | WAWebKeyValueCacheStore 012 @1479456; WAWebUserPrefsCacheStorage 012 @1483338; WAWebUserPrefsMultiDevice 012 @1494311 | hard for login | absent | `caches` ReferenceError is caught, StorageCmd "cache_storage_open_failed", a modal (WAWebCacheStorageOpenFailedPopupLoadable 012 @3435010) |
| localStorage / sessionStorage | gate; prefs and the Noise keys; tab mutex (single-tab check) through localStorage + the window `storage` event with 2-30 s timeouts | gate; WAWebAppMutexCore 012 @3281401 | hard; **persistence** hard to stay logged in | present, localStorage in process memory only (NOTES m5.1) | redirect if absent; (my reading) logged out after every restart while not persisted |
| WebAssembly | first bundles: only a probe (validate bulk-memory and reference-types modules, instantiate one taking/returning i64 as BigInt); lazy: ML-KEM-1024 through liboqs for PQXDH Signal sessions ("WhisperText_X25519_SHA-256_CRYSTALS-KYBER-1024"), a media WASM worker (file hash, HMAC, transcode to MP4, MP4 repair, AI-provenance), VoIP. Two .wasm in this page's data: rZjS1cDvGxc.wasm 1546965 B gzip (tier two), -5fSEd7-h_f.wasm 15815 B gzip (tier three); which module loads which is not seen | WAWebKaleidoscopeWasmFeatureSupport 015 @1539827; WAKemModule 012 @5915438; WASignalPQXDH 012 @5947533; WAWebMediaWasmWorkerClient 014 @119 | optional for QR and text; hard for PQ sessions and calls (my reading) | absent (QuickJS) | probe returns false; media hash falls back to the main thread after a 30 s connect timeout (WAWebCryptoCalculateFilehash 015 @1511256); KEM throws "WASM module not initialized" |
| FileReader | blobToArrayBuffer/readAsDataURL for media files, no fallback in WAWebFileUtils (WABlobToArrayBuffer prefers Blob.arrayBuffer) | WAWebFileUtils 012 @2080791 | hard for sending media | absent | ReferenceError on media send (my reading) |
| service worker | `/sw.js` scope `/`, media streaming probe, push notifications, updates | WAWebAppSwInitializer 012 @3515575; WAWebServiceWorkerSupport 012 @2185737 | optional | absent | skipped cleanly (`'serviceWorker' in navigator`) |
| Notification | permission checks, banners, push subscribe; one unguarded `Notification!==void 0` in requestFocusOnOtherTab | WAWebAppMutexCore 012 @3281401; WAWebBrowserFeatures 012 @267353 | optional | absent | guarded, except that one bare reference (ReferenceError when the user asks to focus the other tab) |
| Web Locks | `navigator.locks.request(...-kill-switch-lock, {steal}/{signal})` for tab takeover and backend-worker restart | WAWebStartBackendWorker 012 @813787, @817909 | optional | absent | guarded; a failed backend-worker init is not retried |
| BroadcastChannel | dexie's cross-tab change events | dexie-3.2.2 012 @1066592 | optional | absent | falls back to localStorage `storage` events |
| SharedWorker | not used; only fingerprinting (WAWebPlatformEstimate) and supportsModuleWorker's fallback probe | 012 @264462, @796901 | not needed | absent | n/a |
| OffscreenCanvas, createImageBitmap | VoIP popout check; AVIF detection | WAWebVoipGatingUtils 013 @560748; WAWebFeatureDetectionDetectAvifSupport 012 @2382745 | optional | absent | guarded / timeout -> false |
| SharedArrayBuffer, Atomics, crossOriginIsolated, RTCPeerConnection | calls only | WAWebVoipGatingUtils 013 @560748 | optional (calls) | SAB absent, Atomics present | calls gated off |
| media capture/audio | getUserMedia, enumerateDevices (calls, audio devices), AudioContext (voice-note waveform, Opus recorder), MediaSource (ads gating) | WAWebAudioDeviceManager 013 @641257; WAOpusRecorderPlayer 012 @2260632 | optional (voice notes, calls) | MediaSource only | those features off |
| CompressionStream, navigator.storage | log compression; quota estimate, persist() | BanzaiCompressionUtils 011 @10312; WAStorageEstimator 012 @983628 | optional | absent | guarded |
| canvas 2D | the QR code (qrcode.js on a canvas), a canvas fingerprint | WAWeb-qrcode 013 @448179 | hard for the QR screen | present (canvas.js) | n/a |

Also collected, not a dependency: WAWebBrowserFeatures (012 @267353) builds an integrity fingerprint (plugins,
mimeTypes, `"chrome" in window` and its shape, canvas hash, automation markers, foreign IndexedDB names). Under
ua=chrome our page would report `chrome` "missing" (my reading: we define no `window.chrome`); what the server does
with that is unknown.

## After the gate (my reading; nothing below was run)

With the task loop fixed and WebSocket + crypto.subtle present, the order the code implies: the self-test (HMAC,
AES-CBC), the App renders, the backend starts: the module worker comes up and opens its Dexie databases (IndexedDB,
inside the worker), user prefs are read (localStorage, Cache API), the socket opens and runs the Noise XX handshake
(AES-GCM, SHA-256, HMAC/HKDF via subtle; X25519 in JS on QuickJS: its speed is not measured), and the QR code is drawn
on a canvas. Which of IndexedDB or the Cache API fails first is not observed. Login itself (the phone scanning the
QR) and everything after it were not probed.

## Order of work, with sizes (all sizes are estimates, not measured)

Sizes are new lines, compared with what similar pieces cost here: js_worker.c 2269 lines (#83), net.js 1346,
cookie.c 816, page_store.c 274, linux_http.c 1310.

1. **Internal tasks never ride page globals** (the first blocker). Keep the timer (or a native task post) at prelude
   start, beside the Promise intrinsics, and use it at every site listed above; the fixture becomes the red test;
   WPT webmessaging/html gates. ~40-80 lines. Effect, verified on the host only: WhatsApp boots to its gate and the
   owner sees WhatsApp's browsers.html page (not fetched here) instead of a frozen splash.
2. **crypto.subtle, the subset WhatsApp exercises**, in page and worker scope: digest SHA-1/256/384/512, HMAC,
   AES-CBC/CTR/GCM, importKey/exportKey raw, generateKey for HMAC/AES, HKDF/PBKDF2 deriveBits, CryptoKey and the
   usage/extractable rules; X25519/Ed25519 must reject with a DOMException named NotSupportedError so WhatsApp's JS
   fallbacks engage; RSA-OAEP and ECDSA later. ~2000-2500 lines C + ~700 JS. Owner decision first: handmade C (AES
   must be constant-time: table AES leaks through the cache; bitsliced, or AES-NI / ARMv8 crypto instructions) or the
   OS (OpenSSL's libcrypto is already linked on Linux, BCrypt on Windows; Android's NDK has no public crypto, so a C
   implementation is needed there either way). Conformance: WPT WebCryptoAPI.
3. **WebSocket**, page and worker: RFC 6455 client in the core (handshake, masking, text/binary, fragmentation,
   ping/pong, close codes, bufferedAmount, events), cookies and per-site UA from the core; each skin gives one new seam,
   a TLS byte stream: Linux socket + OpenSSL (linux_http.c already has both), Windows (WinHTTP's WebSocket API or
   Schannel), Android (javax.net.ssl.SSLSocket through JNI). ~900-1300 lines core + JS, ~250-450 per skin.
   After 2 and 3, WhatsApp's gate passes.
4. **Storage that survives a restart**, small pieces first: localStorage persisted per origin (a versioned file like
   cookies.bin, ~300 lines); the Cache API subset above (open/delete/has/keys, match/put/delete with the three ignore
   flags, persisted, ~600-900 lines).
5. **IndexedDB**, the big one: the surface in the table, shared by the page thread and the backend worker thread
   (transactions scheduled across threads in C), values through #83's StructuredSerialize bytes, persisted per origin
   with crash safety. ~5000-8000 lines C + ~1500 JS. Owner decision: the storage engine (a B-tree file, or a log with an
   in-memory index, which only works while the databases stay small; their size on a real account is not measured
   here, and should be before choosing).
   Conformance: WPT IndexedDB.
6. **MessagePort transfer to and from workers** (search, media workers): entangled ports across threads in
   js_worker.c. ~400-700 lines.
7. **Small fillers**: FileReader (~150 lines); a `Notification` that reports permission "denied" (~30 lines) so the
   bare reference cannot throw. After WhatsApp works under ua=chrome: ship `site web.whatsapp.com ua chrome` in
   src/c/config_shipped.c with the reason (#86's policy), since the gate is server-side.
8. **WebAssembly**, for post-quantum Signal sessions (ML-KEM-1024), the media worker and calls: an interpreter with
   bulk memory, reference types and i64<->BigInt. Owner decision: vendor one (wasm3, WAMR) or write one (~8000-15000
   lines). Not needed to reach the QR code or for text with peers that have no Kyber prekey (my reading).
9. **Later, optional**: service worker (push), Web Locks, BroadcastChannel, real Notification, getUserMedia /
   AudioContext / MediaRecorder (voice notes), SharedArrayBuffer + crossOriginIsolated + RTCPeerConnection (calls).

Items 1-5 are the minimum for the QR screen to work end to end and to stay logged in (my reading); 1 alone is the
fix for what the owner sees today.

## Files

- Committed: reports/whatsapp/needs.md (this), tests/fixtures/whatsapp/scheduler-deadlock.html, and the twelve
  logs/*-114-*.log files cited here.
- Working files, gitignored, kept for whoever builds this: out/whatsapp/fetch{,-honest}/ (pages and headers),
  fetch-js/ (the nine bundles), scripts-chrome/ (inline scripts + INDEX.txt), modules-index.txt, features/*.txt,
  whatsapp.map + fixture.map (site_probe maps), js-unpatched/ js-patched/ patch-experiment.diff, linux-t45.png,
  tools/{extract,modules,features,context}.py and state.js.
- Reproduce the host runs: `out/host/site_probe --prelude out/whatsapp/js-{unpatched,patched}/prelude.js --map
  out/whatsapp/whatsapp.map --fixtures out/whatsapp --fixtures-only --ua chrome --run-ms 20000 --eval "$(cat
  out/whatsapp/tools/state.js)" https://web.whatsapp.com/` (site_probe from main's out/host, built 15:27 by another
  lane; nothing was built here).

## Probe log

- 15:31 claimed #114. Read JOB-RULES.md, INBOX.md (main's copy, up to 2026-10-24 14:15: no builds), NOTES.md
  (#86 per-site ua, #90 Linux skin). Usage guard: weekly all-models 78 % (< 85 %), go.
  Confirmed brief facts: src/js/prelude.js:13-14 (WebSocket deliberately absent), src/js/prelude.js:1443-1444
  (no crypto.subtle).
- 15:32 fetches (logs/153155-114-fetch-honest.log, 153217-114-fetch-chrome.log, 153244-114-fetch-both-browser-headers.log):
  honest UA -> 200, 40789 B, the "Browser not supported" landing page IS the HTML (server-side gate, `vary: User-Agent`);
  Chrome UA without Sec-Fetch-* (bare curl) -> 400 "Sorry, something went wrong" (`vary: Sec-Fetch-Site, Sec-Fetch-Mode`);
  Chrome UA with the exact headers our core sends (src/c/browser_fetch.c:237-252) -> 200, 662224 B, the app page:
  body is `#wa_web_initial_startup` (logo, `<progress value=0>`, "End-to-end encrypted") + 71 scripts.
  Headers on the app page: COOP same-origin + COEP require-corp (crossOriginIsolated), CSP worker-src lists sw.js.
- 15:34 the nine external scripts (logs/153344-114-fetch-js.log): 13.7 MB decoded, the largest 6.35 MB (012) and
  3.81 MB (015). Saved under out/whatsapp/fetch-js/NNN.js (gitignored; NNN = script index in
  out/whatsapp/scripts-chrome/INDEX.txt). Extract tool: out/whatsapp/tools/extract.py.
- 15:38 Linux run, owner's setting reproduced: out/browser-m54-linux (main 182181c, not rebuilt), private Xvfb :100,
  scripts/drive-linux.sh with DRIVE=/tmp/drive-w-a350e3; `config.set site web.whatsapp.com ua chrome` wrote exactly
  that line to config.txt; navigate https://web.whatsapp.com/. After 45 s: title "WhatsApp Web", progress 1.00, console
  empty (no uncaught error), screen = the static splash (logo, "WhatsApp", empty progress bar, "End-to-end
  encrypted"): out/whatsapp/linux-t45.png. Reproduces the owner's stuck loading screen.
- 15:40 page state through the console: module runtime up (`require("__debug").getCounts()` = numDefined 7363,
  numUsed 308, numUndefinedUsed 109); WAWebCometRoot ran (the tier-one entry, `["WAWebCometRoot","init",...]` in
  payload 035), mount div exists but is EMPTY; RequireDeferredReference, WAWebAppInitializer.react, WAWebAppBootstrap,
  WAWebMainWrapper defined but never used: the tier-two payload (045: requires WAWebAppInitializer.react) has not run.
  So the bootstrap's own capability redirect (WAWebFeatureDetectionRedirectIfMissingCapabilities) is never reached.
  APIs present/absent in our page: see the needs table (typeof list taken 15:41).
- 15:44 FIRST BLOCKER found (static + live): the page's task loop deadlocks. Live facts (console, m54 Linux):
  `String(setTimeout)` is WhatsApp's own (module replaceNativeTimer, 008.js @286415, payload 025 requires it:
  window.setTimeout = setTimeoutComet, 008.js @233200, which schedules through JSScheduler = React's Scheduler);
  a fresh `new MessageChannel()` port with onmessage set never receives a message (1 s, 3 tries); the native
  timers saved as `window.__fbNativeSetTimeout` / `__fbNativeRequestAnimationFrame` fire; JSScheduler
  scheduleNormalPriCallback / scheduleUserBlockingPriCallback never run. Mechanism (my reading of the code):
  React's Scheduler (Scheduler-profiling.classic, 008.js @214992) drives its work loop with
  `new MessageChannel` + `port2.postMessage(null)` (no setImmediate here); our MessagePort.postMessage delivers by
  `global.setTimeout(deliver, 0, port)` (src/js/messaging.js:39), a lookup of the page-replaceable global, which is
  now setTimeoutComet -> Scheduler task -> waits for the Scheduler's host message -> which waits for `deliver`.
  Nothing throws; nothing runs again. Same pattern elsewhere: window.postMessage (src/js/prelude.js:2177), the
  inserted-script task queue (prelude.js:3082 queueTask), hashchange (prelude.js:260), PerformanceObserver (548).
- 15:45 host confirmation with site_probe (main's out/host/site_probe, built 15:27 by another lane, not rebuilt here;
  fixtures-only from the 15:32-15:34 fetch: out/whatsapp/whatsapp.map; --ua chrome; 20 s):
  * main's src/js unchanged (out/whatsapp/js-unpatched): same stall as the live run, same counts (numUsed 308),
    mount empty, splash shown [logs/154445-114-probe-fixture-unpatched.log].
  * EXPERIMENT, not product code (out/whatsapp/js-patched, diff in out/whatsapp/patch-experiment.diff): the prelude
    keeps the native setTimeout from before page scripts and uses it for MessagePort delivery, window.postMessage
    and the inserted-script queue. Result: the app runs on: bootstrap, then
    `navigated to https://web.whatsapp.com/browsers.html?missing=subtleCrypto,websocket`
    [logs/154512-114-probe-fixture-patched.log]. That is the SECOND blocker:
    WAWebFeatureDetectionRedirectIfMissingCapabilities (012.js @3562589).
- 15:46 Linux run stopped (browser and its Xvfb gone); its trace/console: logs/154547-114-linux-run-{trace,console}.log.
- 15:48 static scan (out/whatsapp/tools/features.py -> out/whatsapp/features/<feature>.txt, logs/154625-114-features.log;
  module index out/whatsapp/modules-index.txt: 6506 modules in the 9 bundles). Findings so far, module @offset in the
  fetched copy (bundle numbering of out/whatsapp/scripts-chrome/INDEX.txt; bundles are re-partitioned per page load,
  module names are the stable reference):
  * WebSocket: WAWebOpenSocket 012.js @6323818 races wss://web.whatsapp.com/ws/chat and wss://web.whatsapp.com:5222/ws/chat
    (optional ?ED=<edge routing>), no subprotocol, binaryType "arraybuffer", close(1000,"loser socket") on the loser,
    retry fibonacci 1-10 s, `online` event + navigator.onLine. WASocketTransport 012.js @6293887 (binary frames only).
    WAWebOpenChatSocket 012.js @6330564: Noise_XX_25519_AESGCM_SHA256 / Noise_IK / XXfallback, prologue "WA",6,dict.
    Socket realm: main thread or the backend worker by AB prop waweb_comms_in_backend_worker (WAWebCommsGating 012.js @3004930).
  * crypto.subtle: Noise = AES-GCM (importKey raw, encrypt/decrypt, 12-byte iv, additionalData; WANoiseHandshake
    012.js @6290019), SHA-256 digest (WACryptoSha256 @2811203), HMAC SHA-256/512/1 sign (WACryptoHmac @6225767), HKDF
    built on HMAC (WACryptoHkdf @5912982), AES-CBC (WACryptoAesCbc @1513696, Signal message bodies 016.js WASignalCipher),
    AES-CTR, PBKDF2, RSA-OAEP, ECDSA P-256 (stickers), X25519/Ed25519 OPTIONAL (gkx-gated, fall back to JS tweetnacl /
    asm.js curve25519-donna on NotSupportedError: WACryptoPrimitives @6222641, WAWebCryptoCurve25519 @3007751).
  * WebAssembly: only the Kaleidoscope probe (015.js @1539827: validate bulk-memory + reference-types, instantiate with
    BigInt i64) in the first bundles; lazy users WAGetLiboqsWasm (ML-KEM-1024 for PQXDH: WAKemModule 012.js @5915438,
    WASignalPQXDH @5947533), WAWebMediaWasmWorker (014.js @119, a dedicated worker made at module load),
    WAWebVoipWebWasmLoader (calls). Two .wasm in bxData (HEAD, logs/154738-114-wasm-head.log): rZjS1cDvGxc.wasm
    1546965 B gzip (tier two), -5fSEd7-h_f.wasm 15815 B gzip (tier three).
  * Worker: backend worker WAWebStartBackendWorker 012.js @799328 via WebWorkerV4Resource @797700: `new Worker(url,
    {type:"module"})` when supportsModuleWorker (@796901: UA sniff, Blink>80 => module), init by postMessage
    ww-hrp-init; others classic via WorkerBundleResource 010.js @237854 (init script + "sr-init" importScripts).
  * IndexedDB via dexie-3.2.2 (012.js @984605) + WAWebStorage schema builder: DBs model-storage (schema version 167),
    signal-storage, jobs-storage, worker-storage, lru-media-storage-idb, fts-storage, offd-storage, status-storage,
    guest-events-storage, wawc, sw. Uses inline/auto-increment/composite primary keys, plain/unique/multiEntry/compound
    indexes, versionchange upgrades, cursors incl. continuePrimaryKey, getAll/getAllKeys/count, databases(), durability.
- 15:52 more static (same tools): Cache API is load-bearing (WAWebKeyValueCacheStore 012.js @1479456: caches.open/
  match{ignoreSearch,ignoreMethod,ignoreVary}/put(Response JSON)/delete, caches.delete; WAWebUserPrefsCacheStorage
  @1483338 keeps the Noise keys NOISE_INFO/NOISE_INFO_IV/WEB_ENC_SALT there and in localStorage; open failure ->
  StorageCmd "cache_storage_open_failed" -> WAWebCacheStorageOpenFailedPopupLoadable @3435010). Service worker optional
  (WAWebAppSwInitializer @3515575 skips when navigator.serviceWorker is absent). Web Locks optional (guarded; without
  them a failed backend-worker init is not retried: WAWebStartBackendWorker @817909). BroadcastChannel optional
  (dexie falls back to localStorage). SAB/Atomics/crossOriginIsolated/RTCPeerConnection/OffscreenCanvas: calls only
  (WAWebVoipGatingUtils 013.js @560748). FileReader used without fallback by WAWebFileUtils 012.js @2080791 (media
  send). MessagePort transfer to a worker: WAWebBrokerMainConnect 015.js @276410 (FTS search worker) and
  WebWorker.createMessageChannel 012.js @2787509; ours throws DataCloneError (NOTES #83). Notification: guarded
  except a bare `Notification!==void 0` in WAWebAppMutexCore 012.js @3281401 (requestFocusOnOtherTab).
  Media WASM worker: file hash falls back to the main thread after a 30 s connect timeout
  (WAWebMediaWasmWorkerClient 014.js @119, WAWebCryptoCalculateFilehash 015.js @1511256).
- 15:53 FIXTURE (the only non-log file added besides this report): tests/fixtures/whatsapp/scheduler-deadlock.html, 30 lines,
  reduced from the deadlock. site_probe [logs/155323-114-fixture-deadlock.log]: main's src/js -> title stays "FAIL: the scheduler never
  ran"; the experimental prelude -> "PASS". messaging.js is unchanged since m8 (5eb0f24, 2026-10-19), so the
  owner's Windows m51 has the same delivery path (my inference: same prelude, same page, same symptom).
- 15:58 report written above (needs table, both blockers, order of work with estimated sizes). Committed with the
  fixture and the 12 logs/*-114-*.log files it cites (logs are tracked in this repo; the brief's "only a report"
  read as "no product code"). Nothing built; redroid not touched; the Linux run's browser and Xvfb are stopped.

