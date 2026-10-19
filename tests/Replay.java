package dev.meliksah.browser;

import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// Replays a navigation chain on the host the way the app makes it: Page.load with the app's
// headers and the process cookie jar (Set-Cookie kept on every hop, redirects included).
// Each step is a URL, or "follow:<regex>" to take the first match of regex in the previous
// page's HTML (an href, unescaped) as the next URL, so a chain with fresh ids can be walked
// from its start. Prints status, final URL, size and the cookies the jar would send there.
// With --without-jar the same chain runs with no jar (the m7 build), for comparison.
//   java -Djava.library.path=out/host -cp <classes> dev.meliksah.browser.Replay [--without-jar] [--save dir] step...
public final class Replay {
    public static void main(String[] arguments) throws Exception {
        long process = JsEngine.processCreate();
        boolean jar = true;
        String saveDirectory = null;
        String previousHtml = "";
        String previousUrl = null;
        int step = 0;
        for (int index = 0; index < arguments.length; index++) {
            String argument = arguments[index];
            if (argument.equals("--without-jar")) {
                jar = false;
                continue;
            }
            if (argument.equals("--save")) {
                saveDirectory = arguments[++index];
                continue;
            }
            Page.cookieProcess = jar ? process : 0;
            String url = argument;
            if (argument.startsWith("follow:")) {
                Matcher matcher = Pattern.compile(argument.substring(7)).matcher(previousHtml);
                if (!matcher.find()) {
                    System.out.println("step " + step + ": no match for " + argument.substring(7));
                    break;
                }
                String href = (matcher.groupCount() > 0 ? matcher.group(1) : matcher.group()).replace("&amp;", "&");
                url = Page.resolveLink(previousUrl, href);
            }
            Page page = Page.load(url);
            String cookies = jar ? JsEngine.cookieHeader(process, page.finalUrl, null, 0) : null;
            System.out.println("step " + step + ": HTTP " + page.status + " " + page.finalUrl + " (" + page.html.length() + " chars"
                    + (page.error != null ? ", error " + page.error : "") + ")");
            System.out.println("  cookies for it now: " + (cookies == null ? "none" : cookies.split(";").length + " (" + cookies.replaceAll("=[^;]*", "=…") + ")"));
            if (saveDirectory != null) {
                Files.write(Paths.get(saveDirectory, "replay-" + step + ".html"), page.html.getBytes(java.nio.charset.StandardCharsets.UTF_8));
            }
            previousHtml = page.html;
            previousUrl = page.finalUrl;
            step++;
        }
        JsEngine.processDestroy(process);
    }
}
