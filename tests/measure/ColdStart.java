package dev.meliksah.browser;

// Cold start of the JNI harness, timed from main(): load libbrowser.so, make the process and
// one tab. Run once per JVM launch (tests/measure/error_log_ab.sh launches it n times).
public final class ColdStart {
    public static void main(String[] arguments) {
        long start = System.nanoTime();
        long process = JsEngine.processCreate();
        long tab = JsEngine.tabCreate(process);
        long elapsed = System.nanoTime() - start;
        JsEngine.tabDestroy(tab);
        JsEngine.processDestroy(process);
        System.out.println(elapsed / 1000);
    }
}
