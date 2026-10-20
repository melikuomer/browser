package dev.meliksah.browser;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

// Hands exported error logs to whatever app the user shares them with. Hand-written instead
// of androidx's FileProvider (no androidx here): it serves exactly two directories, read
// only, by bare file name, so a crafted URI cannot reach anything else.
//   content://dev.meliksah.browser.logs/exports/<name>   cache/exports/<name>
//   content://dev.meliksah.browser.logs/crash/<name>     files/<name> (crash-*.log only)
// Not exported; the share intent grants read access to its one URI.
public final class LogProvider extends ContentProvider {
    static final String AUTHORITY = "dev.meliksah.browser.logs";

    static Uri exportUri(String name) {
        return Uri.parse("content://" + AUTHORITY + "/exports/" + name);
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    private File fileFor(Uri uri) throws FileNotFoundException {
        java.util.List<String> segments = uri.getPathSegments();
        if (segments.size() != 2) {
            throw new FileNotFoundException(uri.toString());
        }
        String name = segments.get(1);
        if (name.isEmpty() || name.contains("/") || name.startsWith(".")) {
            throw new FileNotFoundException(uri.toString());
        }
        File file;
        if (segments.get(0).equals("exports")) {
            file = new File(new File(getContext().getCacheDir(), "exports"), name);
        } else if (segments.get(0).equals("crash") && name.startsWith("crash-")) {
            file = new File(getContext().getFilesDir(), name);
        } else {
            throw new FileNotFoundException(uri.toString());
        }
        if (!file.isFile()) {
            throw new FileNotFoundException(uri.toString());
        }
        return file;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) {
            throw new FileNotFoundException("read only");
        }
        return ParcelFileDescriptor.open(fileFor(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    // Share targets ask for the name and size before reading.
    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArguments, String sortOrder) {
        File file;
        try {
            file = fileFor(uri);
        } catch (FileNotFoundException missing) {
            return null;
        }
        String[] columns = {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        MatrixCursor cursor = new MatrixCursor(columns, 1);
        cursor.addRow(new Object[] {file.getName(), file.length()});
        return cursor;
    }

    @Override
    public String getType(Uri uri) {
        // Page downloads (m8.3) share this directory: Speedometer's JSON and CSV results.
        String path = uri.getPath() == null ? "" : uri.getPath();
        if (path.endsWith(".json")) {
            return "application/json";
        }
        if (path.endsWith(".csv")) {
            return "text/csv";
        }
        if (path.endsWith(".profraw")) {
            return "application/octet-stream";  // pgo-gen build's clang profile
        }
        return "text/plain";
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        throw new UnsupportedOperationException("read only");
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArguments) {
        throw new UnsupportedOperationException("read only");
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArguments) {
        throw new UnsupportedOperationException("read only");
    }
}
