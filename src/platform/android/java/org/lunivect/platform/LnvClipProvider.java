/*
 * Lunivect Platform - hands out the pictures and other data that this program has copied (RFC-0025 section 9): the clipboard of Android only
 * holds texts and addresses. The manifest of the AAR has it, as ${applicationId}.lunivect.clip; without it only texts can be copied.
 * SPDX-License-Identifier: MIT
 *
 * Everything is in files, because the program can be gone when somebody pastes.
 */
package org.lunivect.platform;

import android.content.ClipDescription;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.pm.ProviderInfo;
import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

public final class LnvClipProvider extends ContentProvider {
    private static final String AUTHORITY = ".lunivect.clip";

    /* clip/<number>/types has the types, one in a line, and clip/<number>/<line> what is of that type. */
    private static File root(Context context) { return new File(context.getCacheDir(), "lunivect-clip"); }

    private static void remove(File folder) {
        final File[] files = folder.listFiles();
        if (files != null) for (File f : files) f.delete();
        folder.delete();
    }

    /** Beside what was there before: only() is for afterwards. null: the manifest has no provider. Adds the types to `kinds`. */
    static Uri keep(Context context, String[] types, byte[][] data, Bitmap picture, List<String> kinds) throws IOException {
        final String authority = context.getPackageName() + AUTHORITY;
        final ProviderInfo info = context.getPackageManager().resolveContentProvider(authority, 0);
        long number = System.currentTimeMillis();
        File folder = new File(root(context), Long.toString(number));
        final StringBuilder lines = new StringBuilder();
        int n = 0;
        boolean png = false;
        if (info == null || !LnvClipProvider.class.getName().equals(info.name)) return null;
        while (folder.exists()) folder = new File(root(context), Long.toString(++number));
        if (!folder.mkdirs()) throw new IOException();
        for (int i = 0; i < types.length; ++i, ++n) {
            try (FileOutputStream out = new FileOutputStream(new File(folder, Integer.toString(n)))) { out.write(data[i]); }
            lines.append(types[i]).append('\n');
            kinds.add(types[i]);
            png |= types[i].equals("image/png");
        }
        if (picture != null && !png) {
            try (FileOutputStream out = new FileOutputStream(new File(folder, Integer.toString(n)))) {
                if (!picture.compress(Bitmap.CompressFormat.PNG, 100, out)) throw new IOException();
            }
            /* The first one is what a program gets that does not say what it wants. */
            lines.append("image/png\n");
            kinds.add("image/png");
        }
        try (FileOutputStream out = new FileOutputStream(new File(folder, "types"))) { out.write(lines.toString().getBytes(StandardCharsets.UTF_8)); }
        return new Uri.Builder().scheme("content").authority(authority).appendPath(Long.toString(number)).build();
    }

    /** The clipboard has `uri` now, or nothing of ours (null): the rest can go. */
    static void only(Context context, Uri uri) {
        final File[] all = root(context).listFiles();
        if (all != null) for (File f : all) if (uri == null || !f.getName().equals(uri.getLastPathSegment())) remove(f);
    }

    /** The clipboard did not take it. */
    static void drop(Context context, Uri uri) {
        if (uri != null) remove(new File(root(context), uri.getLastPathSegment()));
    }

    private File folder(Uri uri) {
        final String number = uri.getPathSegments().size() == 1 ? uri.getPathSegments().get(0) : "";
        return number.matches("[0-9]{1,19}") ? new File(root(getContext()), number) : null;
    }

    private ArrayList<String> types(Uri uri) {
        final ArrayList<String> all = new ArrayList<>();
        final File folder = folder(uri);
        if (folder == null) return all;
        try (BufferedReader in = new BufferedReader(new InputStreamReader(new FileInputStream(new File(folder, "types")), StandardCharsets.UTF_8))) {
            for (String line; (line = in.readLine()) != null; ) all.add(line);
        } catch (IOException ignored) {
        }
        return all;
    }

    private File file(Uri uri, String filter) {
        final ArrayList<String> all = types(uri);
        for (int pass = 0; pass < 2; ++pass) {                /* a picture before anything else, if any will do */
            for (int i = 0; i < all.size(); ++i) {
                if (pass == 0 && !all.get(i).equals("image/png")) continue;
                if (ClipDescription.compareMimeTypes(all.get(i), filter)) return new File(folder(uri), Integer.toString(i));
            }
        }
        return null;
    }

    @Override public boolean onCreate() { return true; }

    @Override public String getType(Uri uri) {
        final ArrayList<String> all = types(uri);
        return all.isEmpty() ? null : all.contains("image/png") ? "image/png" : all.get(0);
    }

    @Override public String[] getStreamTypes(Uri uri, String filter) {
        final ArrayList<String> some = new ArrayList<>();
        for (String type : types(uri)) if (ClipDescription.compareMimeTypes(type, filter)) some.add(type);
        return some.isEmpty() ? null : some.toArray(new String[0]);
    }

    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        final File f = file(uri, "*/*");
        if (f == null) throw new FileNotFoundException();
        if (!mode.equals("r")) throw new SecurityException();
        return ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override public AssetFileDescriptor openTypedAssetFile(Uri uri, String filter, Bundle options) throws FileNotFoundException {
        final File f = file(uri, filter);
        if (f == null) throw new FileNotFoundException();
        return new AssetFileDescriptor(ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY), 0, AssetFileDescriptor.UNKNOWN_LENGTH);
    }

    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] args, String order) {
        final String[] columns = projection != null ? projection : new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        final MatrixCursor c = new MatrixCursor(columns, 1);
        final File f = file(uri, "*/*");
        final Object[] row = new Object[columns.length];
        if (f == null) return c;
        for (int i = 0; i < columns.length; ++i) {
            if (columns[i].equals(OpenableColumns.DISPLAY_NAME)) row[i] = "image/png".equals(getType(uri)) ? "picture.png" : "data";
            else if (columns[i].equals(OpenableColumns.SIZE)) row[i] = f.length();
        }
        c.addRow(row);
        return c;
    }

    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String selection, String[] args) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] args) { throw new UnsupportedOperationException(); }
}
