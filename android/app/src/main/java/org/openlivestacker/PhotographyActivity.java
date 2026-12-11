// SPDX-License-Identifier: GPL-3.0-or-later
package org.openlivestacker;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.text.InputType;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageButton;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import com.sun.jna.Native;
import com.sun.jna.Pointer;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.net.ConnectException;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Semaphore;
import java.util.concurrent.atomic.AtomicBoolean;

public final class PhotographyActivity extends Activity {
    private static final int REQUEST_STORAGE = 41;
    private static final int PICK_PHOTO = 42;
    private static final int THUMBNAIL = 16;
    private static final Semaphore SHOTS = new Semaphore(3);
    private static final ExecutorService SHUTTER = Executors.newSingleThreadExecutor();
    private static final ExecutorService SAVER = Executors.newSingleThreadExecutor();

    private final ExecutorService controls = Executors.newSingleThreadExecutor();
    private final PhotoCamera camera = new PhotoCamera();
    private final AtomicBoolean previewUpdatePending = new AtomicBoolean();
    private PhotoCamera.Preview preview;
    private LivePreviewView image;
    private ImageButton thumbnail;
    private Button shutter, formatButton, exposure, gain, streamButton;
    private TextView status;
    private View flash;
    private boolean visible, streaming, switchingPhoto;
    private int formats, rotation;
    private boolean matchPreview, mirror, stretch;
    private JSONArray streamFormats = new JSONArray();
    private String streamFormat = "";
    private String photoFormat = "";
    private SharedPreferences settings;
    private File recentThumbnail;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if ("yes".equals(getIntent().getStringExtra("landscape"))) {
            setRequestedOrientation(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        settings = getSharedPreferences("photography", MODE_PRIVATE);
        formats = settings.getInt("formats", PhotoFiles.Format.JPEG.bit);
        rotation = settings.getInt("rotation", 0);
        mirror = settings.getBoolean("mirror", false);
        matchPreview = settings.getBoolean("match_preview", true);
        recentThumbnail = new File(getFilesDir(), "most-recent-photo.jpg");
        buildView();
        refreshThumbnail();
    }

    @Override
    protected void onStart() {
        super.onStart();
        visible = true;
        connect();
    }

    @Override
    protected void onStop() {
        visible = false;
        if (preview != null) {
            PhotoCamera.Preview closing = preview;
            preview = null;
            new Thread(closing::close, "close-preview").start();
        }
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        controls.shutdown();
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) return;
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().getInsetsController().hide(WindowInsets.Type.systemBars());
            getWindow().getInsetsController().setSystemBarsBehavior(
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }

    private void buildView() {
        FrameLayout screen = new FrameLayout(this);
        screen.setBackgroundColor(Color.BLACK);
        image = new LivePreviewView(this);
        image.setOrientation(rotation, mirror);
        screen.addView(image, new FrameLayout.LayoutParams(-1, -1));

        flash = new View(this);
        flash.setBackgroundColor(Color.WHITE);
        flash.setAlpha(0);
        screen.addView(flash, new FrameLayout.LayoutParams(-1, -1));

        LinearLayout top = bar(LinearLayout.HORIZONTAL);
        top.addView(button("Advanced", this::openAdvanced));
        streamButton = button("Camera", this::chooseStream);
        top.addView(streamButton);
        top.addView(button("Photos", this::browse));
        screen.addView(top, panel(Gravity.TOP | Gravity.CENTER_HORIZONTAL));

        LinearLayout bottom = bar(LinearLayout.VERTICAL);
        status = new TextView(this);
        status.setGravity(Gravity.CENTER);
        status.setTextColor(Color.WHITE);
        status.setPadding(dp(8), dp(5), dp(8), dp(5));
        status.setBackgroundColor(0xB8000000);
        status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        bottom.addView(status, new LinearLayout.LayoutParams(-1, -2));

        LinearLayout settingsBar = bar(LinearLayout.HORIZONTAL);
        exposure = button("Exposure", () -> editOption("Exposure", "exp", " ms"));
        gain = button("Gain", () -> editOption("Gain", "gain", ""));
        formatButton = button(formatLabel(), this::chooseFormats);
        settingsBar.addView(exposure);
        settingsBar.addView(gain);
        settingsBar.addView(formatButton);
        bottom.addView(settingsBar);

        FrameLayout actions = new FrameLayout(this);
        thumbnail = new ImageButton(this);
        thumbnail.setScaleType(ImageView.ScaleType.CENTER_CROP);
        thumbnail.setContentDescription("Most recent photograph");
        thumbnail.setOnClickListener(v -> showRecent());
        FrameLayout.LayoutParams thumb = new FrameLayout.LayoutParams(dp(56), dp(56), Gravity.START | Gravity.CENTER_VERTICAL);
        thumb.setMarginStart(dp(20));
        actions.addView(thumbnail, thumb);

        shutter = new Button(this);
        shutter.setContentDescription("Take photograph");
        shutter.setBackground(roundShutter());
        shutter.setOnClickListener(v -> releaseShutter());
        FrameLayout.LayoutParams shutterPosition = new FrameLayout.LayoutParams(dp(72), dp(72), Gravity.CENTER);
        actions.addView(shutter, shutterPosition);
        bottom.addView(actions, new LinearLayout.LayoutParams(-1, dp(84)));
        screen.addView(bottom, panel(Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL));
        setContentView(screen);
    }

    private GradientDrawable roundShutter() {
        GradientDrawable circle = new GradientDrawable();
        circle.setShape(GradientDrawable.OVAL);
        circle.setColor(0xFFF3F1EC);
        circle.setStroke(dp(5), 0xFF77A9B6);
        return circle;
    }

    private LinearLayout bar(int orientation) {
        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(orientation);
        bar.setGravity(Gravity.CENTER);
        return bar;
    }

    private FrameLayout.LayoutParams panel(int gravity) {
        FrameLayout.LayoutParams params = new FrameLayout.LayoutParams(-2, -2, gravity);
        params.setMargins(dp(8), dp(10), dp(8), dp(10));
        return params;
    }

    private Button button(String label, Runnable click) {
        Button button = new Button(this);
        button.setText(label);
        button.setAllCaps(false);
        button.setOnClickListener(v -> click.run());
        return button;
    }

    private int dp(float size) {
        return Math.round(size * getResources().getDisplayMetrics().density);
    }

    private void openAdvanced() {
        if (switchingPhoto) return;
        Intent intent = new Intent(this, WViewActivity.class);
        if (getIntent().getExtras() != null) intent.putExtras(getIntent().getExtras());
        startActivity(intent);
    }

    private void connect() {
        setStreaming(false, "Opening camera…");
        controls.execute(() -> {
            try {
                JSONObject state;
                for (int attempt = 0;; attempt++) {
                    try {
                        state = camera.get("/camera/status");
                        break;
                    } catch (ConnectException failure) {
                        if (attempt == 9) throw failure;
                        Thread.sleep(250);
                    }
                }
                if ("closed".equals(state.optString("status"))) {
                    JSONArray cameras = camera.list("/camera");
                    if (cameras.length() == 0) throw new IOException("No camera found. Check the camera connection.");
                    if (cameras.length() > 1) {
                        runOnUiThread(() -> chooseCamera(cameras));
                        return;
                    }
                    openCamera(cameras.getJSONObject(0).getInt("id"));
                } else {
                    configureStream(state);
                }
            } catch (Exception failure) {
                showCameraError(failure);
            }
        });
    }

    private void chooseCamera(JSONArray cameras) {
        if (!visible) return;
        String[] labels = new String[cameras.length()];
        for (int i = 0; i < labels.length; i++) labels[i] = cameras.optJSONObject(i).optString("name");
        new AlertDialog.Builder(this).setTitle("Camera").setItems(labels, (dialog, index) ->
                controls.execute(() -> {
                    try {
                        openCamera(cameras.getJSONObject(index).getInt("id"));
                    } catch (Exception failure) {
                        showCameraError(failure);
                    }
                })).setOnCancelListener(dialog -> setStreaming(false, "Select a camera to start preview")).show();
    }

    private void openCamera(int id) throws Exception {
        camera.post("/camera", new JSONObject().put("operation", "open").put("id", id));
        configureStream(camera.get("/camera/status"));
    }

    private void configureStream(JSONObject state) throws Exception {
        JSONArray choices = camera.list("/camera/formats");
        if (choices.length() == 0) throw new IOException("Camera has no available preview formats");
        JSONObject first = choices.getJSONObject(0);
        String photo = preferredFormat(choices, "photo_format", first).getString("format_id");
        String active = state.optString("format_id");
        if (!"streaming".equals(state.optString("status"))) {
            active = preferredFormat(choices, "preview_format", defaultPreview(choices, first)).getString("format_id");
            startStream(active);
        }
        final String selected = active;
        JSONObject stretchSetting = camera.get("/camera/option/live_stretch");
        runOnUiThread(() -> {
            if (!visible) return;
            streamFormats = choices;
            if (!selected.equals(streamFormat)) image.resetZoom();
            streamFormat = selected;
            photoFormat = photo;
            stretch = stretchSetting.optDouble("value") == 1;
            setStreaming(true, "");
            startPreview();
        });
        refreshExposureAndGain();
    }

    private JSONObject preferredFormat(JSONArray choices, String key, JSONObject fallback) throws Exception {
        String preferred = settings.getString(key, "");
        for (int i = 0; i < choices.length(); i++) {
            JSONObject choice = choices.getJSONObject(i);
            if (preferred.equals(choice.getString("format_id"))) return choice;
        }
        return fallback;
    }

    private static JSONObject defaultPreview(JSONArray choices, JSONObject full) throws Exception {
        final long targetPixels = 2_000_000L;
        long fullPixels = (long) full.getInt("width") * full.getInt("height");
        if (fullPixels <= targetPixels) return full;
        JSONObject best = full;
        long distance = fullPixels - targetPixels;
        for (int i = 0; i < choices.length(); i++) {
            JSONObject choice = choices.getJSONObject(i);
            if (!choice.optBoolean("roi") || !full.getString("format").equals(choice.getString("format"))
                    || full.getInt("bin") != choice.getInt("bin")) continue;
            long pixels = (long) choice.getInt("width") * choice.getInt("height");
            long candidateDistance = Math.abs(pixels - targetPixels);
            if (pixels < fullPixels && candidateDistance < distance) {
                best = choice;
                distance = candidateDistance;
            }
        }
        return best;
    }

    private void startStream(String id) throws Exception {
        camera.post("/camera/stream", new JSONObject().put("op", "start")
                .put("format_id", id).put("max_framerate", 10));
    }

    private void chooseStream() {
        if (switchingPhoto) return;
        if (streamFormats.length() == 0 || !streaming) {
            connect();
            return;
        }
        new AlertDialog.Builder(this).setTitle("Camera resolutions")
                .setItems(new String[]{"Preview · " + streamFormat, "Photo · " + photoFormat},
                        (dialog, index) -> chooseResolution(index == 1))
                .setNegativeButton("Cancel", null).show();
    }

    private void chooseResolution(boolean photo) {
        String active = photo ? photoFormat : streamFormat;
        String[] labels = new String[streamFormats.length()];
        int selected = -1;
        for (int i = 0; i < labels.length; i++) {
            labels[i] = streamFormats.optJSONObject(i).optString("format_id");
            if (labels[i].equals(active)) selected = i;
        }
        new AlertDialog.Builder(this).setTitle(photo ? "Photo resolution and binning" : "Preview resolution and binning")
                .setSingleChoiceItems(labels, selected, (dialog, index) -> {
                    dialog.dismiss();
                    if (switchingPhoto || labels[index].equals(active)) return;
                    if (photo) {
                        photoFormat = labels[index];
                        settings.edit().putString("photo_format", photoFormat).apply();
                        status.setText("Photo resolution · " + photoFormat);
                        return;
                    }
                    setStreaming(false, "Changing preview resolution…");
                    controls.execute(() -> {
                        try {
                            startStream(labels[index]);
                            settings.edit().putString("preview_format", labels[index]).apply();
                            configureStream(camera.get("/camera/status"));
                        } catch (Exception failure) {
                            showCameraError(failure);
                        }
                    });
                }).setNegativeButton("Cancel", null).show();
    }

    private void startPreview() {
        if (preview != null) return;
        PhotoCamera.Preview reader = camera.new Preview();
        preview = reader;
        new Thread(() -> {
            try {
                reader.read(image::decodeTarget, bitmap -> {
                    if (!previewUpdatePending.compareAndSet(false, true)) {
                        bitmap.recycle();
                        return;
                    }
                    runOnUiThread(() -> {
                        previewUpdatePending.set(false);
                        if (preview != reader || !visible) {
                            bitmap.recycle();
                            return;
                        }
                        image.showFrame(bitmap);
                    });
                });
            } catch (Exception failure) {
                runOnUiThread(() -> {
                    if (preview != reader || !visible) return;
                    preview = null;
                    setStreaming(false, "Preview disconnected. Tap Camera to reconnect.");
                });
            }
        }, "camera-preview").start();
    }

    private void setStreaming(boolean active, String message) {
        streaming = active;
        shutter.setEnabled(active);
        shutter.setAlpha(active ? 1 : 0.45f);
        exposure.setEnabled(active);
        gain.setEnabled(active);
        status.setText(message);
    }

    private void showCameraError(Exception failure) {
        runOnUiThread(() -> {
            if (visible) setStreaming(false, detail(failure));
        });
    }

    private void refreshExposureAndGain() {
        readSetting(exposure, "Exposure", "exp", " ms");
        readSetting(gain, "Gain", "gain", "");
    }

    private void readSetting(Button view, String label, String id, String unit) {
        try {
            double value = camera.get("/camera/option/" + id).getDouble("value");
            runOnUiThread(() -> {
                if (!visible) return;
                view.setEnabled(streaming);
                view.setText(label + " " + valueLabel(value) + unit);
            });
        } catch (Exception failure) {
            runOnUiThread(() -> {
                if (!visible) return;
                view.setEnabled(false);
                view.setText(label);
            });
        }
    }

    private void editOption(String label, String id, String unit) {
        if (switchingPhoto) return;
        controls.execute(() -> {
            try {
                JSONArray options = camera.list("/camera/options");
                for (int i = 0; i < options.length(); i++) {
                    JSONObject option = options.getJSONObject(i);
                    if (id.equals(option.optString("option_id"))) {
                        runOnUiThread(() -> settingDialog(label, id, unit, option));
                        return;
                    }
                }
                throw new IOException(label + " is unavailable on this camera");
            } catch (Exception failure) {
                message(detail(failure));
            }
        });
    }

    private void settingDialog(String label, String id, String unit, JSONObject option) {
        if (!visible) return;
        if (option.optBoolean("read_only")) {
            status.setText(label + " is read-only");
            return;
        }
        double min = option.optDouble("min");
        double max = option.optDouble("max");
        EditText entry = new EditText(this);
        entry.setInputType(InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_FLAG_DECIMAL
                | InputType.TYPE_NUMBER_FLAG_SIGNED);
        entry.setText(valueLabel(option.optDouble("cur")));
        entry.selectAll();
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle(label + unit)
                .setMessage(valueLabel(min) + " to " + valueLabel(max) + unit)
                .setView(entry).setNegativeButton("Cancel", null).setPositiveButton("Set", null).create();
        dialog.setOnShowListener(unused -> dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
            double value;
            try {
                value = Double.parseDouble(entry.getText().toString());
                if (!Double.isFinite(value) || value < min || value > max) throw new NumberFormatException();
            } catch (NumberFormatException failure) {
                entry.setError("Enter a value within the range");
                return;
            }
            dialog.dismiss();
            controls.execute(() -> {
                try {
                    camera.post("/camera/option/" + id, new JSONObject().put("value", value));
                    refreshExposureAndGain();
                } catch (Exception failure) {
                    message(detail(failure));
                }
            });
        }));
        dialog.show();
    }

    private static String valueLabel(double value) {
        return java.math.BigDecimal.valueOf(value).stripTrailingZeros().toPlainString();
    }

    private String formatLabel() {
        List<String> selected = new ArrayList<>();
        for (PhotoFiles.Format format : PhotoFiles.Format.values()) {
            if ((formats & format.bit) != 0) selected.add(format.name());
        }
        return selected.size() <= 2 ? TextUtils.join(" + ", selected) : selected.size() + " formats";
    }

    private void chooseFormats() {
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setPadding(dp(18), 0, dp(18), 0);
        PhotoFiles.Format[] available = PhotoFiles.Format.values();
        CheckBox[] selected = new CheckBox[available.length];
        for (int i = 0; i < available.length; i++) {
            PhotoFiles.Format format = available[i];
            selected[i] = check(layout, format == PhotoFiles.Format.TIFF ? "16-bit TIFF" : format.name(),
                    (formats & format.bit) != 0);
        }
        CheckBox match = check(layout, "Match preview stretch and orientation (PNG/JPEG)", matchPreview);
        CheckBox stretchBox = check(layout, "Preview stretch", stretch);
        CheckBox mirrorBox = check(layout, "Mirror preview", mirror);
        int[] angle = {rotation};
        Button rotate = button("Preview rotation " + angle[0] + "°", () -> {});
        rotate.setOnClickListener(v -> {
            angle[0] = (angle[0] + 90) % 360;
            rotate.setText("Preview rotation " + angle[0] + "°");
        });
        layout.addView(rotate);
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(layout);
        AlertDialog dialog = new AlertDialog.Builder(this).setTitle("Photo formats and preview")
                .setView(scroll).setNegativeButton("Cancel", null).setPositiveButton("Apply", null).create();
        dialog.setOnShowListener(unused -> dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
            int mask = 0;
            for (int i = 0; i < available.length; i++) if (selected[i].isChecked()) mask |= available[i].bit;
            if (mask == 0) {
                Toast.makeText(this, "Select at least one format", Toast.LENGTH_SHORT).show();
                return;
            }
            formats = mask;
            matchPreview = match.isChecked();
            mirror = mirrorBox.isChecked();
            rotation = angle[0];
            settings.edit().putInt("formats", formats).putBoolean("match_preview", matchPreview)
                    .putBoolean("mirror", mirror).putInt("rotation", rotation).apply();
            formatButton.setText(formatLabel());
            image.setOrientation(rotation, mirror);
            dialog.dismiss();
            boolean requestedStretch = stretchBox.isChecked();
            if (requestedStretch == stretch || !streaming) return;
            controls.execute(() -> {
                try {
                    camera.post("/camera/option/live_stretch", new JSONObject().put("value", requestedStretch ? 1 : 0));
                    runOnUiThread(() -> stretch = requestedStretch);
                } catch (Exception failure) {
                    message(detail(failure));
                }
            });
        }));
        dialog.show();
    }

    private CheckBox check(LinearLayout layout, String label, boolean selected) {
        CheckBox box = new CheckBox(this);
        box.setText(label);
        box.setChecked(selected);
        layout.addView(box);
        return box;
    }

    @Override
    public boolean onKeyDown(int key, KeyEvent event) {
        if (key != KeyEvent.KEYCODE_VOLUME_UP) return super.onKeyDown(key, event);
        if (event.getRepeatCount() == 0) releaseShutter();
        return true;
    }

    @Override
    public boolean onKeyUp(int key, KeyEvent event) {
        return key == KeyEvent.KEYCODE_VOLUME_UP || super.onKeyUp(key, event);
    }

    private void releaseShutter() {
        if (switchingPhoto) return;
        if (!streaming) {
            status.setText("Start the live preview to take a photograph");
            return;
        }
        if (Build.VERSION.SDK_INT < 29 && checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE)
                != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.WRITE_EXTERNAL_STORAGE}, REQUEST_STORAGE);
            return;
        }
        if (!SHOTS.tryAcquire()) {
            status.setText("Shutter is busy. Try again when a photograph finishes.");
            return;
        }
        int outputs = formats;
        String target = photoFormat;
        boolean changingMode = !target.equals(streamFormat);
        switchingPhoto = changingMode;
        boolean useStretch = matchPreview && stretch;
        int turn = matchPreview ? rotation : 0;
        boolean flip = matchPreview && mirror;
        flash.animate().cancel();
        flash.setAlpha(0.22f);
        flash.animate().alpha(0).setDuration(190).start();
        status.setText(changingMode ? "Capturing " + target + "…" : "Waiting for the next frame…");
        SHUTTER.execute(() -> {
            int[] previewLost = new int[1];
            try {
                OLSApi.OLS nativeApi = LiveStackerMain.ols.api;
                byte[] error = new byte[2048];
                Pointer ticket = nativeApi.ols_android_photo_request(outputs, target, previewLost, error, error.length);
                String warning = Native.toString(error, "UTF-8");
                if (ticket == null) throw new IOException(warning);
                if (changingMode) finishAcquisition(true, previewLost[0] != 0,
                        warning.isEmpty() ? "Saving photograph…" : warning);
                SAVER.execute(() -> save(nativeApi, ticket, outputs, useStretch, turn, flip, warning));
            } catch (Exception failure) {
                SHOTS.release();
                finishAcquisition(changingMode, previewLost[0] != 0, detail(failure));
            }
        });
    }

    private void finishAcquisition(boolean changingMode, boolean previewLost, String text) {
        runOnUiThread(() -> {
            if (changingMode) switchingPhoto = false;
            if (previewLost) setStreaming(false, text);
            else if (visible) status.setText(text);
            else Toast.makeText(getApplicationContext(), text, Toast.LENGTH_LONG).show();
        });
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] result) {
        super.onRequestPermissionsResult(requestCode, permissions, result);
        if (requestCode != REQUEST_STORAGE) return;
        if (result.length > 0 && result[0] == PackageManager.PERMISSION_GRANTED) releaseShutter();
        else status.setText("Storage permission was denied");
    }

    private void save(OLSApi.OLS nativeApi, Pointer ticket, int outputs, boolean useStretch, int turn, boolean flip,
                      String warning) {
        String instant = new SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.US).format(new Date());
        String stem = "OLS_" + instant + "_" + java.util.UUID.randomUUID().toString().substring(0, 8);
        String base = new File(getCacheDir(), stem).getPath();
        byte[] error = new byte[2048];
        File small = new File(base + ".thumb.jpg");
        List<String> saved = new ArrayList<>();
        List<String> failures = new ArrayList<>();
        if (!warning.isEmpty()) failures.add(warning);
        Uri latestUri = null;
        try {
            int done = nativeApi.ols_android_photo_save(ticket, base, outputs, useStretch ? 1 : 0,
                    turn, flip ? 1 : 0, error, error.length);
            String encoderError = Native.toString(error, "UTF-8");
            if (!encoderError.isEmpty()) failures.add(encoderError);
            for (PhotoFiles.Format format : PhotoFiles.Format.values()) {
                if ((done & format.bit) == 0) continue;
                String name = stem + format.extension;
                try {
                    Uri uri = PhotoFiles.publish(getApplicationContext(), new File(base + format.extension), name, format);
                    if (latestUri == null) latestUri = uri;
                    saved.add(format.directory() + "/" + name);
                } catch (Exception failure) {
                    failures.add(format.name() + " " + detail(failure));
                }
            }
            if (!saved.isEmpty()) {
                if ((done & THUMBNAIL) != 0 && small.renameTo(recentThumbnail)) {
                    settings.edit().putString("recent_uri", latestUri == null ? "" : latestUri.toString()).apply();
                    runOnUiThread(this::refreshThumbnail);
                }
                String result = "Saved " + TextUtils.join("\n", saved);
                if (!failures.isEmpty()) result += "\n" + TextUtils.join("\n", failures);
                message(result);
            } else {
                message(failures.isEmpty() ? "Photograph could not be saved" : TextUtils.join("\n", failures));
            }
        } catch (Exception failure) {
            message(detail(failure));
        } finally {
            for (PhotoFiles.Format format : PhotoFiles.Format.values()) new File(base + format.extension).delete();
            small.delete();
            SHOTS.release();
        }
    }

    private void refreshThumbnail() {
        Bitmap bitmap = BitmapFactory.decodeFile(recentThumbnail.getPath());
        thumbnail.setImageBitmap(bitmap);
        thumbnail.setVisibility(bitmap == null ? View.INVISIBLE : View.VISIBLE);
    }

    private void showRecent() {
        String recent = settings.getString("recent_uri", "");
        if (recent.isEmpty() || !openPhoto(Uri.parse(recent))) {
            ImageView picture = new ImageView(this);
            picture.setAdjustViewBounds(true);
            picture.setImageBitmap(BitmapFactory.decodeFile(recentThumbnail.getPath()));
            new AlertDialog.Builder(this).setTitle("Most recent photograph").setView(picture)
                    .setPositiveButton("Browse photos", (dialog, which) -> browse())
                    .setNegativeButton("Close", null).show();
        }
    }

    private void browse() {
        new AlertDialog.Builder(this).setTitle("Saved photographs")
                .setItems(new String[]{"Gallery photos", "Scientific files"}, (dialog, index) ->
                        browseFolder(index == 0 ? Environment.DIRECTORY_PICTURES : Environment.DIRECTORY_DOWNLOADS))
                .setNegativeButton("Cancel", null).show();
    }

    private void browseFolder(String directory) {
        Intent picker = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*");
        picker.addCategory(Intent.CATEGORY_OPENABLE);
        if (Build.VERSION.SDK_INT >= 26) {
            picker.putExtra(DocumentsContract.EXTRA_INITIAL_URI, DocumentsContract.buildDocumentUri(
                    "com.android.externalstorage.documents", "primary:" + directory + "/OpenLiveStacker"));
        }
        try {
            startActivityForResult(picker, PICK_PHOTO);
        } catch (android.content.ActivityNotFoundException failure) {
            status.setText("Photos are in Pictures/OpenLiveStacker and Download/OpenLiveStacker");
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int result, Intent data) {
        super.onActivityResult(requestCode, result, data);
        if (requestCode == PICK_PHOTO && result == RESULT_OK && data != null && data.getData() != null
                && !openPhoto(data.getData())) {
            status.setText("No viewer is installed for this format");
        }
    }

    private boolean openPhoto(Uri uri) {
        Intent intent = new Intent(Intent.ACTION_VIEW, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try {
            startActivity(intent);
            return true;
        } catch (android.content.ActivityNotFoundException | SecurityException failure) {
            return false;
        }
    }

    private void message(String text) {
        runOnUiThread(() -> {
            if (visible) status.setText(text);
            else Toast.makeText(getApplicationContext(), text, Toast.LENGTH_LONG).show();
        });
    }

    private static String detail(Exception failure) {
        return failure.getMessage() == null ? failure.getClass().getSimpleName() : failure.getMessage();
    }
}
