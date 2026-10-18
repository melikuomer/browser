import java.awt.Color;
import java.awt.image.BufferedImage;
import java.awt.image.IndexColorModel;
import java.io.File;
import java.io.IOException;
import javax.imageio.IIOImage;
import javax.imageio.ImageIO;
import javax.imageio.ImageWriteParam;
import javax.imageio.ImageWriter;
import javax.imageio.stream.ImageOutputStream;

// Writes the image fixtures with the JDK's own encoders (no image tools on this VM):
//   quad.{png,jpg,gif,bmp}  40x30, quadrants red / green / blue / white (half transparent
//                           in the PNG, opaque elsewhere), so tests can check a pixel per
//                           quadrant after decoding and after downsampling.
//   with --large <path>     a 4000x3000 photo-like JPEG (smooth gradients plus noise) for
//                           the decode-time / memory measurement; not committed.
//   java tests/MakeImages.java tests/fixtures/images [--large out/measure/large.jpg]
public final class MakeImages {
    public static void main(String[] arguments) throws IOException {
        File directory = new File(arguments[0]);
        directory.mkdirs();
        BufferedImage alpha = new BufferedImage(40, 30, BufferedImage.TYPE_INT_ARGB);
        BufferedImage opaque = new BufferedImage(40, 30, BufferedImage.TYPE_INT_RGB);
        byte[] reds = {(byte) 255, 0, 0, (byte) 255};
        byte[] greens = {0, (byte) 255, 0, (byte) 255};
        byte[] blues = {0, 0, (byte) 255, (byte) 255};
        BufferedImage indexed = new BufferedImage(40, 30, BufferedImage.TYPE_BYTE_INDEXED, new IndexColorModel(2, 4, reds, greens, blues));
        for (int y = 0; y < 30; y++) {
            for (int x = 0; x < 40; x++) {
                int quadrant = (y < 15 ? 0 : 2) + (x < 20 ? 0 : 1);
                int[] rgb = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF};
                alpha.setRGB(x, y, (quadrant == 3 ? 0x80000000 : 0xFF000000) | rgb[quadrant]);
                opaque.setRGB(x, y, 0xFF000000 | rgb[quadrant]);
                indexed.setRGB(x, y, 0xFF000000 | rgb[quadrant]);
            }
        }
        ImageIO.write(alpha, "png", new File(directory, "quad.png"));
        writeJpeg(opaque, new File(directory, "quad.jpg"), 0.95f);
        ImageIO.write(indexed, "gif", new File(directory, "quad.gif"));
        ImageIO.write(opaque, "bmp", new File(directory, "quad.bmp"));
        if (arguments.length > 2 && arguments[1].equals("--large")) {
            BufferedImage large = new BufferedImage(4000, 3000, BufferedImage.TYPE_INT_RGB);
            java.util.Random random = new java.util.Random(42);
            for (int y = 0; y < 3000; y++) {
                for (int x = 0; x < 4000; x++) {
                    int red = (x * 255 / 3999 + random.nextInt(16)) & 0xFF;
                    int green = (y * 255 / 2999 + random.nextInt(16)) & 0xFF;
                    int blue = ((x + y) * 255 / 6998 + random.nextInt(16)) & 0xFF;
                    large.setRGB(x, y, new Color(red, green, blue).getRGB());
                }
            }
            File output = new File(arguments[2]);
            output.getParentFile().mkdirs();
            writeJpeg(large, output, 0.85f);
        }
    }

    private static void writeJpeg(BufferedImage image, File file, float quality) throws IOException {
        ImageWriter writer = ImageIO.getImageWritersByFormatName("jpeg").next();
        ImageWriteParam parameters = writer.getDefaultWriteParam();
        parameters.setCompressionMode(ImageWriteParam.MODE_EXPLICIT);
        parameters.setCompressionQuality(quality);
        file.delete();
        try (ImageOutputStream output = ImageIO.createImageOutputStream(file)) {
            writer.setOutput(output);
            writer.write(null, new IIOImage(image, null, null), parameters);
        }
        writer.dispose();
    }
}
