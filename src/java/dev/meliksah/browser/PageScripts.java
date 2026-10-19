package dev.meliksah.browser;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

// A page's scripts on their way from the parser to the JS thread. The order is decided in
// C (document_scripts: blocking scripts in document order, then defer/async ones); this
// class fetches the external ones on the network thread, before the page is shown, and
// runs the whole list on the JS thread. Plain JDK code, so the host tests drive it with a
// map-backed loader instead of the network.
//
// Fetching everything first and then running is the "blocking parser" model taken to its
// end: every script sees the fully parsed document, and document.write has nothing to
// write into (it is not provided).
final class PageScripts {
    private PageScripts() {
    }

    interface Loader {
        // The script's text, or an IOException saying why not.
        String load(String url) throws IOException;
    }

    // Page-load lifetime. external/deferred/text come from the parser; name, source and
    // failure are filled in by fetch().
    static final class Script {
        final boolean external;
        final boolean deferred;
        final String text;  // the inline source, or the raw src attribute
        String name;        // what error stacks show: the script URL or "<page> inline script N"
        String source;      // null when it could not be loaded
        String failure;

        Script(boolean external, boolean deferred, String text) {
            this.external = external;
            this.deferred = deferred;
            this.text = text;
        }
    }

    // document_scripts' packing: u32 count, then per script u8 external, u8 deferred, u32
    // length, bytes. Little-endian. A truncated buffer yields the scripts before the cut.
    static List<Script> unpack(byte[] packed) {
        List<Script> scripts = new ArrayList<>();
        if (packed == null || packed.length < 4) {
            return scripts;
        }
        ByteBuffer buffer = ByteBuffer.wrap(packed).order(ByteOrder.LITTLE_ENDIAN);
        int count = buffer.getInt();
        for (int index = 0; index < count && buffer.remaining() >= 6; index++) {
            boolean external = buffer.get() != 0;
            boolean deferred = buffer.get() != 0;
            int length = buffer.getInt();
            if (length < 0 || length > buffer.remaining()) {
                break;
            }
            String text = new String(packed, buffer.position(), length, StandardCharsets.UTF_8);
            buffer.position(buffer.position() + length);
            scripts.add(new Script(external, deferred, text));
        }
        return scripts;
    }

    // Network thread. Fetched in parallel (Page.fetchInParallel), each into its own slot, so
    // the run order is still document order. A failure leaves its slot's source null.
    static void fetch(List<Script> scripts, String pageUrl, String baseUrl, Loader loader) {
        int inlineNumber = 0;
        List<Script> external = new ArrayList<>();
        for (Script script : scripts) {
            if (!script.external) {
                inlineNumber++;
                script.name = pageUrl + " inline script " + inlineNumber;
                script.source = script.text;
                continue;
            }
            String url = Page.resolveLink(baseUrl, script.text);
            script.name = url != null ? url : script.text;
            if (url == null) {
                script.failure = "not an http(s) URL";
                continue;
            }
            external.add(script);
        }
        Page.fetchInParallel(external.size(), index -> {
            Script script = external.get(index);
            try {
                script.source = loader.load(script.name);
            } catch (IOException | RuntimeException failure) {
                script.failure = failure.getClass().getSimpleName() + ": " + failure.getMessage();
            }
        });
    }

    // JS thread, right after tabNavigate: every script in order (a throwing one does not
    // stop the next), then DOMContentLoaded and load.
    static void run(long tab, List<Script> scripts) {
        // scripts is Dom.scripts' list in order, so its index is the ordinal C maps back to
        // the <script> element for document.currentScript.
        for (int ordinal = 0; ordinal < scripts.size(); ordinal++) {
            Script script = scripts.get(ordinal);
            if (script.source == null) {
                JsEngine.note(tab, "[script not loaded: " + script.name + ": " + script.failure + "]");
                continue;
            }
            JsEngine.tabSetCurrentScript(tab, ordinal);
            JsEngine.runScript(tab, script.source, script.name);
        }
        JsEngine.tabDispatchLoaded(tab);
    }

    // The same for a frame's document (after tabFrameNavigate): its scripts in order, then
    // its DOMContentLoaded/load and the iframe's load in the parent. document.currentScript
    // is not set inside frames.
    static void runInFrame(long tab, long frame, List<Script> scripts) {
        for (Script script : scripts) {
            if (script.source == null) {
                JsEngine.note(tab, "[frame script not loaded: " + script.name + ": " + script.failure + "]");
                continue;
            }
            JsEngine.frameRunScript(tab, frame, script.source, script.name);
        }
        JsEngine.tabFrameDispatchLoaded(tab, frame);
    }
}
