package dev.meliksah.browser;

import java.util.List;
import java.util.Map;

// The exported error log as text: what the app and device are, the last pages visited,
// then the C ring (one error per line, oldest first) and, after a crash, that crash's file.
// Plain JDK so the host tests pin the format the owner reads.
final class ErrorReport {
    private ErrorReport() {
    }

    static final int NAVIGATIONS_KEPT = 20;

    // Every URL that starts like the custom search template (up to its %s) becomes
    // "[custom search]": the template may carry an account token (the owner's Kagi URL),
    // and pages under it are logged with their full address.
    static String redact(String text, String template) {
        if (!Browser.isSearchTemplate(template)) {
            return text;
        }
        String prefix = template.substring(0, template.indexOf("%s"));
        int query = prefix.indexOf('?');
        // From the query on, the token may sit anywhere: match the address up to its "?".
        String stem = query >= 0 ? prefix.substring(0, query + 1) : prefix;
        return text.replaceAll(java.util.regex.Pattern.quote(stem) + "\\S*", "[custom search]");
    }

    static String format(Map<String, String> info, List<String> navigations, String log, String crashName, String crashText) {
        StringBuilder text = new StringBuilder(4096 + log.length());
        text.append("dev.meliksah.browser error log\n");
        for (Map.Entry<String, String> entry : info.entrySet()) {
            text.append(entry.getKey()).append(": ").append(entry.getValue()).append('\n');
        }
        text.append("\nlast navigations (oldest first, up to ").append(NAVIGATIONS_KEPT).append("):\n");
        if (navigations.isEmpty()) {
            text.append("  (none)\n");
        }
        for (String navigation : navigations) {
            text.append("  ").append(navigation).append('\n');
        }
        text.append("\nerrors (oldest first; time UTC, +ms since boot, tab, kind, page, source | message):\n");
        text.append(log.isEmpty() ? "  (none)\n" : log);
        if (crashName != null) {
            text.append("\ncrash file ").append(crashName).append(":\n").append(crashText);
            if (!crashText.endsWith("\n")) {
                text.append('\n');
            }
        }
        return text.toString();
    }
}
