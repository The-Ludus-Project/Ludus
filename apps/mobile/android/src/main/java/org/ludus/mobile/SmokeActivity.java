package org.ludus.mobile;

import android.content.ComponentCallbacks2;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Bundle;
import android.os.Process;
import android.util.Log;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.TextView;
import androidx.core.graphics.Insets;
import androidx.core.view.ViewCompat;
import androidx.core.view.WindowInsetsCompat;
import com.google.androidgamesdk.GameActivity;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

public final class SmokeActivity extends GameActivity {
    static { System.loadLibrary("ludus_mobile"); }

    // One mailbox per Activity. Only the game loop consumes these flags.
    private static final int HAS_FOCUS = 1;
    private static final int ROUTE_CHANGED = 2;
    private static final int WARNING = 4;
    private static final int CRITICAL = 8;
    private static final int FOCUS_LOST = 16;
    private static final int MEASURE = 32;
    private static final int TWO_IMAGES = 64;
    private static final int DISPLAY_PACING = 128;
    private int events;
    private AudioManager audio;
    private AudioFocusRequest request;
    private long focusGeneration;
    private TextView instruction;
    private boolean hasForwardedFocus;

    // Activity.recreate() can preserve the focused window without sending a
    // new focus transition to the replacement GameActivity's native loop.
    private final Runnable restoreWindowFocus = () -> {
        if (!hasForwardedFocus && hasWindowFocus()) onWindowFocusChanged(true);
    };
    private final AudioDeviceCallback devices = new AudioDeviceCallback() {
        private void changed(AudioDeviceInfo[] devices) {
            for (AudioDeviceInfo device : devices) {
                if (device.isSink()) {
                    report(ROUTE_CHANGED);
                    return;
                }
            }
        }
        @Override public void onAudioDevicesAdded(AudioDeviceInfo[] added) { changed(added); }
        @Override public void onAudioDevicesRemoved(AudioDeviceInfo[] removed) { changed(removed); }
    };

    private synchronized void report(int event) { events |= event; }
    private synchronized void focus(boolean granted) {
        events = granted ? events | HAS_FOCUS : (events & ~HAS_FOCUS) | FOCUS_LOST;
    }
    private synchronized int takeEvents() {
        int result = events;
        events &= HAS_FOCUS | MEASURE | TWO_IMAGES | DISPLAY_PACING;
        return result;
    }

    private void showCaption(byte[] bytes) {
        String text = new String(bytes, StandardCharsets.UTF_8);
        runOnUiThread(() -> {
            if (!isDestroyed() && instruction != null) instruction.setText(text);
        });
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        hasForwardedFocus = hasFocus;
        super.onWindowFocusChanged(hasFocus);
    }

    @Override protected void onResume() {
        super.onResume();
        getWindow().getDecorView().post(restoreWindowFocus);
        if (audio == null) return;
        audio.registerAudioDeviceCallback(devices, null);
        long generation = ++focusGeneration;
        request = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).build())
                .setWillPauseWhenDucked(true)
                .setOnAudioFocusChangeListener(change -> {
                    if (request != null && generation == focusGeneration) {
                        focus(change == AudioManager.AUDIOFOCUS_GAIN);
                    }
                }).build();
        focus(audio.requestAudioFocus(request) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED);
    }

    @Override protected void onPause() {
        getWindow().getDecorView().removeCallbacks(restoreWindowFocus);
        if (request != null) {
            audio.abandonAudioFocusRequest(request);
            request = null;
            focus(false);
            audio.unregisterAudioDeviceCallback(devices);
        }
        super.onPause();
    }

    @Override public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        if (level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL ||
                level >= ComponentCallbacks2.TRIM_MEMORY_COMPLETE) report(CRITICAL);
        else if (level >= ComponentCallbacks2.TRIM_MEMORY_BACKGROUND) report(WARNING);
    }

    @Override protected void onCreate(Bundle state) {
        if (getIntent().getBooleanExtra("ludusMeasure", false)) {
            report(MEASURE | (getIntent().getBooleanExtra("ludusTwoImages", false) ? TWO_IMAGES : 0));
            if (getIntent().getBooleanExtra("ludusDisplayPacing", false)) report(DISPLAY_PACING);
            getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        }
        super.onCreate(state);
        Button stop = new Button(this);
        stop.setText("Ludus M1 · End session");
        stop.setOnClickListener(view -> finish());
        if (!hasPlayablePack()) {
            addContentView(stop, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL));
        } else {
            audio = getSystemService(AudioManager.class);
            instruction = new TextView(this);
            instruction.setGravity(Gravity.CENTER);
            instruction.setTextColor(android.graphics.Color.WHITE);
            ViewCompat.setOnApplyWindowInsetsListener(instruction, (view, insets) -> {
                Insets safe = insets.getInsets(WindowInsetsCompat.Type.systemBars() |
                        WindowInsetsCompat.Type.displayCutout());
                view.setPadding(safe.left, safe.top, safe.right, 0);
                return insets;
            });
            addContentView(instruction, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP));
        }
        Log.i("LudusM1", "event=shell pid=" + Process.myPid() + " ms=" + System.currentTimeMillis());
    }
    private boolean hasPlayablePack() {
        try {
            String[] assets = getAssets().list("");
            return assets != null && Arrays.asList(assets).contains("mobile-play.lupak");
        } catch (IOException error) {
            Log.e("LudusM3", "Could not list the APK assets. Reinstall the complete package.", error);
            return false;
        }
    }
}
