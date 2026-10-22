// Compares the same-named PNGs of two directories (before/after screenshots): per file the
// count of differing pixels and their bounding box, or "same". Sizes that differ are reported
// as such. Pictures only: what changed, not whether it is better.
//   java tests/PngDiff.java <before dir> <after dir>
import java.awt.image.BufferedImage;
import java.io.File;
import javax.imageio.ImageIO;

public final class PngDiff {
    public static void main(String[] arguments) throws Exception {
        File[] files = new File(arguments[0]).listFiles((directory, name) -> name.endsWith(".png"));
        java.util.Arrays.sort(files);
        for (File before : files) {
            File after = new File(arguments[1], before.getName());
            if (!after.exists()) {
                System.out.println(before.getName() + ": missing after");
                continue;
            }
            BufferedImage a = ImageIO.read(before);
            BufferedImage b = ImageIO.read(after);
            if (a.getWidth() != b.getWidth() || a.getHeight() != b.getHeight()) {
                System.out.println(before.getName() + ": size " + a.getWidth() + "x" + a.getHeight() + " -> " + b.getWidth() + "x" + b.getHeight());
                continue;
            }
            long differing = 0;
            int left = Integer.MAX_VALUE, top = Integer.MAX_VALUE, right = -1, bottom = -1;
            for (int y = 0; y < a.getHeight(); y++) {
                for (int x = 0; x < a.getWidth(); x++) {
                    if (a.getRGB(x, y) != b.getRGB(x, y)) {
                        differing++;
                        left = Math.min(left, x);
                        top = Math.min(top, y);
                        right = Math.max(right, x);
                        bottom = Math.max(bottom, y);
                    }
                }
            }
            System.out.println(before.getName() + ": " + (differing == 0 ? "same" : differing + " px differ in " + left + "," + top + " - " + right + "," + bottom));
        }
    }
}
