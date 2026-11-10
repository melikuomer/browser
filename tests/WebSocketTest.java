package dev.meliksah.browser;

import java.io.IOException;
import java.net.HttpURLConnection;
import java.net.ServerSocket;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;

// WebSocket on the Android skin (#196): Browser.java's socket threads and the four JNI natives of
// src/c/jni_browser.c around src/c/websocket.c, on the host JVM against tests/ws_server.py. Pages
// are opened through the whole core, so what is checked is what a page sees: the events and their
// order. The phone has not run this; the JVM's TLS stack stands in for Android's (the trust store
// and the name check are the JDK's here, Conscrypt's there).
//
//   WebSocketTest SRC_JS_DIR WS_SERVER_PY
//
// wss: needs certificates the JVM trusts, so the test makes its own with openssl and keytool and
// points the JVM's default trust store at them before the first TLS use. One of them is trusted
// and right for 127.0.0.1, one is trusted but names another host, one is in no store.
public final class WebSocketTest {
    private static int passed;
    private static int failed;
    private static final List<Process> children = new ArrayList<>();

    private static void check(boolean condition, String name, Object detail) {
        if (condition) {
            passed++;
            System.out.println("PASS " + name);
        } else {
            failed++;
            System.out.println("FAIL " + name + ": " + detail);
        }
    }

    private static void command(Path directory, String... words) throws IOException, InterruptedException {
        Process process = new ProcessBuilder(words).directory(directory.toFile()).redirectErrorStream(true)
                .redirectOutput(ProcessBuilder.Redirect.DISCARD).start();
        if (!process.waitFor(60, java.util.concurrent.TimeUnit.SECONDS) || process.exitValue() != 0) {
            process.destroyForcibly();
            throw new IOException("failed: " + String.join(" ", words));
        }
    }

    private static void certificate(Path directory, String name, String alternativeName) throws IOException, InterruptedException {
        command(directory, "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", name + ".key", "-out", name + ".pem", "-days", "2",
                "-subj", "/CN=" + name, "-addext", "subjectAltName=" + alternativeName);
    }

    // Starts tests/ws_server.py (plain, or TLS with a certificate) and returns its port.
    private static int startServer(String script, Path directory, String name, String... tls) throws IOException, InterruptedException {
        Path portFile = directory.resolve(name + ".port");
        List<String> words = new ArrayList<>(List.of("python3", script, portFile.toString()));
        words.addAll(List.of(tls));
        Process process = new ProcessBuilder(words).redirectErrorStream(true).redirectOutput(ProcessBuilder.Redirect.DISCARD).start();
        children.add(process);
        for (int waited = 0; waited < 10000; waited += 20) {
            if (Files.exists(portFile)) {
                return Integer.parseInt(Files.readString(portFile).trim());
            }
            Thread.sleep(20);
        }
        throw new IOException("no port from " + name);
    }

    private static int unusedPort() throws IOException {
        try (ServerSocket socket = new ServerSocket(0, 1, java.net.InetAddress.getByName("127.0.0.1"))) {
            return socket.getLocalPort();
        }
    }

    private static String get(int port, String path) throws IOException {
        HttpURLConnection connection = (HttpURLConnection) new URL("http://127.0.0.1:" + port + path).openConnection();
        try (java.io.InputStream input = connection.getInputStream()) {
            return new String(input.readAllBytes(), StandardCharsets.UTF_8);
        }
    }

    // Runs script on the open page (it calls note(...) and sets window.done) and returns the notes.
    private static String run(Browser browser, String script, long timeoutMs) throws InterruptedException {
        int tab = browser.activeTab();
        browser.evaluate(tab, "window.notes = []; window.done = false; window.note = function (text) { window.notes.push(String(text)); };", "<test>");
        Browser.Result started = browser.evaluate(tab, script, "<test>");
        if (started.isException) {
            return "script threw: " + started.text;
        }
        long until = System.currentTimeMillis() + timeoutMs;
        while (System.currentTimeMillis() < until) {
            if (browser.evaluate(tab, "String(window.done)", "<test>").text.equals("true")) {
                break;
            }
            Thread.sleep(20);
        }
        String notes = browser.evaluate(tab, "window.notes.join('|')", "<test>").text;
        return browser.evaluate(tab, "String(window.done)", "<test>").text.equals("true") ? notes : "(timeout) " + notes;
    }

    public static void main(String[] arguments) throws Exception {
        Path js = Paths.get(arguments[0]);
        String script = arguments[1];
        Path directory = Files.createTempDirectory("ws-test");
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            for (Process child : children) {
                child.destroy();
            }
            try (java.util.stream.Stream<Path> walk = Files.walk(directory)) {
                walk.sorted(java.util.Comparator.reverseOrder()).forEach(path -> path.toFile().delete());
            } catch (IOException ignored) {
            }
        }));
        certificate(directory, "good", "IP:127.0.0.1");
        certificate(directory, "wrongname", "DNS:not-this-host.invalid");
        certificate(directory, "stranger", "IP:127.0.0.1");
        for (String trusted : new String[] {"good", "wrongname"}) {
            command(directory, "keytool", "-importcert", "-noprompt", "-alias", trusted, "-file", trusted + ".pem", "-keystore", "trust.jks", "-storepass",
                    "changeit");
        }
        System.setProperty("javax.net.ssl.trustStore", directory.resolve("trust.jks").toString());
        System.setProperty("javax.net.ssl.trustStorePassword", "changeit");
        int plain = startServer(script, directory, "plain");
        int secure = startServer(script, directory, "secure", "--tls", directory.resolve("good.pem").toString(), directory.resolve("good.key").toString());
        int wrongName = startServer(script, directory, "wrongname", "--tls", directory.resolve("wrongname.pem").toString(),
                directory.resolve("wrongname.key").toString());
        int stranger = startServer(script, directory, "stranger", "--tls", directory.resolve("stranger.pem").toString(),
                directory.resolve("stranger.key").toString());
        int refused = unusedPort();

        Path files = Files.createTempDirectory(directory, "files");
        BrowserTest.RecordingSkin skin = new BrowserTest.RecordingSkin();
        Browser.Config config = BrowserTest.config(js);
        config.filesDirectory = files.toString();
        Browser browser = new Browser(skin, config);
        skin.browser = browser;
        try {
            String base = "http://127.0.0.1:" + plain;
            browser.navigate(base + "/blank");
            BrowserTest.waitLoaded(browser, 10000);
            int tab = browser.activeTab();
            String type = browser.evaluate(tab, "typeof WebSocket", "<test>").text;
            check(type.equals("function"), "websocket_global_exists_on_the_android_platform", type);

            String text = run(browser,
                    "var s = new WebSocket('ws://127.0.0.1:" + plain + "/echo');"
                            + "s.onopen = function () { note('open ' + s.readyState); s.send('h\\u00e9llo \\ud83d\\ude00'); };"
                            + "s.onmessage = function (e) { note('msg ' + typeof e.data + ' ' + e.data); s.close(1000, 'done'); };"
                            + "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' ' + e.reason + ' ' + s.readyState); window.done = true; };"
                            + "s.onerror = function () { note('error'); };",
                    8000);
            check(text.equals("open 1|msg string héllo 😀|close 1000 true done 3"), "open_and_echo_text", text);

            text = run(browser,
                    "var s = new WebSocket('ws://127.0.0.1:" + plain + "/echo'); var count = 0; s.binaryType = 'arraybuffer';"
                            + "s.onopen = function () { s.send(new Uint8Array([1, 2, 3, 255])); s.send(new Uint8Array(70000).fill(7)); };"
                            + "s.onmessage = function (e) { var bytes = new Uint8Array(e.data);"
                            + "  note((e.data instanceof ArrayBuffer ? 'ab ' : 'other ') + bytes.length + ' ' + bytes[0] + ' ' + bytes[bytes.length - 1]);"
                            + "  if (++count === 2) s.close(); };"
                            + "s.onclose = function () { window.done = true; };",
                    8000);
            check(text.equals("ab 4 1 255|ab 70000 7 7"), "echo_binary_as_arraybuffer", text);

            text = run(browser,
                    "var s = new WebSocket('ws://127.0.0.1:" + plain + "/close?code=4001&reason=bye');"
                            + "s.onmessage = function (e) { note('msg ' + e.data); };"
                            + "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' ' + e.reason); window.done = true; };",
                    8000);
            check(text.equals("msg hello|close 4001 true bye"), "server_close_with_code_and_reason", text);

            text = run(browser,
                    "var s = new WebSocket('ws://127.0.0.1:" + plain + "/echo?client-close');"
                            + "s.onopen = function () { s.close(3000, 'from the page'); };"
                            + "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' ' + e.reason); window.done = true; };",
                    8000);
            check(text.equals("close 3000 true from the page"), "client_close_3000_is_clean", text);
            String log = "";
            for (int waited = 0; waited < 3000 && !log.contains("echo close 3000 from the page"); waited += 50) {
                Thread.sleep(50);
                log = get(plain, "/log");
            }
            check(log.contains("echo close 3000 from the page"), "server_saw_the_close_code_and_reason", log);

            text = run(browser,
                    "var s = new WebSocket('ws://127.0.0.1:" + refused + "/echo');"
                            + "s.onopen = function () { note('open'); };"
                            + "s.onerror = function () { note('error'); };"
                            + "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean + ' ' + s.readyState); window.done = true; };",
                    8000);
            check(text.equals("error|close 1006 false 3"), "refused_connection_is_error_then_1006", text);

            // The same page code against three TLS servers: right certificate, a trusted certificate that names
            // another host, and one no store holds. Only the first may open. Verification is never turned off.
            String secureScript = "var s = new WebSocket('wss://127.0.0.1:%d/echo');"
                    + "s.onopen = function () { note('open'); s.send('over tls'); };"
                    + "s.onmessage = function (e) { note('msg ' + e.data); s.close(); };"
                    + "s.onerror = function () { note('error'); };"
                    + "s.onclose = function (e) { note('close ' + e.code + ' ' + e.wasClean); window.done = true; };";
            text = run(browser, String.format(secureScript, secure), 15000);
            check(text.equals("open|msg over tls|close 1005 true"), "wss_with_a_trusted_certificate_echoes", text);
            text = run(browser, String.format(secureScript, wrongName), 15000);
            check(text.equals("error|close 1006 false"), "wss_certificate_for_another_host_fails", text);
            text = run(browser, String.format(secureScript, stranger), 15000);
            check(text.equals("error|close 1006 false"), "wss_untrusted_self_signed_certificate_fails", text);

            // A socket still open when the browser closes: close() must return and the JVM must be able to exit.
            text = run(browser,
                    "var s = new WebSocket('ws://127.0.0.1:" + plain + "/echo'); s.onopen = function () { note('open'); window.done = true; };",
                    8000);
            check(text.equals("open"), "socket_left_open_for_shutdown", text);
        } finally {
            long started = System.currentTimeMillis();
            browser.close();
            check(System.currentTimeMillis() - started < 5000, "browser_close_returns_with_a_socket_open", System.currentTimeMillis() - started);
        }
        System.out.println("passed " + passed + " failed " + failed + " skipped 0");
        System.exit(failed == 0 ? 0 : 1);
    }
}
