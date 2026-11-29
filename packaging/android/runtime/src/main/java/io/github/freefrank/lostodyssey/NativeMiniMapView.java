package io.github.freefrank.lostodyssey;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.Shader;
import android.view.View;
import java.util.HashMap;

/** Independent Canvas rendering from retail minimap vertices; no screen pixels are read. */
final class NativeMiniMapView extends View {
    private static final int STRIDE = 29;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final float[] vertices = new float[6];
    private final int[] colors = new int[3];
    private final float[] uv = new float[6];
    private final HashMap<Integer, Texture> textures = new HashMap<>();
    private float[] frame = new float[0];
    private static final class Texture {
        final Bitmap bitmap;
        final BitmapShader shader;
        Texture(Bitmap bitmap) { this.bitmap = bitmap; shader = new BitmapShader(bitmap, Shader.TileMode.REPEAT, Shader.TileMode.REPEAT); }
    }

    NativeMiniMapView(Context context) { super(context); }

    void setFrame(float[] value) {
        boolean valid = value != null && value.length >= 4 && (value.length - 4) % STRIDE == 0
            && value.length <= 4 + 8192 * STRIDE;
        if (valid) for (float number : value) if (!Float.isFinite(number)) { valid = false; break; }
        if (valid) valid = value[2] > 0 && value[3] > 0 && value[2] <= 4096 && value[3] <= 4096;
        if (valid) for (int p = 4; p + STRIDE <= value.length; p += STRIDE) {
            int id = (int) value[p + 4];
            if (id > 0 && id <= 32 && !textures.containsKey(id)) {
                int[] pixels = CompanionSnapshot.nativeMinimapTexture(id);
                if (pixels != null && pixels.length >= 2 && pixels[0] > 0 && pixels[1] > 0
                        && pixels[0] <= 2048 && pixels[1] <= 2048 && pixels.length == 2 + pixels[0] * pixels[1]) {
                    Bitmap bitmap = Bitmap.createBitmap(pixels, 2, pixels[0], pixels[0], pixels[1], Bitmap.Config.ARGB_8888);
                    textures.put(id, new Texture(bitmap));
                }
            }
        }
        frame = valid ? value : new float[0];
        invalidate();
    }

    @Override protected void onDetachedFromWindow() { frame = new float[0]; super.onDetachedFromWindow(); }

    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        float[] data = frame;
        if (data.length < 4) return;
        float scale = Math.min(getWidth() / data[2], getHeight() / data[3]);
        int root = canvas.save();
        canvas.translate((getWidth() - data[2] * scale) / 2, (getHeight() - data[3] * scale) / 2);
        canvas.scale(scale, scale);
        canvas.translate(-data[0], -data[1]);
        canvas.clipRect(data[0], data[1], data[0] + data[2], data[1] + data[3]);
        for (int base = 4; base + STRIDE <= data.length; base += STRIDE) {
            int id = (int) data[base + 4];
            Texture texture = textures.get(id);
            if (id != 0 && texture == null) continue;
            paint.setShader(texture == null ? null : texture.shader);
            for (int i = 0; i < 3; i++) {
                int p = base + 5 + i * 8;
                vertices[i * 2] = data[p]; vertices[i * 2 + 1] = data[p + 1];
                colors[i] = (channel(data[p + 5]) << 24) | (srgb(data[p + 2]) << 16)
                    | (srgb(data[p + 3]) << 8) | srgb(data[p + 4]);
                if (texture != null) {
                    uv[i*2] = data[p+6] * texture.bitmap.getWidth();
                    uv[i*2+1] = data[p+7] * texture.bitmap.getHeight();
                }
            }
            int saved = canvas.save();
            if (data[base + 2] > data[base] && data[base + 3] > data[base + 1])
                canvas.clipRect(data[base], data[base + 1], data[base + 2], data[base + 3]);
            canvas.drawVertices(Canvas.VertexMode.TRIANGLES, 6, vertices, 0, texture == null ? null : uv, 0, colors, 0, null, 0, 0, paint);
            canvas.restoreToCount(saved);
        }
        canvas.restoreToCount(root);
        paint.setShader(null);
    }

    private static int channel(float value) { return Math.round(Math.max(0, Math.min(1, value)) * 255); }
    private static int srgb(float value) {
        return channel(value <= 0.0031308f ? value * 12.92f : (float) (1.055 * Math.pow(value, 1.0 / 2.4) - 0.055));
    }
}
