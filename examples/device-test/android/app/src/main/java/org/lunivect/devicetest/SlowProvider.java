package org.lunivect.devicetest;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.OutputStream;

/** content://org.lunivect.devicetest.slow/<bytes>: a file that is still somewhere else. It takes three seconds, and comes through a pipe. */
public final class SlowProvider extends ContentProvider {
    @Override public boolean onCreate() { return true; }
    @Override public String getType(Uri uri) { return "text/plain"; }

    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        final int size = Integer.parseInt(uri.getLastPathSegment());
        try {
            final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
            Thread.sleep(2500);
            new Thread(() -> {
                try (OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
                    Thread.sleep(500);
                    out.write(new byte[size]);
                } catch (IOException | InterruptedException ignored) {
                }
            }).start();
            return pipe[0];
        } catch (IOException | InterruptedException e) {
            throw new FileNotFoundException();
        }
    }

    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] args, String order) {
        final MatrixCursor c = new MatrixCursor(new String[] {OpenableColumns.DISPLAY_NAME}, 1);
        c.addRow(new Object[] {"slow.txt"});
        return c;
    }

    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String selection, String[] args) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] args) { throw new UnsupportedOperationException(); }
}
