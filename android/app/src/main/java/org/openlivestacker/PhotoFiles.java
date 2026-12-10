// SPDX-License-Identifier: GPL-3.0-or-later
package org.openlivestacker;

import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.media.MediaScannerConnection;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.provider.MediaStore;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.UUID;

final class PhotoFiles {
    enum Format {
        PNG(1, ".png", "image/png", false),
        JPEG(2, ".jpg", "image/jpeg", false),
        TIFF(4, ".tiff", "image/tiff", true),
        FITS(8, ".fits", "application/fits", true);

        final int bit;
        final String extension;
        final String mime;
        final boolean scientific;

        Format(int bit, String extension, String mime, boolean scientific) {
            this.bit = bit;
            this.extension = extension;
            this.mime = mime;
            this.scientific = scientific;
        }

        String directory() {
            return (scientific ? Environment.DIRECTORY_DOWNLOADS : Environment.DIRECTORY_PICTURES)
                    + "/OpenLiveStacker";
        }
    }

    static Uri publish(Context context, File source, String name, Format format) throws IOException {
        if (Build.VERSION.SDK_INT >= 29) {
            ContentResolver resolver = context.getContentResolver();
            Uri collection = format.scientific
                    ? MediaStore.Downloads.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
                    : MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY);
            ContentValues values = new ContentValues();
            values.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
            values.put(MediaStore.MediaColumns.MIME_TYPE, format.mime);
            values.put(MediaStore.MediaColumns.RELATIVE_PATH, format.directory() + "/");
            values.put(MediaStore.MediaColumns.IS_PENDING, 1);
            Uri item = resolver.insert(collection, values);
            if (item == null) throw new IOException("Could not create " + name);
            boolean published = false;
            try {
                try (InputStream input = new FileInputStream(source);
                     OutputStream output = resolver.openOutputStream(item)) {
                    if (output == null) throw new IOException("Could not open " + name);
                    copy(input, output);
                }
                values.clear();
                values.put(MediaStore.MediaColumns.IS_PENDING, 0);
                if (resolver.update(item, values, null, null) != 1) {
                    throw new IOException("Could not publish " + name);
                }
                published = true;
                return item;
            } finally {
                if (!published) resolver.delete(item, null, null);
            }
        }

        File directory = new File(Environment.getExternalStorageDirectory(), format.directory());
        if (!directory.isDirectory() && !directory.mkdirs()) throw new IOException("Could not create " + directory);
        File temporary = new File(directory, "." + UUID.randomUUID());
        File target = new File(directory, name);
        try {
            try (InputStream input = new FileInputStream(source); OutputStream output = new FileOutputStream(temporary)) {
                copy(input, output);
            }
            if (!temporary.renameTo(target)) throw new IOException("Could not publish " + name);
        } finally {
            temporary.delete();
        }
        if (!format.scientific) {
            MediaScannerConnection.scanFile(context, new String[]{target.getPath()}, new String[]{format.mime}, null);
        }
        return null;
    }

    static void copy(InputStream input, OutputStream output) throws IOException {
        byte[] buffer = new byte[64 * 1024];
        for (int count; (count = input.read(buffer)) != -1; ) output.write(buffer, 0, count);
    }

    private PhotoFiles() {}
}
