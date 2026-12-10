// SPDX-License-Identifier: GPL-3.0-or-later
package org.openlivestacker;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;

import org.json.JSONArray;
import org.json.JSONObject;
import org.json.JSONTokener;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.function.Consumer;

final class PhotoCamera {
    private static final String BASE = OLSApi.serverUrl() + "/api";
    private static final int MAX_JPEG_BYTES = 32 * 1024 * 1024;

    JSONObject get(String path) throws Exception {
        return (JSONObject) request(path, null);
    }

    JSONArray list(String path) throws Exception {
        Object result = request(path, null);
        // The camera API returns an OK object for an empty result.
        return result instanceof JSONArray ? (JSONArray) result : new JSONArray();
    }

    JSONObject post(String path, JSONObject body) throws Exception {
        return (JSONObject) request(path, body);
    }

    private Object request(String path, JSONObject body) throws Exception {
        HttpURLConnection connection = connect(path);
        try {
            if (body != null) {
                connection.setRequestMethod("POST");
                connection.setRequestProperty("Content-Type", "application/json");
                connection.setDoOutput(true);
                try (java.io.OutputStream stream = connection.getOutputStream()) {
                    stream.write(body.toString().getBytes(StandardCharsets.UTF_8));
                }
            }
            try (BufferedInputStream input = new BufferedInputStream(connection.getInputStream())) {
                ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                PhotoFiles.copy(input, bytes);
                Object result = new JSONTokener(bytes.toString("UTF-8")).nextValue();
                if (result instanceof JSONObject && "fail".equals(((JSONObject) result).optString("status"))) {
                    throw new IOException(((JSONObject) result).optString("error", "Camera command failed"));
                }
                return result;
            }
        } finally {
            connection.disconnect();
        }
    }

    private HttpURLConnection connect(String path) throws IOException {
        HttpURLConnection connection = (HttpURLConnection) new URL(BASE + path).openConnection();
        connection.setConnectTimeout(3500);
        connection.setReadTimeout(12000);
        connection.setInstanceFollowRedirects(false);
        return connection;
    }

    final class Preview {
        private HttpURLConnection connection;
        private volatile boolean closed;

        void read(int previewSize, Consumer<Bitmap> accept) throws IOException {
            synchronized (this) {
                if (closed) return;
                connection = connect("/video/live");
            }
            try (DataInputStream input = new DataInputStream(new BufferedInputStream(connection.getInputStream()))) {
                while (!closed) {
                    String boundary = line(input);
                    if (boundary.isEmpty()) continue;
                    if (!boundary.startsWith("--")) throw new IOException("Invalid live preview boundary");
                    int length = 0;
                    for (String header = line(input); !header.isEmpty(); header = line(input)) {
                        if (header.regionMatches(true, 0, "Content-Length:", 0, 15)) {
                            length = Integer.parseInt(header.substring(15).trim());
                        }
                    }
                    if (length <= 0 || length > MAX_JPEG_BYTES) throw new IOException("Invalid live preview size");
                    byte[] jpeg = new byte[length];
                    input.readFully(jpeg);
                    BitmapFactory.Options options = new BitmapFactory.Options();
                    options.inJustDecodeBounds = true;
                    BitmapFactory.decodeByteArray(jpeg, 0, length, options);
                    int size = Math.max(options.outWidth, options.outHeight);
                    options.inSampleSize = 1;
                    while (size / (options.inSampleSize * 2) >= previewSize) options.inSampleSize *= 2;
                    options.inJustDecodeBounds = false;
                    Bitmap bitmap = BitmapFactory.decodeByteArray(jpeg, 0, length, options);
                    if (bitmap != null && !closed) accept.accept(bitmap);
                }
            } finally {
                close();
            }
        }

        void close() {
            synchronized (this) {
                closed = true;
                if (connection != null) connection.disconnect();
            }
        }

        private String line(DataInputStream input) throws IOException {
            ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            for (int i = 0; i < 1024; i++) {
                int value = input.read();
                if (value == -1) throw new EOFException("Live preview closed");
                if (value == '\n') return bytes.toString("US-ASCII").trim();
                bytes.write(value);
            }
            throw new IOException("Invalid live preview header");
        }
    }
}
