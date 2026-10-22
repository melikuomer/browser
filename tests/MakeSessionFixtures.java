package dev.meliksah.browser;

// #67: golden files written by the m18 Java writers (Session.java, PageStore.java), so the C
// reader and writer are checked against the bytes a phone has on disk today. Run once; the
// outputs are committed in tests/fixtures/session/.
//   java -cp <classes> dev.meliksah.browser.MakeSessionFixtures <output dir>
public final class MakeSessionFixtures {
    public static void main(String[] arguments) throws Exception {
        java.io.File directory = new java.io.File(arguments[0]);
        Session session = SessionTest.sample(3, 4);
        session.searchEngine = Session.SEARCH_CUSTOM;
        session.customSearchTemplate = "https://kagi.com/search?token=secret&q=%s";
        java.nio.file.Files.write(new java.io.File(directory, "m18-v3.bin").toPath(), Session.encode(session));
        java.nio.file.Files.write(new java.io.File(directory, "m4-v1.bin").toPath(), SessionTest.encodeVersion1(SessionTest.sample(2, 3)));
        java.nio.file.Files.write(new java.io.File(directory, "m18-page.page").toPath(),
            PageStore.encode(new PageStore.Stored("https://a.example/", "https://a.example/home", "A 😀", 1000, "<p>a ü</p>")));
        System.out.println(PageStore.fileName("https://a.example/"));
    }
}
