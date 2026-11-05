// Web globals pages expect (milestone 5.1, INBOX 19:00/19:10): navigator, location,
// history, screen, storage, timers of the frame, URL/URLSearchParams, observers, and the
// "missing web API" console line. The fixture page reproduces the owner's phone errors.
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cookie.h"
#include "js_test_util.h"

static const char *fixtures;

// Runs every inline script of the page the way PageScripts does.
static void run_inline_scripts(JsTab *tab)
{
    Document *document = js_tab_document(tab);
    size_t length;
    char *scripts = document_scripts(document, &length);
    if (!scripts)
        return;
    uint32_t count;
    memcpy(&count, scripts, 4);
    size_t at = 4;
    for (uint32_t index = 0; index < count; index++) {
        int kind = scripts[at];
        uint32_t script_length;
        memcpy(&script_length, scripts + at + 2, 4);
        at += 6;
        js_tab_set_current_script(tab, (int32_t)index);
        if (kind == 0)
            js_tab_run_script(tab, scripts + at, script_length, "web_globals.html");
        at += script_length;
    }
    document_release(document, scripts);
}

static void test_fixture_page(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, parse_fixture(fixtures, "web_globals.html"), "https://duckduckgo.com/?q=merhaba&t=h_");
    run_inline_scripts(tab);
    char *console = take_console(tab);
    printf("  (console: %s)\n", console);
    check(strstr(console, "probe ") == NULL && strstr(console, "not defined") == NULL, "fixture_page_no_errors", console);
    check(strstr(console, "navigator=true") != NULL, "fixture_navigator", NULL);
    check(strstr(console, "location=https://duckduckgo.com ?q=merhaba&t=h_") != NULL, "fixture_location", NULL);
    check(strstr(console, "document.location=true") != NULL, "fixture_document_location", NULL);
    check(strstr(console, "currentScript=HEAD") != NULL, "fixture_current_script", NULL);
    check(strstr(console, "URLSearchParams=2") != NULL, "fixture_url_search_params", NULL);
    check(strstr(console, "URL=https://duckduckgo.com/x?y=1") != NULL, "fixture_url", NULL);
    check(strstr(console, "MutationObserver=function") != NULL, "fixture_mutation_observer", NULL);
    check(strstr(console, "matchMedia=false") != NULL, "fixture_match_media", NULL);
    check(strstr(console, "requestAnimationFrame=number") != NULL, "fixture_request_animation_frame", NULL);
    check(strstr(console, "localStorage=v") != NULL, "fixture_local_storage", NULL);
    check(strstr(console, "IntersectionObserver=function") != NULL, "fixture_intersection_observer", NULL);
    free(console);
    js_tab_destroy(tab);
}

static JsTab *open(JsProcess *process, const char *html, const char *url)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse(html, strlen(html)), url);
    return tab;
}

#define EXPECT(tab, source, expected, name) check(evaluates_to(tab, source, expected), name, NULL)

static void test_window_and_navigator(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://example.com/a/b?x=1#h");
    EXPECT(tab, "window === globalThis && self === window && globalThis.window === window", "true", "window_self_globalThis");
    EXPECT(tab, "navigator.userAgent", "Mozilla/5.0 (Linux; Android) dev.meliksah.browser/0.5", "navigator_user_agent_matches_http");
    EXPECT(tab, "navigator.language + ' ' + navigator.languages.join(',')", "tr-TR tr-TR,tr,en-US", "navigator_languages");
    EXPECT(tab, "[navigator.platform, navigator.vendor, navigator.onLine, navigator.cookieEnabled, navigator.maxTouchPoints, "
                "navigator.hardwareConcurrency, navigator.deviceMemory, navigator.webdriver].join()",
           "Linux aarch64,,true,true,5,8,8,false", "navigator_values");
    // #83: cookies have worked since the jar (m7.x); cookieEnabled said false from m6, before it,
    // and Cloudflare's challenge stops at "JavaScript and cookies are required" on that.
    EXPECT(tab, "document.cookie = 'probe=1'; [navigator.cookieEnabled, document.cookie.indexOf('probe=1') >= 0].join()", "true,true",
           "cookie_enabled_tells_the_truth");
    // sendBeacon left this list in #74 (the owner asked for it: facebook's ad-pixel frame calls it),
    // clipboard in #133 (writeText works; reading stays refused).
    EXPECT(tab, "['serviceWorker','userAgentData','geolocation'].filter(function(k){return k in navigator}).length",
           "0", "navigator_absent_features");
    // m7.3: fetch and XMLHttpRequest exist (src/js/net.js); WebSocket still does not.
    EXPECT(tab, "typeof fetch + typeof XMLHttpRequest + typeof WebSocket", "functionfunctionundefined", "fetch_and_xhr_no_websocket");
    // Not frozen (#100): pages write expandos on navigator (OneTrust's navigator.sayswho).
    EXPECT(tab, "Object.isFrozen(navigator)", "false", "navigator_not_frozen");
    js_tab_destroy(tab);
}

static void test_location_and_history(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://user:pw@Example.com:8443/a/b?x=1#h");
    EXPECT(tab, "[location.href, location.protocol, location.host, location.hostname, location.port, location.pathname, location.search, "
                "location.hash, location.origin].join(' ')",
           "https://user:pw@example.com:8443/a/b?x=1#h https: example.com:8443 example.com 8443 /a/b ?x=1 #h https://example.com:8443",
           "location_parts");
    EXPECT(tab, "document.location === location && window.location === location && String(location) === location.href", "true",
           "location_same_object_everywhere");
    JsPageRequests requests;
    evaluates_to(tab, "location.href = '../c?d=2'; 1", "1");
    check(js_tab_take_requests(tab, &requests) && requests.navigate_url && strcmp(requests.navigate_url, "https://user:pw@example.com:8443/c?d=2") == 0 &&
              !requests.navigate_replace,
          "location_href_set_navigates", requests.navigate_url);
    js_page_requests_free(&requests);
    evaluates_to(tab, "location.replace('/r'); 1", "1");
    check(js_tab_take_requests(tab, &requests) && requests.navigate_replace && strstr(requests.navigate_url, "/r"), "location_replace", NULL);
    js_page_requests_free(&requests);
    evaluates_to(tab, "window.location = 'https://other.test/'; 1", "1");
    check(js_tab_take_requests(tab, &requests) && strcmp(requests.navigate_url, "https://other.test/") == 0, "window_location_assignment", NULL);
    js_page_requests_free(&requests);
    evaluates_to(tab, "location.search = '?q=ü'; 1", "1");
    check(js_tab_take_requests(tab, &requests) && strstr(requests.navigate_url, "?q=%C3%BC#h"), "location_search_set", requests.navigate_url);
    js_page_requests_free(&requests);
    evaluates_to(tab, "location.reload(); 1", "1");
    check(js_tab_take_requests(tab, &requests) && requests.reload, "location_reload", NULL);
    js_page_requests_free(&requests);
    evaluates_to(tab, "location.hash = 'part2'; 1", "1");
    check(js_tab_take_requests(tab, &requests) && !requests.navigate_url && requests.history_url && strstr(requests.history_url, "#part2"),
          "location_hash_no_load", NULL);
    js_page_requests_free(&requests);
    EXPECT(tab, "location.hash", "#part2", "location_hash_updated");
    js_tab_set_history_length(tab, 4);
    EXPECT(tab, "history.length", "4", "history_length_from_shell");
    evaluates_to(tab, "history.pushState({n: 1}, '', '/page/2?z=1'); 1", "1");
    check(js_tab_take_requests(tab, &requests) && !requests.navigate_url && !requests.history_replace && requests.history_url &&
              strcmp(requests.history_url, "https://user:pw@example.com:8443/page/2?z=1") == 0,
          "history_push_state", requests.history_url);
    js_page_requests_free(&requests);
    EXPECT(tab, "location.pathname + location.search + ' ' + history.state.n", "/page/2?z=1 1", "history_push_updates_location_and_state");
    evaluates_to(tab, "history.replaceState(null, '', 'three'); 1", "1");
    check(js_tab_take_requests(tab, &requests) && requests.history_replace && strstr(requests.history_url, "/page/three"), "history_replace_state",
          NULL);
    js_page_requests_free(&requests);
    check(throws_with(tab, "history.pushState(null, '', 'https://evil.test/')", "SecurityError"), "history_other_origin_refused", NULL);
    evaluates_to(tab, "history.back(); history.back(); history.forward(); 1", "1");
    check(js_tab_take_requests(tab, &requests) && requests.has_history_delta && requests.history_delta == -1, "history_back_forward_sum", NULL);
    js_page_requests_free(&requests);
    check(!js_tab_take_requests(tab, &requests), "requests_taken_once", NULL);
    js_tab_destroy(tab);
}

static void test_viewport_and_screen(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://example.com/");
    js_tab_set_viewport(tab, 412, 780, 0, 1200);
    EXPECT(tab, "[innerWidth, innerHeight, scrollX, scrollY, pageYOffset, devicePixelRatio, screen.width, screen.height, screen.orientation.type].join()",
           "412,780,0,1200,1200,2.625,412,915,portrait-primary", "viewport_and_screen");
    JsPageRequests requests;
    evaluates_to(tab, "scrollTo(0, 50); scrollBy({top: 10}); 1", "1");
    check(js_tab_take_requests(tab, &requests) && requests.has_scroll && requests.scroll_y == 1210, "scroll_requests_last_wins", NULL);
    js_page_requests_free(&requests);
    js_tab_destroy(tab);
}

static void test_time_frames_microtasks(JsProcess *process, const char *fixtures)
{
    (void)fixtures;
    JsTab *tab = open(process, "<p id=p>x</p>", "https://example.com/");
    EXPECT(tab, "var a = performance.now(); typeof a === 'number' && a >= 0 && performance.timeOrigin > 1e12", "true", "performance_now");
    EXPECT(tab, "var order = []; queueMicrotask(function(){ order.push('micro'); }); order.push('sync'); 1", "1", "queue_microtask_runs");
    EXPECT(tab, "order.join()", "sync,micro", "queue_microtask_order");
    EXPECT(tab, "var frames = []; var id1 = requestAnimationFrame(function(t){ frames.push('a' + (t > 0)); requestAnimationFrame(function(){ frames.push('c'); }); });"
                "var id2 = requestAnimationFrame(function(){ frames.push('b'); }); cancelAnimationFrame(id2); typeof id1", "number", "raf_returns_id");
    JsPageRequests requests;
    check(js_tab_take_requests(tab, &requests) && requests.wants_frame, "raf_asks_for_a_frame", NULL);
    js_page_requests_free(&requests);
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    int more = js_tab_run_frame(tab, &metrics, frame, 400, 16.5);
    EXPECT(tab, "frames.join()", "atrue", "raf_runs_once_cancelled_skipped");
    check(more == 1, "raf_inside_frame_wants_next", NULL);
    more = js_tab_run_frame(tab, &metrics, frame, 400, 33);
    EXPECT(tab, "frames.join()", "atrue,c", "raf_next_frame");
    check(more == 0, "raf_no_more_frames", NULL);
    EXPECT(tab, "btoa('Hello, d\\u00fcnya')", "SGVsbG8sIGT8bnlh", "btoa_latin1");
    EXPECT(tab, "atob('SGVsbG8sIGT8bnlh') === 'Hello, d\\u00fcnya' && atob(' SGk = ') === 'Hi'", "true", "atob");
    check(throws_with(tab, "btoa('\\u015f')", "InvalidCharacterError"), "btoa_rejects_non_latin1", NULL);
    check(throws_with(tab, "atob('a')", "InvalidCharacterError"), "atob_rejects_bad_length", NULL);
    // HTML's forgiving-base64 decode, case by case (the WPT base64 cases): whitespace anywhere,
    // '=' only as one or two at the end of a multiple of 4, leftover bits dropped, every byte
    // value back as one Latin-1 code unit.
    EXPECT(tab, "[atob(''), atob('YQ'), atob('YR'), atob('YWI'), atob('YQ=='), atob('YWI='), atob(' Y\\tW\\nJ\\fj\\r '), atob('Y Q = =')].join('|')",
           "|a|a|ab|a|ab|abc|a", "atob_forgiving_cases");
    EXPECT(tab, "[['YQ='], ['YQ==='], ['Y=Q='], ['=YQ'], ['YQ=a'], ['YQ\\v'], ['YQ\\u00a0'], ['YWJj\\u00ff'], ['YWJj\\u0100'], ['YQ-_'], [undefined]]"
                ".map(function (c) { try { atob(c[0]); return 'ok'; } catch (e) { return e.name; } }).join()",
           "InvalidCharacterError,InvalidCharacterError,InvalidCharacterError,InvalidCharacterError,InvalidCharacterError,InvalidCharacterError,"
           "InvalidCharacterError,InvalidCharacterError,InvalidCharacterError,InvalidCharacterError,InvalidCharacterError",
           "atob_rejects");
    EXPECT(tab, "var bytes = ''; for (var b = 0; b < 256; b++) bytes += String.fromCharCode(b); var big = ''; for (var r = 0; r < 400; r++) big += bytes;"
                "[atob(btoa(bytes)) === bytes, atob(btoa(big)) === big, atob(btoa(big)).length, atob(null).length, atob(btoa(bytes) + '\\n').charCodeAt(255)].join()",
           "true,true,102400,3,255", "atob_round_trips_every_byte");
    // IntersectionObserver: the paragraph is on screen at scroll 0, off it at 5000.
    js_tab_set_viewport(tab, 400, 600, 0, 0);
    EXPECT(tab, "var seen = []; new IntersectionObserver(function(entries){ entries.forEach(function(e){ seen.push(e.target.id + ':' + e.isIntersecting); }); })"
                ".observe(document.getElementById('p')); 1", "1", "intersection_observe");
    js_tab_run_frame(tab, &metrics, frame, 400, 50);
    EXPECT(tab, "seen.join()", "p:true", "intersection_initial_entry");
    js_tab_run_frame(tab, &metrics, frame, 400, 66);
    EXPECT(tab, "seen.join()", "p:true", "intersection_no_entry_without_change");
    js_tab_set_viewport(tab, 400, 600, 0, 5000);
    js_tab_run_frame(tab, &metrics, frame, 400, 83);
    EXPECT(tab, "seen.join()", "p:true,p:false", "intersection_leaves_viewport");
    arena_destroy(frame);
    js_tab_destroy(tab);
}

static void test_storage(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://a.example/one");
    EXPECT(tab, "localStorage.setItem('k', 1); localStorage.other = 'x'; [localStorage.getItem('k'), localStorage.k, localStorage.length, "
                "'other' in localStorage, Object.keys(localStorage).join('+'), localStorage.key(0)].join()",
           "1,1,2,true,k+other,k", "local_storage_methods_and_properties");
    EXPECT(tab, "sessionStorage.setItem('s', 'tab'); delete localStorage.other; localStorage.length", "1", "local_storage_delete");
    // Same origin, next page, same tab: both survive.
    js_tab_navigate(tab, html_parse("", 0), "https://a.example/two");
    EXPECT(tab, "localStorage.getItem('k') + ' ' + sessionStorage.getItem('s')", "1 tab", "storage_survives_navigation");
    // Other origin: nothing.
    js_tab_navigate(tab, html_parse("", 0), "https://b.example/");
    EXPECT(tab, "String(localStorage.getItem('k')) + ' ' + sessionStorage.length", "null 0", "storage_per_origin");
    // Another tab: localStorage shared, sessionStorage not.
    JsTab *other = open(process, "", "https://a.example/");
    EXPECT(other, "localStorage.getItem('k') + ' ' + sessionStorage.getItem('s')", "1 null", "session_storage_per_tab");
    EXPECT(other, "localStorage.clear(); localStorage.length", "0", "storage_clear");
    check(throws_with(other, "localStorage.setItem('big', 'x'.repeat(6 * 1024 * 1024))", "QuotaExceededError"), "storage_quota", NULL);
    js_tab_destroy(other);
    js_tab_destroy(tab);
}

static void test_media_style_console(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=d>a</div><span id=s>b</span><p id=h hidden>c</p><li id=l>d</li>", "https://example.com/");
    EXPECT(tab, "var m = matchMedia('(max-width: 991px)'); m.addListener(function(){}); m.addEventListener('change', function(){}); m.matches + m.media",
           "false(max-width: 991px)", "match_media");
    EXPECT(tab, "['d','s','h','l'].map(function(id){ return getComputedStyle(document.getElementById(id)).display; }).join()",
           "block,inline,none,list-item", "computed_style_display");
    EXPECT(tab, "document.getElementById('d').style.display = 'none'; getComputedStyle(document.getElementById('d')).getPropertyValue('display')",
           "none", "computed_style_follows_style_display");
    free(take_console(tab));
    evaluates_to(tab, "console.info('i'); console.debug('d'); console.warn('w'); console.error('e'); 1", "1");
    char *console = take_console(tab);
    check(strcmp(console, "i\nd\nw\ne\n") == 0, "console_levels", console);
    free(console);
    evaluates_to(tab, "console.log('before'); console.clear(); console.log('after'); 1", "1");
    console = take_console(tab);
    check(strcmp(console, "\f\nafter\n") == 0, "console_clear_marker", console);
    free(console);
    js_tab_destroy(tab);
}

static void test_computed_style_values(JsProcess *process)
{
    JsTab *tab = open(process, "<style>.c { color: rgb(10, 20, 30); font-size: 20px; margin-left: 2em; width: 50% }</style><p id=p class=c>x</p>",
                      "https://example.com/");
    EXPECT(tab, "var s = getComputedStyle(document.getElementById('p')); [s.color, s.fontSize, s.getPropertyValue('font-size'), s.marginLeft, s.width, s.display, s.unknownThing].join('|')",
           "rgb(10, 20, 30)|20px|20px|40px|50%|block|", "computed_style_real_values");
    js_tab_destroy(tab);
}

static void test_missing_api_line(JsProcess *process)
{
    JsTab *tab = open(process, "", "https://example.com/");
    free(take_console(tab));
    js_tab_run_script(tab, "BarcodeDetector.getSupportedFormats()", 37, "page.js");
    char *console = take_console(tab);
    check(strstr(console, "ReferenceError: BarcodeDetector is not defined") && strstr(console, "missing web API: BarcodeDetector\n"),
          "missing_web_api_named", console);
    free(console);
    js_tab_run_script(tab, "null.x", 6, "page.js");
    console = take_console(tab);
    check(strstr(console, "missing web API") == NULL, "other_errors_not_called_missing_api", console);
    free(console);
    // (#190: Notification now exists, so BarcodeDetector stands in as an API this browser lacks.)
    // INBOX 23:05 (6): one missing-web-api line per name per page, however often it throws.
    js_tab_run_script(tab, "BarcodeDetector.x", 17, "page.js");
    js_tab_run_script(tab, "BarcodeDetector.y", 17, "page.js");
    console = take_console(tab);
    check(strstr(console, "missing web API") == NULL && strstr(console, "ReferenceError"), "missing_web_api_once_per_page", console);
    free(console);
    js_tab_destroy(tab);
    tab = open(process, "", "https://example.com/again");
    free(take_console(tab));
    js_tab_run_script(tab, "BarcodeDetector.z", 17, "page.js");
    console = take_console(tab);
    check(strstr(console, "missing web API: BarcodeDetector\n") != NULL, "missing_web_api_again_on_next_page", console);
    free(console);
    // #113 (5): a page's own function that never loaded is the page's bug, not an API we lack.
    // The owner's m51 log called getCookie, fixBrokenLink and solveSimpleChallenge missing web APIs.
    js_tab_run_script(tab, "getCookie('consent')", 20, "page.js");
    console = take_console(tab);
    check(strstr(console, "ReferenceError: getCookie is not defined") && strstr(console, "missing web API") == NULL,
          "page_function_not_called_missing_api", console);
    free(console);
    js_tab_destroy(tab);
}

static void test_url(JsProcess *process)
{
    JsTab *tab = open(process, "", "https://example.com/");
    EXPECT(tab, "new URL('../c/./d?e=1#f', 'https://Ex.com:443/a/b/x').href", "https://ex.com/a/c/d?e=1#f", "url_relative_dot_segments");
    EXPECT(tab, "var u = new URL('http://h.test:8080/p a/ü?q=ş x#frag ment'); [u.host, u.pathname, u.search, u.hash].join(' ')",
           "h.test:8080 /p%20a/%C3%BC ?q=%C5%9F%20x #frag%20ment", "url_percent_encoding");
    EXPECT(tab, "new URL('//cdn.test/x', 'https://a.test/').href + ' ' + new URL('?z', 'https://a.test/p?q#h').href", "https://cdn.test/x https://a.test/p?z",
           "url_protocol_relative_and_query");
    check(throws_with(tab, "new URL('/relative')", "Invalid URL"), "url_relative_without_base_throws", NULL);
    EXPECT(tab, "URL.canParse('nope') + ' ' + URL.canParse('mailto:a@b.c') + ' ' + new URL('mailto:a@b.c').pathname", "false true a@b.c",
           "url_can_parse_and_opaque");
    EXPECT(tab, "var u = new URL('https://a.test/?a=1&b=2&a=3'); u.searchParams.append('c', 'x y'); u.searchParams.delete('b'); u.href",
           "https://a.test/?a=1&a=3&c=x+y", "url_search_params_live");
    EXPECT(tab, "u.search = '?z=9'; u.searchParams.get('z') + u.searchParams.has('a')", "9false", "url_search_set_updates_params");
    EXPECT(tab, "var p = new URLSearchParams('?q=merhaba+d%C3%BCnya&x=%ZZ&e='); [p.get('q'), p.get('x'), p.get('e'), p.get('none')].join('|')",
           "merhaba dünya|%ZZ||", "params_parse");
    EXPECT(tab, "var p2 = new URLSearchParams({b: 2, a: 1}); p2.sort(); p2.toString() + ' ' + Array.from(p2).join(';') + ' ' + p2.size",
           "a=1&b=2 a,1;b,2 2", "params_object_sort_iterate");
    EXPECT(tab, "new URLSearchParams([['k','ş'],['k','~']]).getAll('k').join() + ' ' + new URLSearchParams([['k','ş ~*']]).toString()",
           "ş,~ k=%C5%9F+%7E*", "params_pairs_and_encoding");
    EXPECT(tab, "var seen=[]; new URLSearchParams('a=1&b=2').forEach(function(v,k){seen.push(k+v)}); seen.join()", "a1,b2", "params_for_each");
    js_tab_destroy(tab);
}

static void test_mutation_observer(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=root><p id=a>one</p></div>", "https://example.com/");
    EXPECT(tab, "var log = []; var root = document.getElementById('root');"
                "var observer = new MutationObserver(function(records){ records.forEach(function(r){"
                "  log.push(r.type + ':' + (r.attributeName || '') + ':' + r.addedNodes.length + '/' + r.removedNodes.length + ':' + r.oldValue); }); });"
                "observer.observe(root, {childList: true, attributes: true, attributeOldValue: true, subtree: true, characterData: true, characterDataOldValue: true});"
                "root.appendChild(document.createElement('span')); root.setAttribute('class', 'x'); root.setAttribute('class', 'y');"
                "document.getElementById('a').firstChild.data = 'two'; log.length", "0", "mutation_records_wait_for_microtask");
    EXPECT(tab, "log.join(' ')", "childList::1/0:null attributes:class:0/0:null attributes:class:0/0:x characterData::0/0:one",
           "mutation_records_delivered");
    EXPECT(tab, "log = []; root.innerHTML = '<b>1</b><i>2</i>'; root.firstChild.remove(); 1", "1", "mutation_inner_html_and_remove");
    EXPECT(tab, "log.join(' ')", "childList::2/2:null childList::0/1:null", "mutation_child_lists");
    EXPECT(tab, "log = []; observer.disconnect(); var filtered = new MutationObserver(function(r){ log.push(r.length); });"
                "filtered.observe(root, {attributes: true, attributeFilter: ['data-k']}); root.id = 'root2'; root.setAttribute('data-k', 1);"
                "root.classList.add('z'); 1", "1", "mutation_attribute_filter");
    EXPECT(tab, "log.join()", "1", "mutation_filter_keeps_only_named");
    EXPECT(tab, "root.setAttribute('data-k', 2); var taken = filtered.takeRecords().length; taken + ',' + log.join()", "1,1", "mutation_take_records");
    EXPECT(tab, "filtered.disconnect(); root.setAttribute('data-k', 3); 1", "1", "mutation_disconnect");
    EXPECT(tab, "log.join()", "1", "mutation_nothing_after_disconnect");
    check(throws_with(tab, "new MutationObserver(function(){}).observe(root, {})", "TypeError"), "mutation_observe_needs_options", NULL);
    js_tab_destroy(tab);
}

static void test_current_script_null_outside(JsProcess *process)
{
    JsTab *tab = open(process, "<script id=s>1</script>", "https://example.com/");
    EXPECT(tab, "String(document.currentScript)", "null", "current_script_null_outside_scripts");
    js_tab_set_current_script(tab, 0);
    js_tab_run_script(tab, "window.seen = document.currentScript.id", 39, "inline");
    EXPECT(tab, "seen + ' ' + document.currentScript", "s null", "current_script_during_and_after");
    js_tab_destroy(tab);
}

// Remaining errors from the host site check (logs/195022-site-probe.log): document.cookie
// (duckduckgo), HTMLElement (kagi), getBoundingClientRect/offset* (kagi). The paragraph
// sits at y 16: its 16 px top margin collapses with the body's 8.
static void test_site_check_gaps(JsProcess *process)
{
    JsTab *tab = open(process, "<p id=p>hello world</p><div id=d><span id=s>x</span></div>", "https://example.com/");
    EXPECT(tab, "typeof document.cookie + ':' + document.cookie.split(';').length", "string:1", "document_cookie_empty_string");
    // m7.1: document.cookie is the process jar (src/c/cookie.c), not an empty stub.
    EXPECT(tab, "document.cookie = 'a=1'; document.cookie", "a=1", "document_cookie_write_then_read");
    EXPECT(tab, "document.cookie = 'b=2; HttpOnly'; document.cookie = 'c=3; path=/; max-age=3600'; document.cookie", "a=1; c=3",
           "document_cookie_http_only_refused");
    cookie_store(js_process_cookies(process), "https://example.com/", NULL, "h=1; HttpOnly", 13, 0, js_wall_clock_ms());
    EXPECT(tab, "document.cookie = 'c=; max-age=0'; document.cookie", "a=1", "document_cookie_hides_http_only_and_deletes");
    // INBOX 23:05 (3)(4): per-tag interfaces and new Image().
    EXPECT(tab, "var d = document.createElement('details'); var v = document.createElement('div');"
                "[d instanceof HTMLDetailsElement, v instanceof HTMLDetailsElement, v instanceof HTMLDivElement, d instanceof HTMLElement,"
                " document.createElement('x-foo') instanceof HTMLUnknownElement, document.createElement('section') instanceof HTMLUnknownElement,"
                " Object.getPrototypeOf(document.createElement('a')) === HTMLAnchorElement.prototype, d.constructor === HTMLDetailsElement,"
                " document.createElement('h3') instanceof HTMLHeadingElement, document.body instanceof HTMLBodyElement].join()",
           "true,false,true,true,true,false,true,true,true,true", "per_tag_interfaces");
    EXPECT(tab, "var i = new Image(10, 20); [i.tagName, i.getAttribute('width'), i.getAttribute('height'), i instanceof HTMLImageElement,"
                " new Image().getAttribute('width')].join()",
           "IMG,10,20,true,", "image_constructor");
    JsTab *other = open(process, "", "https://other.example/");
    EXPECT(other, "document.cookie", "", "document_cookie_per_site");
    js_tab_destroy(other);
    cookie_jar_clear(js_process_cookies(process));
    EXPECT(tab, "[document.body instanceof HTMLElement, document.body instanceof Element, document.body instanceof Node, "
                "document.getElementById('p').firstChild instanceof Text, document instanceof Document, "
                "document.getElementById('p').firstChild instanceof HTMLElement].join()",
           "true,true,true,true,true,false", "constructors_for_instanceof");
    check(throws_with(tab, "new HTMLElement()", "Illegal constructor"), "constructors_illegal", NULL);
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    js_tab_set_layout(tab, &metrics, 400);
    js_tab_set_viewport(tab, 400, 600, 0, 10);
    EXPECT(tab, "var r = document.getElementById('p').getBoundingClientRect(); [r.x, r.y, r.width > 0, r.height, r.top, r.bottom > r.top].join()",
           "8,6,true,19.2,6,true", "bounding_client_rect_viewport_relative");
    EXPECT(tab, "var p = document.getElementById('p'); [p.offsetLeft, p.offsetTop, p.offsetWidth > 0, p.offsetHeight].join()", "8,16,true,19.2",
           "offset_box");
    EXPECT(tab, "var e = document.createElement('div'); var z = e.getBoundingClientRect(); [z.width, z.height, e.offsetWidth].join()", "0,0,0",
           "detached_element_zero_rect");
    arena_destroy(frame);
    js_tab_destroy(tab);
}

// m.facebook.com inline script 4:5:1126 (INBOX 23:05-5, saved as tests/fixtures/sites/facebook.html):
// `document.getElementsByTagName("html")[0]` - "not a function". Also #40's (a). Snapshot
// arrays like querySelectorAll, not live HTMLCollections.
// #87: the document's named collections (Cloudflare Turnstile's api.js reads
// document.scripts.length when its widget asks for its parameters).
static void test_document_collections(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<script>1</script><img><img name=n><form></form><a href=/x>x</a><a name=y>y</a><area href=/z><embed><script>2</script>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "[document.scripts.length, document.scripts instanceof HTMLCollection, document.scripts[1].textContent, document.images.length,"
                " document.forms.length, document.links.length, document.anchors.length, document.embeds.length, document.plugins.length].join()",
           "2,true,2,2,1,2,1,1,1", "document_named_collections");
    js_tab_destroy(tab);
    // #126: libgen's dark-mode-switch.js reads document.forms["formlibgen"] (the form's id) and died on
    // "removeAttribute of undefined". HTMLCollection answers by id, then by name; a name never hides a
    // member of the collection's prototype (length, item).
    tab = js_tab_create(process);
    static const char named[] = "<form id=formlibgen></form><form name=byname></form><form id=length></form><img name=pic><img id=7>";
    js_tab_navigate(tab, html_parse(named, sizeof named - 1), "https://example.com/");
    EXPECT(tab, "[document.forms['formlibgen'] === document.querySelector('#formlibgen'), document.forms.byname === document.querySelector('[name=byname]'),"
                " document.forms.length, typeof document.forms.item, document.images.pic === document.querySelector('img'), document.images['7'] === undefined,"
                " Object.keys(document.forms).join('|'), document.forms.nothere].join()",
           "true,true,3,function,true,true,0|1|2,", "document_collections_named_access");
    js_tab_destroy(tab);
    // document.styleSheets (api.js reads its length too): <style> and <link rel=stylesheet>
    // sheets in document order; a linked sheet is a CSSStyleSheet with its href and owner.
    tab = js_tab_create(process);
    static const char sheets[] = "<style>p { color: red }</style><link rel=stylesheet href=/a.css><link rel=icon href=/i.png><style>b {}</style>";
    js_tab_navigate(tab, html_parse(sheets, sizeof sheets - 1), "https://example.com/page");
    EXPECT(tab, "var list = document.styleSheets; [list.length, list[0].ownerNode.localName, list[0].cssRules.length, list[1].href,"
                " list[1] === document.querySelector('link').sheet, list[1] instanceof CSSStyleSheet, list.item(2).ownerNode === document.querySelectorAll('style')[1],"
                " document.querySelector('link[rel=icon]').sheet].join()",
           "3,style,1,https://example.com/a.css,true,true,true,", "document_style_sheets");
    js_tab_destroy(tab);
}

static void test_get_elements_by(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=d class='a b'><p class=a>1</p><P class='b a'>2</P><span class=b>3</span></div><p>4</p>", "https://example.com/");
    EXPECT(tab, "document.getElementsByTagName('html')[0] === document.documentElement", "true", "get_elements_by_tag_name_html");
    EXPECT(tab, "document.getElementsByTagName('p').length + ',' + document.getElementById('d').getElementsByTagName('P').length", "3,2",
           "get_elements_by_tag_name_scoped_case_insensitive");
    EXPECT(tab, "document.getElementsByTagName('*').length > 6 && document.getElementsByTagName('x:y').length === 0", "true",
           "get_elements_by_tag_name_star_and_odd_names");
    EXPECT(tab, "[document.getElementsByClassName('a').length, document.getElementsByClassName(' a  b ').length, "
                "document.getElementById('d').getElementsByClassName('b').length, document.getElementsByClassName('').length].join()",
           "3,2,2,0", "get_elements_by_class_name");
    // Live, as HTMLCollection is (#155): lazysizes keeps getElementsByClassName('lazyload') for
    // the page's life and unveils what is in it; a snapshot kept every loaded image in it, so
    // myanimelist's covers were fetched again on every check (971 times each in two minutes).
    EXPECT(tab, "var live = document.getElementsByClassName('a'); var tags = document.getElementById('d').getElementsByTagName('span');"
                " var first = live.length; document.querySelector('p').className = 'c'; var after = live.length;"
                " var made = document.createElement('span'); made.className = 'a'; document.getElementById('d').appendChild(made);"
                " [first, after, live.length, live[live.length - 1] === made, tags.length, live.item(0) === document.getElementById('d')].join()",
           "3,2,3,true,2,true", "get_elements_by_live");
    // A DocumentFragment's textContent setter replaces its children, as an element's does (DOM
    // "string replace all"). jQuery 3's buildFragment empties its fragment that way before
    // putting the parsed nodes back; the old wrapper div stayed first, so $('<div id=x></div>')
    // came back as a bare <div> (#155: myanimelist's fancybox wrapper lost its id and its
    // display:none, and its shadow images showed as a grey band across the page).
    EXPECT(tab, "var fragment = document.createDocumentFragment(); var wrapper = fragment.appendChild(document.createElement('div'));"
                " wrapper.innerHTML = '<div id=\"w\"></div>'; var parsed = wrapper.firstChild; wrapper.textContent = ''; fragment.textContent = '';"
                " fragment.appendChild(parsed); var other = document.createDocumentFragment(); other.appendChild(document.createElement('b'));"
                " other.textContent = 'text';"
                " [fragment.childNodes.length, fragment.firstChild === parsed, other.childNodes.length, other.firstChild.nodeType, other.textContent].join()",
           "1,true,1,3,text", "fragment_text_content_replaces_children");
    js_tab_destroy(tab);
}

// INBOX 00:12 triage of the owner's m7.1 console (#40 first): the DOM methods behind most
// "not a function" entries. Each check names the site that died on it.
static void test_triage_dom_methods(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=d class='dropdown'><input class=dd-toggle type=checkbox checked><p id=p class=x><b id=b>bold</b> text</p></div>"
                               "<div id=e class=dropdown><input class=dd-toggle type=checkbox></div>", "https://example.com/");
    // (b) jQuery's support check (jquery-custom.min.js 4:3656): without it jQuery never defines $.
    EXPECT(tab, "var f = document.createDocumentFragment(); var div = f.appendChild(document.createElement('div'));"
                "var input = document.createElement('input'); input.setAttribute('type', 'radio'); input.setAttribute('checked', 'checked');"
                "div.appendChild(input);"
                "[f instanceof DocumentFragment, f.nodeType, f.nodeName, f.childNodes.length, div.parentNode === f, f.firstChild === div,"
                " div.cloneNode(true).cloneNode(true).lastChild.checked, div.cloneNode(false).childNodes.length, f.querySelector('input') === input].join()",
           "true,11,#document-fragment,1,true,true,true,0,true", "document_fragment_and_clone_node");
    EXPECT(tab, "var f = new DocumentFragment(); f.appendChild(document.createElement('i')); f.appendChild(document.createTextNode('t'));"
                "var host = document.getElementById('d'); var before = host.childNodes.length; host.appendChild(f);"
                "[host.childNodes.length - before, f.childNodes.length, host.lastChild.nodeType, host.lastChild.previousSibling.tagName].join()",
           "2,0,3,I", "fragment_inserted_moves_children");
    // (c) wikipedia 1:674 polyfills closest through Element.prototype.matches.call; kagi calls
    // e.target.closest(...).
    EXPECT(tab, "var b = document.getElementById('b');"
                "[typeof Element.prototype.matches, b.matches('#p b'), b.matches('.x > i'), b.closest('.dropdown').id, b.closest('#p') === b.parentNode,"
                " b.closest('section'), Element.prototype.matches.call(b, 'b'), typeof b.webkitMatchesSelector].join()",
           "function,true,false,d,true,,true,function", "matches_and_closest");
    // (d) kagi k_lan.js 1:45803: `.dropdown:has(.dd-toggle:checked)`.
    EXPECT(tab, "[document.querySelectorAll('.dropdown:has(.dd-toggle:checked)').length, document.querySelector('.dropdown:has(.dd-toggle:checked)').id,"
                " document.querySelectorAll('div:has(> input)').length, document.querySelectorAll('p:has(b, i)').length,"
                " document.querySelectorAll('div:not(:has(p))').length].join()",
           "1,d,2,1,1", "has_pseudo_class");
    // (e) prism.min.js 1:3083.
    EXPECT(tab, "var fragment = document.createRange().createContextualFragment('<span>a</span><em>b</em>');"
                "var p = document.getElementById('p'); p.replaceChildren(fragment, 'c');"
                "[fragment instanceof DocumentFragment, p.childNodes.length, p.firstChild.tagName, p.lastChild.data, p.textContent].join()",
           "true,3,SPAN,c,abc", "contextual_fragment_and_replace_children");
    EXPECT(tab, "var p = document.getElementById('p'); p.replaceChildren(); var n = p.childNodes.length;"
                "p.append('x', document.createElement('u')); p.prepend('w'); p.firstChild.after('y'); p.lastChild.before('z');"
                "p.lastChild.replaceWith(document.createElement('s')); [n, p.textContent, p.lastChild.tagName].join()",
           "0,wyxz,S", "append_prepend_before_after_replace_with");
    // (f) dotnet ocv-feedback.
    EXPECT(tab, "var a = crypto.getRandomValues(new Uint8Array(16)); var b = crypto.getRandomValues(new Uint32Array(4));"
                "var u = crypto.randomUUID();"
                "[a.length, a.some(function (v) { return v !== 0; }), b.length, /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(u),"
                " u !== crypto.randomUUID()].join()",
           "16,true,4,true,true", "crypto_random");
    check(throws_with(tab, "crypto.getRandomValues(new Uint8Array(65537))", "QuotaExceededError"), "crypto_random_quota", NULL);
    js_tab_destroy(tab);
}

// dotnet.microsoft.com (#40 (3), fixture tests/fixtures/sites/dotnet.*), each named by the
// error the m7.3 diagnostics printed for it.
static void test_dotnet_gaps(JsProcess *process)
{
    JsTab *tab = open(process, "<html><head><script src='/static/js/lite.js'></script></head><body>"
                               "<button id=t data-aria-label-to-dark='Dark' data-x=1>t</button><a id=a href='/docs?x=1'>d</a>"
                               "<img id=i src='pic.png' alt=pic width=10><ul><li>1</li><li>2</li></ul></body></html>",
                      "https://dotnet.microsoft.com/en-us/learn/");
    // webpack "Automatic publicPath is not supported in this browser": script.src.
    EXPECT(tab, "[document.getElementsByTagName('script')[0].src, document.getElementById('a').href, document.getElementById('i').src,"
                " document.getElementById('i').alt, document.getElementById('i').width, document.createElement('a').href].join()",
           "https://dotnet.microsoft.com/static/js/lite.js,https://dotnet.microsoft.com/docs?x=1,https://dotnet.microsoft.com/en-us/learn/pic.png,pic,10,",
           "reflected_url_attributes");
    EXPECT(tab, "var a = document.getElementById('a'); a.title = 'T'; a.hidden = true; a.tabIndex = 3;"
                "[a.getAttribute('title'), a.hasAttribute('hidden'), a.getAttribute('tabindex'), a.hidden, a.lang].join()",
           "T,true,3,true,", "reflected_string_and_boolean_attributes");
    // theme-toggle.min.js 2:2484: t.dataset.ariaLabelToDark.
    EXPECT(tab, "var t = document.getElementById('t'); t.dataset.newThing = 'n';"
                "[t.dataset.ariaLabelToDark, t.dataset.x, t.getAttribute('data-new-thing'), 'x' in t.dataset, Object.keys(t.dataset).length,"
                " delete t.dataset.x, t.hasAttribute('data-x')].join()",
           "Dark,1,n,true,3,true,false", "dataset");
    // jQuery's support check in general.min.js 2:148434: input.type = "checkbox".
    EXPECT(tab, "var e = document.createElement('input'); e.type = 'checkbox'; [e.type, e.getAttribute('type'), e.value].join()",
           "checkbox,checkbox,on", "input_type_settable");
    // inline script 3:6:81: querySelectorAll(...).item(0).
    EXPECT(tab, "var l = document.querySelectorAll('li'); [typeof l.item, l.item(1).textContent, l.item(5), Array.isArray(l), l.length,"
                " typeof document.body.childNodes.item, typeof [].item].join()",
           "function,2,,true,2,function,undefined", "node_list_item");
    // os-toggle / tutorial: document.createEvent, Event, CustomEvent, dispatchEvent.
    EXPECT(tab, "var seen = []; var t = document.getElementById('t');"
                "document.body.addEventListener('ping', function (e) { seen.push(e.type + ':' + e.target.id + ':' + e.detail + ':' + e.isTrusted); });"
                "t.dispatchEvent(new CustomEvent('ping', { bubbles: true, detail: 7 }));"
                "var old = document.createEvent('Event'); old.initEvent('ping', true, true); t.dispatchEvent(old);"
                "var plain = new Event('ping'); var r = t.dispatchEvent(plain);"
                "t.addEventListener('stop', function (e) { e.preventDefault(); });"
                "var cancelled = t.dispatchEvent(new Event('stop', { cancelable: true }));"
                "window.addEventListener('hello', function (e) { seen.push('window:' + e.type); }); window.dispatchEvent(new Event('hello'));"
                "[seen.join(' '), r, cancelled, new Event('x') instanceof Event, new CustomEvent('y') instanceof Event].join()",
           "ping:t:7:false ping:t:undefined:false window:hello,true,false,true,true", "script_events");
    // jQuery (general.min.js): support.createHTMLDocument and parseHTML.
    EXPECT(tab, "var d = document.implementation.createHTMLDocument(''); var b = d.body; b.innerHTML = '<form></form><form></form>';"
                "[b.childNodes.length, d.createElement('p').tagName, b.ownerDocument === document, document.contains(b)].join()",
           "2,P,false,false", "create_html_document");  // m10: a real document (was a shim in this one)
    js_tab_destroy(tab);
}

// kagi.com k_lan.js 1:30456 (fixture tests/fixtures/scripts/kagi/k_lan.js):
// window.visualViewport.addEventListener("resize", ...).
static void test_kagi_gaps(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://kagi.com/");
    // DuckDuckGo's bot check (INBOX 17:45 (2)): its image form posts to anomaly.js with
    // target="ifr" (an iframe). Without frames that answer replaced the tab with a script.
    {
        JsTab *frames = open(process, "<form id=f target=ifr method=post action='/anomaly.js'><input name=a value=1></form>"
                                      "<form id=g target=_self action='/ok'></form>", "https://duckduckgo.com/");
        js_tab_run_script(frames, "document.getElementById('f').submit()", 37, "inline");
        FormSubmission taken;
        int framed = js_tab_take_submission(frames, &taken);
        js_tab_run_script(frames, "document.getElementById('g').submit()", 37, "inline");
        int normal = js_tab_take_submission(frames, &taken);
        char *console = take_console(frames);
        check(!framed && normal && console && strstr(console, "targets frame 'ifr'") != NULL, "form_targeting_a_frame_not_submitted", console);
        free(console);
        js_tab_destroy(frames);
    }
    // Console commands (INBOX 17:45 (5)): ls lists what the page added, cookies truncates.
    EXPECT(tab, "var commands = globalThis[Symbol.for('dev.meliksah.browser.console')]; window.myThing = 1; document.cookie = 'long=abcdefghijklmnopqrstuvwxyz';"
                "[commands.ls(), commands.cookies()].join('|')",
           "commands myThing|long=abcdefghijkl…", "console_commands");
    // google.com home inline 1:1:241 (INBOX 17:45 (4), fixture sites/google-home.html):
    // document.fonts.load(...).catch(...).
    EXPECT(tab, "var p = document.fonts.load('400 10pt Google Sans'); [typeof p.then, document.fonts.status, document.fonts.check('10pt x'),"
                " typeof document.fonts.ready.then, typeof FontFace].join()",
           "function,loaded,true,function,function", "document_fonts");
    js_tab_set_viewport(tab, 412, 780, 0, 30);
    EXPECT(tab, "var v = window.visualViewport; v.addEventListener('resize', function () {}); v.removeEventListener('resize', function () {});"
                "[v.width, v.height, v.scale, v.offsetTop, v.pageTop, typeof v.addEventListener].join()",
           "412,780,1,0,30,function", "visual_viewport");
    js_tab_destroy(tab);
}

// The shell's half, played by the test: take what the page queued, answer it.
// Drops whatever requests are queued (a failed or closed EventSource queues a cancel record),
// so the next take_one sees only what the next statement queues.
static void drain_requests(JsTab *tab)
{
    size_t length;
    free(js_tab_take_net_requests(tab, &length));
}

static uint32_t take_one(JsTab *tab, char *method, char *url, char *headers, int *credentials)
{
    size_t length;
    char *packed = js_tab_take_net_requests(tab, &length);
    if (!packed)
        return 0;
    uint32_t count;
    uint32_t id;
    uint32_t flag;
    memcpy(&count, packed, 4);
    memcpy(&id, packed + 4, 4);
    memcpy(&flag, packed + 8, 4);
    *credentials = (int)flag;
    size_t at = 12;
    char *fields[3] = {method, url, headers};
    for (int field = 0; field < 3; field++) {
        uint32_t field_length;
        memcpy(&field_length, packed + at, 4);
        at += 4;
        memcpy(fields[field], packed + at, field_length < 1023 ? field_length : 1023);
        fields[field][field_length < 1023 ? field_length : 1023] = 0;
        at += field_length;
    }
    free(packed);
    return count == 1 ? id : 0;
}

// The id of the queued request whose URL ends in suffix (cancel entries skipped), 0 if none.
static uint32_t request_id_for(const char *packed, size_t length, const char *suffix)
{
    if (!packed || length < 4)
        return 0;
    uint32_t count;
    memcpy(&count, packed, 4);
    size_t at = 4;
    for (uint32_t index = 0; index < count && at + 8 <= length; index++) {
        uint32_t id;
        uint32_t flags;
        memcpy(&id, packed + at, 4);
        memcpy(&flags, packed + at + 4, 4);
        at += 8;
        const char *url = NULL;
        uint32_t url_length = 0;
        // method, url, headers, body, initiator (#112).
        for (int field = 0; field < 5 && at + 4 <= length; field++) {
            uint32_t field_length;
            memcpy(&field_length, packed + at, 4);
            at += 4;
            if (field == 1) {
                url = packed + at;
                url_length = field_length;
            }
            at += field_length;
        }
        size_t suffix_length = strlen(suffix);
        if (!(flags & 4) && url && url_length >= suffix_length && memcmp(url + url_length - suffix_length, suffix, suffix_length) == 0)
            return id;
    }
    return 0;
}

static void run_source(JsTab *tab, const char *source)
{
    js_tab_run_script(tab, source, strlen(source), "inline");
}

// #75: fetch() over the streamed request path. The promise resolves at the head; the body
// comes piece by piece through Response.body's reader, each piece as it arrived (a HWM-0 pull
// source: nothing waits in the stream's own queue); text() waits for the end; a body is read
// once (getReader then text() rejects); clone() tees; an abort after the head errors the body.
static void test_fetch_streams(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://kagi.example/search?q=a");
    char method[1024];
    char url[1024];
    char headers[1024];
    int flags = 0;
    const char *stream_headers = "content-type: application/vnd.kagi.stream\n";
    uint32_t serial = js_tab_page_serial(tab);
    run_source(tab, "var got = []; var response = null; fetch('/socket?q=a').then(function (r) { response = r;"
                    " got.push('head', r.status, r.bodyUsed, r.body instanceof ReadableStream); var reader = r.body.getReader();"
                    " function next() { return reader.read().then(function (part) {"
                    "   if (part.done) { got.push('done', r.bodyUsed); return; }"
                    "   got.push(part.value.constructor.name + ':' + part.value.length); return next(); }); }"
                    " return next(); }, function (e) { got.push('failed:' + e.message); });");
    uint32_t id = take_one(tab, method, url, headers, &flags);
    check(id != 0 && (flags & 2) != 0, "fetch_is_streamed_request", headers);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), stream_headers, strlen(stream_headers), "", 0);
    EXPECT(tab, "got.join()", "head,200,false,true", "fetch_resolves_at_head");
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, "top:a\0\n", 7);
    EXPECT(tab, "got.join()", "head,200,false,true,Uint8Array:7", "fetch_body_piece_read_as_it_arrives");
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, "nav:b", 5);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, "c\0\n", 3);
    EXPECT(tab, "got.join()", "head,200,false,true,Uint8Array:7,Uint8Array:5,Uint8Array:3", "fetch_body_pieces_keep_their_boundaries");
    js_tab_net_done(tab, serial, id, 200, url, strlen(url), stream_headers, strlen(stream_headers), "", 0, NULL, 0);
    EXPECT(tab, "got.join()", "head,200,false,true,Uint8Array:7,Uint8Array:5,Uint8Array:3,done,true", "fetch_body_ends_and_is_used");
    EXPECT(tab, "var late = []; response.text().then(function () { late.push('read'); }, function (e) { late.push(e.name); }); 1", "1",
           "fetch_text_after_reader_runs");
    EXPECT(tab, "late.join()", "TypeError", "fetch_text_after_reader_rejects");
    // text() over pieces, json(), and a clone read both ways.
    run_source(tab, "var texts = []; fetch('/t').then(function (r) { var copy = r.clone(); r.text().then(function (t) { texts.push('text:' + t); });"
                    " copy.json().then(function (j) { texts.push('json:' + j.a); }); });");
    id = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "content-type: application/json\n", 31, "", 0);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, "{\"a\":", 5);
    EXPECT(tab, "texts.length", "0", "fetch_text_waits_for_end");
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, " \"\xc3\xa9\"}", 6);
    js_tab_net_done(tab, serial, id, 200, url, strlen(url), "", 0, "", 0, NULL, 0);
    EXPECT(tab, "texts.sort().join('|')", "json:\xc3\xa9|text:{\"a\": \"\xc3\xa9\"}", "fetch_text_and_clone_json");
    // An abort after the head errors the body: a pending read rejects with AbortError and
    // the stream is cancelled in the shell.
    run_source(tab, "var aborted = []; var controller = new AbortController(); fetch('/forever', { signal: controller.signal }).then(function (r) {"
                    " var reader = r.body.getReader(); reader.read().then(function (part) { aborted.push('piece:' + part.value.length);"
                    "   return reader.read(); }).then(function () { aborted.push('more'); }, function (e) { aborted.push(e.name); }); });");
    id = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), stream_headers, strlen(stream_headers), "x", 1);
    EXPECT(tab, "controller.abort(); aborted.join()", "piece:1", "fetch_abort_after_head");
    EXPECT(tab, "aborted.join()", "piece:1,AbortError", "fetch_abort_errors_body");
    uint32_t cancelled = take_one(tab, method, url, headers, &flags);
    check(cancelled == id && (flags & 4) != 0, "fetch_abort_cancels_stream", NULL);
    // Bodies from script: a ReadableStream body, used-once rules, a stream body needs duplex.
    EXPECT(tab, "var made = []; var source = new ReadableStream({ start: function (c) { c.enqueue(new TextEncoder().encode('he'));"
                " c.enqueue(new TextEncoder().encode('llo')); c.close(); } }); var own = new Response(source);"
                " made.push(own.bodyUsed, source.locked); own.text().then(function (t) { made.push(t, own.bodyUsed); }); 1", "1",
           "response_from_stream_runs");
    EXPECT(tab, "made.join()", "false,false,hello,true", "response_from_stream_text");
    EXPECT(tab, "var errors = []; try { new Request('/x', { method: 'POST', body: new ReadableStream() }); } catch (e) { errors.push(e.name); }"
                " var r2 = new Response('abc'); r2.body.getReader(); try { r2.clone(); } catch (e) { errors.push(e.name); }"
                " errors.join()", "TypeError,TypeError", "stream_body_rules");
    js_tab_destroy(tab);
}

// #109/#101: a native SIGSEGV on YouTube right after a page script wrapped fetch to clone()
// googlevideo responses. The clone of a streamed body is a tee: both branches see every piece,
// read at their own pace, and either one can be dropped or cancelled while pieces still come.
// Each case pushes media-sized pieces (64 KB) the way the shell does and ends the request.
static void test_fetch_clone_streamed_paces(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://www.youtube.com/watch?v=x");
    char method[1024];
    char url[1024];
    char headers[1024];
    int flags = 0;
    const char *media_headers = "content-type: application/vnd.yt-ump\n";
    uint32_t serial = js_tab_page_serial(tab);
    size_t piece_length = 64 * 1024;
    char *piece = malloc(piece_length);
    memset(piece, 'v', piece_length);
    // 1: the original reads each piece as it comes; the clone is read only after the end.
    run_source(tab, "var paces = { original: 0, copy: 0, copyText: -1 }; var keepCopy = null;"
                    " fetch('/videoplayback?a', { method: 'POST', body: 'x' }).then(function (r) { keepCopy = r.clone();"
                    " var reader = r.body.getReader(); function next() { return reader.read().then(function (part) {"
                    "   if (part.done) return; paces.original += part.value.length; return next(); }); } next(); });");
    uint32_t id = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), media_headers, strlen(media_headers), "", 0);
    for (int index = 0; index < 64; index++)
        js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, piece, piece_length);
    js_tab_net_done(tab, serial, id, 200, url, strlen(url), "", 0, "", 0, NULL, 0);
    EXPECT(tab, "keepCopy.arrayBuffer().then(function (b) { paces.copyText = b.byteLength; }); paces.original", "4194304",
           "fetch_clone_original_reads_at_its_pace");
    EXPECT(tab, "paces.copyText", "4194304", "fetch_clone_copy_reads_after_the_end");
    // 2: the clone is dropped (never read, no reference left) while pieces keep coming.
    run_source(tab, "var dropped = { original: 0, done: false };"
                    " fetch('/videoplayback?b', { method: 'POST', body: 'x' }).then(function (r) { r.clone();"
                    " var reader = r.body.getReader(); function next() { return reader.read().then(function (part) {"
                    "   if (part.done) { dropped.done = true; return; } dropped.original += part.value.length; return next(); }); } next(); });");
    id = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), media_headers, strlen(media_headers), "", 0);
    for (int index = 0; index < 64; index++)
        js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, piece, piece_length);
    js_tab_net_done(tab, serial, id, 200, url, strlen(url), "", 0, "", 0, NULL, 0);
    EXPECT(tab, "dropped.original + ' ' + dropped.done", "4194304 true", "fetch_clone_dropped_copy_original_reads_all");
    // 3: the original is cancelled mid-stream; the clone reads one piece at a time, slowly.
    run_source(tab, "var cancelled = { copy: 0, done: false, reader: null };"
                    " fetch('/videoplayback?c', { method: 'POST', body: 'x' }).then(function (r) { var copy = r.clone();"
                    " r.body.cancel(); cancelled.reader = copy.body.getReader(); });");
    id = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), media_headers, strlen(media_headers), "", 0);
    for (int index = 0; index < 64; index++) {
        js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, piece, piece_length);
        if (index % 8 == 0)
            run_source(tab, "cancelled.reader.read().then(function (part) { if (part.done) cancelled.done = true; else cancelled.copy += part.value.length; });");
    }
    js_tab_net_done(tab, serial, id, 200, url, strlen(url), "", 0, "", 0, NULL, 0);
    EXPECT(tab, "function drain() { return cancelled.reader.read().then(function (part) { if (part.done) { cancelled.done = true; return; }"
                " cancelled.copy += part.value.length; return drain(); }); } drain(); 1", "1", "fetch_clone_copy_drains_runs");
    EXPECT(tab, "cancelled.copy + ' ' + cancelled.done", "4194304 true", "fetch_clone_cancelled_original_copy_reads_all");
    // 4: both sides dropped and cancelled while the request still streams; then the page goes on.
    run_source(tab, "var both = 0; fetch('/videoplayback?d', { method: 'POST', body: 'x' }).then(function (r) { var copy = r.clone();"
                    " r.body.cancel(); copy.body.cancel(); both = 1; });");
    id = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), media_headers, strlen(media_headers), "", 0);
    for (int index = 0; index < 16; index++)
        js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), "", 0, piece, piece_length);
    js_tab_net_done(tab, serial, id, 200, url, strlen(url), "", 0, "", 0, NULL, 0);
    EXPECT(tab, "both", "1", "fetch_clone_both_cancelled_page_goes_on");
    free(piece);
    js_tab_destroy(tab);
}

// #79 (a): an element's load event did not stop at the document: it reached window capture
// listeners, and the prelude's own (document.readyState = 'complete' on the window's load)
// said "complete" before DOMContentLoaded. DOM: a Document's parent in the event path is
// its window except for a load event. Other events still reach the window.
static void test_element_load_stays_off_window(JsProcess *process)
{
    JsTab *tab = open(process, "<p id=p>x</p>", "https://www.example.com/");
    EXPECT(tab, "var seen = []; window.addEventListener('load', function (e) { seen.push('capture'); }, true);"
                " window.addEventListener('load', function (e) { seen.push('bubble'); });"
                " window.addEventListener('ping', function (e) { seen.push('ping'); }, true);"
                " var path; var p = document.getElementById('p'); p.addEventListener('load', function (e) { path = e.composedPath().length; });"
                " var before = document.readyState; p.dispatchEvent(new Event('load', { bubbles: true }));"
                " p.dispatchEvent(new Event('ping')); [seen.join('+'), path, document.readyState === before].join()",
           "ping,4,true", "element_load_event_does_not_reach_window");
    js_tab_destroy(tab);
}

// #54 (1): EventSource over a streamed request (Kagi streams its results this way): pieces
// parsed as they arrive (a UTF-8 character split between two), named events, id, retry,
// reconnection with Last-Event-ID, close() cancelling the stream.
static void test_event_source(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://kagi.example/search?q=a");
    char method[1024];
    char url[1024];
    char headers[1024];
    int flags = 0;
    run_source(tab, "var events = []; var es = new EventSource('/stream?q=a', { withCredentials: true });"
                      " es.onopen = function () { events.push('open:' + es.readyState); };"
                      " es.onmessage = function (e) { events.push('msg:' + e.data + ':' + e.lastEventId + ':' + e.origin); };"
                      " es.addEventListener('result', function (e) { events.push('result:' + e.data); });"
                      " es.onerror = function () { events.push('error:' + es.readyState); };");
    EXPECT(tab, "typeof EventSource + ' ' + es.readyState + ' ' + EventSource.OPEN + ' ' + es.url", "function 0 1 https://kagi.example/stream?q=a",
           "event_source_constructed");
    uint32_t id = take_one(tab, method, url, headers, &flags);
    check(id != 0 && strcmp(method, "GET") == 0 && (flags & 3) == 3 && strstr(headers, "accept: text/event-stream") != NULL, "event_source_streamed_request",
          headers);
    const char *stream_headers = "content-type: text/event-stream; charset=utf-8\n";
    uint32_t serial = js_tab_page_serial(tab);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), stream_headers, strlen(stream_headers), "retry: 5\ndata: h\xc3", 17);
    js_tab_net_chunk(tab, serial, id, 200, url, strlen(url), stream_headers, strlen(stream_headers), "\xa9llo\nid: 7\n\n: comment\nevent: result\ndata: a\ndata: b\n\n",
                     strlen("\xa9llo\nid: 7\n\n: comment\nevent: result\ndata: a\ndata: b\n\n"));
    EXPECT(tab, "events.join('|')", "open:1|msg:h\xc3\xa9llo:7:https://kagi.example|result:a\nb", "event_source_messages_in_pieces");
    // The server ends the stream: an error event, CONNECTING, and a new request after the retry.
    js_tab_net_done(tab, serial, id, 200, url, strlen(url), stream_headers, strlen(stream_headers), "", 0, NULL, 0);
    EXPECT(tab, "events[events.length - 1]", "error:0", "event_source_reconnecting");
    run_source(tab, "var waited = Date.now(); while (Date.now() - waited < 20) {}");
    js_tab_run_timers(tab);
    uint32_t again = take_one(tab, method, url, headers, &flags);
    check(again != 0 && again != id && strstr(headers, "last-event-id: 7") != NULL, "event_source_reconnects_with_last_event_id", headers);
    run_source(tab, "es.close(); events.push('closed:' + es.readyState);");
    uint32_t cancelled = take_one(tab, method, url, headers, &flags);
    check(cancelled == again && (flags & 4) != 0, "event_source_close_cancels_stream", NULL);
    js_tab_net_chunk(tab, serial, again, 200, url, strlen(url), stream_headers, strlen(stream_headers), "data: late\n\n", 12);
    EXPECT(tab, "events[events.length - 1]", "closed:2", "event_source_closed_gets_nothing");
    // A non-event-stream answer fails the connection for good.
    run_source(tab, "var bad = []; var es2 = new EventSource('/notastream'); es2.onerror = function () { bad.push(es2.readyState); };");
    uint32_t third = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, third, 200, url, strlen(url), "content-type: text/html\n", 24, "<p>", 3);
    EXPECT(tab, "bad.join()", "2", "event_source_wrong_type_fails");
    // Bug hunt m17. F5: a 200 answer with an empty body skipped the content-type check (only a
    // piece with bytes went through it) and reconnected forever; it must fail the connection.
    // An empty text/event-stream answer opens, then reconnects.
    drain_requests(tab);
    run_source(tab, "var log = []; var e1 = new EventSource('/empty'); e1.onerror = function () { log.push('error:' + e1.readyState); };");
    uint32_t fifth = take_one(tab, method, url, headers, &flags);
    js_tab_net_done(tab, serial, fifth, 200, url, strlen(url), "content-type: application/json\n", 31, "", 0, NULL, 0);
    EXPECT(tab, "log.join() + '|' + e1.readyState", "error:2|2", "event_source_empty_wrong_type_fails");
    drain_requests(tab);
    run_source(tab, "var log2 = []; var e2 = new EventSource('/emptystream'); e2.onopen = function () { log2.push('open'); };"
                    " e2.onerror = function () { log2.push('error:' + e2.readyState); };");
    uint32_t sixth = take_one(tab, method, url, headers, &flags);
    js_tab_net_done(tab, serial, sixth, 200, url, strlen(url), stream_headers, strlen(stream_headers), "", 0, NULL, 0);
    EXPECT(tab, "e2.close(); log2.join()", "open,error:0", "event_source_empty_stream_opens_then_reconnects");
    // F6: a CR that ends a piece is a line end now (the next piece's LF, if any, is the rest of
    // a CRLF and is skipped): "data: x\r\r" dispatches without waiting for more bytes.
    drain_requests(tab);
    run_source(tab, "var got = []; var e3 = new EventSource('/cr'); e3.onmessage = function (e) { got.push(e.data); };");
    uint32_t seventh = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, seventh, 200, url, strlen(url), stream_headers, strlen(stream_headers), "data: x\r\r", 9);
    EXPECT(tab, "got.join('|')", "x", "event_source_cr_only_event_dispatched");
    js_tab_net_chunk(tab, serial, seventh, 200, url, strlen(url), stream_headers, strlen(stream_headers), "data: y\r", 8);
    js_tab_net_chunk(tab, serial, seventh, 200, url, strlen(url), stream_headers, strlen(stream_headers), "\ndata: z\r\n\r\n", strlen("\ndata: z\r\n\r\n"));
    js_tab_net_chunk(tab, serial, seventh, 200, url, strlen(url), stream_headers, strlen(stream_headers), "data: w\r", 8);
    js_tab_net_chunk(tab, serial, seventh, 200, url, strlen(url), stream_headers, strlen(stream_headers), "", 0);
    js_tab_net_chunk(tab, serial, seventh, 200, url, strlen(url), stream_headers, strlen(stream_headers), "\ndata: v\r\n\r\n", strlen("\ndata: v\r\n\r\n"));
    EXPECT(tab, "e3.close(); got.join('|')", "x|y\nz|w\nv", "event_source_crlf_split_across_pieces_is_one_line_end");
    // F7: a UTF-8 BOM at the start of the stream is not part of the first field name.
    drain_requests(tab);
    run_source(tab, "var bom = []; var e4 = new EventSource('/bom'); e4.onmessage = function (e) { bom.push(e.data); };");
    uint32_t eighth = take_one(tab, method, url, headers, &flags);
    js_tab_net_chunk(tab, serial, eighth, 200, url, strlen(url), stream_headers, strlen(stream_headers), "\xEF\xBB\xBF" "data: y\n\n", 12);
    EXPECT(tab, "e4.close(); bom.join('|')", "y", "event_source_bom_skipped");
    js_tab_destroy(tab);
}

// #93: reflected attributes live on the interface the HTML standard gives them, not on every
// element. YouTube's ES5 build assigns S.prototype.async = function () {...} on a class whose
// prototype inherits HTMLElement.prototype; an inherited accessor turns that assignment into a
// setter call on a non-node ("TypeError: not a DOM node") and the app script stops there.
static void test_reflected_per_interface(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://www.youtube.example/");
    // #93: a deep clone of a <template> copies its contents (HTML's cloning steps). YouTube's
    // Polymer stamps clones of templates; with empty contents the stamped nodes did not match the
    // template's recorded node paths ("cannot set property '__dataHost' of undefined").
    EXPECT(tab, "var t = document.createElement('template'); t.innerHTML = '<p>x</p><template><b>in</b></template>';"
                " var deep = t.cloneNode(true); var shallow = t.cloneNode(false); var imported = document.importNode(t, true);"
                " document.body.appendChild(t); var attached = t.cloneNode(true);"
                " [deep.content.childNodes.length, shallow.content.childNodes.length, imported.content.childNodes.length,"
                "  attached.content.childNodes.length, deep.content.lastChild.content.firstChild.textContent, t.content.childNodes.length,"
                "  deep.content.firstChild !== t.content.firstChild].join()",
           "2,0,2,2,in,2,true", "template_deep_clone_copies_contents");
    // #93: style is [PutForwards=cssText]. YouTube's yt-icon observes its style attribute and
    // assigns the value back to the property in strict code; without a setter that threw.
    EXPECT(tab, "(function () { 'use strict'; var d = document.createElement('div'); d.style = 'color: red; margin-left: 2px';"
                " return [d.style.color, d.style.marginLeft, d.getAttribute('style').indexOf('color') >= 0].join(); })()",
           "red,2px,true", "style_put_forwards_css_text");
    EXPECT(tab, "function S() {} S.prototype = Object.create(HTMLElement.prototype);"
                " S.prototype.async = function () { return 'own'; }; S.prototype.open = function () { return 'opened'; };"
                " S.prototype.size = 3; S.prototype.start = 4;"
                " [S.prototype.async(), S.prototype.open(), S.prototype.size, S.prototype.start].join()",
           "own,opened,3,4", "custom_prototype_takes_reflected_names");
    EXPECT(tab, "var div = document.createElement('div');"
                " ['async', 'src', 'href', 'open', 'size', 'start', 'width', 'content'].filter(function (name) { return name in div; }).join()",
           "", "div_has_no_per_interface_attributes");
    EXPECT(tab, "[HTMLScriptElement.prototype.hasOwnProperty('async'), HTMLImageElement.prototype.hasOwnProperty('src'),"
                " HTMLAnchorElement.prototype.hasOwnProperty('href'), HTMLDetailsElement.prototype.hasOwnProperty('open'),"
                " HTMLElement.prototype.hasOwnProperty('title'), HTMLElement.prototype.hasOwnProperty('hidden'),"
                " Element.prototype.hasOwnProperty('slot'), HTMLElement.prototype.hasOwnProperty('src')].join()",
           "true,true,true,true,true,true,true,false", "reflected_on_their_interfaces");
    EXPECT(tab, "var s = document.createElement('script'); s.async = false; var t = document.createElement('td'); t.colSpan = 2;"
                " var o = document.createElement('ol'); o.start = 5; var d = document.createElement('dialog'); d.open = true;"
                " [s.async, t.getAttribute('colspan'), o.getAttribute('start'), d.hasAttribute('open'), 'colSpan' in document.createElement('th')].join()",
           "false,2,5,true,true", "per_interface_reflection_works");
    js_tab_destroy(tab);
}

// #54 (2): label.control / label.form (Kagi's settings dropdowns set d.control.onclick) and
// ARIA reflection (the same code sets dropdown.ariaExpanded).
static void test_label_control_and_aria(JsProcess *process)
{
    JsTab *tab = open(process,
                      "<form id=f><div class=dropdown><label for=t>Theme</label><input id=t type=checkbox></div>"
                      "<div class=dropdown><label>Lang <span><select id=s></select></span></label></div>"
                      "<label for=nope>x</label><label for=d>y</label><div id=d></div></form>",
                      "https://kagi.example/settings");
    EXPECT(tab, "var labels = document.querySelectorAll('.dropdown > label');"
                " labels.forEach(function (d) { d.control.onclick = function () {}; });"
                " [labels[0].control.id, labels[1].control.id, labels[0].form.id, document.querySelectorAll('label')[2].control,"
                "  document.querySelectorAll('label')[3].control, typeof Object.getOwnPropertyDescriptor(HTMLLabelElement.prototype, 'control').get].join()",
           "t,s,f,,,function", "label_control_and_form");
    EXPECT(tab, "var dd = document.querySelector('.dropdown'); var before = dd.ariaExpanded; dd.ariaExpanded = 'true';"
                " var attribute = dd.getAttribute('aria-expanded'); dd.ariaExpanded = null;"
                " [String(before), attribute, dd.hasAttribute('aria-expanded'), (dd.setAttribute('aria-label', 'Menu'), dd.ariaLabel),"
                "  'ariaHidden' in dd, 'ariaValueNow' in document.body].join()",
           "null,true,false,Menu,true,true", "aria_reflection");
    js_tab_destroy(tab);
}

// #54 (3): structuredClone (Google's homepage calls it in an inserted classic script).
static void test_structured_clone(JsProcess *process)
{
    JsTab *tab = open(process, "<p id=p>x</p>", "https://www.google.example/");
    EXPECT(tab, "var source = { n: 1, s: 'two', nested: { list: [1, { deep: true }], when: new Date(86400000) }, re: /a+b/gi,"
                " map: new Map([[1, 'one'], ['k', { v: 2 }]]), set: new Set(['a', 'b']), bytes: new Uint8Array([1, 2, 3]),"
                " big: 10n, nothing: null, missing: undefined, error: new RangeError('too far') };"
                " source.self = source; source.nested.back = source.nested;"
                " var copy = structuredClone(source);"
                " [copy !== source, copy.n, copy.s, copy.nested.list[1].deep, copy.nested.when instanceof Date, copy.nested.when.getTime(),"
                "  copy.re instanceof RegExp, copy.re.source, copy.re.flags, copy.map.get('k').v, copy.map.get('k') !== source.map.get('k'),"
                "  copy.set.has('b'), copy.bytes instanceof Uint8Array, copy.bytes.join('-'), copy.bytes.buffer !== source.bytes.buffer,"
                "  typeof copy.big, copy.nothing, 'missing' in copy, copy.error instanceof RangeError, copy.error.message,"
                "  copy.self === copy, copy.nested.back === copy.nested].join()",
           "true,1,two,true,true,86400000,true,a+b,gi,2,true,true,true,1-2-3,true,bigint,,true,true,too far,true,true",
           "structured_clone_values_and_cycles");
    EXPECT(tab, "var failures = [];"
                " [function () {}, document.getElementById('p'), Symbol('s'), { f: function () {} }].forEach(function (value) {"
                "   try { structuredClone(value); failures.push('cloned'); } catch (e) { failures.push(e instanceof DOMException ? e.name : String(e)); } });"
                " failures.join()",
           "DataCloneError,DataCloneError,DataCloneError,DataCloneError", "structured_clone_data_clone_errors");
    // Bug hunt m17. F1: the memory of what was cloned is keyed by object address; a getter
    // that drops an already-cloned object and makes a new one could get the dead one's clone.
    EXPECT(tab, "var src = { a: { tag: 'A' } };"
                " Object.defineProperty(src, 'b', { enumerable: true, get: function () { delete src.a; return { tag: 'B' }; } });"
                " var out = structuredClone(src); out.a.tag + ',' + out.b.tag + ',' + (out.a === out.b)",
           "A,B,false", "structured_clone_identity_survives_getter_frees");
    // F2: any ordinary object clones as an Object (its prototype is not consulted); boxed
    // primitives stay boxed.
    EXPECT(tab, "class A { constructor() { this.x = 1; } }; var c = structuredClone(new A());"
                " [Object.getPrototypeOf(c) === Object.prototype, c.x].join()", "true,1", "structured_clone_class_instance_as_plain");
    // ...but the interfaces the prelude implements in JS are platform objects (WPT url/historical).
    EXPECT(tab, "var r = []; [function () { return new URL('https://a.example/'); }, function () { return new URLSearchParams('a=1'); },"
                " function () { return new Headers(); }, function () { return new Blob(['x']); }, function () { return new Event('x'); },"
                " function () { return navigator; }].forEach(function (make) {"
                "   try { structuredClone(make()); r.push('cloned'); } catch (e) { r.push(e.name); } }); r.join()",
           "DataCloneError,DataCloneError,DataCloneError,DataCloneError,DataCloneError,DataCloneError", "structured_clone_prelude_interfaces_refused");
    EXPECT(tab, "var o = structuredClone(Object.create({ inherited: 1 }, { own: { value: 2, enumerable: true } })); [o.own, 'inherited' in o].join()",
           "2,false", "structured_clone_object_create_as_plain");
    EXPECT(tab, "var b = structuredClone(new Number(5)); [b instanceof Number, +b].join()", "true,5", "structured_clone_boxed_number");
    EXPECT(tab, "var s = structuredClone(new String('ab')); [typeof s, s instanceof String, s + '', s.length].join()", "object,true,ab,2",
           "structured_clone_boxed_string");
    // F3: an array keeps its length (holes, new Array(n)).
    EXPECT(tab, "[structuredClone(new Array(3)).length, structuredClone([1,,]).length].join()", "3,2", "structured_clone_array_length");
    // F4: a detached ArrayBuffer is a DataCloneError, not an empty buffer with an exception left pending.
    EXPECT(tab, "var ab = new ArrayBuffer(8); ab.transfer(); var r; try { r = 'cloned'; structuredClone(ab); } catch (e) { r = e.name; } r",
           "DataCloneError", "structured_clone_detached_buffer");
    // F19: the walk reads and rebuilds through the realm's own intrinsics, not the page's globals.
    EXPECT(tab, "var f = Array.from; Array.from = function () { return []; };"
                " var m = structuredClone(new Map([[1, 'a']])); Array.from = f; m.size", "1", "structured_clone_map_ignores_page_array_from");
    EXPECT(tab, "var v = Date.prototype.valueOf; Date.prototype.valueOf = function () { return 0; };"
                " var d = structuredClone(new Date(5)); Date.prototype.valueOf = v; d.getTime()", "5", "structured_clone_date_ignores_value_of");
    EXPECT(tab, "var M = Map; Map = function () { this.x = 1; }; var r; try { r = structuredClone(new M([[1, 2]])); r = (r instanceof M) + ':' + r.size; }"
                " catch (e) { r = String(e); } Map = M; r", "true:1", "structured_clone_map_ignores_page_map_global");
    EXPECT(tab, "var e = TypeError; TypeError = function () { this.fake = 1; }; var r = structuredClone(new e('m')); TypeError = e;"
                " [r instanceof e, r.message].join()", "true,m", "structured_clone_error_ignores_page_constructor");
    js_tab_destroy(tab);
}

// #40 (4): fetch / XMLHttpRequest through the shell's network stack (here: the test).
static void test_fetch_and_xhr(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://www.example.com/page");
    char method[1024];
    char url[1024];
    char headers[1024];
    int credentials = 0;
    run_source(tab, "var log = []; fetch('/api?q=1', { headers: { 'X-A': 'b' } }).then(function (r) { log.push(r.status, r.ok, r.headers.get('content-type'));"
                      " return r.json(); }).then(function (data) { log.push(data.answer); });");
    uint32_t id = take_one(tab, method, url, headers, &credentials);
    check(id != 0 && strcmp(method, "GET") == 0 && strcmp(url, "https://www.example.com/api?q=1") == 0 && strstr(headers, "x-a: b") != NULL && credentials,
          "fetch_queued_same_origin_with_cookies", url);
    const char *body = "{\"answer\": 42}";
    const char *response_headers = "content-type: application/json\n";
    js_tab_net_done(tab, js_tab_page_serial(tab), id, 200, url, strlen(url), response_headers, strlen(response_headers), body, strlen(body), NULL, 0);
    EXPECT(tab, "log.join()", "200,true,application/json,42", "fetch_resolves_json");
    // Cross-origin: an Origin header, no cookies by default, and the answer must allow us.
    run_source(tab, "var cors = []; fetch('https://api.other.test/x').then(function () { cors.push('read'); }, function (e) { cors.push(e.name); });"
                      " fetch('https://api.other.test/y').then(function (r) { return r.text(); }).then(function (t) { cors.push(t); });");
    size_t length;
    char *packed = js_tab_take_net_requests(tab, &length);
    uint32_t count = 0;
    if (packed)
        memcpy(&count, packed, 4);
    check(packed && count == 2 && memmem(packed, length, "origin: https://www.example.com", 31) != NULL, "cross_origin_sends_origin", NULL);
    uint32_t first_id = 0;
    if (packed)
        memcpy(&first_id, packed + 4, 4);
    free(packed);
    js_tab_net_done(tab, js_tab_page_serial(tab), first_id, 200, "https://api.other.test/x", 24, "", 0, "secret", 6, NULL, 0);
    const char *allow = "access-control-allow-origin: *\n";
    js_tab_net_done(tab, js_tab_page_serial(tab), first_id + 1, 200, "https://api.other.test/y", 24, allow, strlen(allow), "public", 6, NULL, 0);
    EXPECT(tab, "cors.join()", "TypeError,public", "cors_blocks_unless_allowed");
    // The refusal queued a note for the network log (#112); the next take_one wants one request.
    drain_requests(tab);
    // XMLHttpRequest (wikipedia's portal: index-43aa8c7b47.js 1:16206).
    run_source(tab, "var states = []; var x = new XMLHttpRequest(); x.onreadystatechange = function () { states.push(x.readyState); };"
                      " x.onload = function () { states.push(x.status + ':' + x.responseText + ':' + x.getResponseHeader('X-Count')); };"
                      " x.open('POST', 'data.json'); x.setRequestHeader('Content-Type', 'application/json'); x.send('{}');");
    id = take_one(tab, method, url, headers, &credentials);
    check(id != 0 && strcmp(method, "POST") == 0 && strstr(headers, "content-type: application/json") != NULL, "xhr_queued", headers);
    js_tab_net_done(tab, js_tab_page_serial(tab), id, 201, url, strlen(url), "x-count: 3\n", 11, "ok", 2, NULL, 0);
    EXPECT(tab, "states.join()", "1,2,3,4,201:ok:3", "xhr_states_and_load");
    // Abort and network failure.
    run_source(tab, "var outcomes = []; var c = new AbortController(); fetch('/slow', { signal: c.signal }).catch(function (e) { outcomes.push(e.name); });"
                      " c.abort(); fetch('/down').catch(function (e) { outcomes.push(e.message); });");
    // The aborted one was queued too, and its cancel after it (#75: fetch is a streamed
    // request, and an abort stops the stream).
    packed = js_tab_take_net_requests(tab, &length);
    uint32_t down_id = request_id_for(packed, length, "/down");
    free(packed);
    js_tab_net_done(tab, js_tab_page_serial(tab), down_id, 0, "", 0, "", 0, "", 0, "timeout", 7);
    EXPECT(tab, "outcomes.join()", "AbortError,Failed to fetch: timeout", "fetch_abort_and_failure");
    // An answer for a page that is gone is dropped.
    uint32_t old_serial = js_tab_page_serial(tab);
    js_tab_navigate(tab, html_parse("", 0), "https://www.example.com/next");
    js_tab_net_done(tab, old_serial, 1, 200, "", 0, "", 0, "", 0, NULL, 0);
    check(1, "stale_answer_ignored", NULL);
    js_tab_destroy(tab);
}

// #40 (4) for m.youtube.com: Intl (QuickJS-ng has none) and navigation timing with the
// shell's real request times.
static void test_intl_and_timing(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    int64_t now = js_wall_clock_ms();
    js_tab_set_navigation_timing(tab, now - 900, now - 400, now - 300);
    js_tab_navigate(tab, html_parse("<p>x</p>", 8), "https://m.youtube.com/watch?v=x");
    EXPECT(tab, "var t = performance.timing; var n = performance.getEntriesByType('navigation')[0];"
                "[t.navigationStart === t.fetchStart, t.responseStart - t.fetchStart, t.responseEnd - t.responseStart, n.entryType, n.name,"
                " n.responseStart - n.fetchStart, n.type, performance.getEntriesByType('resource').length].join()",
           "true,500,100,navigation,https://m.youtube.com/watch?v=x,500,navigate,0", "navigation_timing_from_shell");
    EXPECT(tab, "[typeof Intl, new Intl.NumberFormat('en-US').format(1234567.891), new Intl.NumberFormat('tr-TR').format(1234.5),"
                " new Intl.NumberFormat('en-US', { style: 'percent' }).format(0.25), new Intl.NumberFormat('en-US', { minimumFractionDigits: 2 }).format(3),"
                " new Intl.DateTimeFormat('en-US', { timeZone: 'UTC' }).format(new Date(Date.UTC(2026, 9, 19))),"
                " new Intl.PluralRules('en-US').select(1), new Intl.PluralRules('en-US').select(2), new Intl.Collator('en').compare('a', 'b'),"
                " new Intl.Locale('tr-TR').language, Intl.DateTimeFormat().resolvedOptions().locale.length > 0,"
                " (1234.5).toLocaleString('en-US')].join('|')",
           "object|1,234,567.891|1.234,5|25%|3.00|10/19/2026|one|other|-1|tr|true|1,234.5", "intl_minimal");
    js_tab_destroy(tab);
}

// #117: Turnstile's widget calls Intl.DisplayNames, Intl.ListFormat and
// RelativeTimeFormat.prototype.resolvedOptions (all ECMA-402); with
// them missing its own `typeof x !== "function"` assertions threw a message-less TypeError.
// The answers below are what ECMA-402 requires of an implementation whose only data is
// English: DisplayNames has no names, so of() returns the canonical code (fallback "code")
// or undefined (fallback "none").
// crypto.subtle (#148): Cloudflare's challenge widget calls crypto.subtle.digest('SHA-256', ...)
// and found no subtle at all. Vectors: FIPS 180-4's "abc" examples, RFC 4231 test case 2, the
// GCM spec's test case 4, and a P-256 ECDH pair whose answers came from OpenSSL 3.5.
static void settle(JsTab *tab)
{
    for (int round = 0; round < 4; round++)
        js_tab_run_timers(tab);
}

static void test_web_crypto(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://challenges.example/");
    run_source(tab, "var hex = function (buffer) { return Array.prototype.map.call(new Uint8Array(buffer), function (b) { return (b < 16 ? '0' : '') + b.toString(16); }).join(''); };"
                    " var bytes = function (text) { return new TextEncoder().encode(text); };"
                    " var fromHex = function (text) { var out = new Uint8Array(text.length / 2); for (var i = 0; i < out.length; i++) out[i] = parseInt(text.substr(2 * i, 2), 16); return out; };"
                    " var got = {}; var keep = function (name) { return function (value) { got[name] = value; }; };"
                    " var fail = function (name) { return function (error) { got[name] = 'rejected ' + error.name; }; };");
    EXPECT(tab, "[crypto instanceof Crypto, Object.prototype.toString.call(crypto.subtle), crypto.subtle === crypto.subtle,"
                " 'subtle' in Crypto.prototype, typeof SubtleCrypto, typeof CryptoKey, crypto.getRandomValues(new Uint8Array(4)).length,"
                " typeof crypto.randomUUID(), Object.getOwnPropertyNames(crypto).length].join()",
           "true,[object SubtleCrypto],true,true,function,function,4,string,0", "webcrypto_interfaces");
    EXPECT(tab, "(function () { try { new SubtleCrypto(); return 'no throw'; } catch (e) { return e.name; } })()", "TypeError", "webcrypto_subtle_illegal_constructor");
    run_source(tab, "var early = 'pending'; crypto.subtle.digest('SHA-256', bytes('abc')).then(function () { early = 'settled'; });"
                    " Promise.resolve().then(function () { got.afterMicrotasks = early; });"
                    " ['SHA-1', 'sha-256', { name: 'SHA-384' }, 'SHA-512'].forEach(function (name, index) {"
                    "   crypto.subtle.digest(name, bytes('abc')).then(function (b) { got['d' + index] = hex(b); }); });"
                    " crypto.subtle.digest('SHA-256', bytes('abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq').buffer).then(function (b) { got.twoBlocks = hex(b); });"
                    " crypto.subtle.digest('SHA-256', new DataView(bytes('xabcx').buffer, 1, 3)).then(function (b) { got.view = hex(b); });"
                    " crypto.subtle.digest('MD5', bytes('abc')).then(keep('md5'), fail('md5'));"
                    " crypto.subtle.digest({}, bytes('abc')).then(keep('noName'), fail('noName'));"
                    " crypto.subtle.digest('SHA-256', 'abc').then(keep('string'), fail('string'));");
    EXPECT(tab, "early", "pending", "webcrypto_digest_not_synchronous");
    settle(tab);
    EXPECT(tab, "got.afterMicrotasks + ' ' + early", "pending settled", "webcrypto_digest_settles_from_a_task");
    EXPECT(tab, "[got.d0, got.d1, got.d2, got.d3].join(' ')",
           "a9993e364706816aba3e25717850c26c9cd0d89d ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad "
           "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7 "
           "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
           "webcrypto_digest_abc_vectors");
    EXPECT(tab, "got.twoBlocks + ' ' + got.view", "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1 "
                                                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "webcrypto_digest_two_blocks_and_view");
    EXPECT(tab, "[got.md5, got.noName, got.string].join()", "rejected NotSupportedError,rejected TypeError,rejected TypeError", "webcrypto_digest_errors_reject");
    // HMAC: RFC 4231 test case 2, raw and jwk, sign and verify; usages and extractability.
    run_source(tab, "crypto.subtle.importKey('raw', bytes('Jefe'), { name: 'HMAC', hash: 'SHA-256' }, true, ['sign', 'verify']).then(function (key) {"
                    "   got.hmacKey = [key.type, key.extractable, key.algorithm.name, key.algorithm.hash.name, key.algorithm.length, key.usages.join('+'),"
                    "                  Object.prototype.toString.call(key), key.algorithm === key.algorithm].join();"
                    "   return crypto.subtle.sign('HMAC', key, bytes('what do ya want for nothing?')).then(function (signature) {"
                    "     got.hmac = hex(signature);"
                    "     return Promise.all([crypto.subtle.verify('HMAC', key, signature, bytes('what do ya want for nothing?')),"
                    "                         crypto.subtle.verify('HMAC', key, signature, bytes('what do ya want for nothing!')),"
                    "                         crypto.subtle.exportKey('jwk', key)]); }).then(function (all) { got.verify = all[0] + ',' + all[1]; got.jwk = JSON.stringify(all[2]); }); });"
                    " crypto.subtle.importKey('jwk', { kty: 'oct', k: 'SmVmZQ', alg: 'HS512' }, { name: 'HMAC', hash: 'SHA-512' }, false, ['sign']).then(function (key) {"
                    "   return crypto.subtle.sign({ name: 'hmac' }, key, bytes('what do ya want for nothing?')); }).then(function (s) { got.hmac512 = hex(s); });"
                    " crypto.subtle.importKey('raw', bytes('Jefe'), { name: 'HMAC', hash: 'SHA-256' }, false, []).then(keep('noUsages'), fail('noUsages'));"
                    " crypto.subtle.importKey('raw', bytes('Jefe'), { name: 'HMAC', hash: 'SHA-256' }, false, ['encrypt']).then(keep('badUsage'), fail('badUsage'));"
                    " crypto.subtle.importKey('raw', bytes('Jefe'), { name: 'HMAC', hash: 'SHA-256' }, false, ['verify']).then(function (key) {"
                    "   return Promise.all([crypto.subtle.sign('HMAC', key, bytes('x')).then(keep('wrongUsage'), fail('wrongUsage')),"
                    "                       crypto.subtle.exportKey('raw', key).then(keep('notExtractable'), fail('notExtractable'))]); });"
                    " crypto.subtle.generateKey({ name: 'HMAC', hash: 'SHA-384' }, true, ['sign']).then(function (key) {"
                    "   return crypto.subtle.exportKey('raw', key).then(function (raw) { got.generatedHmac = key.algorithm.length + ':' + raw.byteLength; }); });");
    settle(tab);
    EXPECT(tab, "got.hmacKey", "secret,true,HMAC,SHA-256,32,sign+verify,[object CryptoKey],true", "webcrypto_hmac_key_attributes");
    EXPECT(tab, "got.hmac", "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", "webcrypto_hmac_sha256_rfc4231");
    EXPECT(tab, "got.hmac512", "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea2505549758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737",
           "webcrypto_hmac_sha512_from_jwk");
    EXPECT(tab, "got.verify", "true,false", "webcrypto_hmac_verify");
    EXPECT(tab, "got.jwk", "{\"kty\":\"oct\",\"k\":\"SmVmZQ\",\"alg\":\"HS256\",\"key_ops\":[\"sign\",\"verify\"],\"ext\":true}", "webcrypto_hmac_export_jwk");
    EXPECT(tab, "[got.noUsages, got.badUsage, got.wrongUsage, got.notExtractable].join()",
           "rejected SyntaxError,rejected SyntaxError,rejected InvalidAccessError,rejected InvalidAccessError", "webcrypto_key_usage_errors");
    EXPECT(tab, "got.generatedHmac", "1024:128", "webcrypto_hmac_generate_default_length");
    // AES-GCM: the GCM spec's test case 4 (AES-128, 12-byte IV, 20 bytes of additional data).
    run_source(tab, "var gcm = { name: 'AES-GCM', iv: fromHex('cafebabefacedbaddecaf888'), additionalData: fromHex('feedfacedeadbeeffeedfacedeadbeefabaddad2') };"
                    " crypto.subtle.importKey('raw', fromHex('feffe9928665731c6d6a8f9467308308'), 'AES-GCM', false, ['encrypt', 'decrypt']).then(function (key) {"
                    "   got.aesKey = key.algorithm.name + ':' + key.algorithm.length;"
                    "   return crypto.subtle.encrypt(gcm, key, fromHex('d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39')).then(function (sealed) {"
                    "     got.gcm = hex(sealed);"
                    "     var tampered = new Uint8Array(sealed.slice(0)); tampered[0] ^= 1;"
                    "     return Promise.all([crypto.subtle.decrypt(gcm, key, sealed).then(function (plain) { got.opened = hex(plain); }),"
                    "                         crypto.subtle.decrypt(gcm, key, tampered).then(keep('tampered'), fail('tampered')),"
                    "                         crypto.subtle.encrypt({ name: 'AES-GCM', iv: gcm.iv, tagLength: 100 }, key, bytes('x')).then(keep('badTag'), fail('badTag')),"
                    "                         crypto.subtle.encrypt({ name: 'AES-GCM', iv: gcm.iv, tagLength: 96 }, key, bytes('')).then(function (s) { got.shortTag = s.byteLength; })]); }); });"
                    " crypto.subtle.importKey('raw', new Uint8Array(15), 'AES-GCM', false, ['encrypt']).then(keep('aesLength'), fail('aesLength'));"
                    " crypto.subtle.generateKey({ name: 'AES-GCM', length: 256 }, true, ['encrypt', 'decrypt']).then(function (key) {"
                    "   return crypto.subtle.encrypt({ name: 'AES-GCM', iv: new Uint8Array(12) }, key, bytes('round trip')).then(function (s) {"
                    "     return crypto.subtle.decrypt({ name: 'AES-GCM', iv: new Uint8Array(12) }, key, s); }).then(function (p) { got.aesRoundTrip = new TextDecoder().decode(p); }); });");
    settle(tab);
    EXPECT(tab, "got.aesKey", "AES-GCM:128", "webcrypto_aes_key_attributes");
    EXPECT(tab, "got.gcm", "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091"
                           "5bc94fbc3221a5db94fae95ae7121a47", "webcrypto_aes_gcm_spec_test_case_4");
    EXPECT(tab, "got.opened", "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39",
           "webcrypto_aes_gcm_decrypts");
    EXPECT(tab, "[got.tampered, got.badTag, got.shortTag, got.aesLength, got.aesRoundTrip].join()",
           "rejected OperationError,rejected OperationError,12,rejected DataError,round trip", "webcrypto_aes_gcm_errors_and_round_trip");
    // ECDH on P-256: a fixed private key (jwk) with OpenSSL's answer, and two generated pairs agreeing.
    run_source(tab, "var curve = { name: 'ECDH', namedCurve: 'P-256' };"
                    " Promise.all([crypto.subtle.importKey('jwk', { kty: 'EC', crv: 'P-256', d: 'yI8B9RDZrD9wopLaojFt5UTpqriv6EBJxiqcV4YtFDM',"
                    "                x: '2tC2U5QiHPmwUeH-yleH0Jjf5jf8kLnvlF0MN3JYEYA', y: 'UnGgRhzbglLWHxxFb6PlmrH0WzOsz19YOJ4Fd7iZC7M' }, curve, true, ['deriveBits']),"
                    "              crypto.subtle.importKey('raw', fromHex('040217e617f0b6443928278f96999e69a23a4f2c152bdf6d6cdf66e5b80282d4ed194a7debcb97712d2dda3ca85aa8765a56f45fc758599652f2897c65306e5794'), curve, true, [])])"
                    " .then(function (keys) { got.ecTypes = keys[0].type + ',' + keys[1].type + ',' + keys[0].algorithm.namedCurve;"
                    "   return Promise.all([crypto.subtle.deriveBits({ name: 'ECDH', public: keys[1] }, keys[0], 256),"
                    "                       crypto.subtle.deriveBits({ name: 'ECDH', public: keys[1] }, keys[0], 12),"
                    "                       crypto.subtle.exportKey('spki', keys[1]), crypto.subtle.exportKey('jwk', keys[0])]); })"
                    " .then(function (all) { got.ecdh = hex(all[0]); got.ecdh12 = hex(all[1]); got.spki = hex(all[2]).slice(0, 52) + ':' + all[2].byteLength; got.ecJwk = all[3].x + ',' + all[3].d.length; }, fail('ecdh'));"
                    " Promise.all([crypto.subtle.generateKey(curve, false, ['deriveBits', 'deriveKey']), crypto.subtle.generateKey(curve, false, ['deriveBits'])])"
                    " .then(function (pairs) { got.pairUsages = pairs[0].publicKey.usages.length + ':' + pairs[0].privateKey.usages.join('+') + ':' + pairs[0].publicKey.extractable;"
                    "   return Promise.all([crypto.subtle.deriveBits({ name: 'ECDH', public: pairs[1].publicKey }, pairs[0].privateKey, 256),"
                    "                       crypto.subtle.deriveBits({ name: 'ECDH', public: pairs[0].publicKey }, pairs[1].privateKey, 256),"
                    "                       crypto.subtle.deriveKey({ name: 'ECDH', public: pairs[1].publicKey }, pairs[0].privateKey, { name: 'AES-GCM', length: 128 }, true, ['encrypt']),"
                    "                       crypto.subtle.exportKey('raw', pairs[0].publicKey)]); })"
                    " .then(function (all) { got.agree = hex(all[0]) === hex(all[1]) && all[0].byteLength === 32;"
                    "   got.derivedKey = all[2].algorithm.name + ':' + all[2].algorithm.length; got.rawPublic = all[3].byteLength;"
                    "   return crypto.subtle.exportKey('raw', all[2]).then(function (raw) { got.derivedMatches = hex(raw) === hex(all[0]).slice(0, 32); }); }, fail('pairs'));"
                    " crypto.subtle.importKey('raw', fromHex('04' + '00'.repeat(64)), curve, true, []).then(keep('offCurve'), fail('offCurve'));"
                    " crypto.subtle.generateKey({ name: 'ECDH', namedCurve: 'P-521' }, true, ['deriveBits']).then(keep('p521'), fail('p521'));");
    settle(tab);
    EXPECT(tab, "got.ecTypes", "private,public,P-256", "webcrypto_ecdh_import");
    EXPECT(tab, "got.ecdh + ' ' + got.ecdh12", "ffe62ef718ad3c7df30f62028fd5896ec48eecbf724f04ff786dd3fb8738a3f5 ffe0", "webcrypto_ecdh_matches_openssl");
    EXPECT(tab, "got.spki + ' ' + got.ecJwk", "3059301306072a8648ce3d020106082a8648ce3d030107034200:91 2tC2U5QiHPmwUeH-yleH0Jjf5jf8kLnvlF0MN3JYEYA,43",
           "webcrypto_ecdh_export_spki_jwk");
    EXPECT(tab, "[got.pairUsages, got.agree, got.derivedKey, got.rawPublic, got.derivedMatches].join()", "0:deriveKey+deriveBits:true,true,AES-GCM:128,65,true",
           "webcrypto_ecdh_generated_pairs_agree");
    EXPECT(tab, "got.offCurve + ',' + got.p521", "rejected DataError,rejected NotSupportedError", "webcrypto_ecdh_refuses_bad_points_and_curves");
    // [SecureContext]: an http page that is not loopback has no subtle; loopback is potentially trustworthy.
    JsTab *insecure = open(process, "<p>x</p>", "http://plain.example/");
    EXPECT(insecure, "[isSecureContext, typeof crypto.subtle, typeof crypto.getRandomValues].join()", "false,undefined,function", "webcrypto_subtle_needs_secure_context");
    JsTab *loopback = open(process, "<p>x</p>", "http://127.0.0.1:8080/");
    EXPECT(loopback, "[isSecureContext, typeof crypto.subtle].join()", "true,object", "secure_context_loopback_is_trustworthy");
    js_tab_destroy(loopback);
    js_tab_destroy(insecure);
    js_tab_destroy(tab);
}

// #148: what Cloudflare's challenge scripts read that was missing (out/c148 failed-read logs):
// navigator.plugins/mimeTypes (HTML, NavigatorPlugins: empty without an inline PDF viewer),
// Node.baseURI (DOM: the document base URL, <base href> included), and nonce (HTML,
// HTMLOrSVGElement: an internal slot the content attribute sets and the IDL attribute reads).
static void test_challenge_reads(JsProcess *process)
{
    JsTab *tab = open(process, "<head><base href='/base/dir/'></head><p id=p>x</p><script id=s nonce=abc123></script>", "https://challenges.example/page?q=1");
    EXPECT(tab, "[navigator.plugins.length, navigator.mimeTypes.length, Object.prototype.toString.call(navigator.plugins),"
                " Object.prototype.toString.call(navigator.mimeTypes), navigator.plugins.item(0), navigator.plugins.namedItem('PDF Viewer'),"
                " navigator.mimeTypes.item(0), typeof navigator.plugins.refresh, navigator.plugins === navigator.plugins,"
                " typeof PluginArray, typeof MimeTypeArray, navigator.pdfViewerEnabled].join()",
           "0,0,[object PluginArray],[object MimeTypeArray],,,,function,true,function,function,false", "navigator_plugins_empty_without_pdf_viewer");
    EXPECT(tab, "[document.baseURI, document.getElementById('p').baseURI, document.createTextNode('t').baseURI, 'baseURI' in Node.prototype].join()",
           "https://challenges.example/base/dir/,https://challenges.example/base/dir/,https://challenges.example/base/dir/,true", "node_base_uri_follows_base_element");
    EXPECT(tab, "var s = document.getElementById('s'); var before = s.nonce; s.nonce = 'xyz';"
                " [before, s.nonce, s.getAttribute('nonce'), document.createElement('div').nonce === '', 'nonce' in HTMLElement.prototype].join()",
           "abc123,xyz,abc123,true,true", "nonce_slot_from_attribute");
    EXPECT(tab, "s.setAttribute('nonce', 'changed'); s.nonce", "changed", "nonce_follows_attribute_change");
    // Encoding standard: iso-8859-1, latin1, ascii and friends are labels of windows-1252, which
    // TextDecoder decodes (only "replacement" is refused). 0x80-0x9F are the 1252 table, not C1
    // controls; its five holes map to the C1 code point itself. #169: Turnstile's widget builds
    // a TextDecoder('iso-8859-1') and the RangeError ended its handler.
    EXPECT(tab, "[new TextDecoder('iso-8859-1').encoding, new TextDecoder(' Latin1 ').encoding, new TextDecoder('us-ascii').encoding,"
                " new TextDecoder('windows-1252').encoding].join()",
           "windows-1252,windows-1252,windows-1252,windows-1252", "text_decoder_windows_1252_labels");
    EXPECT(tab, "Array.from(new TextDecoder('iso-8859-1').decode(new Uint8Array([0x41, 0x80, 0x81, 0x9F, 0xA0, 0xE9, 0xFF])),"
                " function (c) { return c.charCodeAt(0).toString(16); }).join()",
           "41,20ac,81,178,a0,e9,ff", "text_decoder_windows_1252_decodes");
    EXPECT(tab, "try { new TextDecoder('replacement'); 'made' } catch (e) { e.name }", "RangeError", "text_decoder_replacement_label_refused");
    js_tab_destroy(tab);
    JsTab *plain = open(process, "<p id=p>x</p>", "https://challenges.example/a/b?c");
    EXPECT(plain, "document.baseURI + ' ' + document.getElementById('p').baseURI", "https://challenges.example/a/b?c https://challenges.example/a/b?c", "node_base_uri_is_document_url");
    js_tab_destroy(plain);
}

static void test_intl_display_names_list_format(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<p>x</p>", 8), "https://challenges.example/");
    EXPECT(tab, "var list = new Intl.ListFormat('en', { type: 'conjunction' });"
                "[typeof Intl.ListFormat, list.format(['a', 'b', 'c']), list.format(['a', 'b']), list.format(['a']), list.format([]),"
                " new Intl.ListFormat('en', { type: 'disjunction' }).format(['a', 'b', 'c']),"
                " new Intl.ListFormat('en', { type: 'unit', style: 'narrow' }).format(['a', 'b', 'c']),"
                " new Intl.ListFormat('en', { style: 'short' }).format(['a', 'b', 'c']),"
                " list.formatToParts(['a', 'b']).map(function (p) { return p.type + ':' + p.value; }).join(';'),"
                " list.resolvedOptions().type + '/' + list.resolvedOptions().style,"
                " (function () { try { Intl.ListFormat(); return 'no throw'; } catch (e) { return e.name; } })(),"
                " (function () { try { list.format(['a', 1]); return 'no throw'; } catch (e) { return e.name; } })(),"
                " (function () { try { new Intl.ListFormat('en', { type: 'x' }); return 'no throw'; } catch (e) { return e.name; } })(),"
                " Intl.ListFormat.supportedLocalesOf(['en']).join(), Object.prototype.toString.call(list)].join('|')",
           "function|a, b, and c|a and b|a||a, b, or c|a b c|a, b, & c|element:a;literal: and ;element:b|conjunction/long|TypeError|TypeError|RangeError|en|[object Intl.ListFormat]",
           "intl_list_format");
    EXPECT(tab, "var names = new Intl.DisplayNames('en', { type: 'region' });"
                "[typeof Intl.DisplayNames, names.of('tr'), new Intl.DisplayNames('en', { type: 'script' }).of('latn'),"
                " new Intl.DisplayNames('en', { type: 'language' }).of('EN-us'), new Intl.DisplayNames('en', { type: 'currency' }).of('usd'),"
                " String(new Intl.DisplayNames('en', { type: 'region', fallback: 'none' }).of('TR')),"
                " names.resolvedOptions().type + '/' + names.resolvedOptions().fallback + '/' + names.resolvedOptions().style,"
                " (function () { try { new Intl.DisplayNames('en'); return 'no throw'; } catch (e) { return e.name; } })(),"
                " (function () { try { names.of('x1'); return 'no throw'; } catch (e) { return e.name; } })(),"
                " (function () { try { Intl.DisplayNames('en', { type: 'region' }); return 'no throw'; } catch (e) { return e.name; } })(),"
                " Object.prototype.toString.call(names)].join('|')",
           "function|TR|Latn|en-US|USD|undefined|region/code/long|TypeError|RangeError|TypeError|[object Intl.DisplayNames]",
           "intl_display_names");
    EXPECT(tab, "var relative = new Intl.RelativeTimeFormat('en');var options = relative.resolvedOptions();"
                "[typeof Intl.RelativeTimeFormat.prototype.resolvedOptions, options.locale, options.style, options.numeric, options.numberingSystem,"
                " typeof Intl.RelativeTimeFormat.supportedLocalesOf, relative.format(-2, 'day'),"
                " relative.formatToParts(3, 'hours').map(function (p) { return p.type + ':' + p.value; }).join(';')].join('|')",
           "function|en|long|always|latn|function|2 days ago|literal:in ;integer:3;literal: hours",
           "intl_relative_time_resolved_options");
    js_tab_destroy(tab);
}

// #117: the Console Standard's namespace has dirxml ("Perform Logger("dirxml", data)"); the
// Turnstile widget calls it and asserted on a missing function. Logged like log.
static void test_console_dirxml(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse("<p>x</p>", 8), "https://challenges.example/");
    EXPECT(tab, "typeof console.dirxml", "function", "console_dirxml_defined");
    int threw = 0;
    free(evaluate(tab, "console.dirxml('dirxml line')", &threw));
    char *console = take_console(tab);
    check(!threw && strstr(console, "dirxml line") != NULL, "console_dirxml_logs", console);
    free(console);
    js_tab_destroy(tab);
}

// Speedometer 3.1 (milestone 8, reports/speedometer/gap-report.md G3 + G4): what the runner's
// PageElement helpers and the first errors of the TodoMVC workloads need, each named by the
// probe line that showed it.
// MessageChannel and window.postMessage (G5): React's scheduler (React x2, NewsSite-Next,
// Stockcharts) yields with a MessageChannel; Perf-Dashboard posts to its window. A message is
// a task: after the poster's script and its microtasks, in order, never synchronously.
static void test_messaging(JsProcess *process)
{
    JsTab *tab = open(process, "<p>m</p>", "https://example.com/page");
    EXPECT(tab, "var seen = []; var channel = new MessageChannel();"
                "channel.port1.onmessage = function (e) { seen.push('port1:' + e.data + ':' + (e instanceof MessageEvent) + ':' + (e.target === channel.port1)); };"
                "channel.port1.postMessage('lost?'); channel.port2.postMessage('a'); channel.port2.postMessage('b');"
                "var listened = new MessageChannel(); listened.port2.addEventListener('message', function (e) { seen.push('listener:' + e.data); });"
                "listened.port1.postMessage('waits for start');"
                "window.addEventListener('message', function (e) { seen.push('window:' + e.data.n + ':' + e.origin + ':' + (e.source === window)); });"
                "window.onmessage = function (e) { seen.push('onmessage:' + e.data.n); };"
                "window.postMessage({ n: 1 }, '*');"
                "Promise.resolve().then(function () { seen.push('micro'); }); seen.push('sync');"
                "[typeof MessagePort, channel.port1 instanceof MessagePort, typeof MessageEvent, new MessageEvent('message', { data: 3 }).data].join()",
           "function,true,function,3", "message_channel_globals");
    EXPECT(tab, "seen.join(' ')", "sync micro", "messages_not_synchronous");
    js_tab_run_timers(tab);
    js_tab_run_timers(tab);
    EXPECT(tab, "listened.port2.start(); seen.join(' ')", "sync micro port1:a:true:true port1:b:true:true window:1:https://example.com:true onmessage:1",
           "messages_delivered_as_tasks_in_order");
    js_tab_run_timers(tab);
    EXPECT(tab, "channel.port1.close(); channel.port2.postMessage('after close'); seen.slice(6).join(' ')", "listener:waits for start",
           "add_event_listener_needs_start");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.length", "7", "closed_port_drops_messages");
    js_tab_destroy(tab);
}

// #123 (#114's WhatsApp blocker): the prelude's own tasks must not go through the page's
// timers. A page may replace window.setTimeout (WhatsApp's replaceNativeTimer puts React's
// Scheduler behind it, and the Scheduler drives itself with a MessageChannel); if MessagePort
// delivery then calls the page's setTimeout, each waits for the other and nothing runs again.
// Every internal task is checked with the page's timers replaced by no-ops.
static void test_internal_tasks_ignore_page_timers(JsProcess *process)
{
    JsTab *tab = open(process, "<p id=p>text text</p>", "https://example.com/page");
    EXPECT(tab, "var seen = [];"
                "window.setTimeout = function () { seen.push('page setTimeout'); return 1; };"
                "window.setInterval = function () { return 1; }; window.clearTimeout = function () {}; window.clearInterval = function () {};"
                "window.queueMicrotask = function () {}; window.requestAnimationFrame = function () { return 1; };"
                "var channel = new MessageChannel(); channel.port1.onmessage = function (e) { seen.push('port:' + e.data); };"
                "channel.port2.postMessage('a');"
                "window.onmessage = function (e) { seen.push('window:' + e.data); }; window.postMessage('w', '*');"
                "var bad = document.createElement('script'); bad.setAttribute('src', ''); bad.onerror = function () { seen.push('script-error'); };"
                "document.body.appendChild(bad);"
                "window.onhashchange = function () { seen.push('hashchange'); }; location.hash = 'frag';"
                "new PerformanceObserver(function (list) { seen.push('perf:' + list.getEntries()[0].name); }).observe({ entryTypes: ['mark'] });"
                "performance.mark('m');"
                "var input = document.createElement('input'); input.value = 'abc'; document.body.appendChild(input);"
                "input.onselect = function () { seen.push('select'); }; input.select();"
                "var dialog = document.createElement('dialog'); document.body.appendChild(dialog); dialog.show();"
                "dialog.onclose = function () { seen.push('close'); }; dialog.close();"
                "document.onselectionchange = function () { seen.push('selectionchange'); }; getSelection().selectAllChildren(document.getElementById('p'));"
                "var worker = new Worker('blob:https://example.com/no-such-blob'); worker.onerror = function () { seen.push('worker-error'); };"
                "AbortSignal.timeout(0).onabort = function () { seen.push('signal-timeout'); };"
                "'set'",
           "set", "internal_tasks_page_timers_replaced");
    js_tab_run_timers(tab);
    js_tab_run_timers(tab);
    js_tab_run_timers(tab);
    static const char *const wanted[] = {"port:a", "window:w", "script-error", "hashchange", "perf:m", "select", "close", "selectionchange", "worker-error", "signal-timeout"};
    static const char *const names[] = {"message_port_without_page_timers", "window_post_message_without_page_timers",
                                        "inserted_script_error_without_page_timers", "hashchange_without_page_timers",
                                        "performance_observer_without_page_timers", "select_event_without_page_timers",
                                        "dialog_close_without_page_timers", "selectionchange_without_page_timers",
                                        "worker_error_without_page_timers", "abort_signal_timeout_without_page_timers"};
    for (size_t index = 0; index < sizeof wanted / sizeof wanted[0]; index++) {
        char source[160];
        snprintf(source, sizeof source, "seen.indexOf('%s') >= 0 ? 'yes' : seen.join(' ')", wanted[index]);
        EXPECT(tab, source, "yes", names[index]);
    }
    EXPECT(tab, "seen.indexOf('page setTimeout') >= 0 ? seen.join(' ') : 'untouched'", "untouched", "page_set_timeout_never_called_by_the_prelude");
    js_tab_destroy(tab);
    // The fixture from #114 (tests/fixtures/whatsapp/scheduler-deadlock.html): a scheduler on a
    // MessageChannel behind window.setTimeout.
    tab = open(process, "<p>w</p>", "https://example.com/wa");
    EXPECT(tab, "var channel = new MessageChannel(); var queue = []; var loopRunning = false;"
                "channel.port1.onmessage = function () { loopRunning = false; var tasks = queue; queue = []; for (var i = 0; i < tasks.length; i++) tasks[i](); };"
                "function scheduleTask(task) { queue.push(task); if (!loopRunning) { loopRunning = true; channel.port2.postMessage(null); } }"
                "window.setTimeout = function (callback) { var extra = Array.prototype.slice.call(arguments, 2); scheduleTask(function () { callback.apply(null, extra); }); return 1; };"
                "scheduleTask(function () { document.title = 'PASS'; }); 'scheduled'",
           "scheduled", "scheduler_on_message_channel_set_up");
    js_tab_run_timers(tab);
    js_tab_run_timers(tab);
    EXPECT(tab, "document.title", "PASS", "scheduler_deadlock_fixture_runs");
    js_tab_destroy(tab);
}

// Comment nodes (G6): Vue, Angular, Lit and Nuxt mark where a list or a conditional block
// goes with an empty comment and insert before it.
static void test_comments(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=d>a<!-- parsed -->b</div>", "https://example.com/");
    EXPECT(tab, "var c = document.createComment('anchor'); var d = document.getElementById('d');"
                "[c.nodeType, c.nodeName, c.data, c.nodeValue, c.textContent, c instanceof Comment, c instanceof Node, c instanceof Text,"
                " c.parentNode, d.childNodes.length, d.childNodes[1].nodeType, d.childNodes[1].data, d.textContent].join()",
           "8,#comment,anchor,anchor,anchor,true,true,false,,3,8, parsed ,ab", "comment_created_and_parsed");
    EXPECT(tab, "d.insertBefore(c, d.lastChild); var p = document.createElement('p'); p.textContent = 'x'; d.insertBefore(p, c);"
                "c.data = 'moved'; [d.innerHTML, d.textContent, d.cloneNode(true).innerHTML === d.innerHTML, c.previousSibling === p,"
                " d.children.length, d.firstChild.nextSibling.nodeType].join()",
           "a<!-- parsed --><p>x</p><!--moved-->b,axb,true,true,1,8", "comment_in_tree_serialized_skipped_by_text_content");
    EXPECT(tab, "c.remove(); var t = document.createTreeWalker ? 'tw' : 'no'; [d.innerHTML, typeof Comment, Object.prototype.toString.call(Comment.prototype) !== ''].join()",
           "a<!-- parsed --><p>x</p>b,function,true", "comment_removed");
    js_tab_destroy(tab);
}

// createElementNS (G10, the part without drawing): React and Vue create SVG icons with it
// (NewsSite-Next, NewsSite-Nuxt), Observable Plot and Stockcharts build whole charts.
static void test_element_ns(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=d></div>", "https://example.com/");
    EXPECT(tab, "var SVG = 'http://www.w3.org/2000/svg'; var svg = document.createElementNS(SVG, 'svg'); var g = document.createElementNS(SVG, 'linearGradient');"
                "[svg.tagName, svg.nodeName, svg.localName, svg.namespaceURI === SVG, g.tagName, g.localName, svg instanceof SVGElement,"
                " svg instanceof SVGSVGElement, g instanceof SVGElement, g instanceof SVGSVGElement, svg instanceof Element].join()",
           "svg,svg,svg,true,linearGradient,linearGradient,true,true,true,false,true", "create_element_ns_svg");
    EXPECT(tab, "var h = document.createElementNS('http://www.w3.org/1999/xhtml', 'DIV'); var p = document.createElement('p');"
                "[h.tagName, h.localName, h.namespaceURI, h instanceof HTMLDivElement, h instanceof SVGElement, p.localName,"
                " p.namespaceURI, document.createTextNode('').namespaceURI].join()",
           "DIV,div,http://www.w3.org/1999/xhtml,true,false,p,http://www.w3.org/1999/xhtml,", "create_element_ns_html");
    EXPECT(tab, "svg.setAttribute('viewBox', '0 0 10 10'); svg.setAttributeNS(null, 'width', '10');"
                "var use = document.createElementNS(SVG, 'use'); use.setAttributeNS('http://www.w3.org/1999/xlink', 'xlink:href', '#icon');"
                "svg.appendChild(g); svg.appendChild(use); document.getElementById('d').appendChild(svg);"
                "[svg.getAttribute('viewBox'), svg.getAttributeNS(null, 'width'), use.getAttributeNS('http://www.w3.org/1999/xlink', 'href'),"
                " svg.hasAttributeNS(null, 'width'), document.querySelector('#d svg') === svg, svg.childNodes.length,"
                " document.getElementById('d').innerHTML].join()",
           "0 0 10 10,10,#icon,true,true,2,<svg viewBox=\"0 0 10 10\" width=\"10\"><linearGradient></linearGradient><use xlink:href=\"#icon\"></use></svg>",
           "svg_attributes_and_tree");
    EXPECT(tab, "svg.removeAttributeNS(null, 'width'); [svg.hasAttribute('width'), typeof svg.getBBox].join()", "false,function", "svg_remove_attribute_ns_and_bbox");
    js_tab_destroy(tab);
}

// deepmind.google (owner 2026-10-28): its labs_bookcase and abc_canvas components call
// el.toggleAttribute(name, force), which did not exist.
static void test_toggle_attribute(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=d hidden></div>", "https://example.com/");
    EXPECT(tab, "var d = document.getElementById('d');"
                "[d.toggleAttribute('hidden'), d.hasAttribute('hidden'), d.toggleAttribute('hidden'), d.getAttribute('hidden'),"
                " d.toggleAttribute('data-on', true), d.toggleAttribute('data-on', true), d.toggleAttribute('data-on', false),"
                " d.hasAttribute('data-on'), d.toggleAttribute('data-x', false), d.hasAttribute('data-x'), d.toggleAttribute('ARIA-busy'),"
                " d.hasAttribute('aria-busy'), typeof Element.prototype.toggleAttribute].join()",
           "false,false,true,,true,true,false,false,false,false,true,true,function", "toggle_attribute");
    js_tab_destroy(tab);
}

// deepmind.google's footer custom element (class extends HTMLElement, strict code) does
// this.form = <form>. Every element prototype here carried the form controls' getter-only
// properties, so that assignment threw "no setter for property" on every deepmind.google page.
static void test_custom_element_form_fields(JsProcess *process)
{
    JsTab *tab = open(process, "<input id=i><form id=f><input></form>", "https://example.com/");
    EXPECT(tab, "'use strict'; class Newsletter extends HTMLElement { connect(form) { this.form = form; this.elements = 3; this.options = 'o';"
                " this.length = 2; return [this.form === form, this.elements, this.options, this.length].join(); } }"
                "customElements.define('x-newsletter', Newsletter); var n = document.createElement('x-newsletter');"
                "n.connect(document.getElementById('f'))",
           "true,3,o,2", "custom_element_assigns_form_control_names");
    EXPECT(tab, "var input = document.getElementById('i'); var form = document.getElementById('f'); input.form = form;"
                "[input.form === null, form.elements.length, Object.prototype.hasOwnProperty.call(input, 'form')].join()",
           "true,1,false", "form_control_keeps_its_getter");
    js_tab_destroy(tab);
}

// The text script asked to put on the clipboard (#133), or "" when none; the requests are taken.
static const char *clipboard_request(JsTab *tab)
{
    static char text[256];
    JsPageRequests requests;
    text[0] = 0;
    if (js_tab_take_requests(tab, &requests) && requests.has_clipboard && requests.clipboard_text) {
        size_t length = requests.clipboard_text_length < sizeof text - 1 ? requests.clipboard_text_length : sizeof text - 1;
        memcpy(text, requests.clipboard_text, length);
        text[length] = 0;
    }
    js_page_requests_free(&requests);
    return text;
}

// Copy from script (#133): document.execCommand('copy') with the copy event (clipboard.js,
// "copy to clipboard" buttons), navigator.clipboard.writeText. The text reaches the shell as a
// page request; the skin puts it on the system clipboard.
static void test_copy_commands(JsProcess *process)
{
    JsTab *tab = open(process, "<p id=p>Hello <b>copy</b></p><textarea id=t>from the field</textarea>", "https://example.com/");
    EXPECT(tab, "var log = []; var listener = function (event) { log.push(event.type + ':' + (event instanceof ClipboardEvent) + ':' +"
                " (typeof event.clipboardData.setData) + ':' + event.bubbles); }; document.addEventListener('copy', listener);"
                "var range = document.createRange(); range.selectNodeContents(document.getElementById('p'));"
                "getSelection().removeAllRanges(); getSelection().addRange(range);"
                "[document.queryCommandSupported('copy'), document.queryCommandEnabled('copy'), document.execCommand('copy'), log.join()].join()",
           "true,true,true,copy:true:function:true", "exec_command_copy_fires_copy_event");
    const char *copied = clipboard_request(tab);
    check(strcmp(copied, "Hello copy") == 0, "exec_command_copy_writes_the_selection", copied);
    EXPECT(tab, "document.removeEventListener('copy', listener); document.addEventListener('copy', function (event) {"
                " event.clipboardData.setData('text/plain', 'custom text'); event.preventDefault(); }, { once: true });"
                "document.execCommand('copy')",
           "true", "copy_event_set_data_and_prevent_default");
    copied = clipboard_request(tab);
    check(strcmp(copied, "custom text") == 0, "copy_event_data_is_what_is_copied", copied);
    EXPECT(tab, "getSelection().removeAllRanges(); var field = document.getElementById('t'); field.focus(); field.setSelectionRange(5, 8);"
                "document.execCommand('copy')",
           "true", "exec_command_copy_in_a_field");
    copied = clipboard_request(tab);
    check(strcmp(copied, "the") == 0, "field_selection_is_copied", copied);
    EXPECT(tab, "field.blur(); getSelection().removeAllRanges(); [document.execCommand('copy'), document.execCommand('cut'),"
                " document.queryCommandSupported('paste')].join()",
           "false,false,false", "nothing_selected_copies_nothing");
    check(clipboard_request(tab)[0] == 0, "nothing_selected_no_request", NULL);
    EXPECT(tab, "var outcome = 'pending'; navigator.clipboard.writeText('written').then(function (value) { outcome = 'resolved ' + value; });"
                "navigator.clipboard.readText().catch(function (error) { outcome += ', read ' + error.name; });"
                "['clipboard' in navigator, navigator.clipboard === navigator.clipboard, typeof Clipboard].join()",
           "true,true,function", "navigator_clipboard_present");
    EXPECT(tab, "outcome", "resolved undefined, read NotAllowedError", "clipboard_write_resolves_read_is_refused");
    copied = clipboard_request(tab);
    check(strcmp(copied, "written") == 0, "clipboard_write_text_is_copied", copied);
    js_tab_destroy(tab);
}

// NewsSite-Nuxt/Next after createElementNS: Vue's reactive() proxies anything whose
// Object.prototype.toString tag is "Object", and a proxied element breaks every native
// getter (the receiver is the Proxy); browsers tag DOM objects with their interface name.
// Then the routers call element.scrollTo and isEqualNode.
static void test_newssite_gaps(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=page><p class=a title=t>x<b>y</b></p></div>", "https://example.com/");
    EXPECT(tab, "var tag = function (o) { return Object.prototype.toString.call(o).slice(8, -1); };"
                "[tag(document.getElementById('page')), tag(document.createElement('p')), tag(document.createElement('x-custom')),"
                " tag(document.createTextNode('')), tag(document.createComment('')), tag(document),"
                " tag(document.createElementNS('http://www.w3.org/2000/svg', 'svg')), tag(document.querySelectorAll('p'))].join()",
           "HTMLDivElement,HTMLParagraphElement,HTMLUnknownElement,Text,Comment,HTMLDocument,SVGSVGElement,NodeList", "dom_objects_tagged");
    EXPECT(tab, "var page = document.getElementById('page'); page.scrollTo(0, 0); page.scroll({ top: 0 }); page.scrollBy(0, 1);"
                "page.querySelector('b').scrollIntoView(); [page.scrollTop, page.scrollLeft, typeof page.scrollHeight].join()",
           "0,0,number", "element_scroll_methods");
    EXPECT(tab, "var p = page.querySelector('p'); var q = p.cloneNode(true); var r = p.cloneNode(true); r.setAttribute('title', 'u');"
                "var s = p.cloneNode(true); s.lastChild.textContent = 'z'; var t = document.createElement('p'); t.setAttribute('title', 't');"
                "t.setAttribute('class', 'a'); t.innerHTML = 'x<b>y</b>';"
                "[p.isEqualNode(q), p.isEqualNode(r), p.isEqualNode(s), p.isEqualNode(t), p.isEqualNode(null), p.isSameNode(p), p.isSameNode(q)].join()",
           "true,false,false,true,false,true,false", "is_equal_node");
    js_tab_destroy(tab);
}

// Canvas 2D (G11 without pixels): Chart.js and React-Stockcharts lay out their charts in
// JS and draw through a 2D context. State, transforms and measureText are real; nothing is
// rasterized, so the canvas stays blank.
static void test_canvas(JsProcess *process)
{
    JsTab *tab = open(process, "<canvas id=c></canvas><canvas id=d width=40 height=20></canvas>", "https://example.com/");
    EXPECT(tab, "var c = document.getElementById('c'); var x = c.getContext('2d');"
                "[c.width, c.height, document.getElementById('d').width, x === c.getContext('2d'), x.canvas === c, c.getContext('webgl'),"
                " x instanceof CanvasRenderingContext2D, typeof x.fillRect, x.fillStyle, x.lineWidth, x.font].join()",
           "300,150,40,true,true,,true,function,#000000,1,10px sans-serif", "canvas_context");
    EXPECT(tab, "c.width = 64; c.height = 32; x.fillStyle = 'red'; x.lineWidth = 3; x.save(); x.fillStyle = 'blue'; x.translate(5, 6); x.scale(2, 2);"
                "var inner = [x.fillStyle, x.getTransform().e, x.getTransform().a].join(); x.restore();"
                "[c.width, c.getAttribute('width'), inner, x.fillStyle, x.lineWidth, x.getTransform().e].join()",
           "64,64,blue,5,2,red,3,0", "canvas_state_stack");
    EXPECT(tab, "x.font = '12px sans-serif'; var a = x.measureText('ab').width; x.font = 'bold 24px Arial'; var b = x.measureText('ab').width;"
                "var m = x.measureText('ab'); [a > 0, b > a * 1.9, m.actualBoundingBoxAscent > 0, x.measureText('').width].join()",
           "true,true,true,0", "canvas_measure_text");
    EXPECT(tab, "x.beginPath(); x.moveTo(0, 0); x.lineTo(10, 10); x.arc(5, 5, 2, 0, 6.3); x.closePath(); x.stroke(); x.fill(); x.fillRect(0, 0, 4, 4);"
                "x.clearRect(0, 0, 64, 32); x.fillText('t', 1, 1); x.setLineDash([2, 1]); var g = x.createLinearGradient(0, 0, 1, 1); g.addColorStop(0, 'red');"
                "var d = x.getImageData(0, 0, 4, 2); [x.getLineDash().join(':'), d.width, d.height, d.data.length, d.data[0], typeof x.isPointInPath(1, 1),"
                " typeof c.toDataURL()].join()",
           "2:1,4,2,32,0,boolean,string", "canvas_drawing_calls_accepted");
    js_tab_destroy(tab);
}

// ResizeObserver (G13): Chart.js sizes its canvas from it. First observation reports the
// current size at the next frame; later frames report only changes.
static void test_resize_observer(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=box style='width:200px'>x</div>", "https://example.com/");
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    js_tab_set_layout(tab, &metrics, 400);
    js_tab_set_viewport(tab, 400, 600, 0, 0);
    EXPECT(tab, "var sizes = []; var box = document.getElementById('box'); var observer = new ResizeObserver(function (entries, o) {"
                " entries.forEach(function (e) { sizes.push(e.target.id + ':' + e.contentRect.width + ':' + e.borderBoxSize[0].inlineSize + ':' + (o === observer)); }); });"
                "observer.observe(box); [typeof ResizeObserver, sizes.length].join()", "function,0", "resize_observer_async");
    js_tab_run_frame(tab, &metrics, frame, 400, 16);
    EXPECT(tab, "sizes.join()", "box:200:200:true", "resize_observer_initial_size");
    js_tab_run_frame(tab, &metrics, frame, 400, 32);
    EXPECT(tab, "box.style.width = '120px'; sizes.join()", "box:200:200:true", "resize_observer_no_change_no_entry");
    js_tab_run_frame(tab, &metrics, frame, 400, 48);
    EXPECT(tab, "observer.unobserve(box); box.style.width = '80px'; sizes.join()", "box:200:200:true,box:120:120:true", "resize_observer_reports_change");
    // getComputedStyle width/height are the used size in px, not "auto" (react-stockcharts'
    // fitWidth sizes its chart from them).
    EXPECT(tab, "var padded = document.createElement('div'); padded.style.cssText = 'padding: 0 10px'; document.body.appendChild(padded);"
                "var cs = getComputedStyle(padded); [/^[0-9.]+px$/.test(cs.width), cs.paddingLeft,"
                " parseFloat(cs.width) + 20 === padded.getBoundingClientRect().width, parseFloat(cs.width) > 300].join()",
           "true,10px,true,true", "computed_width_is_used_size");
    // d3's mouse position subtracts clientLeft/clientTop (the border widths).
    EXPECT(tab, "var bordered = document.createElement('div'); bordered.style.cssText = 'border: 3px solid black'; document.body.appendChild(bordered);"
                "[bordered.clientLeft, bordered.clientTop, document.createElement('p').clientLeft].join()", "3,3,0", "client_left_top");
    js_tab_run_frame(tab, &metrics, frame, 400, 64);
    EXPECT(tab, "sizes.length", "2", "resize_observer_unobserve");
    arena_destroy(frame);
    js_tab_destroy(tab);
}

// <template> content, importNode and TreeWalker (G7): how Lit (and Angular, Vue) stamp
// their templates.
static void test_templates_and_tree_walker(JsProcess *process)
{
    JsTab *tab = open(process, "<template id=t><li class=item><!--?lit$1$--><b>x</b></li></template><ul id=u></ul>", "https://example.com/");
    EXPECT(tab, "var t = document.getElementById('t'); var c = t.content;"
                "[c instanceof DocumentFragment, c === t.content, t.childNodes.length, c.childNodes.length, c.firstChild.className,"
                " document.querySelector('.item'), t.innerHTML].join()",
           "true,true,0,1,item,,<li class=\"item\"><!--?lit$1$--><b>x</b></li>", "template_content_parsed");
    EXPECT(tab, "var made = document.createElement('template'); made.innerHTML = '<p>a</p><p>b</p>';"
                "var copy = document.importNode(made.content, true); document.getElementById('u').appendChild(copy);"
                "[made.content.childNodes.length, copy.childNodes.length, document.querySelectorAll('#u p').length, document.adoptNode(made) === made].join()",
           "2,0,2,true", "template_import_node");
    EXPECT(tab, "var fragment = document.importNode(t.content, true); var walker = document.createTreeWalker(document, 129);"
                "walker.currentNode = fragment; var seen = []; var node; while ((node = walker.nextNode()) !== null) seen.push(node.nodeType + ':' + (node.data || node.nodeName));"
                "[seen.join(' '), walker.currentNode.nodeName, NodeFilter.SHOW_ELEMENT, NodeFilter.SHOW_COMMENT, NodeFilter.FILTER_SKIP].join()",
           "1:LI 8:?lit$1$ 1:B,B,1,128,3", "tree_walker_lit_pattern");
    EXPECT(tab, "var root = document.createElement('div'); root.innerHTML = '<a>1</a><b><i>2</i></b>text<c></c>';"
                "var names = []; var w = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT, { acceptNode: function (n) { return n.nodeName === 'B' ? NodeFilter.FILTER_REJECT : NodeFilter.FILTER_ACCEPT; } });"
                "while (w.nextNode()) names.push(w.currentNode.nodeName); var all = []; var w2 = document.createTreeWalker(root, NodeFilter.SHOW_ALL);"
                "while (w2.nextNode()) all.push(w2.currentNode.nodeName); w2.currentNode = root.lastChild; var back = w2.previousNode().nodeName;"
                "var it = document.createNodeIterator(root, NodeFilter.SHOW_TEXT); var texts = []; var n2; while ((n2 = it.nextNode())) texts.push(n2.data);"
                "[names.join(), all.join(), back, w2.parentNode() && w2.currentNode.nodeName, texts.join()].join(' | ')",
           "A,C | A,#text,B,I,#text,#text,C | #text | DIV | 1,2,text", "tree_walker_filters_and_node_iterator");
    js_tab_destroy(tab);
}

// EventTarget as a base class (Lit's todo store extends it) and constructable stylesheets
// (G9's first part: the sheet objects; applying them to shadow trees comes with shadow DOM).
static void test_event_target_and_style_sheets(JsProcess *process)
{
    JsTab *tab = open(process, "<p id=p>x</p>", "https://example.com/");
    EXPECT(tab, "class Store extends EventTarget { constructor() { super(); this.items = []; } add(x) { this.items.push(x); this.dispatchEvent(new CustomEvent('change', { detail: x })); } }"
                "var store = new Store(); var seen = []; var listener = function (e) { seen.push(e.type + ':' + e.detail + ':' + (e.target === store) + ':' + (this === store)); };"
                "store.addEventListener('change', listener); store.addEventListener('change', { handleEvent: function (e) { seen.push('object'); } });"
                "store.addEventListener('change', function () { seen.push('once'); }, { once: true }); store.add(1); store.removeEventListener('change', listener); store.add(2);"
                "[seen.join(' '), store instanceof EventTarget, document.getElementById('p') instanceof EventTarget, window instanceof EventTarget,"
                " new EventTarget().dispatchEvent(new Event('x', { cancelable: true }))].join(' | ')",
           "change:1:true:true object once object | true | true | true | true", "event_target_constructible");
    EXPECT(tab, "var sheet = new CSSStyleSheet(); sheet.replaceSync(':host { display: block; }\\n.app { color: red; }'); var r = sheet.replace('.a{b:c}');"
                "sheet.insertRule('.z { top: 0 }', 1); var texts = Array.prototype.map.call(sheet.cssRules, function (rule) { return rule.cssText; });"
                "sheet.deleteRule(0); ['replace' in CSSStyleSheet.prototype, r instanceof Promise, texts.join('|'), sheet.cssRules.length,"
                " 'adoptedStyleSheets' in Document.prototype, Array.isArray(document.adoptedStyleSheets)].join()",
           "true,true,.a{b:c}|.z { top: 0 },1,true,true", "constructable_style_sheet");
    js_tab_destroy(tab);
}

// Shadow DOM core (G9): the tree a host renders instead of its children, closed to queries
// from outside, events crossing it only when composed (and then retargeted to the host).
static void test_shadow_dom(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=host><span id=light>light text</span></div><p id=after>after</p>", "https://example.com/");
    FontMetrics metrics;
    test_font_metrics(&metrics);
    js_tab_set_layout(tab, &metrics, 400);
    EXPECT(tab, "var host = document.getElementById('host'); var root = host.attachShadow({ mode: 'open' });"
                "var second; try { host.attachShadow({ mode: 'open' }); } catch (e) { second = e.name; }"
                "var closedHost = document.createElement('div'); var closed = closedHost.attachShadow({ mode: 'closed' });"
                "[root instanceof ShadowRoot, root instanceof DocumentFragment, host.shadowRoot === root, root.host === host, root.mode, second,"
                " closedHost.shadowRoot, closed.mode, closed.host === closedHost, Object.prototype.toString.call(root), root.nodeType, root.parentNode].join()",
           "true,true,true,true,open,NotSupportedError,,closed,true,[object ShadowRoot],11,", "attach_shadow");
    EXPECT(tab, "root.innerHTML = '<p class=inner id=deep>shadow <b>text</b></p><button id=go>go</button>'; var deep = root.querySelector('.inner');"
                "[deep.textContent, root.innerHTML.length > 10, document.querySelector('.inner'), host.querySelector('.inner'), document.getElementById('deep'),"
                " root.getElementById('deep') === deep, deep.isConnected, deep.getRootNode() === root, deep.getRootNode({ composed: true }) === document,"
                " root.firstChild === deep, root.children.length, host.children.length].join()",
           "shadow text,true,,,,true,true,true,true,true,2,1", "shadow_tree_scoped_queries");
    EXPECT(tab, "var detached = document.createElement('div'); var r2 = detached.attachShadow({ mode: 'open' }); r2.innerHTML = '<i>x</i>';"
                "var before = r2.firstChild.isConnected; document.body.appendChild(detached); [before, r2.firstChild.isConnected].join()",
           "false,true", "shadow_is_connected_follows_host");
    EXPECT(tab, "var seen = []; var log = function (where) { return function (e) { seen.push(where + ':' + e.type + ':' + (e.target.id || e.target.nodeName)); }; };"
                "deep.addEventListener('ping', log('deep')); root.addEventListener('ping', log('root')); host.addEventListener('ping', log('host'));"
                "document.addEventListener('ping', log('doc')); root.addEventListener('click', log('root')); host.addEventListener('click', log('host'));"
                "deep.dispatchEvent(new Event('ping', { bubbles: true })); seen.push('|');"
                "var composed = new Event('ping', { bubbles: true, composed: true }); deep.dispatchEvent(composed); seen.push('|');"
                "root.getElementById('go').click(); [seen.join(' '), composed.composed, composed.target === null].join(' / ')",
           "deep:ping:deep root:ping:deep | deep:ping:deep root:ping:deep host:ping:host doc:ping:host | root:click:go host:click:host / true / true",
           "shadow_event_path_composed_and_retargeted");
    EXPECT(tab, "var light = document.getElementById('light'); [deep.getBoundingClientRect().width > 0, light.getBoundingClientRect().width,"
                " document.getElementById('after').getBoundingClientRect().top > deep.getBoundingClientRect().top].join()",
           "true,0,true", "host_renders_shadow_tree_not_light_children");
    js_tab_destroy(tab);
}

// Custom elements (G8): TodoMVC-WebComponents, Lit and Perf-Dashboard define their UI as
// classes; elements become instances when created, parsed, cloned or upgraded at define(),
// and hear about connection and observed attribute changes.
static void test_custom_elements(JsProcess *process)
{
    JsTab *tab = open(process, "<x-early id=early a=1></x-early><div id=box></div>", "https://example.com/");
    EXPECT(tab, "var log = []; class XEarly extends HTMLElement {"
                " static get observedAttributes() { return ['a']; }"
                " constructor() { super(); this.made = true; log.push('construct ' + this.id); }"
                " connectedCallback() { log.push('connected ' + this.id); } disconnectedCallback() { log.push('disconnected ' + this.id); }"
                " attributeChangedCallback(name, oldValue, newValue) { log.push('attr ' + name + ' ' + oldValue + '>' + newValue); } }"
                "var early = document.getElementById('early'); var before = early instanceof XEarly; customElements.define('x-early', XEarly);"
                "[before, early instanceof XEarly, early instanceof HTMLElement, early.made, customElements.get('x-early') === XEarly, log.join(' | ')].join(' / ')",
           "false / true / true / true / true / construct early | attr a null>1 | connected early", "define_upgrades_parsed_elements");
    EXPECT(tab, "log = []; var made = document.createElement('x-early'); made.id = 'made'; var direct = new XEarly();"
                "[made instanceof XEarly, made.made, direct.localName, direct.tagName, made.isConnected, log.join(' | ')].join(' / ')",
           "true / true / x-early / X-EARLY / false / construct  | construct ", "create_element_and_new_construct");
    EXPECT(tab, "log = []; var box = document.getElementById('box'); box.appendChild(made); made.setAttribute('a', '2'); made.setAttribute('b', '3');"
                "made.remove(); box.innerHTML = '<x-early id=parsed a=x></x-early>'; var parsed = box.firstChild; box.innerHTML = ''; log.join(' | ')",
           "connected made | attr a null>2 | disconnected made | construct parsed | attr a null>x | connected parsed | disconnected parsed",
           "connected_disconnected_and_attributes");
    EXPECT(tab, "log = []; var t = document.createElement('template'); t.innerHTML = '<p><x-early id=cloned></x-early></p>';"
                "var copy = document.importNode(t.content, true); var inner = copy.querySelector('x-early');"
                "[inner instanceof XEarly, inner.made, log.join(' | ')].join(' / ')",
           "true / true / construct cloned", "cloned_template_content_upgraded");
    EXPECT(tab, "log = []; class XHost extends HTMLElement { constructor() { super(); this.attachShadow({ mode: 'open' }).innerHTML = '<x-early id=nested></x-early>'; }"
                " connectedCallback() { log.push('host connected'); } } customElements.define('x-host', XHost);"
                "var host = document.createElement('x-host'); var nested = host.shadowRoot.firstChild; var wasConnected = nested.isConnected;"
                "document.body.appendChild(host); [nested instanceof XEarly, wasConnected, nested.isConnected, log.join(' | ')].join(' / ')",
           "true / false / true / construct nested | host connected | connected nested", "shadow_nested_custom_elements");
    EXPECT(tab, "var resolved = ''; customElements.whenDefined('x-late').then(function (c) { resolved = c.name; });"
                "var bad; try { customElements.define('nodash', class extends HTMLElement {}); } catch (e) { bad = e.name; }"
                "var twice; try { customElements.define('x-early', class extends HTMLElement {}); } catch (e) { twice = e.name; }"
                "customElements.define('x-late', class XLate extends HTMLElement {}); [bad, twice, customElements.get('x-none')].join()",
           "SyntaxError,NotSupportedError,", "define_errors");
    EXPECT(tab, "resolved", "XLate", "when_defined_resolves");
    // Perf-Dashboard defines 31 names: more than one selector list's worth.
    EXPECT(tab, "var upgradedCount = 0; for (var i = 0; i < 20; i++) customElements.define('x-many-' + i, class extends HTMLElement { constructor() { super(); upgradedCount++; } });"
                "var holder = document.createElement('div'); holder.innerHTML = '<x-many-0></x-many-0><x-many-19></x-many-19><x-many-17></x-many-17>'; upgradedCount",
           "3", "many_definitions_upgrade");
    // The runner's results page offers JSON/CSV downloads through Blob URLs.
    EXPECT(tab, "var blob = new Blob(['{\"a\":', 1, '}'], { type: 'application/json' }); var url = URL.createObjectURL(blob); var text = ''; blob.text().then(function (t) { text = t; });"
                "[blob.size, blob.type, url.indexOf('blob:https://example.com/') === 0, blob instanceof Blob, blob.slice(1, 4).size, typeof URL.revokeObjectURL].join()",
           "7,application/json,true,true,3,function", "blob_and_object_url");
    EXPECT(tab, "text", "{\"a\":1}", "blob_text");
    // element.attributes: Perf-Dashboard copies attributes onto the components it upgrades.
    EXPECT(tab, "var el = document.createElement('p'); el.setAttribute('id', 'x'); el.setAttribute('data-k', 'v'); var list = el.attributes;"
                "[list.length, list[0].name, list[1].value, list.item(1).name, list.getNamedItem('id').value, list.getNamedItem('none'),"
                " Array.prototype.map.call(list, function (a) { return a.name + '=' + a.value; }).join('&'), list[0].ownerElement === el,"
                " document.createElement('i').attributes.length].join()",
           "2,id,v,data-k,x,,id=x&data-k=v,true,0", "element_attributes");
    EXPECT(tab, "var parent = document.createElement('div'); parent.innerHTML = '<a></a><b></b>'; var old = parent.firstChild; var made = document.createElement('i');"
                "var returned = parent.replaceChild(made, old); var bad; try { parent.replaceChild(document.createElement('u'), old); } catch (e) { bad = e.name; }"
                "[returned === old, parent.innerHTML, old.parentNode, bad].join()",
           "true,<i></i><b></b>,,NotFoundError", "replace_child");
    // Lit walks template elements with hasAttributes() before reading getAttributeNames().
    EXPECT(tab, "[document.createElement('p').hasAttributes(), document.getElementById('box').hasAttributes()].join()", "false,true",
           "has_attributes");
    js_tab_destroy(tab);
}

// Selection and Range (G12, the part the editor workloads need before any typing):
// CodeMirror and TipTap read and set the selection while they build their views, and
// measure text through ranges.
static void test_selection_and_range(JsProcess *process)
{
    JsTab *tab = open(process, "<p id=p>hello <b id=b>bold</b> world</p><p id=q>second</p>", "https://example.com/");
    FontMetrics metrics;
    test_font_metrics(&metrics);
    js_tab_set_layout(tab, &metrics, 400);
    js_tab_set_viewport(tab, 400, 600, 0, 0);
    EXPECT(tab, "var p = document.getElementById('p'); var b = document.getElementById('b'); var hello = p.firstChild; var world = p.lastChild;"
                "var r = document.createRange(); r.setStart(hello, 2); r.setEnd(world, 3);"
                "[r instanceof Range, r.startContainer === hello, r.startOffset, r.endOffset, r.collapsed, r.commonAncestorContainer === p, r.toString()].join()",
           "true,true,2,3,false,true,llo bold wo", "range_basics");
    EXPECT(tab, "var c = r.cloneRange(); c.collapse(true); var all = document.createRange(); all.selectNodeContents(p);"
                "[c.collapsed, c.endContainer === hello, c.endOffset, all.startOffset, all.endOffset, all.toString(),"
                " r.compareBoundaryPoints(Range.START_TO_START, all), r.comparePoint(b, 0), r.isPointInRange(world, 5), r.intersectsNode(b)].join()",
           "true,true,2,0,3,hello bold world,1,0,false,true", "range_clone_compare");
    EXPECT(tab, "var q = document.getElementById('q'); [p.compareDocumentPosition(q), q.compareDocumentPosition(p), p.compareDocumentPosition(b), b.compareDocumentPosition(p),"
                " p.compareDocumentPosition(p), Node.DOCUMENT_POSITION_FOLLOWING].join()",
           "4,2,20,10,0,4", "compare_document_position");
    EXPECT(tab, "var s = getSelection(); var changes = 0; document.addEventListener('selectionchange', function () { changes++; });"
                "[s === document.getSelection(), s === window.getSelection(), s.rangeCount, s.type, s instanceof Selection].join()",
           "true,true,0,None,true", "selection_object");
    EXPECT(tab, "s.addRange(r); var first = [s.rangeCount, s.anchorNode === hello, s.anchorOffset, s.focusNode === world, s.focusOffset, s.isCollapsed, s.type, s.toString()].join();"
                "s.collapse(b.firstChild, 2); var second = [s.anchorNode === b.firstChild, s.anchorOffset, s.isCollapsed, s.type].join();"
                "s.setBaseAndExtent(world, 4, hello, 1); var third = [s.anchorOffset, s.focusOffset, s.getRangeAt(0).startContainer === hello, s.toString().length].join();"
                "s.removeAllRanges(); [first, second, third, s.rangeCount, changes].join(' | ')",
           "1,true,2,true,3,false,Range,llo bold wo | true,2,true,Caret | 4,1,true,13 | 0 | 0", "selection_changes");
    js_tab_run_timers(tab);
    EXPECT(tab, "changes", "1", "selectionchange_coalesced_async");
    // Element.getClientRects: one rect per box here (no line fragments), none when not rendered.
    EXPECT(tab, "var shown = p.getClientRects(); [shown.length, shown[0].width === p.getBoundingClientRect().width, document.createElement('div').getClientRects().length].join()",
           "1,true,0", "element_client_rects");
    // CodeMirror syncs attributes by walking el.attributes and removing Attr nodes.
    EXPECT(tab, "var at = document.createElement('div'); at.setAttribute('a', '1'); at.setAttribute('b', '2'); var node = at.getAttributeNode('a');"
                "var removed = at.removeAttributeNode(at.attributes[1]); var fresh = { name: 'c', value: '3' }; at.setAttributeNode(fresh);"
                "[node.value, removed.name, at.getAttributeNames().join(''), at.getAttribute('c'), at.getAttributeNode('zz')].join()",
           "1,b,ac,3,", "attribute_nodes");
    // CodeMirror asks whether the page has focus before it reads the selection.
    EXPECT(tab, "typeof document.hasFocus() + ' ' + document.hasFocus()", "boolean true", "document_has_focus");
    // #125: diff.wikimedia.org's wpDiscuz (Quill) calls document.execCommand('enableObjectResizing', ...) at
    // DOMContentLoaded. No editing commands are done here: every one answers false, as a browser
    // does for a command it does not support.
    EXPECT(tab, "[document.execCommand('enableObjectResizing', false, false), document.queryCommandSupported('bold'),"
                " document.queryCommandEnabled('bold'), document.queryCommandState('bold'), JSON.stringify(document.queryCommandValue('bold'))].join()",
           "false,false,false,false,\"\"", "document_exec_command_answers_false");
    // #126: VitePress (fmhy.net) asks `a.href instanceof SVGAnimatedString` for every link it may prefetch;
    // without the interface that line threw and the prefetcher stopped.
    EXPECT(tab, "var made = 'none'; try { new SVGAnimatedString(); } catch (error) { made = error.name; }"
                "[typeof SVGAnimatedString, document.createElement('a').href instanceof SVGAnimatedString, 'x' instanceof SVGAnimatedString, made,"
                " Object.prototype.toString.call(SVGAnimatedString.prototype)].join()",
           "function,false,false,TypeError,[object SVGAnimatedString]", "svg_animated_string_interface");
    EXPECT(tab, "var text = document.createRange(); text.setStart(hello, 0); text.setEnd(hello, 5); var rects = text.getClientRects(); var box = text.getBoundingClientRect();"
                "[rects.length > 0, rects[0].height > 0, box.width > 0, box.width < p.getBoundingClientRect().width,"
                " document.caretRangeFromPoint(5, 5) instanceof Range].join()",
           "true,true,true,true,true", "range_geometry");
    EXPECT(tab, "var place = document.createRange(); place.setStart(q.firstChild, 3); place.collapse(true); place.insertNode(document.createElement('i'));"
                "var cut = document.createRange(); cut.selectNodeContents(b); cut.deleteContents(); [q.innerHTML, b.innerHTML, p.textContent].join(' | ')",
           "sec<i></i>ond |  | hello  world", "range_insert_and_delete");
    js_tab_destroy(tab);
}

// Shadow-tree styles (G9 part 2): a shadow root's adopted sheets style its tree and, via
// :host, its host; the document's sheets stay outside. TodoMVC-WebComponents and Lit style
// every component this way.
static void test_shadow_styles(JsProcess *process)
{
    JsTab *tab = open(process, "<style>.app { display: none }</style><div id=plain class=app>x</div><div id=host></div>", "https://example.com/");
    EXPECT(tab, "var host = document.getElementById('host'); var root = host.attachShadow({ mode: 'open' });"
                "root.innerHTML = '<p class=app id=inner>in</p><span class=other>s</span>'; var inner = root.getElementById('inner'); var other = root.querySelector('.other');"
                "var sheet = new CSSStyleSheet(); sheet.replaceSync(':host { display: block; margin-left: 7px } .other { display: none } :host(.dark) .app { font-size: 30px }');"
                "root.adoptedStyleSheets = [sheet];"
                "[getComputedStyle(document.getElementById('plain')).display, getComputedStyle(inner).display, getComputedStyle(other).display,"
                " getComputedStyle(host).marginLeft, getComputedStyle(inner).fontSize, root.adoptedStyleSheets[0] === sheet, root.adoptedStyleSheets.length].join()",
           "none,block,none,7px,16px,true,1", "shadow_sheets_scoped");
    EXPECT(tab, "host.classList.add('dark'); var dark = getComputedStyle(inner).fontSize; sheet.replaceSync('.other { display: inline }');"
                "[dark, getComputedStyle(other).display, getComputedStyle(host).marginLeft].join()",
           "30px,inline,0px", "host_selector_and_replace");
    EXPECT(tab, "var page = new CSSStyleSheet(); page.replaceSync('#plain { color: rgb(1, 2, 3) } .app { color: rgb(9, 9, 9) }'); document.adoptedStyleSheets = [page];"
                "[getComputedStyle(document.getElementById('plain')).color, getComputedStyle(inner).color !== 'rgb(9, 9, 9)'].join()",
           "rgb(1, 2, 3),true", "document_adopted_sheets");
    js_tab_destroy(tab);
    // #126: z-lib's <z-dropdown> writes its markup and a <style> into its shadow root with innerHTML;
    // `.content-wrap { display: none }` never applied (a <style> only ever styled the document's tree),
    // so every language link stood open over the header. A shadow tree's <style> styles that tree and,
    // through :host, its host; it stays out of the document and out of other shadow trees.
    tab = open(process, "<div id=outside class=wrap>o</div><div id=host></div><div id=other></div>", "https://example.com/");
    EXPECT(tab, "var host = document.getElementById('host'); var root = host.attachShadow({ mode: 'open' });"
                "root.innerHTML = '<style>:host { margin-left: 5px } .wrap { display: none }</style><span>shown</span><div class=wrap id=hidden>menu</div>';"
                "var otherRoot = document.getElementById('other').attachShadow({ mode: 'open' }); otherRoot.innerHTML = '<div class=wrap id=foreign>f</div>';"
                "[getComputedStyle(root.getElementById('hidden')).display, getComputedStyle(document.getElementById('outside')).display,"
                " getComputedStyle(otherRoot.getElementById('foreign')).display, getComputedStyle(host).marginLeft].join()",
           "none,block,block,5px", "shadow_style_element_scoped");
    EXPECT(tab, "root.querySelector('style').textContent = '.wrap { display: inline }'; var after = getComputedStyle(root.getElementById('hidden')).display;"
                "root.querySelector('style').remove(); [after, getComputedStyle(root.getElementById('hidden')).display, getComputedStyle(host).marginLeft].join()",
           "inline,block,0px", "shadow_style_element_changes");
    // The usual order on a real page: styles were computed before the component filled its shadow root
    // (z-lib's scripts run after first layout), so the new <style> arrives through the mutation path.
    EXPECT(tab, "getComputedStyle(document.getElementById('outside')).display; var late = document.createElement('div'); document.body.appendChild(late);"
                "var lateRoot = late.attachShadow({ mode: 'open' }); lateRoot.innerHTML = '<style>.wrap { display: none }</style><div class=wrap id=lateHidden>x</div>';"
                "getComputedStyle(lateRoot.getElementById('lateHidden')).display", "none", "shadow_style_element_after_first_style");
    // #126: z-lib's <z-masonry> builds its shadow content from each child's outerHTML; there was no
    // outerHTML at all, so every Most Popular card read "undefined".
    EXPECT(tab, "var box = document.createElement('div'); box.innerHTML = '<a href=\"/b?x=1&amp;y=2\" class=c>A &lt; B</a><br><p>t</p>'; document.body.appendChild(box);"
                "var link = box.firstChild; var before = [link.outerHTML, box.children[1].outerHTML];"
                "box.lastChild.outerHTML = '<i>one</i><b>two</b>';"
                "var detached = 'none'; try { document.createElement('span').outerHTML = '<u></u>'; } catch (error) { detached = error.name; }"
                "before.concat([box.innerHTML, detached, 'outerHTML' in Element.prototype]).join(' | ')",
           "<a href=\"/b?x=1&amp;y=2\" class=\"c\">A &lt; B</a> | <br> | <a href=\"/b?x=1&amp;y=2\" class=\"c\">A &lt; B</a><br><i>one</i><b>two</b> | NoModificationAllowedError | true",
           "element_outer_html");
    js_tab_destroy(tab);
}

// Geometry questions without DOM changes in between share one layout pass (the runner's
// page.layout() after every step, CodeMirror measuring hundreds of nodes): measured by the
// process-wide layout pass counter.
static void test_box_cache(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=a style='width:100px'>one</div><p id=b>two <span id=s>three</span></p>", "https://example.com/");
    FontMetrics metrics;
    test_font_metrics(&metrics);
    js_tab_set_layout(tab, &metrics, 400);
    js_tab_set_viewport(tab, 400, 600, 0, 0);
    EXPECT(tab, "var a = document.getElementById('a'), b = document.getElementById('b'), s = document.getElementById('s');"
                "var first = [a.getBoundingClientRect().width, b.offsetTop, s.getBoundingClientRect().left].join(); 'ok'", "ok", "box_cache_setup");
    uint32_t before = layout_pass_count();
    EXPECT(tab, "var same = true; for (var i = 0; i < 50; i++) { same = same && [a.getBoundingClientRect().width, b.offsetTop, s.getBoundingClientRect().left].join() === first; } same",
           "true", "box_cache_same_answers");
    uint32_t unchanged = layout_pass_count() - before;
    before = layout_pass_count();
    EXPECT(tab, "a.style.width = '150px'; var changed = a.getBoundingClientRect().width; var again = a.getBoundingClientRect().width; changed + ' ' + again",
           "150 150", "box_cache_sees_changes");
    uint32_t after_change = layout_pass_count() - before;
    char detail[64];
    snprintf(detail, sizeof detail, "%u passes for 150 questions, %u after one change", unchanged, after_change);
    check(unchanged == 0 && after_change == 1, "box_cache_one_pass_per_change", detail);
    js_tab_destroy(tab);
}

static void test_speedometer_gaps(JsProcess *process)
{
    JsTab *tab = open(process, "<p id=p>hello world</p><ul id=u><li>1</li><li>2</li></ul>"
                               "<input id=c type=checkbox><button id=b>b</button><label id=l for=c>c</label>",
                      "https://example.com/");
    // ES5 helpers.js: NodeList.prototype.forEach = ...; Vue: SVGElement; React router: document.defaultView;
    // Perf-Dashboard reports a missing feature with alert().
    EXPECT(tab, "NodeList.prototype.forEach = Array.prototype.forEach; var n = 0; document.querySelectorAll('li').forEach(function () { n++; });"
                "[typeof NodeList, document.querySelectorAll('li') instanceof NodeList, n, typeof HTMLCollection, typeof SVGElement,"
                " document.createElement('div') instanceof SVGElement, document.defaultView === window, typeof alert, typeof confirm,"
                " typeof prompt].join()",
           "function,true,2,function,function,false,true,function,function,function", "speedometer_globals");
    // React 16 picks its IE path when 'oninput' in document is false; director (Backbone, jQuery) builds a
    // history iframe when 'onhashchange' in window is false.
    EXPECT(tab, "var t = document.getElementById('b'); var n = 0; t.onclick = function (e) { n++; return false; };"
                "var r = t.dispatchEvent(new Event('click', { cancelable: true })); var same = typeof t.onclick; t.onclick = null;"
                "t.dispatchEvent(new Event('click', { cancelable: true })); var w = 0; window.onhashchange = function () { w++; };"
                "window.dispatchEvent(new Event('hashchange'));"
                "['oninput' in document, 'onhashchange' in window, 'onclick' in t, 'onkeydown' in document.body, n, r, same, t.onclick, w].join()",
           "true,true,true,true,1,false,function,,1", "on_handler_properties");
    // ES5 view.js: new DOMParser().parseFromString(html, 'text/html') then replaceChildren(...body.childNodes).
    EXPECT(tab, "var d = new DOMParser().parseFromString('<li class=a>x</li><li>y</li>', 'text/html'); var u = document.getElementById('u');"
                "u.replaceChildren.apply(u, d.body.childNodes); [u.children.length, u.firstChild.className, u.textContent].join()",
           "2,a,xy", "dom_parser");
    // #113: Google CSE (cse_element__en.js) serializes with XMLSerializer (DOM Parsing "XML serialization"):
    // the root says its namespace, void HTML elements close with " /", text and attribute values are escaped.
    EXPECT(tab, "var d = document.createElement('div'); d.setAttribute('class', 'a&\\\"<'); d.innerHTML = 'x<br>y&amp;<b>z</b><p></p><!--c-->';"
                "var x = new XMLSerializer(); [x.serializeToString(d), x.serializeToString(document.createTextNode('a<b>')),"
                " typeof XMLSerializer.prototype.serializeToString].join('|')",
           "<div xmlns=\"http://www.w3.org/1999/xhtml\" class=\"a&amp;&quot;&lt;\">x<br />y&amp;<b>z</b><p></p><!--c--></div>|a&lt;b&gt;|function",
           "xml_serializer");
    // benchmark-runner.mjs PageElement: enter() is a KeyboardEvent with keyCode/which/key, mouse helpers
    // build contentWindow.MouseEvent, the warmup suite a WheelEvent.
    EXPECT(tab, "var seen = []; var b = document.getElementById('b'); document.body.addEventListener('keypress', function (e) { seen.push(e.keyCode + e.key); });"
                "var k = new KeyboardEvent('keypress', { bubbles: true, cancelable: true, keyCode: 13, which: 13, key: 'Enter' }); b.dispatchEvent(k);"
                "var m = new MouseEvent('mousedown', { clientX: 5, bubbles: true }); var w = new WheelEvent('wheel', { deltaY: -10 });"
                "[seen.join(), k instanceof Event, k instanceof KeyboardEvent, k.which, k.bubbles, k.ctrlKey, m.clientX, m.button, m instanceof UIEvent,"
                " w.deltaY, w instanceof MouseEvent, typeof InputEvent, typeof FocusEvent, new FocusEvent('focus').type].join()",
           "13Enter,true,true,13,true,false,5,0,true,-10,true,function,function,focus", "event_constructors");
    // HTMLElement.click(): every TodoMVC toggle and destroy button. A checkbox flips before the click
    // listeners run and fires change after; nothing runs microtasks in the middle of the caller's script.
    EXPECT(tab, "var seen = []; var c = document.getElementById('c'); c.addEventListener('click', function (e) { seen.push('click:' + c.checked); });"
                "c.addEventListener('change', function () { seen.push('change'); });"
                "document.body.addEventListener('click', function (e) { seen.push('body:' + e.target.id); });"
                "c.click(); var b = document.getElementById('b'); b.addEventListener('click', function () { Promise.resolve().then(function () { seen.push('micro'); }); });"
                "b.click(); seen.push('sync'); document.getElementById('l').click(); [seen.join(' '), c.checked].join()",
           "click:true body:c change body:b sync body:l click:false body:c change,false", "element_click");
    // performance.now() finer than 1 ms (Speedometer times steps of a few ms with it).
    EXPECT(tab, "var a = performance.now(); var b; do { b = performance.now(); } while (b === a); [b - a < 0.5, b > a].join()", "true,true",
           "performance_now_sub_millisecond");
    // element.style beyond display (the runner sizes its iframe with style.width/height; React,
    // Vue and the chart libraries set style properties): edits the style attribute.
    EXPECT(tab, "var d = document.createElement('div'); document.body.appendChild(d); d.style.width = '800px'; d.style.backgroundColor = 'red';"
                "d.style.setProperty('--x', '1'); [d.getAttribute('style'), d.style.width, d.style.backgroundColor, d.style.getPropertyValue('background-color'),"
                " d.style.getPropertyValue('--x'), 'width' in d.style, 'fooBar' in d.style, getComputedStyle(d).width].join('|')",
           "width: 800px; background-color: red; --x: 1;|800px|red|red|1|true|false|800px", "element_style_properties");
    EXPECT(tab, "d.style.width = ''; [d.style.removeProperty('--x'), d.getAttribute('style'), d.style.cssText].join('|')",
           "1|background-color: red;|background-color: red;", "element_style_remove");
    FontMetrics metrics;
    test_font_metrics(&metrics);
    js_tab_set_layout(tab, &metrics, 400);
    js_tab_set_viewport(tab, 400, 600, 0, 10);
    // benchmark-runner.mjs Page.layout(): document.elementFromPoint in viewport coordinates.
    EXPECT(tab, "[document.elementFromPoint(20, 10).id, document.elementFromPoint(20, 500).tagName, document.elementFromPoint(-1, 5)].join()",
           "p,HTML,", "element_from_point");
    js_tab_destroy(tab);
}

// m8.3: the Speedometer runner shows progress with <progress>.value/max (main.mjs didRunTest).
static void test_progress_element(JsProcess *process)
{
    JsTab *tab = open(process, "<progress id=p></progress>", "https://example.com/");
    EXPECT(tab, "var p = document.getElementById('p'); [p instanceof HTMLProgressElement, p.value, p.max, p.position].join()", "true,0,1,-1",
           "progress_indeterminate_defaults");
    EXPECT(tab, "p.max = 580; p.value = 145; [p.getAttribute('max'), p.getAttribute('value'), p.value, p.max, p.position].join()",
           "580,145,145,580,0.25", "progress_value_max_reflect");
    EXPECT(tab, "p.value = 1000; p.value", "580", "progress_value_clamped_to_max");
    js_tab_destroy(tab);
}

// m8.3: Speedometer's "Download JSON" is <a download href=blob:...>. With no download
// manager, a tap (or click()) on such a link hands the blob's bytes, its type and the file
// name to the shell, which saves them and opens the share sheet.
static void test_blob_download(JsProcess *process)
{
    JsTab *tab = open(process, "<a id=d download=\"speedometer-3.json\">Download JSON</a><a id=n href=\"/next\">next</a>", "https://bench.example/");
    JsPageRequests requests;
    js_tab_take_requests(tab, &requests);
    js_page_requests_free(&requests);
    EXPECT(tab, "var d = document.getElementById('d'); d.href = URL.createObjectURL(new Blob(['{\"score\":', '5.1}'], { type: 'application/json' }));"
                " var seen = 0; d.addEventListener('click', function () { seen++; }); d.click(); seen", "1", "download_link_click_reaches_listeners");
    js_tab_take_requests(tab, &requests);
    char detail[256];
    snprintf(detail, sizeof detail, "has %d name %.*s type %.*s bytes %.*s", requests.has_download, (int)requests.download_name_length,
             requests.download_name ? requests.download_name : "", (int)requests.download_type_length, requests.download_type ? requests.download_type : "",
             (int)requests.download_length, requests.download_bytes ? requests.download_bytes : "");
    check(requests.has_download && requests.download_name_length == 18 && memcmp(requests.download_name, "speedometer-3.json", 18) == 0 &&
              requests.download_type_length == 16 && memcmp(requests.download_type, "application/json", 16) == 0 && requests.download_length == 13 &&
              memcmp(requests.download_bytes, "{\"score\":5.1}", 13) == 0 && !requests.navigate_url,
          "blob_download_handed_to_shell", detail);
    js_page_requests_free(&requests);
    EXPECT(tab, "d.addEventListener('click', function (e) { e.preventDefault(); }); d.click(); 'ok'", "ok", "prevented_download_click");
    js_tab_take_requests(tab, &requests);
    check(!requests.has_download, "prevented_download_not_saved", NULL);
    js_page_requests_free(&requests);
    js_tab_destroy(tab);
}

// m10 (WPT): testharness.js's own result table calls insertAdjacentText; 17 of 31 url/ tests
// never reported before the runner turned that table off.
static void test_insert_adjacent(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=p><b id=b>x</b></div>", "https://example.com/");
    EXPECT(tab, "var b = document.getElementById('b'); var p = b.parentNode;"
                "b.insertAdjacentText('beforebegin', '1'); b.insertAdjacentText('afterbegin', '2'); b.insertAdjacentText('beforeend', '3');"
                "b.insertAdjacentText('afterend', '4'); p.textContent", "12x34", "insert_adjacent_text_positions");
    EXPECT(tab, "var i = document.createElement('i'); b.insertAdjacentElement('afterend', i) === i && b.nextSibling === i", "true",
           "insert_adjacent_element_returns_it");
    EXPECT(tab, "b.insertAdjacentHTML('beforeend', '<em>e</em>!'); [b.lastChild.nodeValue, b.lastChild.previousSibling.tagName].join()", "!,EM",
           "insert_adjacent_html");
    check(throws_with(tab, "b.insertAdjacentText('middle', 'x')", "SyntaxError"), "insert_adjacent_bad_position_throws", NULL);
    EXPECT(tab, "document.createElement('q').insertAdjacentElement('afterend', document.createElement('s'))", "null", "insert_adjacent_no_parent_null");
    js_tab_destroy(tab);
}

// m10 (WPT url/a-element*.html, ~1800 subtests): <a> and <area> expose the URL parts.
static void test_hyperlink_utils(JsProcess *process)
{
    JsTab *tab = open(process, "<a id=a href='/p/q?x=1#h'>a</a><a id=n>none</a><area id=r href='https://u:pw@ex.com:8080/z'>", "https://example.com/d/");
    EXPECT(tab, "var a = document.getElementById('a'); [a.protocol, a.host, a.hostname, a.port, a.pathname, a.search, a.hash, a.origin].join('|')",
           "https:|example.com|example.com||/p/q|?x=1|#h|https://example.com", "anchor_url_parts");
    EXPECT(tab, "var r = document.getElementById('r'); [r.username, r.password, r.host, r.port, String(r)].join('|')",
           "u|pw|ex.com:8080|8080|https://u:pw@ex.com:8080/z", "area_url_parts_and_stringifier");
    EXPECT(tab, "a.hash = 'k'; a.search = 'y=2'; a.getAttribute('href')", "https://example.com/p/q?y=2#k", "anchor_setters_rewrite_href");
    EXPECT(tab, "var n = document.getElementById('n'); [n.protocol, n.host, n.origin].join('|')", ":||", "anchor_without_href");
    js_tab_destroy(tab);
}

// m10 (WPT): event handler content attributes. testharness tests start from
// <iframe onload=...> and <body onload=...> everywhere; 40 of dom/nodes never reported.
static void test_attribute_handlers(JsProcess *process)
{
    JsTab *tab = open(process, "<body onload=\"window.loaded = (window.loaded || 0) + 1\"><form id=f><button id=b name=n "
                               "onclick=\"window.clicked = event.type + ':' + this.id + ':' + formMarker\">b</button></form>",
                      "https://example.com/");
    js_tab_dispatch_loaded(tab);
    EXPECT(tab, "window.loaded", "1", "body_onload_attribute_on_window");
    // The form is in scope (an expando: the form IDL properties sit on every element here,
    // so `elements` itself would resolve on the button first).
    EXPECT(tab, "document.getElementById('f').formMarker = 'form'; document.getElementById('b').click(); window.clicked", "click:b:form",
           "onclick_attribute_scope_and_this");
    EXPECT(tab, "var d = document.createElement('div'); d.setAttribute('onclick', 'return false'); document.body.appendChild(d);"
                "var e = new MouseEvent('click', {cancelable: true}); d.dispatchEvent(e); e.defaultPrevented + ':' + typeof d.onclick",
           "true:function", "set_attribute_handler_return_false_prevents");
    EXPECT(tab, "d.removeAttribute('onclick'); d.onclick", "null", "remove_attribute_clears_handler");
    EXPECT(tab, "document.body.insertAdjacentHTML('beforeend', '<i id=i onclick=\"window.viaHtml = 1\">i</i>');"
                "document.getElementById('i').click(); window.viaHtml", "1", "innerhtml_markup_handlers");
    js_tab_destroy(tab);
}

// m10 (WPT dom/nodes): Text/Comment constructors and Node.moveBefore.
static void test_node_constructors_and_move_before(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=a><i id=i></i><b id=b></b></div>", "https://example.com/");
    EXPECT(tab, "var t = new Text('x'); var c = new Comment(); [t instanceof Text, t.data, c instanceof Comment, c.data, t.ownerDocument === document].join()",
           "true,x,true,,true", "text_and_comment_constructors");
    check(throws_with(tab, "Text('x')", "new"), "text_constructor_needs_new", NULL);
    EXPECT(tab, "var u = new Text(undefined); u.appendData('abc'); u.insertData(1, 'X'); u.deleteData(0, 1); u.replaceData(1, 1, 'yz');"
                "[u.data, u.length, u.substringData(1, 2), u instanceof CharacterData, Object.getPrototypeOf(Text.prototype) === CharacterData.prototype].join()",
           "Xyzc,4,yz,true,true", "character_data_methods");
    check(throws_with(tab, "u.substringData(9, 1)", "IndexSizeError"), "character_data_offset_checked", NULL);
    EXPECT(tab, "var a = document.getElementById('a'); a.moveBefore(document.getElementById('b'), document.getElementById('i'));"
                "a.firstChild.id + a.lastChild.id", "bi", "move_before_reorders");
    check(throws_with(tab, "a.moveBefore(document.createElement('p'), null)", "HierarchyRequestError"), "move_before_detached_into_connected_throws", NULL);
    EXPECT(tab, "a.innerHTML = '<input name=q><p name=q></p><input name=Q>'; document.getElementsByName('q').length", "2", "get_elements_by_name");
    js_tab_destroy(tab);
}

// m10 (WPT): document.doctype and document.readyState with readystatechange.
static void test_doctype_and_ready_state(JsProcess *process)
{
    JsTab *tab = open(process, "<!DOCTYPE html><p>x", "https://example.com/");
    EXPECT(tab, "[document.doctype.nodeType, document.doctype.name, document.doctype.parentNode === document, document.readyState].join()",
           "10,html,true,loading", "doctype_and_loading");
    EXPECT(tab, "window.states = []; document.addEventListener('readystatechange', function () { states.push(document.readyState); }); 'ok'", "ok",
           "ready_state_listener");
    js_tab_dispatch_loaded(tab);
    EXPECT(tab, "states.join() + '|' + document.readyState", "interactive,complete|complete", "ready_state_changes_with_load_events");
    js_tab_destroy(tab);
}

// m10 (WPT custom-elements, 30 tests stopped at "customized built-in elements are not supported").
static void test_customized_builtins(JsProcess *process)
{
    JsTab *tab = open(process, "<p is=fancy-p id=parsed>x</p>", "https://example.com/");
    EXPECT(tab, "window.made = 0; class FancyP extends HTMLParagraphElement { constructor() { super(); made++; } connectedCallback() { this.dataset.on = 'yes'; } }"
                "customElements.define('fancy-p', FancyP, { extends: 'p' });"
                "var parsed = document.getElementById('parsed'); [parsed instanceof FancyP, parsed.dataset.on, made].join()", "true,yes,1",
           "parsed_customized_builtin_upgraded");
    EXPECT(tab, "var p = document.createElement('p', { is: 'fancy-p' }); [p instanceof FancyP, p.localName, p.getAttribute('is'), made].join()",
           "true,p,,2", "create_element_with_is");
    EXPECT(tab, "var q = new FancyP(); [q.localName, q instanceof HTMLParagraphElement].join()", "p,true", "new_customized_builtin");
    check(throws_with(tab, "customElements.define('fancy-x', class extends HTMLElement {}, { extends: 'fancy-y' })", "NotSupportedError"),
          "extends_must_be_builtin", NULL);
    check(throws_with(tab, "new HTMLParagraphElement()", "Illegal constructor"), "interface_constructor_still_illegal", NULL);
    EXPECT(tab, "[customElements instanceof CustomElementRegistry, typeof CustomElementRegistry.prototype.define].join()", "true,function",
           "custom_element_registry_interface");
    js_tab_destroy(tab);
}

// m10 (WPT dom, custom-elements): documents made by script are real documents whose nodes
// move into this one when inserted, keeping their wrappers.
static void test_script_made_documents(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=host></div>", "https://example.com/");
    EXPECT(tab, "var d = document.implementation.createHTMLDocument('T'); [d.nodeType, d.title, d.body.nodeName, d !== document, d.doctype.name,"
                " d.documentElement.ownerDocument === d, d instanceof Document].join()", "9,T,BODY,true,html,true,true", "create_html_document_is_real");
    EXPECT(tab, "var p = d.createElement('p'); p.id = 'moved'; p.expando = 7; p.addEventListener('click', function () { window.heard = 1; });"
                "document.getElementById('host').appendChild(p); [p.ownerDocument === document, p.expando, document.getElementById('moved') === p,"
                " p.parentNode.id].join()", "true,7,true,host", "adopted_node_keeps_wrapper_and_moves");
    EXPECT(tab, "p.click(); window.heard", "1", "adopted_node_keeps_listeners");
    EXPECT(tab, "var e = new Document(); [e.nodeType, e.childNodes.length, e.documentElement].join()", "9,0,", "new_document_is_empty");
    EXPECT(tab, "var x = document.implementation.createDocument(null, 'root', document.implementation.createDocumentType('root', 'p', 's'));"
                "[x.documentElement.localName, x.doctype.name, x.doctype.publicId, x.doctype.systemId].join()", "root,root,p,s", "create_document_with_doctype");
    EXPECT(tab, "var c = document.cloneNode(true); [c !== document, c.nodeType, c.getElementById('host') !== null, c.getElementById('host') !== document.getElementById('host')].join()",
           "true,9,true,true", "clone_document_deep");
    EXPECT(tab, "d.body.appendChild(d.createElement('span')); document.body.contains(d.body.firstChild)", "false", "other_document_not_contained");
    js_tab_destroy(tab);
}

// m10 (WPT xhr: "FormData is not defined" x14, "ProgressEvent" x5; shadow-dom setHTMLUnsafe x6).
static void test_form_data(JsProcess *process)
{
    JsTab *tab = open(process, "<form id=f><input name=a value=1><input type=checkbox name=c checked><input type=checkbox name=d>"
                               "<select name=s><option>x<option selected>y</select><textarea name=t>z</textarea><input name=n disabled value=no></form>",
                      "https://example.com/");
    EXPECT(tab, "var fd = new FormData(document.getElementById('f')); Array.from(fd).map(function (e) { return e.join('='); }).join('&')",
           "a=1&c=on&s=y&t=z", "form_data_from_form");
    EXPECT(tab, "fd.append('a', 2); fd.set('t', 'w'); fd.delete('c'); [fd.getAll('a').join(), fd.get('t'), fd.has('c'), fd.get('zz')].join('|')",
           "1,2|w|false|", "form_data_methods");
    EXPECT(tab, "var e = new ProgressEvent('progress', { loaded: 5, total: 10, lengthComputable: true }); [e.type, e.loaded, e.total, e.lengthComputable, e instanceof Event].join()",
           "progress,5,10,true,true", "progress_event");
    EXPECT(tab, "var h = document.createElement('div'); h.setHTMLUnsafe('<b>x</b>'); h.firstChild.tagName", "B", "set_html_unsafe");
    js_tab_destroy(tab);
}

// m10 (WPT xhr: 17 tests stopped at "synchronous XMLHttpRequest is not supported").
static char *canned_sync_fetch(void *opaque, const char *request, size_t request_length, size_t *answer_length)
{
    (void)opaque;
    (void)request_length;
    uint32_t method_length;
    memcpy(&method_length, request, 4);
    static const char url[] = "https://example.com/data.txt";
    static const char headers[] = "content-type: text/plain\r\n";
    char body[64];
    int body_length = snprintf(body, sizeof body, "method=%.*s", (int)method_length, request + 4);
    size_t total = 16 + sizeof url - 1 + sizeof headers - 1 + (size_t)body_length;
    char *answer = malloc(total);
    uint32_t values[4] = {200, sizeof url - 1, sizeof headers - 1, (uint32_t)body_length};
    size_t at = 0;
    memcpy(answer + at, &values[0], 4);
    at += 4;
    memcpy(answer + at, &values[1], 4);
    at += 4;
    memcpy(answer + at, url, sizeof url - 1);
    at += sizeof url - 1;
    memcpy(answer + at, &values[2], 4);
    at += 4;
    memcpy(answer + at, headers, sizeof headers - 1);
    at += sizeof headers - 1;
    memcpy(answer + at, &values[3], 4);
    at += 4;
    memcpy(answer + at, body, (size_t)body_length);
    *answer_length = total;
    return answer;
}

static void test_sync_xhr(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x", "https://example.com/");
    check(throws_with(tab, "var x = new XMLHttpRequest(); x.open('GET', 'data.txt', false); x.send(); 'sent'", "NetworkError"),
          "sync_xhr_without_network_is_network_error", NULL);
    js_process_set_sync_fetch(process, canned_sync_fetch, NULL);
    EXPECT(tab, "var y = new XMLHttpRequest(); var seen = []; y.onreadystatechange = function () { seen.push(y.readyState); };"
                "y.open('POST', 'data.txt', false); y.send('q'); [y.status, y.responseText, y.getResponseHeader('content-type'), seen[seen.length - 1]].join()",
           "200,method=POST,text/plain,4", "sync_xhr_answers_before_send_returns");
    js_process_set_sync_fetch(process, NULL, NULL);
    js_tab_destroy(tab);
}

// m10 (WPT html/syntax, html/semantics): document.write from a running page script.
static void test_document_write(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<div id=a><script>document.write('<b id=w>1</b>'); document.write('<i>2</i><script>window.ran = 1<\\/script>');</script>"
                               "<span id=after></span></div><script id=second>window.second = document.currentScript && document.currentScript.id</script>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    run_inline_scripts(tab);
    EXPECT(tab, "Array.prototype.map.call(document.getElementById('a').childNodes, function (n) { return n.nodeName; }).join() + '|' + window.ran",
           "SCRIPT,B,I,SCRIPT,SPAN|1", "document_write_places_after_script_and_runs_scripts");
    // The written <script> sits before #second in tree order; ordinals stay the parser's.
    EXPECT(tab, "window.second", "second", "current_script_after_written_script");
    js_tab_dispatch_loaded(tab);
    EXPECT(tab, "document.write('<p>late</p>'); document.querySelectorAll('p').length", "0", "document_write_after_load_dropped");
    js_tab_destroy(tab);
}

static void test_custom_element_define_order(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<body></body>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "var make = function (id) { var e = document.createElement('some-custom'); e.id = id; return e; };"
                "var container = document.createElement('div'); var host = document.createElement('div');"
                "var shadow = host.attachShadow({mode: 'closed'}); var customHost = make('customHost');"
                "container.appendChild(make('before')); container.appendChild(host); container.appendChild(make('after'));"
                "host.appendChild(make('child')); shadow.appendChild(make('inShadow')); shadow.appendChild(customHost);"
                "customHost.attachShadow({mode: 'closed'}).appendChild(make('nested'));"
                "var calls = []; document.body.appendChild(container);"
                "try { customElements.define('some-custom', class extends HTMLElement { constructor() { super(); calls.push(this.id); } }); } catch (e) { calls.push(String(e)); }"
                "calls.join()",
           "before,inShadow,customHost,nested,child,after", "define_upgrades_in_shadow_including_order");
    EXPECT(tab, "var calls = []; var proxy = new Proxy(class extends HTMLElement {}, { get: function (target, name) { calls.push(String(name)); return target[name]; } });"
                "customElements.define('proxy-element', proxy); calls.join()",
           "prototype,disabledFeatures,formAssociated", "define_reads_in_standard_order");
    EXPECT(tab, "customElements.whenDefined('later-one') === customElements.whenDefined('later-one')", "true", "when_defined_same_promise");
    // #93: the construction stack is per definition. YouTube's element constructors make other
    // custom elements while they are being upgraded; with one stack for every definition the inner
    // construction took the outer element (and gave it the inner class's prototype), and the outer
    // constructor then failed (TypeError: this.created is not a function).
    EXPECT(tab, "document.body.insertAdjacentHTML('beforeend', '<outer-one id=outer></outer-one>'); var inner = null;"
                " class InnerOne extends HTMLElement { constructor() { super(); this.kind = 'inner'; } }"
                " customElements.define('inner-one', InnerOne);"
                " class OuterOne extends HTMLElement { constructor() { super(); inner = document.createElement('inner-one'); this.outerReady(); }"
                "   outerReady() { this.kind = 'outer'; } }"
                " var failure = ''; window.onerror = function (message) { failure = String(message); };"
                " customElements.define('outer-one', OuterOne); window.onerror = null; var outer = document.getElementById('outer');"
                " [outer instanceof OuterOne, outer.kind, inner instanceof InnerOne, inner !== outer, inner.kind, failure].join()",
           "true,outer,true,true,inner,", "nested_construction_during_upgrade");
    // #93: YouTube defines hundreds of elements in one task into a document of ~1200 elements. Each
    // define() looked again for every name defined so far (names x elements per call) and the task
    // ran into the 5 s script budget. A define's upgrade candidates are its own name's elements.
    EXPECT(tab, "var box = document.createElement('div'); for (var i = 0; i < 1200; i++) box.appendChild(document.createElement(i % 2 ? 'span' : 'p'));"
                " document.body.appendChild(box); var started = Date.now();"
                " for (var n = 0; n < 800; n++) customElements.define('many-' + n, class extends HTMLElement {});"
                " var spent = Date.now() - started; spent < 1500 ? 'fast' : 'slow ' + spent",
           "fast", "define_many_into_a_big_document");
    js_tab_destroy(tab);
}

static void test_processing_instruction_and_cdata(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<div id=d></div>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "var xml = document.implementation.createDocument(null, null, null); var pi = xml.createProcessingInstruction('xml-stylesheet', 'href=a');"
                "var cdata = xml.createCDATASection('1<2'); var d = document.getElementById('d'); d.appendChild(pi); d.appendChild(cdata);"
                "[pi.nodeType, pi.nodeName, pi.target, pi.data, pi instanceof ProcessingInstruction, pi instanceof CharacterData, pi.length,"
                " cdata.nodeType, cdata.nodeName, cdata instanceof Text, cdata instanceof CDATASection, d.textContent, d.innerHTML,"
                " xml instanceof XMLDocument, pi.cloneNode().target].join('|')",
           "7|xml-stylesheet|xml-stylesheet|href=a|true|true|6|4|#cdata-section|true|true|1<2|<?xml-stylesheet href=a>1&lt;2|true|xml-stylesheet",
           "processing_instruction_and_cdata");
    EXPECT(tab, "[['createCDATASection', ['x']], ['createProcessingInstruction', ['1x', '']], ['createProcessingInstruction', ['x', '?>']]].map(function (c) {"
                " try { document[c[0]].apply(document, c[1]); return 'ok'; } catch (e) { return e.name; } }).join()",
           "NotSupportedError,InvalidCharacterError,InvalidCharacterError", "processing_instruction_and_cdata_errors");
    js_tab_destroy(tab);
}

static void test_image_events(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<img id=i src=a.png width=20 height=20 onload=\"window.loaded = [this.complete, this.naturalWidth].join()\">"
                               "<img id=j src=b.png width=20 height=20 onerror=\"window.failed = this.complete\">";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    FontMetrics metrics;
    test_font_metrics(&metrics);
    Arena *frame = arena_create(64 * 1024);
    EXPECT(tab, "var i = document.getElementById('i'); var j = document.getElementById('j'); [i.complete, i.naturalWidth].join()", "false,0", "image_pending_not_complete");
    ImageRequest requests[4];
    uint32_t count = js_tab_image_requests(tab, &metrics, frame, 400, 0, 600, requests, 4);
    check(count == 2, "image_requests_two", NULL);
    uint32_t serial = js_tab_page_serial(tab);
    js_tab_image_install_platform(tab, serial, requests[0].index, 30, 30, 30, 30);
    js_tab_image_broken(tab, serial, requests[1].index);
    EXPECT(tab, "[window.loaded, window.failed].join()", "true,30,true", "image_load_and_error_events");
    EXPECT(tab, "var detached = new Image(); detached.onload = function () { window.detachedLoaded = detached.naturalWidth; };"
                "detached.src = 'c.png'; detached.complete", "false", "detached_image_pending");
    count = js_tab_image_requests(tab, &metrics, frame, 400, 0, 600, requests, 4);
    check(count == 1, "detached_image_requested", NULL);
    js_tab_image_install_platform(tab, serial, requests[0].index, 8, 8, 8, 8);
    EXPECT(tab, "window.detachedLoaded", "8", "detached_image_loads");
    EXPECT(tab, "window.loaded = ''; i.src = 'd.png'; [i.complete, i.naturalWidth].join()", "false,0", "image_src_change_restarts");
    count = js_tab_image_requests(tab, &metrics, frame, 400, 0, 600, requests, 4);
    check(count == 1 && requests[0].index == 0, "image_src_change_requested_again", NULL);
    js_tab_image_install_platform(tab, serial, requests[0].index, 12, 12, 12, 12);
    EXPECT(tab, "window.loaded", "true,12", "image_src_change_loads_again");
    EXPECT(tab, "var settled = []; i.decode().then(function () { settled.push('ok'); }); j.decode().catch(function (e) { settled.push(e.name); });"
                "Promise.resolve().then(function () {}); 'started'", "started", "image_decode_started");
    EXPECT(tab, "settled.join()", "ok,EncodingError", "image_decode_settles");
    arena_destroy(frame);
    js_tab_destroy(tab);
}

static void test_inserted_scripts(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<body><div id=host></div></body>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "var s = document.createElement('script'); s.id = 'dyn'; s.textContent = 'window.ran = (window.ran || 0) + 1; window.seen = document.currentScript.id';"
                "var before = window.ran; document.body.appendChild(s); document.getElementById('host').appendChild(s);"
                "[before, window.ran, window.seen, document.currentScript].join()",
           ",1,dyn,", "inserted_inline_script_runs_once");
    EXPECT(tab, "document.getElementById('host').innerHTML = '<script>window.fromInner = 1<\\/script>';"
                "var detached = document.createElement('script'); detached.textContent = 'window.detachedRan = 1';"
                "var data = document.createElement('script'); data.type = 'text/plain'; data.textContent = 'window.plainRan = 1'; document.body.appendChild(data);"
                "[window.fromInner, window.detachedRan, window.plainRan].join()",
           ",,", "inner_html_detached_and_data_scripts_do_not_run");
    EXPECT(tab, "var wrapper = document.createElement('div'); var nested = document.createElement('script'); nested.text = 'window.nestedRan = 1';"
                "wrapper.appendChild(nested); document.body.appendChild(wrapper); window.nestedRan", "1", "inserted_subtree_script_runs");
    EXPECT(tab, "var pair = document.createElement('div'); var first = document.createElement('script'); var second = document.createElement('script');"
                "second.id = 'second-script'; first.text = 'document.getElementById(\\'second-script\\').remove()'; second.text = 'window.secondRan = 1';"
                "pair.appendChild(first); pair.appendChild(second); document.body.appendChild(pair); String(window.secondRan)", "undefined",
           "script_removed_by_earlier_script_does_not_run");
    EXPECT(tab, "var got = []; fetch('data:text/plain;base64,aGk=').then(function (r) { return r.text(); }).then(function (t) { got.push(t); });"
                "fetch('data:,a%20b').then(function (r) { got.push(r.headers.get('content-type')); return r.text(); }).then(function (t) { got.push(t); });"
                "var ext = document.createElement('script'); ext.src = 'data:text/javascript,window.fromData%3D7';"
                "ext.onload = function () { got.push('load:' + window.fromData); }; document.body.appendChild(ext); 'queued'",
           "queued", "data_url_fetch_and_script_queued");
    js_tab_run_timers(tab);
    EXPECT(tab, "got.sort().join('|')", "a b|hi|load:7|text/plain;charset=US-ASCII", "data_url_fetch_and_script");
    EXPECT(tab, "[host === document.getElementById('host'), window.host.id, typeof nothere].join()", "true,host,undefined", "window_named_access");
    EXPECT(tab, "host = 5; host", "5", "window_named_access_assignable");
    EXPECT(tab, "var events = []; var remote = document.createElement('script'); remote.src = 'https://cdn.other.test/lib.js';"
                "remote.onload = function () { events.push('load:' + window.libRan); }; document.body.appendChild(remote);"
                "var missing = document.createElement('script'); missing.src = '/missing.js'; missing.onerror = function () { events.push('error'); };"
                "document.body.appendChild(missing); 'queued'", "queued", "external_scripts_queued");
    size_t net_length;
    char *packed = js_tab_take_net_requests(tab, &net_length);
    uint32_t net_count = 0;
    uint32_t first_id = 0;
    if (packed) {
        memcpy(&net_count, packed, 4);
        memcpy(&first_id, packed + 4, 4);
    }
    free(packed);
    check(net_count == 2, "external_scripts_requested", NULL);
    js_tab_net_done(tab, js_tab_page_serial(tab), first_id, 200, "https://cdn.other.test/lib.js", 29, "", 0, "window.libRan = 1", 17, NULL, 0);
    js_tab_net_done(tab, js_tab_page_serial(tab), first_id + 1, 404, "https://example.com/missing.js", 30, "", 0, "", 0, NULL, 0);
    EXPECT(tab, "events.sort().join()", "error,load:1", "external_scripts_run_cross_origin_and_fail");
    js_tab_destroy(tab);
}

static void test_forms_module(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<form id=f><input id=name required><input id=mail type=email value=bad><input id=n type=number min=2 max=8 step=2 value=5>"
                               "<input id=pat pattern=[a-z]+ value=ABC><input id=h type=hidden required><textarea id=t>hello</textarea>"
                               "<select id=s required><option value=''>pick</option><option>a</option></select></form><dialog id=d></dialog>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "var get = function (id) { return document.getElementById(id); };"
                "[get('name').validity.valueMissing, get('mail').validity.typeMismatch, get('n').validity.stepMismatch, get('n').validity.rangeUnderflow,"
                " get('pat').validity.patternMismatch, get('h').willValidate, get('s').validity.valueMissing, get('name').validity === get('name').validity].join()",
           "true,true,true,false,true,false,true,true", "validity_flags");
    EXPECT(tab, "var invalid = 0; get('name').addEventListener('invalid', function () { invalid++; });"
                "var before = get('f').checkValidity(); get('name').value = 'x'; get('name').setCustomValidity('no');"
                "[before, invalid, get('name').validity.customError, get('name').validationMessage, get('name').checkValidity()].join()",
           "false,1,true,no,false", "check_validity_and_custom");
    EXPECT(tab, "var t = get('t'); var at = [t.selectionStart, t.selectionEnd]; t.setSelectionRange(1, 3); at.push(t.selectionStart, t.selectionEnd);"
                "t.setRangeText('EL', 1, 3, 'select'); at.push(t.value, t.selectionStart, t.selectionEnd);"
                "try { get('n').setSelectionRange(0, 1); } catch (e) { at.push(e.name); } at.push(get('n').selectionStart); at.join()",
           "5,5,1,3,hELlo,1,3,InvalidStateError,", "text_selection");
    EXPECT(tab, "var d = get('d'); var log = []; d.addEventListener('close', function () { log.push('close:' + d.returnValue); });"
                "d.showModal(); log.push(d.open); try { d.show(); } catch (e) { log.push(e.name); } d.close('ok'); log.push(d.open); log.join()",
           "true,InvalidStateError,false", "dialog_methods");
    js_tab_run_timers(tab);
    EXPECT(tab, "log.join()", "true,InvalidStateError,false,close:ok", "dialog_close_event");
    EXPECT(tab, "var o = new Option('Label', 'v', true); [o.text, o.value, o.defaultSelected, o instanceof HTMLOptionElement].join()",
           "Label,v,true,true", "option_constructor");
    js_tab_destroy(tab);
}

static void test_attr_and_lists(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<div id=a title=t class='x y'><p name=n>1</p><p id=q>2</p></div>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "var a = document.getElementById('a'); var attr = a.getAttributeNode('title');"
                "var same = attr === a.attributes.getNamedItem('title'); attr.value = 'u';"
                "var made = document.createAttribute('Data-X'); made.value = 'v'; a.setAttributeNode(made);"
                "var hierarchy; try { a.appendChild(made); } catch (e) { hierarchy = e.name; }"
                "var removed = a.removeAttributeNode(attr);"
                "[same, a.getAttribute('title'), made.name, a.getAttribute('data-x'), made.ownerElement === a, hierarchy, removed.value,"
                " removed.ownerElement, attr instanceof Attr, attr instanceof Node, attr.nodeType].join()",
           "true,,data-x,v,true,HierarchyRequestError,u,,true,true,2", "attr_nodes");
    EXPECT(tab, "var list = a.getElementsByTagName('p'); [list.namedItem('n').textContent, list.namedItem('q').textContent, list.namedItem('z'),"
                " a.classList.item(1), a.classList.replace('x', 'z'), a.className, Array.from(a.classList).join('+'),"
                " document.getElementsByTagNameNS('http://www.w3.org/1999/xhtml', 'p').length, a.lookupNamespaceURI(null), a.isDefaultNamespace('')].join()",
           "1,2,,y,true,z y,z+y,2,http://www.w3.org/1999/xhtml,false", "collections_tokens_namespaces");
    js_tab_destroy(tab);
}

static void test_inner_text(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<div id=t>  a  <b> b </b><p>para</p>c<br>d<span style='display:none'>hidden</span>"
                               "<pre>x  y</pre><table><tr><td>1</td><td>2</td></tr><tr><td>3</td></tr></table></div>"
                               "<div id=s translate=no><span id=u>z</span></div>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "JSON.stringify(document.getElementById('t').innerText)", "\"a b\\n\\npara\\n\\nc\\nd\\nx  y\\n1\\t2\\n3\"", "inner_text_rendered");
    EXPECT(tab, "var p = document.querySelector('p'); var before = getComputedStyle(p).color; var sheet = document.createElement('style');"
                "sheet.textContent = 'p { color: rgb(1, 2, 3) }'; document.head.appendChild(sheet); var added = getComputedStyle(p).color;"
                "sheet.textContent = 'p { color: rgb(4, 5, 6) }'; var changed = getComputedStyle(p).color;"
                "sheet.appendChild(document.createTextNode('p { background-color: rgb(7, 8, 9) }')); var appended = getComputedStyle(p).backgroundColor;"
                "sheet.remove(); [before, added, changed, appended, getComputedStyle(p).color].join('|')",
           "rgb(0, 0, 0)|rgb(1, 2, 3)|rgb(4, 5, 6)|rgb(7, 8, 9)|rgb(0, 0, 0)", "script_style_elements_live");
    EXPECT(tab, "var linkLog = []; var link = document.createElement('link'); link.rel = 'stylesheet';"
                "link.href = 'data:text/css,p%20%7B%20color%3A%20rgb(9%2C%209%2C%209)%20%7D'; link.onload = function () { linkLog.push('load:' + getComputedStyle(p).color); };"
                "document.head.appendChild(link); 'queued'", "queued", "inserted_link_queued");
    js_tab_run_timers(tab);
    EXPECT(tab, "linkLog.join()", "load:rgb(9, 9, 9)", "inserted_link_stylesheet_applies_and_loads");
    EXPECT(tab, "var u = document.getElementById('u'); u.innerText = 'p\\nq'; [u.innerHTML, u.translate, document.body.translate].join()",
           "p<br>q,false,true", "inner_text_setter_and_translate");
    js_tab_destroy(tab);
}

static void test_slots_and_composed_path(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<div id=host><span slot=a>A</span>text<b>B</b></div>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "var host = document.getElementById('host'); var root = host.attachShadow({mode: 'open'});"
                "root.innerHTML = '<slot name=a></slot><slot></slot><slot name=a></slot>'; var slots = root.querySelectorAll('slot');"
                "[slots[0] instanceof HTMLSlotElement, slots[0].assignedNodes().map(function (n) { return n.textContent; }).join('+'),"
                " slots[1].assignedNodes().length, slots[2].assignedNodes().length, host.firstChild.assignedSlot === slots[0], slots[1].name === ''].join()",
           "true,A,2,0,true,true", "named_slot_assignment");
    EXPECT(tab, "var seen = []; var b = host.querySelector('b'); var event = new Event('ping', {bubbles: true, composed: true});"
                "host.addEventListener('ping', function (e) { seen = e.composedPath().map(function (n) { return n.nodeName || 'window'; }); });"
                "b.dispatchEvent(event); [seen.slice(0, 4).join('/'), event.composedPath().length, event.cancelBubble, event.returnValue].join()",
           "B/DIV/BODY/HTML,0,false,true", "composed_path");
    js_tab_destroy(tab);
}

// #74 (1): m.facebook.com/unified/login_via/app (fixture sites/facebook-login.html), inline
// script 4:5:247 is the bootloader's scan of its own <script>/<link> tags:
// `e.dataset instanceof window.DOMStringMap ? e.dataset : null`. No DOMStringMap meant a
// TypeError, and the bootloader never learnt which resources the HTML already loaded.
static void test_facebook_dataset(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<script data-bootloader-hash='Z6c7i9R'></script><p data-a-b=1>x</p>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://m.facebook.com/unified/login_via/app/");
    EXPECT(tab, "var s = document.querySelector('script'); var d = s.dataset instanceof window.DOMStringMap ? s.dataset : null;"
                "[typeof DOMStringMap, d !== null && d.bootloaderHash, s.dataset === s.dataset, Object.prototype.toString.call(s.dataset),"
                " s.dataset.constructor === DOMStringMap, 'toString' in s.dataset, 'bootloaderHash' in s.dataset, 'nope' in s.dataset,"
                " Object.keys(document.querySelector('p').dataset).join('+')].join()",
           "function,Z6c7i9R,true,[object DOMStringMap],true,true,true,false,aB", "dataset_is_dom_string_map");
    EXPECT(tab, "try { new DOMStringMap(); 'constructed' } catch (e) { e.name }", "TypeError", "dom_string_map_not_constructible");
    js_tab_destroy(tab);
}

// #74 (1) sweep: interface objects Chrome exposes that page scripts test with instanceof and
// that were missing, each with the prototype chain Chrome has. A missing right operand is a
// TypeError that kills the whole script; a present one answers false at worst.
static void test_instanceof_interfaces(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<p class=a style='color: red'>x</p><video></video><audio></audio><font>f</font><marquee>m</marquee>"
                               "<frameset></frameset><dir></dir>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "['Window', 'DOMStringMap', 'HTMLMediaElement', 'HTMLFontElement', 'HTMLMarqueeElement', 'HTMLFrameElement', 'HTMLFrameSetElement',"
                " 'HTMLDirectoryElement', 'DOMTokenList', 'CSSStyleDeclaration', 'Location', 'History', 'Navigator', 'Screen', 'Performance',"
                " 'Storage', 'MediaQueryList', 'VisualViewport', 'DOMImplementation', 'ErrorEvent', 'PromiseRejectionEvent', 'PopStateEvent',"
                " 'HashChangeEvent', 'PageTransitionEvent', 'StorageEvent', 'SubmitEvent', 'AnimationEvent', 'TransitionEvent', 'ClipboardEvent',"
                " 'DragEvent', 'CloseEvent', 'ToggleEvent', 'TouchEvent']"
                ".filter(function (name) { return typeof window[name] !== 'function'; }).join() || 'none'",
           "none", "interfaces_exposed");
    EXPECT(tab, "[window instanceof Window, Object.getPrototypeOf(window) === Window.prototype, Object.prototype.toString.call(window),"
                " window.constructor === Window, window instanceof EventTarget, Object.getPrototypeOf(Window.prototype) === EventTarget.prototype].join()",
           "true,true,[object Window],true,true,true", "window_interface");
    EXPECT(tab, "var v = document.querySelector('video'); var a = document.querySelector('audio');"
                "[v instanceof HTMLMediaElement, a instanceof HTMLMediaElement, v instanceof HTMLVideoElement, HTMLMediaElement.prototype instanceof HTMLElement,"
                " document.querySelector('p') instanceof HTMLMediaElement, document.querySelector('font') instanceof HTMLFontElement,"
                " document.querySelector('marquee') instanceof HTMLMarqueeElement, document.querySelector('dir') instanceof HTMLDirectoryElement,"
                " document.createElement('frame') instanceof HTMLFrameElement, document.createElement('frameset') instanceof HTMLFrameSetElement].join()",
           "true,true,true,true,false,true,true,true,true,true", "element_interfaces");
    EXPECT(tab, "var p = document.querySelector('p'); [p.classList instanceof DOMTokenList, p.style instanceof CSSStyleDeclaration,"
                " Object.prototype.toString.call(p.classList), location instanceof Location, history instanceof History, navigator instanceof Navigator,"
                " screen instanceof Screen, performance instanceof Performance, localStorage instanceof Storage, sessionStorage instanceof Storage,"
                " matchMedia('(min-width: 1px)') instanceof MediaQueryList, visualViewport instanceof VisualViewport,"
                " document.implementation instanceof DOMImplementation, Object.prototype.toString.call(navigator), String(location) === location.href].join()",
           "true,true,[object DOMTokenList],true,true,true,true,true,true,true,true,true,true,[object Navigator],true", "object_interfaces");
    EXPECT(tab, "[new ErrorEvent('error', { message: 'm' }).message, new ErrorEvent('error') instanceof Event, new PopStateEvent('popstate', { state: 1 }).state,"
                " new HashChangeEvent('hashchange').newURL, new DragEvent('drop') instanceof MouseEvent, new TouchEvent('touchstart').touches.length,"
                " new PromiseRejectionEvent('unhandledrejection', { promise: null, reason: 'r' }).reason, new TransitionEvent('transitionend').propertyName,"
                " new SubmitEvent('submit').submitter, new StorageEvent('storage').key, new CloseEvent('close').code,"
                " Object.getPrototypeOf(TouchEvent.prototype) === UIEvent.prototype].join()",
           "m,true,1,,true,0,r,,,,0,true", "event_interfaces");
    EXPECT(tab, "var fired = []; window.addEventListener('hashchange', function (e) { fired.push(e instanceof HashChangeEvent, e.newURL); });"
                "location.hash = 'here'; 'set'", "set", "hashchange_queued");
    js_tab_run_timers(tab);
    EXPECT(tab, "fired.join()", "true,https://example.com/#here", "hashchange_is_hash_change_event");
    js_tab_destroy(tab);
}

// #74 (3): WebBloksStyle (OPli_KsFP1G.js 51:653, facebook's login UI) appends a
// <style data-styled> to the head, nullthrows(style.sheet), then feeds it rules with
// sheet.insertRule(rule, sheet.cssRules.length). No sheet: "[WebBloks] Got unexpected null
// or undefined" and the login form never rendered.
static void test_style_element_sheet(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<p id=p>x</p>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://m.facebook.com/");
    EXPECT(tab, "var style = document.createElement('style'); style.setAttribute('data-styled', 'true'); var detached = style.sheet;"
                "document.head.appendChild(style); var sheet = style.sheet;"
                "sheet.insertRule('#p { color: rgb(1, 2, 3) }', sheet.cssRules.length);"
                "sheet.insertRule('#p { background-color: rgb(4, 5, 6) }', sheet.cssRules.length); var p = document.getElementById('p');"
                "[detached, sheet instanceof CSSStyleSheet, style.sheet === sheet, sheet.ownerNode === style, sheet.cssRules.length,"
                " getComputedStyle(p).color, getComputedStyle(p).backgroundColor, style.textContent].join('|')",
           "|true|true|true|2|rgb(1, 2, 3)|rgb(4, 5, 6)|", "style_sheet_insert_rule_applies");
    EXPECT(tab, "sheet.deleteRule(0); var afterDelete = getComputedStyle(p).color; style.textContent = '#p { color: rgb(7, 8, 9) }';"
                "[afterDelete, style.sheet !== sheet, style.sheet.cssRules.length, getComputedStyle(p).color, getComputedStyle(p).backgroundColor].join('|')",
           "rgb(0, 0, 0)|true|1|rgb(7, 8, 9)|rgba(0, 0, 0, 0)", "style_sheet_follows_text");
    js_tab_destroy(tab);
}

// The shell's half for one queued request, body included: method, URL, header lines and body
// as C strings (truncated to 1023 bytes), the flags word; 0 unless exactly one was queued.
static uint32_t take_request(JsTab *tab, char fields[4][1024], uint32_t *flags, uint32_t *body_length)
{
    size_t length;
    char *packed = js_tab_take_net_requests(tab, &length);
    if (!packed)
        return 0;
    uint32_t count;
    uint32_t id;
    memcpy(&count, packed, 4);
    memcpy(&id, packed + 4, 4);
    memcpy(flags, packed + 8, 4);
    size_t at = 12;
    for (int field = 0; field < 4; field++) {
        uint32_t field_length;
        memcpy(&field_length, packed + at, 4);
        at += 4;
        uint32_t kept = field_length < 1023 ? field_length : 1023;
        memcpy(fields[field], packed + at, kept);
        fields[field][kept] = 0;
        if (field == 3)
            *body_length = field_length;
        at += field_length;
    }
    free(packed);
    return count == 1 ? id : 0;
}

// #74 (4): the www.fbsbx.com ad-pixel frame on the login page (fixture
// sites/facebook-login-pixel.html, inline script 3:1:17) calls window.navigator.sendBeacon(url, ''):
// "Object.sendBeacon is not a function". A fire-and-forget POST with cookies, the answer
// ignored, true when queued, false past keepalive's 64 KiB in flight.
static void test_send_beacon(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://www.fbsbx.com/paid_ads_pixel/iframe/");
    char fields[4][1024];
    uint32_t flags = 0;
    uint32_t body_length = 0;
    EXPECT(tab, "[typeof navigator.sendBeacon, 'sendBeacon' in navigator, Navigator.prototype.hasOwnProperty('sendBeacon'),"
                " window.navigator.sendBeacon('https://www.fbsbx.com/paid_ads_pixel/logging/?caller=bloks', '')].join()",
           "function,true,true,true", "send_beacon_returns_true");
    uint32_t id = take_request(tab, fields, &flags, &body_length);
    check(id != 0 && strcmp(fields[0], "POST") == 0 && strcmp(fields[1], "https://www.fbsbx.com/paid_ads_pixel/logging/?caller=bloks") == 0 &&
              strstr(fields[2], "content-type: text/plain;charset=UTF-8") != NULL && strstr(fields[2], "origin: https://www.fbsbx.com") != NULL &&
              (flags & 1) && body_length == 0,
          "send_beacon_posts_with_cookies", fields[2]);
    // The answer is nobody's: delivering it must not throw or log.
    js_tab_net_done(tab, js_tab_page_serial(tab), id, 204, fields[1], strlen(fields[1]), "", 0, "", 0, NULL, 0);
    char *console = take_console(tab);
    check(console && console[0] == 0, "send_beacon_answer_ignored", console);
    free(console);
    EXPECT(tab, "navigator.sendBeacon('/collect', new Blob(['{\"a\":1}'], { type: 'application/json' }))", "true", "send_beacon_blob");
    id = take_request(tab, fields, &flags, &body_length);
    check(id != 0 && strcmp(fields[1], "https://www.fbsbx.com/collect") == 0 && strstr(fields[2], "content-type: application/json") != NULL &&
              strcmp(fields[3], "{\"a\":1}") == 0,
          "send_beacon_blob_body_and_type", fields[2]);
    js_tab_net_done(tab, js_tab_page_serial(tab), id, 200, "", 0, "", 0, "", 0, NULL, 0);
    EXPECT(tab, "var params = new URLSearchParams(); params.set('q', 'a b'); navigator.sendBeacon('/p', params)", "true", "send_beacon_params");
    id = take_request(tab, fields, &flags, &body_length);
    check(id != 0 && strstr(fields[2], "content-type: application/x-www-form-urlencoded;charset=UTF-8") != NULL && strcmp(fields[3], "q=a+b") == 0,
          "send_beacon_params_body", fields[3]);
    js_tab_net_done(tab, js_tab_page_serial(tab), id, 200, "", 0, "", 0, "", 0, NULL, 0);
    // Keepalive's quota: 64 KiB in flight; the full quota fits, one byte more does not
    // until the first answer comes back.
    EXPECT(tab, "var big = new Array(65537).join('x'); [navigator.sendBeacon('/big', big), navigator.sendBeacon('/one', 'y')].join()", "true,false",
           "send_beacon_quota");
    id = take_request(tab, fields, &flags, &body_length);
    check(id != 0 && body_length == 65536, "send_beacon_quota_only_first_queued", NULL);
    js_tab_net_done(tab, js_tab_page_serial(tab), id, 200, "", 0, "", 0, "", 0, NULL, 0);
    EXPECT(tab, "navigator.sendBeacon('/one', 'y')", "true", "send_beacon_quota_released");
    take_request(tab, fields, &flags, &body_length);
    EXPECT(tab, "['ftp://example.com/x', 'http://[', ''].map(function (url, index) {"
                " try { return index === 2 ? navigator.sendBeacon() : navigator.sendBeacon(url); } catch (e) { return e.name; } }).join()",
           "TypeError,TypeError,TypeError", "send_beacon_bad_arguments");
    js_tab_destroy(tab);
}

// #76: Cloudflare's managed challenge (fixture sites/sahibinden-challenge.*, its orchestrate
// script at 2:9263) does `new PerformanceObserver(cb).observe({entryTypes: ['resource',
// 'navigation']})` and died with "not a function". The navigation entry is the one this page
// timeline has: queued to observers after the load event, replayed for type + buffered.
static void test_performance_observer(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<p>x</p>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://www.sahibinden.com/cs/checkLoading");
    EXPECT(tab, "var seen = []; var observer = new PerformanceObserver(function (list, self) {"
                " seen.push(list.getEntries().map(function (e) { return e.entryType; }).join('+'), self === observer, list instanceof PerformanceObserverEntryList); });"
                "observer.observe({ entryTypes: ['resource', 'navigation'] });"
                "[typeof PerformanceObserver, PerformanceObserver.supportedEntryTypes.join(), observer.takeRecords().length, seen.length].join()",
           "function,mark,measure,navigation,0,0", "performance_observer_observes");
    run_source(tab, "window.dispatchEvent(new Event('load'))");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.join()", "navigation,true,true", "performance_observer_gets_navigation_after_load");
    EXPECT(tab, "var late = []; new PerformanceObserver(function (list) { var entry = list.getEntriesByType('navigation')[0];"
                " late.push(list.getEntries().length, entry instanceof PerformanceNavigationTiming, entry instanceof PerformanceResourceTiming, entry instanceof PerformanceEntry,"
                " list.getEntriesByName(location.href).length); }).observe({ type: 'navigation', buffered: true });"
                "var unbuffered = []; new PerformanceObserver(function () { unbuffered.push(1); }).observe({ type: 'navigation' }); late.length",
           "0", "performance_observer_buffered_is_a_task");
    js_tab_run_timers(tab);
    EXPECT(tab, "[late.join(), unbuffered.length, performance.getEntriesByType('navigation')[0] instanceof PerformanceNavigationTiming].join('|')",
           "1,true,true,true,1|0|true", "performance_observer_buffered_replay");
    EXPECT(tab, "var o = new PerformanceObserver(function () {}); var names = [];"
                "[function () { new PerformanceObserver(); }, function () { o.observe({}); }, function () { o.observe({ entryTypes: ['navigation'], type: 'navigation' }); },"
                " function () { o.observe({ type: 'navigation' }); o.observe({ entryTypes: ['navigation'] }); }].forEach(function (f) {"
                " try { f(); names.push('none'); } catch (e) { names.push(e.name); } }); o.disconnect(); names.join()",
           "TypeError,TypeError,TypeError,InvalidModificationError", "performance_observer_errors");
    js_tab_destroy(tab);
}

// #100: the owner's m46 console on sahibinden.com's login page. Each EXPECT replays the line
// of the site's own code that threw (the scripts are in tests/fixtures/sites/sahibinden-login.*).
static void test_sahibinden_login(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=app ng:jq=''></div><p>x</p>", "https://secure.sahibinden.com/login");
    // AngularJS 1.8.2 jq() (responsive.js:216:275): the third probe is [ng\:jq].
    EXPECT(tab, "var found; ['ng-', 'data-ng-', 'ng:', 'x-ng-'].some(function (prefix) {"
                " return found = document.querySelector('[' + prefix.replace(':', '\\\\:') + 'jq]'); });"
                "[found && found.id, document.querySelectorAll('[ng\\\\:jq]').length, document.body.firstChild.matches('[ng\\\\:jq]'),"
                " document.querySelector('p').closest(':is(body, [ng\\\\:jq])').tagName].join()",
           "app,1,true,BODY", "angular_jq_probe_escaped_selector");
    // OneTrust otBannerSdk.js:7:18983: an expando on navigator, read back at once.
    EXPECT(tab, "navigator.sayswho = 'Chrome 141'; [navigator.sayswho.split(' ')[1], Object.isExtensible(navigator)].join()", "141,true",
           "navigator_takes_expandos");
    // WebIDL: attributes are getters on Navigator.prototype; the instance has no own properties.
    EXPECT(tab, "var d = Object.getOwnPropertyDescriptor(Navigator.prototype, 'userAgent');"
                "[Object.getOwnPropertyNames(navigator).filter(function (n) { return n !== 'sayswho'; }).length, navigator.hasOwnProperty('webdriver'),"
                " typeof d.get, d.set, d.enumerable, d.configurable, 'userAgent' in navigator, navigator.webdriver].join()",
           "0,false,function,,true,true,true,false", "navigator_attributes_on_prototype");
    EXPECT(tab, "var before = navigator.userAgent; navigator.userAgent = 'x'; var strict = (function () { 'use strict';"
                " try { navigator.platform = 'x'; return 'assigned'; } catch (e) { return e.name; } })();"
                "[navigator.userAgent === before, strict, navigator.platform !== 'x'].join()",
           "true,TypeError,true", "navigator_attributes_read_only");
    EXPECT(tab, "screen.probe = 1; var w = screen.width; screen.width = 1;"
                "[screen.probe, screen.width === w, Object.getOwnPropertyNames(screen).length, typeof Object.getOwnPropertyDescriptor(Screen.prototype, 'width').get].join()",
           "1,true,1,function", "screen_takes_expandos_attributes_on_prototype");
    // analytics:1.js:29:122: `var g = k.referrer ... 0 < g.length` with k = document. No request
    // here carries a referrer, so the document has none: the empty string.
    EXPECT(tab, "var g = document.referrer; [typeof g, 0 < g.length, document.hasOwnProperty('referrer'), 'referrer' in Document.prototype].join()",
           "string,false,false,true", "document_referrer_is_a_string");
    js_tab_destroy(tab);
}

// #100, found while reading element_matches (js_dom.c): it freed the selector's C string
// right after parsing and matched afterwards, while the parsed names still pointed into it.
// QuickJS hands out the string's own bytes only for plain ASCII strings; a non-ASCII or
// concatenated selector gets a fresh copy, which the free released. Use after free; ASan sees it.
static void test_matches_selector_lifetime(JsProcess *process)
{
    JsTab *tab = open(process, "<div title='caf\xc3\xa9'><p class=item>x</p></div>", "https://example.com/");
    EXPECT(tab, "var p = document.querySelector('p'); var tail = 'f\\u00e9\"]';"
                "[p.matches('div[title=\"ca' + tail + ' > .item'), p.closest('[title=\"ca' + tail).tagName,"
                " p.matches({ toString: function () { return '.ite' + 'm'; } })].join()",
           "true,DIV,true", "matches_and_closest_keep_selector_text");
    js_tab_destroy(tab);
}

// #100 (2): User Timing (performance.mark/measure, PerformanceMark/PerformanceMeasure) and its
// delivery to PerformanceObserver. Facebook's login page observes 'mark' and was told "no
// supported entry type in [mark]".
static void test_user_timing(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://m.facebook.com/unified/login_via/app/");
    EXPECT(tab, "PerformanceObserver.supportedEntryTypes.join()", "mark,measure,navigation", "supported_entry_types_sorted");
    EXPECT(tab, "var m = performance.mark('a'); [m instanceof PerformanceMark, m instanceof PerformanceEntry, m.name, m.entryType, m.duration,"
                " m.detail, typeof m.startTime, m.startTime <= performance.now(), Object.prototype.toString.call(m),"
                " JSON.stringify(Object.keys(m.toJSON()))].join('|')",
           "true|true|a|mark|0||number|true|[object PerformanceMark]|[\"name\",\"entryType\",\"startTime\",\"duration\"]", "mark_returns_entry");
    EXPECT(tab, "var detail = { x: 1 }; var c = new PerformanceMark('c', { startTime: 5, detail: detail });"
                "[c.startTime, c.detail.x, c.detail !== detail, c.detail === c.detail, performance.getEntriesByName('c').length].join()",
           "5,1,true,true,0", "mark_constructor_clones_detail_not_buffered");
    EXPECT(tab, "var names = []; [function () { performance.mark('navigationStart'); }, function () { performance.mark('x', { startTime: -1 }); },"
                " function () { performance.mark(); }, function () { new PerformanceMark('x', { detail: Symbol() }); },"
                " function () { new PerformanceMeasure(); }].forEach(function (f) {"
                " try { f(); names.push('none'); } catch (e) { names.push(e.name); } }); names.join()",
           "SyntaxError,TypeError,TypeError,DataCloneError,TypeError", "mark_errors");
    EXPECT(tab, "performance.clearMarks(); performance.mark('s', { startTime: 10 }); performance.mark('e', { startTime: 25 });"
                "var a = performance.measure('a', 's', 'e'); var b = performance.measure('b', { start: 1, end: 4, detail: [7] });"
                "var c = performance.measure('c', { start: 2, duration: 3 }); var d = performance.measure('d', { duration: 3, end: 10 });"
                "var e = performance.measure('e', 's'); var f = performance.measure('f');"
                "[a instanceof PerformanceMeasure, a.entryType, a.startTime, a.duration, b.startTime, b.duration, b.detail[0], c.duration,"
                " d.startTime, e.startTime, f.startTime, a.detail].join()",
           "true,measure,10,15,1,3,7,3,7,10,0,", "measure_forms");
    EXPECT(tab, "var names = []; [function () { performance.measure('x', 'nope'); }, function () { performance.measure('x', { start: 1 }, 'e'); },"
                " function () { performance.measure('x', { start: 1, end: 2, duration: 1 }); }, function () { performance.measure('x', { detail: 1 }); },"
                " function () { performance.measure('x', { start: -1 }); }, function () { performance.measure('x', 's', -1); },"
                " function () { performance.measure('x', 51.15, 's'); }, function () { performance.measure('x', 'loadEventEnd'); }].forEach(function (f) {"
                " try { f(); names.push('none'); } catch (e) { names.push(e.name); } }); names.join()",
           "SyntaxError,TypeError,TypeError,TypeError,TypeError,SyntaxError,SyntaxError,InvalidAccessError", "measure_errors");
    EXPECT(tab, "[performance.measure('n', 'navigationStart').startTime, performance.getEntriesByType('mark').map(function (e) { return e.name; }).join('+'),"
                " performance.getEntriesByName('a', 'measure').length, performance.getEntries().filter(function (e) { return e.entryType === 'measure'; }).length,"
                " performance.getEntries()[0].entryType].join()",
           "0,s+e,1,7,navigation", "timeline_queries_sorted");
    EXPECT(tab, "performance.clearMarks('s'); var left = performance.getEntriesByType('mark').length; performance.clearMarks();"
                "performance.clearMeasures('a'); var measures = performance.getEntriesByType('measure').length; performance.clearMeasures();"
                "[left, performance.getEntriesByType('mark').length, measures, performance.getEntriesByType('measure').length].join()",
           "1,0,6,0", "clear_marks_and_measures");
    // #161: Taboola's loader calls setResourceTimingBufferSize unguarded before its first
    // request; without it the request path threw and the widget was never asked for.
    EXPECT(tab, "var names = [typeof performance.setResourceTimingBufferSize, typeof performance.clearResourceTimings,"
                " String(performance.setResourceTimingBufferSize(performance.getEntries().length + 1000)), String(performance.clearResourceTimings())];"
                "try { performance.setResourceTimingBufferSize(); names.push('none'); } catch (e) { names.push(e.name); } names.join()",
           "function,function,undefined,undefined,TypeError", "resource_timing_buffer_controls");
    EXPECT(tab, "var seen = []; var o = new PerformanceObserver(function (list) { seen.push(list.getEntries().map(function (e) { return e.entryType + ':' + e.name; }).join('+')); });"
                "o.observe({ entryTypes: ['mark', 'measure'] }); performance.mark('one'); performance.measure('two', 'one'); seen.length",
           "0", "observer_mark_measure_is_a_task");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.join()", "mark:one+measure:two", "observer_gets_mark_and_measure");
    EXPECT(tab, "var late = []; new PerformanceObserver(function (list) { late.push(list.getEntries().map(function (e) { return e.name; }).join('+')); })"
                ".observe({ type: 'mark', buffered: true }); var none = []; new PerformanceObserver(function (list) { none.push(1); })"
                ".observe({ type: 'mark' }); late.length",
           "0", "observer_buffered_mark_is_a_task");
    js_tab_run_timers(tab);
    EXPECT(tab, "[late.join(), none.length].join('|')", "one|0", "observer_buffered_mark_replay");
    char *console = take_console(tab);
    check(strstr(console, "no supported entry type") == NULL, "no_unsupported_mark_warning", console);
    free(console);
    js_tab_destroy(tab);
}

static void test_dom_exception(JsProcess *process)
{
    JsTab *tab = js_tab_create(process);
    static const char html[] = "<p>x</p>";
    js_tab_navigate(tab, html_parse(html, sizeof html - 1), "https://example.com/");
    EXPECT(tab, "var e = new DOMException('m', 'NotFoundError'); [e instanceof Error, e.name, e.message, e.code, DOMException.NOT_FOUND_ERR, "
                "String(e), Object.prototype.hasOwnProperty.call(e, 'name'), new DOMException().name, new DOMException('', 'EncodingError').code].join()",
           "true,NotFoundError,m,8,8,NotFoundError: m,false,Error,0", "dom_exception_constructor");
    EXPECT(tab, "try { document.body.appendChild(document.documentElement); 'no throw' } catch (e) { [e.constructor === DOMException, e.name, e.code].join() }",
           "true,HierarchyRequestError,3", "native_dom_error_is_dom_exception");
    EXPECT(tab, "try { customElements.define('nodash', class extends HTMLElement {}); 'no throw' } catch (e) { [e instanceof DOMException, e.code].join() }",
           "true,12", "module_dom_error_is_dom_exception");
    EXPECT(tab, "['1x', '-x', 'a b', 'a/b', ':x', '_x', '\\u00e9x', 'a<b', 'x:y', '_a!'].map(function (name) {"
                " try { document.createElement(name); return 'ok'; } catch (e) { return e.name[0]; } }).join()",
           "I,I,I,I,ok,ok,ok,ok,ok,I", "create_element_name_rules");
    js_tab_destroy(tab);
}

// #185: standard APIs a real browser on a machine without the hardware still has, and that
// challenge widgets read. Each answers what such a browser answers: nothing granted, no
// devices, no GPU context. Nothing here invents a device or a reading.
static void test_permissions(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://example.com/");
    EXPECT(tab, "var seen = [];"
                "['geolocation', 'notifications', 'camera', 'microphone', 'push', 'persistent-storage'].forEach(function (name) {"
                " navigator.permissions.query({ name: name }).then(function (status) {"
                "  seen.push(name + ':' + status.state + ':' + (status instanceof PermissionStatus) + ':' + status.name); }); });"
                "navigator.permissions.query({ name: 'no-such-permission' }).catch(function (e) { seen.push('unknown:' + e.name); });"
                "navigator.permissions.query().catch(function (e) { seen.push('none:' + e.name); });"
                "[typeof Permissions, typeof PermissionStatus, navigator.permissions instanceof Permissions, navigator.permissions === navigator.permissions,"
                " Object.prototype.toString.call(navigator.permissions)].join()",
           "function,function,true,true,[object Permissions]", "permissions_interfaces");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.sort().join(' ')",
           "camera:prompt:true:camera geolocation:prompt:true:geolocation microphone:prompt:true:microphone none:TypeError "
           "notifications:denied:true:notifications persistent-storage:prompt:true:persistent-storage push:prompt:true:push unknown:TypeError",
           "permissions_query_prompt_and_unknown_rejects");
    EXPECT(tab, "var status; navigator.permissions.query({ name: 'camera' }).then(function (s) { status = s; });"
                "typeof PermissionStatus", "function", "permissions_status_setup");
    js_tab_run_timers(tab);
    EXPECT(tab, "var fired = 0; status.onchange = function () { fired++; }; status.addEventListener('change', function () { fired++; });"
                "[status instanceof EventTarget, status.onchange !== null, fired, (function () { try { new PermissionStatus(); } catch (e) { return e.name; } })(),"
                " (function () { try { new Permissions(); } catch (e) { return e.name; } })()].join()",
           "true,true,0,TypeError,TypeError", "permissions_status_is_event_target_and_illegal_constructor");
    js_tab_destroy(tab);
}

static void test_media_devices(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://example.com/");
    EXPECT(tab, "var seen = [];"
                "navigator.mediaDevices.enumerateDevices().then(function (list) { seen.push('devices:' + Array.isArray(list) + ':' + list.length); });"
                "navigator.mediaDevices.getUserMedia({ video: true }).then(function () { seen.push('granted'); }, function (e) {"
                " seen.push('gum:' + e.name + ':' + (e instanceof DOMException) + ':' + e.code); });"
                "navigator.mediaDevices.getUserMedia({}).catch(function (e) { seen.push('empty:' + e.name); });"
                "[typeof MediaDevices, navigator.mediaDevices instanceof MediaDevices, navigator.mediaDevices instanceof EventTarget,"
                " navigator.mediaDevices === navigator.mediaDevices, Object.prototype.toString.call(navigator.mediaDevices),"
                " typeof navigator.mediaDevices.getSupportedConstraints(), 'getDisplayMedia' in navigator.mediaDevices].join()",
           "function,true,true,true,[object MediaDevices],object,false", "media_devices_interface");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.join(' ')", "devices:true:0 gum:NotFoundError:true:8 empty:TypeError", "media_devices_empty_and_not_found");
    EXPECT(tab, "var heard = 0; navigator.mediaDevices.addEventListener('devicechange', function () { heard++; });"
                "navigator.mediaDevices.ondevicechange = function () {}; [heard, (function () { try { new MediaDevices(); } catch (e) { return e.name; } })()].join()",
           "0,TypeError", "media_devices_event_target");
    js_tab_destroy(tab);
    // [SecureContext]: an http page has neither the attribute nor the interface's methods.
    tab = open(process, "<p>x</p>", "http://example.com/");
    EXPECT(tab, "[navigator.mediaDevices, 'mediaDevices' in navigator, typeof navigator.getGamepads].join()", ",false,undefined",
           "media_devices_and_gamepads_need_secure_context");
    EXPECT(tab, "typeof navigator.permissions", "object", "permissions_available_on_insecure_pages");
    js_tab_destroy(tab);
}

static void test_webgl_interfaces(JsProcess *process)
{
    JsTab *tab = open(process, "<canvas id=c></canvas>", "https://example.com/");
    EXPECT(tab, "var c = document.getElementById('c');"
                "[typeof WebGLRenderingContext, typeof WebGL2RenderingContext,"
                " ['webgl', 'experimental-webgl', 'webgl2', 'no-such-context', 'bitmaprenderer', ''].map(function (kind) { return c.getContext(kind); }).join('|'),"
                " [WebGLRenderingContext, WebGL2RenderingContext].map(function (type) { try { new type(); return 'no throw'; } catch (e) { return e.name + ':' + e.message; } }).join(),"
                " Object.prototype.toString.call(WebGLRenderingContext.prototype), c.getContext('2d') instanceof CanvasRenderingContext2D].join()",
           "function,function,|||||,TypeError:Illegal constructor,TypeError:Illegal constructor,[object WebGLRenderingContext],true", "webgl_interfaces_and_null_contexts");
    EXPECT(tab, "var again = document.createElement('canvas'); again.getContext('webgl2') === null && again.getContext('2d') !== null", "true",
           "webgl_null_does_not_block_2d");
    js_tab_destroy(tab);
}

static void test_canvas_gradient(JsProcess *process)
{
    JsTab *tab = open(process, "<canvas id=c></canvas>", "https://example.com/");
    EXPECT(tab, "var x = document.getElementById('c').getContext('2d');"
                "var linear = x.createLinearGradient(0, 0, 10, 0); var radial = x.createRadialGradient(0, 0, 1, 5, 5, 9);"
                "[typeof CanvasGradient, linear instanceof CanvasGradient, radial instanceof CanvasGradient, typeof linear.addColorStop,"
                " linear.addColorStop(0, 'red'), linear.addColorStop(1, 'blue'),"
                " (function () { try { linear.addColorStop(2, 'red'); } catch (e) { return e.name; } })(),"
                " (function () { try { new CanvasGradient(); } catch (e) { return e.name; } })(),"
                " Object.prototype.toString.call(linear), typeof CanvasPattern, x.createPattern(document.getElementById('c'), 'repeat') instanceof CanvasPattern].join()",
           "function,true,true,function,,,IndexSizeError,TypeError,[object CanvasGradient],function,true", "canvas_gradient_interface");
    EXPECT(tab, "x.fillStyle = linear; x.fillRect(0, 0, 4, 4); x.fillStyle === linear", "true", "canvas_gradient_as_fill_style");
    js_tab_destroy(tab);
}

static void test_gamepads(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://example.com/");
    EXPECT(tab, "var pads = navigator.getGamepads(); [Array.isArray(pads), pads.length, 'getBattery' in navigator, typeof navigator.getBattery].join()",
           "true,0,false,undefined", "gamepads_empty_and_battery_stays_absent");
    js_tab_destroy(tab);
}

// Trusted Types (W3C spec): the factory, policies, the three wrapper types, and sinks that take
// the wrapper where a string goes. Enforcement of require-trusted-types-for is not done.
static void test_trusted_types(JsProcess *process)
{
    JsTab *tab = open(process, "<div id=d></div><iframe id=f></iframe>", "https://example.com/");
    EXPECT(tab, "[typeof trustedTypes, typeof TrustedTypePolicyFactory, typeof TrustedTypePolicy, typeof TrustedHTML, typeof TrustedScript, typeof TrustedScriptURL,"
                " trustedTypes instanceof TrustedTypePolicyFactory, trustedTypes === window.trustedTypes, Object.prototype.toString.call(trustedTypes),"
                " trustedTypes.defaultPolicy, (function () { try { new TrustedHTML(); } catch (e) { return e.name; } })(),"
                " (function () { try { new TrustedTypePolicy(); } catch (e) { return e.name; } })()].join()",
           "object,function,function,function,function,function,true,true,[object TrustedTypePolicyFactory],,TypeError,TypeError", "trusted_types_interfaces");
    EXPECT(tab, "var log = [];"
                "var policy = trustedTypes.createPolicy('app', {"
                " createHTML: function (input, a, b) { log.push('html:' + input + ':' + a + ':' + b); return input.toUpperCase(); },"
                " createScript: function (input) { return 'script(' + input + ')'; },"
                " createScriptURL: function (input) { return 'https://example.com/' + input; } });"
                "var html = policy.createHTML('<b>x</b>', 1, 2); var script = policy.createScript('s'); var url = policy.createScriptURL('a.js');"
                "[policy instanceof TrustedTypePolicy, policy.name, html instanceof TrustedHTML, script instanceof TrustedScript, url instanceof TrustedScriptURL,"
                " String(html), String(script), String(url), html.toString(), JSON.stringify(html), '' + url, log.join(),"
                " Object.prototype.toString.call(html), Object.prototype.toString.call(script), Object.prototype.toString.call(url)].join('|')",
           "true|app|true|true|true|<B>X</B>|script(s)|https://example.com/a.js|<B>X</B>|\"<B>X</B>\"|https://example.com/a.js|html:<b>x</b>:1:2|"
           "[object TrustedHTML]|[object TrustedScript]|[object TrustedScriptURL]", "trusted_types_policy_wraps_callback_results");
    EXPECT(tab, "[trustedTypes.isHTML(html), trustedTypes.isHTML(script), trustedTypes.isHTML('<b>'), trustedTypes.isScript(script), trustedTypes.isScript(url),"
                " trustedTypes.isScriptURL(url), trustedTypes.isScriptURL('x'), trustedTypes.isHTML({ toString: function () { return 'x'; } }),"
                " String(trustedTypes.emptyHTML), String(trustedTypes.emptyScript), trustedTypes.emptyHTML instanceof TrustedHTML,"
                " trustedTypes.emptyScript instanceof TrustedScript, trustedTypes.emptyHTML === trustedTypes.emptyHTML].join()",
           "true,false,false,true,false,true,false,false,,,true,true,true", "trusted_types_is_and_empty");
    EXPECT(tab, "var bare = trustedTypes.createPolicy('bare', {});"
                "[bare.name, ['createHTML', 'createScript', 'createScriptURL'].map(function (name) {"
                "  try { bare[name]('x'); return 'no throw'; } catch (e) { return e.name; } }).join(),"
                " (function () { try { trustedTypes.createPolicy(); } catch (e) { return e.name; } })(),"
                " trustedTypes.createPolicy('bare', {}) instanceof TrustedTypePolicy, trustedTypes.createPolicy('noRules').name].join('|')",
           "bare|TypeError,TypeError,TypeError|TypeError|true|noRules", "trusted_types_missing_callbacks_throw");
    EXPECT(tab, "var thrower = trustedTypes.createPolicy('thrower', { createHTML: function () { throw new RangeError('mine'); } });"
                "[(function () { try { thrower.createHTML('x'); } catch (e) { return e.name + ':' + e.message; } })(),"
                " trustedTypes.defaultPolicy,"
                " trustedTypes.createPolicy('default', { createHTML: function (s) { return 'd' + s; } }) === trustedTypes.defaultPolicy,"
                " trustedTypes.defaultPolicy.name, trustedTypes.defaultPolicy.createHTML('x').toString(),"
                " (function () { try { trustedTypes.createPolicy('default', {}); } catch (e) { return e.name; } })()].join('|')",
           "RangeError:mine||true|default|dx|TypeError", "trusted_types_default_policy_and_callback_errors");
    EXPECT(tab, "[trustedTypes.getPropertyType('div', 'innerHTML'), trustedTypes.getPropertyType('script', 'src'), trustedTypes.getPropertyType('script', 'text'),"
                " trustedTypes.getPropertyType('iframe', 'srcdoc'), trustedTypes.getPropertyType('div', 'title'),"
                " trustedTypes.getAttributeType('script', 'src'), trustedTypes.getAttributeType('div', 'onclick'), trustedTypes.getAttributeType('img', 'src'),"
                " trustedTypes.getAttributeType('iframe', 'srcdoc')].join()",
           "TrustedHTML,TrustedScriptURL,TrustedScript,TrustedHTML,,TrustedScriptURL,TrustedScript,,TrustedHTML", "trusted_types_sink_types");
    EXPECT(tab, "var d = document.getElementById('d'); d.innerHTML = html; var a = d.innerHTML; d.insertAdjacentHTML('beforeend', html);"
                "var b = d.innerHTML; var s = document.createElement('script'); s.src = url; s.text = script; var f = document.getElementById('f'); f.setAttribute('srcdoc', html);"
                "d.setAttribute('title', url);"
                "[a, b, s.getAttribute('src'), s.text, f.getAttribute('srcdoc'), d.getAttribute('title')].join('|')",
           "<b>X</b>|<b>X</b><b>X</b>|https://example.com/a.js|script(s)|<B>X</B>|https://example.com/a.js", "trusted_types_sinks_stringify");
    // eval takes a TrustedScript for its text (Cloudflare's widget evals policy.createScript(source) and
    // needs the function that source declares). Plain objects and strings keep their old answers.
    EXPECT(tab, "var made = trustedTypes.createPolicy('evaluator', { createScript: function (source) { return source; } });"
                "var declared = (0, eval)(made.createScript('function trustedDeclared() { return 7; } trustedDeclared() + 1'));"
                "(function () { var local = 5; return eval(made.createScript('local * 2')); })() + ',' + declared + ',' + typeof trustedDeclared",
           "10,8,function", "trusted_types_eval_takes_a_trusted_script");
    EXPECT(tab, "var plain = { toString: function () { return '1 + 1'; } };"
                "[eval(plain) === plain, eval('2 + 3'), eval(trustedTypes.emptyScript), eval(trustedTypes.emptyHTML) === trustedTypes.emptyHTML,"
                " (0, eval)(made.createScript('')) === undefined,"
                " (function () { try { eval(made.createScript('throw new RangeError(1)')); } catch (e) { return e.name; } })()].join()",
           "true,5,,true,true,RangeError", "trusted_types_eval_leaves_other_objects_alone");
    // The widget's other two uses: a Worker made from a TrustedScriptURL of a blob, and Function(trustedScript).
    EXPECT(tab, "var blobUrl = URL.createObjectURL(new Blob(['postMessage(1)'], { type: 'text/javascript' }));"
                "var plainPolicy = trustedTypes.createPolicy('plain', { createScriptURL: function (s) { return s; }, createScript: function (s) { return s; } });"
                "var worker = new Worker(plainPolicy.createScriptURL(blobUrl));"
                "[worker instanceof Worker, new Function(plainPolicy.createScript('return 41 + 1'))()].join()",
           "true,42", "trusted_types_worker_and_function_take_wrappers");
    js_tab_destroy(tab);
}

// #190: navigator.storage (StorageManager) on secure pages only. usage is the bytes the origin
// holds in Web Storage (key + value, local and session), quota the two caps the engine really
// enforces (5 MiB per origin and area); nothing is persistent, so persisted() and persist() say no.
static void test_storage_manager(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://example.com/");
    EXPECT(tab, "var seen = [];"
                "[typeof StorageManager, navigator.storage instanceof StorageManager, navigator.storage === navigator.storage,"
                " Object.prototype.toString.call(navigator.storage), 'storage' in navigator,"
                " (function () { try { new StorageManager(); } catch (e) { return e.name; } })()].join()",
           "function,true,true,[object StorageManager],true,TypeError", "storage_manager_interface");
    EXPECT(tab, "navigator.storage.estimate().then(function (e) { seen.push('e0:' + e.usage + ':' + e.quota + ':' + Object.keys(e).sort().join('/')); });"
                "navigator.storage.persisted().then(function (v) { seen.push('persisted:' + v); });"
                "navigator.storage.persist().then(function (v) { seen.push('persist:' + v); });"
                "localStorage.setItem('abc', 'defgh'); sessionStorage.setItem('k', 'vv');"
                "navigator.storage.estimate().then(function (e) { seen.push('e1:' + e.usage); });"
                "StorageManager.prototype.estimate.call({}).catch(function (e) { seen.push('brand:' + e.name); }); 'ok'",
           "ok", "storage_manager_calls");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.join(' ')",
           "e0:0:10485760:quota/usage persisted:false persist:false e1:11 brand:TypeError", "storage_manager_estimate_persisted_persist");
    js_tab_destroy(tab);
    tab = open(process, "<p>x</p>", "http://example.com/");
    EXPECT(tab, "['storage' in navigator, typeof navigator.storage].join()", "false,undefined", "storage_manager_secure_contexts_only");
    js_tab_destroy(tab);
}

// #190: the Notification interface exists and nothing can be shown: permission is "denied", a
// request resolves "denied" (also through the legacy callback), construction throws as it does in
// browsers with no notification support, and Permissions says the same as Notification.permission
// (a mismatch between the two is how pages spot a headless browser).
static void test_notification(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://example.com/");
    EXPECT(tab, "var seen = [];"
                "[typeof Notification, Notification.permission, Notification.prototype instanceof EventTarget,"
                " Object.prototype.toString.call(Notification.prototype),"
                " (function () { try { new Notification('hi'); } catch (e) { return e.name + ':' + (e instanceof TypeError); } return 'no throw'; })(),"
                " (function () { try { Notification('hi'); } catch (e) { return e.name; } })()].join()",
           "function,denied,true,[object Notification],TypeError:true,TypeError", "notification_interface_and_permission");
    EXPECT(tab, "Notification.requestPermission().then(function (p) { seen.push('promise:' + p); });"
                "Notification.requestPermission(function (p) { seen.push('callback:' + p); }).then(function (p) { seen.push('callback-promise:' + p); });"
                "navigator.permissions.query({ name: 'notifications' }).then(function (s) { seen.push('query:' + s.state); }); 'ok'",
           "ok", "notification_request_permission_calls");
    js_tab_run_timers(tab);
    EXPECT(tab, "seen.sort().join(' ')", "callback-promise:denied callback:denied promise:denied query:denied", "notification_request_permission_denied");
    js_tab_destroy(tab);
}

// #190: PerformanceNavigationTiming.serverTiming (PerformanceResourceTiming) is a frozen array of
// PerformanceServerTiming {name, duration, description} parsed from the document's Server-Timing
// response header(s); [] when it sent none. Resource entries do not exist yet, so only the
// navigation entry carries it.
static void test_server_timing(JsProcess *process)
{
    JsTab *tab = open(process, "<p>x</p>", "https://example.com/");
    EXPECT(tab, "var n = performance.getEntriesByType('navigation')[0];"
                "[typeof PerformanceServerTiming, Array.isArray(n.serverTiming), n.serverTiming.length, Object.isFrozen(n.serverTiming),"
                " n.serverTiming === n.serverTiming, 'serverTiming' in PerformanceResourceTiming.prototype].join()",
           "function,true,0,true,true,true", "server_timing_empty_by_default");
    js_tab_destroy(tab);
    tab = js_tab_create(process);
    const char *header = "cache;desc=\"Cache Read\";dur=23.2, db;dur=53, app;dur=47.2;desc=a, bare, bad;dur=x, \"q\";dur=1";
    js_tab_set_server_timing(tab, header, strlen(header));
    const char *html = "<p>x</p>";
    js_tab_navigate(tab, html_parse(html, strlen(html)), "https://example.com/");
    EXPECT(tab, "var n = performance.getEntriesByType('navigation')[0]; var t = n.serverTiming;"
                "[t.length, t.map(function (e) { return e.name + '=' + e.duration + '/' + e.description; }).join(' '),"
                " t[0] instanceof PerformanceServerTiming, Object.prototype.toString.call(t[0]), JSON.stringify(t[0]),"
                " (function () { try { new PerformanceServerTiming(); } catch (e) { return e.name; } })()].join('|')",
           "5|cache=23.2/Cache Read db=53/ app=47.2/a bare=0/ bad=0/|true|[object PerformanceServerTiming]|"
           "{\"name\":\"cache\",\"duration\":23.2,\"description\":\"Cache Read\"}|TypeError",
           "server_timing_parsed_from_header");
    js_tab_destroy(tab);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    JsProcess *process = js_test_process_with_prelude(fixtures);
    test_fixture_page(process);
    test_window_and_navigator(process);
    test_location_and_history(process);
    test_viewport_and_screen(process);
    test_time_frames_microtasks(process, fixtures);
    test_storage(process);
    test_media_style_console(process);
    test_computed_style_values(process);
    test_missing_api_line(process);
    test_url(process);
    test_mutation_observer(process);
    test_current_script_null_outside(process);
    test_site_check_gaps(process);
    test_get_elements_by(process);
    test_document_collections(process);
    test_triage_dom_methods(process);
    test_dotnet_gaps(process);
    test_kagi_gaps(process);
    test_fetch_and_xhr(process);
    test_fetch_streams(process);
    test_fetch_clone_streamed_paces(process);
    test_event_source(process);
    test_element_load_stays_off_window(process);
    test_label_control_and_aria(process);
    test_reflected_per_interface(process);
    test_structured_clone(process);
    test_intl_and_timing(process);
    test_intl_display_names_list_format(process);
    test_web_crypto(process);
    test_challenge_reads(process);
    test_console_dirxml(process);
    test_speedometer_gaps(process);
    test_messaging(process);
    test_internal_tasks_ignore_page_timers(process);
    test_comments(process);
    test_element_ns(process);
    test_newssite_gaps(process);
    test_canvas(process);
    test_resize_observer(process);
    test_templates_and_tree_walker(process);
    test_event_target_and_style_sheets(process);
    test_shadow_dom(process);
    test_custom_elements(process);
    test_selection_and_range(process);
    test_shadow_styles(process);
    test_box_cache(process);
    test_progress_element(process);
    test_blob_download(process);
    test_insert_adjacent(process);
    test_hyperlink_utils(process);
    test_attribute_handlers(process);
    test_node_constructors_and_move_before(process);
    test_doctype_and_ready_state(process);
    test_customized_builtins(process);
    test_script_made_documents(process);
    test_form_data(process);
    test_sync_xhr(process);
    test_document_write(process);
    test_dom_exception(process);
    test_sahibinden_login(process);
    test_matches_selector_lifetime(process);
    test_user_timing(process);
    test_custom_element_define_order(process);
    test_processing_instruction_and_cdata(process);
    test_image_events(process);
    test_inserted_scripts(process);
    test_forms_module(process);
    test_attr_and_lists(process);
    test_inner_text(process);
    test_slots_and_composed_path(process);
    test_facebook_dataset(process);
    test_instanceof_interfaces(process);
    test_style_element_sheet(process);
    test_send_beacon(process);
    test_performance_observer(process);
    test_toggle_attribute(process);
    test_custom_element_form_fields(process);
    test_copy_commands(process);
    test_permissions(process);
    test_media_devices(process);
    test_webgl_interfaces(process);
    test_canvas_gradient(process);
    test_gamepads(process);
    test_trusted_types(process);
    test_storage_manager(process);
    test_notification(process);
    test_server_timing(process);
    js_process_destroy(process);
    return check_summary("web_globals");
}
