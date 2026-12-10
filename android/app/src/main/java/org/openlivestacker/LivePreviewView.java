// SPDX-License-Identifier: GPL-3.0-or-later
package org.openlivestacker;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Matrix;
import android.graphics.drawable.Drawable;
import android.util.DisplayMetrics;
import android.util.Size;
import android.view.GestureDetector;
import android.view.MotionEvent;
import android.view.ScaleGestureDetector;
import android.widget.ImageView;

final class LivePreviewView extends ImageView {
    private static final float MAX_ZOOM = 16f;

    private final Matrix transform = new Matrix();
    private final ScaleGestureDetector scaling;
    private final GestureDetector gestures;
    private int rotation;
    private boolean mirror, multiTouch;
    private float zoom = 1f;
    private float panX, panY;
    private volatile Size decodeTarget;

    LivePreviewView(Context context) {
        super(context);
        setScaleType(ScaleType.MATRIX);
        setClickable(true);
        setContentDescription("Live camera preview. Pinch to zoom, drag to pan, and double-tap to reset.");
        DisplayMetrics display = getResources().getDisplayMetrics();
        decodeTarget = new Size(display.widthPixels, display.heightPixels);
        scaling = new ScaleGestureDetector(context, new ScaleGestureDetector.SimpleOnScaleGestureListener() {
            private float previousX, previousY;

            @Override
            public boolean onScaleBegin(ScaleGestureDetector detector) {
                previousX = detector.getFocusX();
                previousY = detector.getFocusY();
                return getDrawable() != null;
            }

            @Override
            public boolean onScale(ScaleGestureDetector detector) {
                float next = Math.max(1f, Math.min(MAX_ZOOM, zoom * detector.getScaleFactor()));
                float ratio = next / zoom;
                float centerX = getWidth() / 2f;
                float centerY = getHeight() / 2f;
                float focusX = detector.getFocusX();
                float focusY = detector.getFocusY();
                panX = focusX - centerX - ratio * (previousX - centerX - panX);
                panY = focusY - centerY - ratio * (previousY - centerY - panY);
                previousX = focusX;
                previousY = focusY;
                zoom = next;
                updateDecodeTarget();
                updateTransform();
                return true;
            }
        });
        scaling.setQuickScaleEnabled(false);
        gestures = new GestureDetector(context, new GestureDetector.SimpleOnGestureListener() {
            @Override
            public boolean onDown(MotionEvent event) {
                return true;
            }

            @Override
            public boolean onScroll(MotionEvent down, MotionEvent move, float dx, float dy) {
                if (multiTouch || zoom == 1f) return false;
                panX -= dx;
                panY -= dy;
                updateTransform();
                return true;
            }

            @Override
            public boolean onDoubleTapEvent(MotionEvent event) {
                if (event.getActionMasked() == MotionEvent.ACTION_UP && !multiTouch) performClick();
                return true;
            }
        });
        gestures.setIsLongpressEnabled(false);
    }

    @Override
    @SuppressLint("ClickableViewAccessibility") // The double-tap callback calls performClick.
    public boolean onTouchEvent(MotionEvent event) {
        if (event.getActionMasked() == MotionEvent.ACTION_DOWN) multiTouch = false;
        if (event.getPointerCount() > 1) multiTouch = true;
        scaling.onTouchEvent(event);
        gestures.onTouchEvent(event);
        return true;
    }

    @Override
    public boolean performClick() {
        super.performClick();
        resetZoom();
        return true;
    }

    @Override
    protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
        super.onSizeChanged(width, height, oldWidth, oldHeight);
        updateDecodeTarget();
        updateTransform();
    }

    void showFrame(Bitmap bitmap) {
        setImageBitmap(bitmap);
        updateTransform();
    }

    void setOrientation(int degrees, boolean mirrored) {
        if (rotation == degrees && mirror == mirrored) return;
        rotation = degrees;
        mirror = mirrored;
        updateDecodeTarget();
        updateTransform();
    }

    void resetZoom() {
        zoom = 1f;
        panX = 0;
        panY = 0;
        updateDecodeTarget();
        updateTransform();
    }

    Size decodeTarget() {
        return decodeTarget;
    }

    private boolean sideways() {
        return rotation == 90 || rotation == 270;
    }

    private void updateDecodeTarget() {
        if (getWidth() <= 0 || getHeight() <= 0) return;
        int width = Math.round(getWidth() * zoom);
        int height = Math.round(getHeight() * zoom);
        decodeTarget = sideways() ? new Size(height, width) : new Size(width, height);
    }

    private void updateTransform() {
        Drawable frame = getDrawable();
        if (frame == null || getWidth() == 0 || getHeight() == 0) return;
        int sourceWidth = frame.getIntrinsicWidth();
        int sourceHeight = frame.getIntrinsicHeight();
        int orientedWidth = sideways() ? sourceHeight : sourceWidth;
        int orientedHeight = sideways() ? sourceWidth : sourceHeight;
        float scale = zoom * Math.min(getWidth() / (float) orientedWidth,
                getHeight() / (float) orientedHeight);
        panX = clampPan(panX, orientedWidth * scale - getWidth());
        panY = clampPan(panY, orientedHeight * scale - getHeight());

        transform.setTranslate(-sourceWidth / 2f, -sourceHeight / 2f);
        transform.postRotate(rotation);
        transform.postScale(mirror ? -scale : scale, scale);
        transform.postTranslate(getWidth() / 2f + panX, getHeight() / 2f + panY);
        setImageMatrix(transform);
    }

    private static float clampPan(float pan, float excess) {
        float limit = Math.max(0, excess / 2f);
        return Math.max(-limit, Math.min(limit, pan));
    }
}
