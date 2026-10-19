package dev.meliksah.browser;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.MalformedURLException;
import java.net.URL;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;

// Page-load lifetime: one fetch, its decoded HTML, and what the C parser pulled out of it
// (Dom.parsePage fills the second half). Built on a network thread; touches no UI and no JS.
//
// documentHandle is the one field with a lifetime longer than this object: it is a C
// Document that the tab adopts on the JS thread (or that MainActivity destroys there, if
// the load is stale by the time it lands). Zero once handed over or never parsed.
final class Page {
    final String requestedUrl;
    String finalUrl;
    int status;
    String error;
    String html = "";
    long documentHandle;
    String title = "";
    String baseHref;
    // A stored copy (PageStore) rather than a fresh fetch; fetchedAt is when it was fetched.
    boolean fromStore;
    long fetchedAt;
    // Every classic script in run order (Dom.parsePage), sources filled in by
    // PageScripts.fetch on the same network thread.
    final List<PageScripts.Script> scripts = new ArrayList<>();
    // <link rel=stylesheet> hrefs in document order (Dom.parsePage) and their fetched texts
    // (fetchStylesheets on the network thread; null where a fetch failed).
    final List<String> stylesheetHrefs = new ArrayList<>();
    final List<byte[]> stylesheets = new ArrayList<>();
    final List<String> stylesheetFailures = new ArrayList<>();
    // Shown before its external scripts arrived (MainActivity runs them when they do).
    boolean scriptsPending;

    void fetchStylesheets(List<String> failures) {
        fetchStylesheets(failures, null);
    }

    // Network thread, after Dom.parsePage: every linked stylesheet, in order. A failed one
    // is skipped (the page renders without it) and noted in failures. They are fetched in
    // parallel (fetchInParallel) and each distinct URL once: github.com links 28 sheets, 9
    // of them repeats, and one at a time they were most of its blank seconds.
    // A sheet linked twice is handed over at its last position only. That is the same
    // cascade: every rule of the earlier copy is beaten by the same rule in the later one,
    // which also beats whatever sits between them at equal specificity. It saves parsing
    // 3.4 MB of repeats on github.com. progress (any thread) hears the count fetched so far.
    void fetchStylesheets(List<String> failures, java.util.function.IntConsumer progress) {
        String base = baseUrl();
        int count = stylesheetHrefs.size();
        String[] urls = new String[count];
        java.util.Map<String, Integer> last = new java.util.HashMap<>();
        List<Integer> unique = new ArrayList<>();
        for (int index = 0; index < count; index++) {
            urls[index] = resolveLink(base, stylesheetHrefs.get(index));
            if (urls[index] != null && last.put(urls[index], index) == null) {
                unique.add(index);
            }
        }
        byte[][] texts = new byte[count][];
        String[] errors = new String[count];
        java.util.concurrent.atomic.AtomicInteger done = new java.util.concurrent.atomic.AtomicInteger();
        fetchInParallel(unique.size(), job -> {
            int index = unique.get(job);
            try {
                Page sheet = new Page(urls[index]);
                sheet.siteUrl = finalUrl;
                byte[] text = sheet.fetch("text/css,*/*;q=0.1", false);
                if (sheet.status >= 400) {
                    errors[index] = stylesheetHrefs.get(index) + ": HTTP " + sheet.status;
                } else {
                    texts[index] = text;
                }
            } catch (IOException | RuntimeException failure) {
                errors[index] = stylesheetHrefs.get(index) + ": " + failure.getMessage();
            }
            if (progress != null) {
                progress.accept(done.incrementAndGet());
            }
        });
        java.util.Map<String, Integer> first = new java.util.HashMap<>();
        for (int index : unique) {
            first.put(urls[index], index);
        }
        for (int index = 0; index < count; index++) {
            String url = urls[index];
            if (url == null) {
                stylesheets.add(null);
                continue;
            }
            int fetched = first.get(url);
            if (errors[fetched] != null && fetched == index) {
                failures.add(errors[fetched]);
            }
            stylesheets.add(last.get(url) == index ? texts[fetched] : null);
        }
    }

    // How many requests one page load has in flight at once: what browsers allow per host.
    static final int FETCH_PARALLELISM = 6;

    // Runs fetch(0) .. fetch(count - 1) on up to FETCH_PARALLELISM threads and returns when
    // all are done. The threads are page-load lifetime: made here, gone when this returns.
    // fetch must catch its own failures. An interrupt (the load was abandoned) stops waiting
    // and cancels what has not started.
    static void fetchInParallel(int count, java.util.function.IntConsumer fetch) {
        if (count <= 1) {
            for (int index = 0; index < count; index++) {
                fetch.accept(index);
            }
            return;
        }
        java.util.concurrent.ExecutorService pool = java.util.concurrent.Executors.newFixedThreadPool(Math.min(FETCH_PARALLELISM, count), runnable -> {
            Thread thread = new Thread(runnable, "page-fetch");
            thread.setDaemon(true);
            return thread;
        });
        try {
            List<java.util.concurrent.Future<?>> jobs = new ArrayList<>();
            for (int index = 0; index < count; index++) {
                int job = index;
                jobs.add(pool.submit(() -> fetch.accept(job)));
            }
            for (java.util.concurrent.Future<?> job : jobs) {
                job.get();
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
        } catch (java.util.concurrent.ExecutionException failure) {
            // fetch catches its own; a RuntimeException here leaves that slot empty.
        } finally {
            pool.shutdownNow();
        }
    }

    // Sent on every request, and what navigator.userAgent says (the prelude's environment):
    // a page comparing the two must see the same string. MainActivity replaces it once per
    // process with chromeUserAgent(release, model); the default is what host tests send.
    // Sites (Google first) treat an unknown UA as a bot: "dev.meliksah.browser/0.5" got the
    // owner the unusual-traffic CAPTCHA page.
    static volatile String userAgent = chromeUserAgent("16", "Linux");

    // Chrome's stable major in 2026-10, counted from the 4-week release train (not looked
    // up: no network check here). It goes stale: sites gate
    // features on it, and a Chrome too old for them is what a stale number looks like.
    static final int CHROME_MAJOR = 153;

    static String chromeUserAgent(String release, String model) {
        String cleanModel = model == null || model.isEmpty() ? "K" : model.replace(';', ' ').replace(')', ' ').trim();
        return "Mozilla/5.0 (Linux; Android " + release + "; " + cleanModel + ") AppleWebKit/537.36 (KHTML, like Gecko) Chrome/"
            + CHROME_MAJOR + ".0.0.0 Mobile Safari/537.36";
    }

    // From the device's locale list, the same list navigator.languages gives (MainActivity
    // builds both from it): "tr-TR,tr;q=0.9,en-US;q=0.8,en;q=0.7".
    static volatile String acceptLanguage = "en-US,en;q=0.9";

    static String acceptLanguageFrom(List<String> tags) {
        StringBuilder header = new StringBuilder();
        int quality = 10;
        for (String tag : tags) {
            if (tag == null || tag.isEmpty() || tag.indexOf(',') >= 0 || tag.indexOf(';') >= 0) {
                continue;
            }
            if (header.length() > 0) {
                header.append(',');
            }
            header.append(tag);
            if (quality < 10) {
                header.append(";q=0.").append(quality);
            }
            if (quality > 1) {
                quality--;
            }
        }
        return header.length() > 0 ? header.toString() : "en-US,en;q=0.9";
    }

    // What Chrome sends for a document (minus signed exchanges, which we cannot read).
    static final String ACCEPT_DOCUMENT = "text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,*/*;q=0.8";

    // The process cookie jar's owner (JsEngine.processCreate), 0 until MainActivity has it;
    // with 0 no cookies are sent or kept (host tests that load no native library).
    static volatile long cookieProcess;

    // The document whose request this is, for the third-party rule; null for a top-level
    // navigation (the URL is its own site).
    String siteUrl;

    private static final int MAXIMUM_BODY_BYTES = 5 * 1024 * 1024;
    private static final int MAXIMUM_REDIRECTS = 10;
    private static final int TIMEOUT_MS = 15000;

    private Page(String requestedUrl) {
        this.requestedUrl = requestedUrl;
        this.finalUrl = requestedUrl;
    }

    // ---- forms and search (milestone 5) -------------------------------------------------

    // Where a form submission goes. action is the raw attribute (empty means the document
    // itself), resolved like a link against the page's base. GET replaces the query with
    // the encoded entries and drops the fragment (the HTML spec's "mutate action URL");
    // POST keeps the URL as it is and sends encoded as the body. null when the action is
    // not http(s).
    static String submissionUrl(String base, String action, String encoded, boolean isPost) {
        String resolved = action.trim().isEmpty() ? base : resolveLink(base, action);
        if (resolved == null) {
            return null;
        }
        if (isPost) {
            return resolved;
        }
        int cut = resolved.length();
        int fragment = resolved.indexOf('#');
        if (fragment >= 0) {
            cut = fragment;
        }
        int query = resolved.indexOf('?');
        if (query >= 0 && query < cut) {
            cut = query;
        }
        return resolved.substring(0, cut) + "?" + encoded;
    }

    static final String[] SEARCH_ENGINE_NAMES = {"Google", "DuckDuckGo"};

    // The engine's result page for query. DuckDuckGo uses its HTML endpoint, the one made
    // for clients without full JavaScript (its main page needs much more script than this
    // browser runs).
    static String searchUrl(int engine, String query) {
        String encoded = urlEncode(query.trim());
        if (engine == Session.SEARCH_DUCKDUCKGO) {
            return "https://html.duckduckgo.com/html/?q=" + encoded;
        }
        return "https://www.google.com/search?q=" + encoded;
    }

    // application/x-www-form-urlencoded with UTF-8, byte for byte the C encoder's rules
    // (src/c/form.c): alphanumerics and *-._ stay, space is '+', the rest is %XX.
    static String urlEncode(String text) {
        byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
        StringBuilder output = new StringBuilder(bytes.length * 3);
        for (byte value : bytes) {
            int unsigned = value & 0xFF;
            boolean keep = (unsigned >= 'a' && unsigned <= 'z') || (unsigned >= 'A' && unsigned <= 'Z')
                    || (unsigned >= '0' && unsigned <= '9') || unsigned == '*' || unsigned == '-' || unsigned == '.' || unsigned == '_';
            if (keep) {
                output.append((char) unsigned);
            } else if (unsigned == ' ') {
                output.append('+');
            } else {
                output.append('%').append(Character.toUpperCase(Character.forDigit(unsigned >> 4, 16)))
                        .append(Character.toUpperCase(Character.forDigit(unsigned & 15, 16)));
            }
        }
        return output.toString();
    }

    // What the URL bar does with typed text: an address when it looks like one (a scheme,
    // localhost, an IPv4 address, or a dotted host ending in a letter label, with no
    // spaces), otherwise a search. "merhaba dünya", "1.5" and "foo" search; "example.com",
    // "example.com/a b" (space after the host) and "http://x" navigate.
    static String typedToUrl(String typed, int engine) {
        String trimmed = typed.trim();
        if (trimmed.isEmpty()) {
            return null;
        }
        if (looksLikeAddress(trimmed)) {
            String url = normalizeTypedUrl(trimmed);
            if (url != null) {
                return url;
            }
        }
        return searchUrl(engine, trimmed);
    }

    static boolean looksLikeAddress(String trimmed) {
        int schemeEnd = trimmed.indexOf("://");
        if (schemeEnd > 0) {
            String scheme = trimmed.substring(0, schemeEnd).toLowerCase(Locale.ROOT);
            return scheme.equals("http") || scheme.equals("https");
        }
        int hostEnd = trimmed.length();
        for (int index = 0; index < trimmed.length(); index++) {
            char character = trimmed.charAt(index);
            if (character == '/' || character == '?' || character == '#') {
                hostEnd = index;
                break;
            }
        }
        String host = trimmed.substring(0, hostEnd);
        if (host.isEmpty() || host.chars().anyMatch(Character::isWhitespace)) {
            return false;
        }
        int port = host.lastIndexOf(':');
        if (port >= 0) {
            String digits = host.substring(port + 1);
            if (digits.isEmpty() || !digits.chars().allMatch(Character::isDigit)) {
                return false;
            }
            host = host.substring(0, port);
        }
        if (host.equalsIgnoreCase("localhost")) {
            return true;
        }
        String[] labels = host.split("\\.", -1);
        if (labels.length < 2) {
            return false;
        }
        for (String label : labels) {
            if (label.isEmpty()) {
                return false;
            }
        }
        if (labels.length == 4 && Arrays.stream(labels).allMatch(label -> label.chars().allMatch(Character::isDigit))) {
            return true;
        }
        String last = labels[labels.length - 1];
        return last.length() >= 2 && last.chars().allMatch(Character::isLetter);
    }

    // Typed text to an absolute URL. A bare host ("example.com", "example.com/path") gets
    // https://. Returns null for something that still is not a URL.
    static String normalizeTypedUrl(String typed) {
        String trimmed = typed.trim();
        if (trimmed.isEmpty()) {
            return null;
        }
        String candidate = trimmed.contains("://") ? trimmed : "https://" + trimmed;
        try {
            URL parsed = new URL(candidate);
            String protocol = parsed.getProtocol();
            if (!protocol.equals("http") && !protocol.equals("https")) {
                return null;
            }
            if (parsed.getHost().isEmpty()) {
                return null;
            }
            return parsed.toString();
        } catch (IOException malformed) {
            return null;
        }
    }

    // A link's href against the page's base (the page URL, or its <base href> resolved
    // against the page URL). Returns null for anything that is not http(s) once resolved:
    // javascript:, mailto:, data:, garbage. The URL spec strips leading/trailing
    // whitespace and drops tabs and newlines anywhere, so hrefs split across source lines
    // still work.
    static String resolveLink(String base, String href) {
        if (base == null || href == null) {
            return null;
        }
        String cleaned = href.replaceAll("[\\t\\n\\r]", "").trim();
        if (cleaned.startsWith("?")) {
            // java.net.URL follows RFC 2396 here and drops the last path segment
            // ("/a/b.html" + "?p=2" -> "/a/?p=2"); RFC 3986 and every browser keep it.
            int cut = base.length();
            int query = base.indexOf('?');
            int fragment = base.indexOf('#');
            if (query >= 0) {
                cut = query;
            }
            if (fragment >= 0 && fragment < cut) {
                cut = fragment;
            }
            cleaned = base.substring(0, cut) + cleaned;
        }
        try {
            URL resolved = new URL(new URL(base), cleaned);
            String protocol = resolved.getProtocol();
            if (!protocol.equals("http") && !protocol.equals("https")) {
                return null;
            }
            if (resolved.getHost().isEmpty()) {
                return null;
            }
            return resolved.toString();
        } catch (MalformedURLException | RuntimeException malformed) {
            return null;
        }
    }

    // The URL links on this page resolve against.
    String baseUrl() {
        if (baseHref != null) {
            String resolved = resolveLink(finalUrl, baseHref);
            if (resolved != null) {
                return resolved;
            }
        }
        return finalUrl;
    }

    static Page load(String url) {
        return load(url, null);
    }

    // postBody: a form's urlencoded entries, sent as POST to url; null for a GET.
    static Page load(String url, byte[] postBody) {
        Page page = new Page(url);
        page.postBody = postBody;
        try {
            byte[] body = page.fetch(ACCEPT_DOCUMENT, true);
            Charset charset = page.charset != null ? page.charset : StandardCharsets.UTF_8;
            page.html = new String(body, charset);
        } catch (IOException | RuntimeException failure) {
            page.error = failure.getClass().getSimpleName() + ": " + failure.getMessage();
        }
        return page;
    }

    // An external script's text: same redirects, caps and timeouts as a page. An HTTP error
    // status is a failure here (a 404 page is not JavaScript).
    static String fetchScript(String url) throws IOException {
        return fetchScript(url, null);
    }

    // siteUrl: the page the script is for (its cookies; a third-party script gets none).
    static String fetchScript(String url, String siteUrl) throws IOException {
        Page page = new Page(url);
        page.siteUrl = siteUrl;
        byte[] body = page.fetch("*/*", false);
        if (page.status >= 400) {
            throw new IOException("HTTP " + page.status);
        }
        Charset charset = page.charset != null ? page.charset : StandardCharsets.UTF_8;
        return new String(body, charset);
    }

    // An image's bytes (milestone 6): same redirects, caps, cookies and timeouts as a page.
    static byte[] fetchImage(String url, String siteUrl) throws IOException {
        Page page = new Page(url);
        page.siteUrl = siteUrl;
        byte[] body = page.fetch("image/avif,image/webp,image/apng,image/*,*/*;q=0.8", false);
        if (page.status >= 400) {
            throw new IOException("HTTP " + page.status);
        }
        return body;
    }

    // data:[<type>][;base64],<data> -> bytes; null when it is not a data URL we can read.
    static byte[] dataUrlBytes(String url) {
        if (url == null || !url.regionMatches(true, 0, "data:", 0, 5)) {
            return null;
        }
        int comma = url.indexOf(',');
        if (comma < 0) {
            return null;
        }
        String header = url.substring(5, comma).toLowerCase(Locale.ROOT);
        String payload = url.substring(comma + 1);
        try {
            if (header.endsWith(";base64")) {
                return java.util.Base64.getMimeDecoder().decode(payload.replace("%2B", "+").replace("%2F", "/").replace("%3D", "="));
            }
            return java.net.URLDecoder.decode(payload.replace("+", "%2B"), "ISO-8859-1").getBytes(StandardCharsets.ISO_8859_1);
        } catch (IllegalArgumentException | java.io.UnsupportedEncodingException malformed) {
            return null;
        }
    }

    // A page from the store: shown at once, then replaced when the network answers.
    static Page fromStored(String url, PageStore.Stored stored) {
        Page page = new Page(url);
        page.finalUrl = stored.finalUrl;
        page.status = 200;
        page.html = stored.html;
        page.fromStore = true;
        page.fetchedAt = stored.fetchedAt;
        return page;
    }

    // For tests and for pages the shell writes itself (errors, "not a web address").
    static Page fromHtml(String url, String html) {
        Page page = new Page(url);
        page.html = html;
        return page;
    }

    // A small page explaining what went wrong, rendered by the same parser and layout as
    // any other page so there is one drawing path.
    static Page message(String url, String heading, String detail) {
        String html = "<!doctype html><title>" + escapeHtml(heading) + "</title><h2>" + escapeHtml(heading) + "</h2><p>"
            + escapeHtml(detail).replace("\n", "<br>") + "</p>";
        return fromHtml(url, html);
    }

    static String escapeHtml(String text) {
        StringBuilder output = new StringBuilder(text.length() + 16);
        for (int index = 0; index < text.length(); index++) {
            char character = text.charAt(index);
            switch (character) {
                case '&':
                    output.append("&amp;");
                    break;
                case '<':
                    output.append("&lt;");
                    break;
                case '>':
                    output.append("&gt;");
                    break;
                case '"':
                    output.append("&quot;");
                    break;
                default:
                    output.append(character);
            }
        }
        return output.toString();
    }

    // null only until fetch() decides; load() falls back to UTF-8.
    private Charset charset;
    // A form POST's body for the first request; a 301/302/303 answer turns it into a GET
    // (what browsers do), 307/308 repeat it.
    private byte[] postBody;

    // HttpURLConnection only follows redirects that keep the protocol, so http -> https
    // (the most common one) would stop dead. Redirects are followed here instead.
    // sniffMeta: look for <meta charset> when the header names none (HTML only; a script
    // that mentions "charset=" must not pick its own encoding).
    private byte[] fetch(String accept, boolean sniffMeta) throws IOException {
        String current = requestedUrl;
        for (int hop = 0; hop <= MAXIMUM_REDIRECTS; hop++) {
            HttpURLConnection connection = (HttpURLConnection) new URL(current).openConnection();
            boolean reusable = false;
            try {
                connection.setInstanceFollowRedirects(false);
                connection.setConnectTimeout(TIMEOUT_MS);
                connection.setReadTimeout(TIMEOUT_MS);
                connection.setRequestProperty("User-Agent", userAgent);
                connection.setRequestProperty("Accept", accept);
                connection.setRequestProperty("Accept-Language", acceptLanguage);
                long jar = cookieProcess;
                if (jar != 0) {
                    String cookies = JsEngine.cookieHeader(jar, current, siteUrl, postBody != null ? JsEngine.COOKIE_UNSAFE_METHOD : 0);
                    if (cookies != null) {
                        connection.setRequestProperty("Cookie", cookies);
                    }
                }
                if (postBody != null) {
                    connection.setRequestMethod("POST");
                    connection.setDoOutput(true);
                    connection.setRequestProperty("Content-Type", "application/x-www-form-urlencoded");
                    connection.setFixedLengthStreamingMode(postBody.length);
                    try (java.io.OutputStream output = connection.getOutputStream()) {
                        output.write(postBody);
                    }
                }
                status = connection.getResponseCode();
                // Every hop's Set-Cookie counts, redirects included: sign-in flows set their
                // state on the 302 that sends you on (why redirects are followed by hand).
                if (jar != 0) {
                    for (java.util.Map.Entry<String, List<String>> field : connection.getHeaderFields().entrySet()) {
                        if (field.getKey() != null && field.getKey().equalsIgnoreCase("Set-Cookie")) {
                            for (String line : field.getValue()) {
                                JsEngine.cookieStore(jar, current, siteUrl, line);
                            }
                        }
                    }
                }
                String location = connection.getHeaderField("Location");
                if (status >= 300 && status < 400 && location != null) {
                    if (status != 307 && status != 308) {
                        postBody = null;
                    }
                    current = new URL(new URL(current), location).toString();
                    finalUrl = current;
                    continue;
                }
                finalUrl = current;
                charset = charsetFromContentType(connection.getContentType());
                InputStream stream = status >= 400 ? connection.getErrorStream() : connection.getInputStream();
                if (stream == null) {
                    return new byte[0];
                }
                byte[] body = readCapped(stream);
                // Read to the end and closed, the socket goes back to the platform's pool and
                // the next request to this host skips the TCP and TLS handshakes (several
                // round trips each on a phone). disconnect() would close it.
                reusable = body.length < MAXIMUM_BODY_BYTES;
                if (charset == null && sniffMeta) {
                    charset = charsetFromMeta(body);
                }
                return body;
            } finally {
                if (!reusable) {
                    connection.disconnect();
                }
            }
        }
        throw new IOException("more than " + MAXIMUM_REDIRECTS + " redirects");
    }

    private static byte[] readCapped(InputStream stream) throws IOException {
        try (InputStream input = stream) {
            ByteArrayOutputStream output = new ByteArrayOutputStream();
            byte[] chunk = new byte[16384];
            while (output.size() < MAXIMUM_BODY_BYTES) {
                int count = input.read(chunk);
                if (count < 0) {
                    break;
                }
                output.write(chunk, 0, count);
            }
            return output.toByteArray();
        }
    }

    // null when the header names no charset, so the <meta> sniff gets a chance.
    private static Charset charsetFromContentType(String contentType) {
        if (contentType == null) {
            return null;
        }
        int index = contentType.toLowerCase(Locale.ROOT).indexOf("charset=");
        if (index < 0) {
            return null;
        }
        String name = contentType.substring(index + 8).split(";")[0].trim().replace("\"", "");
        return charsetOrNull(name);
    }

    private static Charset charsetFromMeta(byte[] body) {
        int length = Math.min(body.length, 2048);
        String head = new String(body, 0, length, StandardCharsets.ISO_8859_1).toLowerCase(Locale.ROOT);
        int index = head.indexOf("charset=");
        if (index >= 0) {
            int start = index + 8;
            while (start < head.length() && (head.charAt(start) == '"' || head.charAt(start) == '\'')) {
                start++;
            }
            int end = start;
            while (end < head.length() && (Character.isLetterOrDigit(head.charAt(end)) || head.charAt(end) == '-' || head.charAt(end) == '_')) {
                end++;
            }
            Charset found = charsetOrNull(head.substring(start, end));
            if (found != null) {
                return found;
            }
        }
        return StandardCharsets.UTF_8;
    }

    private static Charset charsetOrNull(String name) {
        try {
            return Charset.forName(name);
        } catch (RuntimeException unknown) {
            return null;
        }
    }
}
