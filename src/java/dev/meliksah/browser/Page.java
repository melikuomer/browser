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

    private static final int MAXIMUM_BODY_BYTES = 5 * 1024 * 1024;
    private static final int MAXIMUM_REDIRECTS = 10;
    private static final int TIMEOUT_MS = 15000;

    private Page(String requestedUrl) {
        this.requestedUrl = requestedUrl;
        this.finalUrl = requestedUrl;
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
        Page page = new Page(url);
        try {
            byte[] body = page.fetch("text/html,application/xhtml+xml,text/plain;q=0.9,*/*;q=0.5", true);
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
        Page page = new Page(url);
        byte[] body = page.fetch("*/*", false);
        if (page.status >= 400) {
            throw new IOException("HTTP " + page.status);
        }
        Charset charset = page.charset != null ? page.charset : StandardCharsets.UTF_8;
        return new String(body, charset);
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

    // HttpURLConnection only follows redirects that keep the protocol, so http -> https
    // (the most common one) would stop dead. Redirects are followed here instead.
    // sniffMeta: look for <meta charset> when the header names none (HTML only; a script
    // that mentions "charset=" must not pick its own encoding).
    private byte[] fetch(String accept, boolean sniffMeta) throws IOException {
        String current = requestedUrl;
        for (int hop = 0; hop <= MAXIMUM_REDIRECTS; hop++) {
            HttpURLConnection connection = (HttpURLConnection) new URL(current).openConnection();
            try {
                connection.setInstanceFollowRedirects(false);
                connection.setConnectTimeout(TIMEOUT_MS);
                connection.setReadTimeout(TIMEOUT_MS);
                connection.setRequestProperty("User-Agent", "Mozilla/5.0 (Linux; Android) dev.meliksah.browser/0.3");
                connection.setRequestProperty("Accept", accept);
                status = connection.getResponseCode();
                String location = connection.getHeaderField("Location");
                if (status >= 300 && status < 400 && location != null) {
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
                if (charset == null && sniffMeta) {
                    charset = charsetFromMeta(body);
                }
                return body;
            } finally {
                connection.disconnect();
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
