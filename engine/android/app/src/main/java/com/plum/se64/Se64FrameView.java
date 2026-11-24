package com.plum.se64;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.os.Handler;
import android.os.Looper;
import android.view.View;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/** Displays the latest complete frame from the native driver's shared ring. */
final class Se64FrameView extends View {
    private static final long POLL_MS = 33;
    private final File frameFile;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.DITHER_FLAG);
    private Bitmap bitmap;
    private ByteBuffer pixels;
    private long sharedHandle;
    private long shownFrame = -1;
    private boolean attached;
    private boolean active;
    interface FrameSizeListener { void resized(int width, int height); }
    private FrameSizeListener sizeListener;
    void setFrameSizeListener(FrameSizeListener listener) { sizeListener = listener; }

    private static native long nativeOpenFrameShm(String path);
    private static native int nativeFrameWidth(long handle);
    private static native int nativeFrameHeight(long handle);
    private static native long nativeCopyFrame(long handle, ByteBuffer target);
    private static native void nativeCloseFrameShm(long handle);

    private final Runnable poll = new Runnable() {
        @Override public void run() {
            if (!attached || !active) return;
            if (sharedHandle == 0) {
                sharedHandle = nativeOpenFrameShm(frameFile.getAbsolutePath());
                if (sharedHandle != 0) {
                    int width = nativeFrameWidth(sharedHandle);
                    int height = nativeFrameHeight(sharedHandle);
                    if (width <= 0 || height <= 0 || (long)width * height * 4 > Integer.MAX_VALUE) {
                        nativeCloseFrameShm(sharedHandle);
                        sharedHandle = 0;
                    } else {
                        if (sizeListener != null) sizeListener.resized(width, height);
                        bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
                        pixels = ByteBuffer.allocateDirect(width * height * 4).order(ByteOrder.nativeOrder());
                    }
                }
            }
            if (sharedHandle != 0 && pixels != null) {
                long number = nativeCopyFrame(sharedHandle, pixels);
                if (number > shownFrame) {
                    pixels.position(0);
                    bitmap.copyPixelsFromBuffer(pixels);
                    shownFrame = number;
                    invalidate();
                }
            }
            handler.postDelayed(this, POLL_MS);
        }
    };

    Se64FrameView(Context context, File runDir) {
        super(context);
        frameFile = new File(runDir, "frame-shm.bin");
        setLayerType(View.LAYER_TYPE_HARDWARE, null);
    }

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        attached = true;
        if (active) handler.post(poll);
    }

    @Override protected void onDetachedFromWindow() {
        attached = false;
        releaseFrame();
        super.onDetachedFromWindow();
    }

    void setActive(boolean value) {
        if (active == value) return;
        active = value;
        handler.removeCallbacks(poll);
        if (active && attached) handler.post(poll);
        else releaseFrame();
    }

    private void releaseFrame() {
        handler.removeCallbacks(poll);
        if (sharedHandle != 0) nativeCloseFrameShm(sharedHandle);
        sharedHandle = 0;
        pixels = null;
        if (bitmap != null) { bitmap.recycle(); bitmap = null; }
        shownFrame = -1;
        invalidate();
    }

    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        Bitmap current = bitmap;
        if (current == null || current.isRecycled() || getWidth() <= 0 || getHeight() <= 0) return;
        float scale = Math.min((float)getWidth() / current.getWidth(),
                (float)getHeight() / current.getHeight());
        float width = current.getWidth() * scale;
        float height = current.getHeight() * scale;
        float left = (getWidth() - width) * 0.5f;
        float top = (getHeight() - height) * 0.5f;
        canvas.drawBitmap(current, null, new RectF(left, top, left + width, top + height), paint);
    }
}
