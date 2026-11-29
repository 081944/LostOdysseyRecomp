package io.github.freefrank.lostodyssey;

import android.content.Context;
import android.media.AudioAttributes;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.util.Log;

/** Main-thread fallback for handheld controllers without an InputDevice vibrator. */
final class BodyRumble {
    private final Vibrator vibrator;
    private boolean active;
    private boolean reported;

    BodyRumble(Context context) { vibrator = context.getSystemService(Vibrator.class); }

    void setActive(boolean value) {
        active = value;
        if (!value && vibrator != null) vibrator.cancel();
    }

    void apply(int packed) {
        if (vibrator == null || !vibrator.hasVibrator()) return;
        int amplitude = packed & 255;
        int duration = packed >>> 8;
        if (!active || amplitude == 0 || duration == 0) {
            vibrator.cancel();
            return;
        }
        VibrationEffect effect = duration == 0xFFFFFF
            ? VibrationEffect.createWaveform(new long[] {0, 1000}, new int[] {0, amplitude}, 0)
            : VibrationEffect.createOneShot(duration, amplitude);
        try {
            vibrator.vibrate(effect, new AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_GAME).setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build());
            if (!reported) {
                Log.i("LOHaptics", "Using handheld body vibrator for game rumble");
                reported = true;
            }
        } catch (SecurityException error) {
            Log.w("LOHaptics", "Vibration permission unavailable", error);
        }
    }
}
