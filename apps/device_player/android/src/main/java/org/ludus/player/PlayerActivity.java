package org.ludus.player;

import android.content.Context;
import android.content.res.AssetManager;
import android.graphics.Color;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.TextView;
import androidx.core.graphics.Insets;
import androidx.core.view.ViewCompat;
import androidx.core.view.WindowCompat;
import androidx.core.view.WindowInsetsCompat;
import androidx.core.view.WindowInsetsControllerCompat;
import com.google.androidgamesdk.GameActivity;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

/**
 * Hosts one Play on Device demo. Native code (apps/device_player/android/host.cpp) draws and navigates; this class owns
 * the message, the button, the launch request and the private copy of the demo.
 */
public final class PlayerActivity extends GameActivity {
    static { System.loadLibrary("ludus_device_player"); }

    private static final String TAG = "LudusPlayer";
    // scripts/python/mobile_deploy_android.py stages these assets and passes these extras.
    private static final String DEMO_ASSETS = "demo";
    private static final String DEMO_IDENTITY_ASSET = "ludus/demo-identity";
    private static final String BUILD_IDENTITY_ASSET = "ludus/build-identity";
    private static final String LAUNCH_EXTRA = "ludusDeployLaunch";
    private static final String EXPORT_EXTRA = "ludusExportFrame";
    private static final int IDENTITY_LENGTH = 64;
    private static final int COPY_BYTES = 1 << 16;
    // PlayerAction in player_bridge.hpp.
    private static final int ACTION_NONE = 0;
    private static final int ACTION_TRY_AGAIN = 2;
    private static final int MARGIN_DP = 20;
    private static final int MESSAGE_SP = 20;

    private TextView message;
    private Button action;
    private int offeredAction = ACTION_NONE;
    private int chosenAction = ACTION_NONE;
    private boolean hasForwardedFocus;

    // Activity.recreate() can preserve the focused window without sending a
    // new focus transition to the replacement GameActivity's native loop.
    private final Runnable restoreWindowFocus = () -> {
        if (!hasForwardedFocus && hasWindowFocus()) onWindowFocusChanged(true);
    };

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        hasForwardedFocus = hasFocus;
        super.onWindowFocusChanged(hasFocus);
    }

    @Override protected void onResume() {
        super.onResume();
        getWindow().getDecorView().post(restoreWindowFocus);
    }

    @Override protected void onPause() {
        getWindow().getDecorView().removeCallbacks(restoreWindowFocus);
        super.onPause();
    }

    @Override protected void onCreate(Bundle state) {
        // The demo fills the screen, like on iPad. A swipe from an edge shows the system bars again for a moment.
        WindowCompat.setDecorFitsSystemWindows(getWindow(), false);
        WindowManager.LayoutParams attributes = getWindow().getAttributes();
        attributes.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(attributes);
        super.onCreate(state);
        WindowInsetsControllerCompat bars = WindowCompat.getInsetsController(getWindow(), getWindow().getDecorView());
        bars.setSystemBarsBehavior(WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        bars.hide(WindowInsetsCompat.Type.systemBars());
        addControls();
    }

    private void addControls() {
        int margin = Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, MARGIN_DP,
                getResources().getDisplayMetrics()));
        message = new TextView(this);
        message.setTextColor(Color.WHITE);
        message.setTextSize(TypedValue.COMPLEX_UNIT_SP, MESSAGE_SP);
        message.setGravity(Gravity.CENTER);
        message.setPadding(margin, margin, margin, margin);
        message.setText("Checking the demo…");
        action = new Button(this);
        action.setVisibility(View.GONE);
        action.setOnClickListener(view -> choose());
        FrameLayout controls = new FrameLayout(this);
        controls.addView(message, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER));
        FrameLayout.LayoutParams corner = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.END);
        corner.setMargins(margin, margin, margin, margin);
        controls.addView(action, corner);
        ViewCompat.setOnApplyWindowInsetsListener(controls, (view, insets) -> {
            Insets safe = insets.getInsets(WindowInsetsCompat.Type.systemBars()
                    | WindowInsetsCompat.Type.displayCutout());
            view.setPadding(safe.left, safe.top, safe.right, safe.bottom);
            return insets;
        });
        // The layer has no click listener of its own, so a touch beside the button reaches the demo.
        addContentView(controls, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));
    }

    private synchronized void choose() { chosenAction = offeredAction; }

    // Everything below is called from native code.

    private synchronized int takeAction() {
        int result = chosenAction;
        chosenAction = ACTION_NONE;
        return result;
    }

    private void showState(byte[] bytes, int offered) {
        String text = new String(bytes, StandardCharsets.UTF_8);
        runOnUiThread(() -> {
            if (isDestroyed()) return;
            message.setText(text);
            message.setVisibility(text.isEmpty() ? View.GONE : View.VISIBLE);
            synchronized (this) { offeredAction = offered; }
            action.setText(offered == ACTION_TRY_AGAIN ? "Try Again" : "Reset View");
            action.setVisibility(offered == ACTION_NONE ? View.GONE : View.VISIBLE);
        });
    }

    private String getBuildIdentity() { return readIdentity(this, BUILD_IDENTITY_ASSET); }
    private String getDemoIdentity() { return readIdentity(this, DEMO_IDENTITY_ASSET); }
    private String getLaunch() {
        String launch = getIntent().getStringExtra(LAUNCH_EXTRA);
        return launch == null ? "" : launch;
    }
    private boolean shouldExportFrame() { return getIntent().getBooleanExtra(EXPORT_EXTRA, false); }
    private int getSystemMajor() {
        String major = Build.VERSION.RELEASE.split("[^0-9]", 2)[0];
        // Preview builds can name a release without a number. The manifest's minSdkVersion is Android 10.
        return major.isEmpty() ? 10 : Integer.parseInt(major);
    }

    /** A worker thread calls this. Returns the demo's directory, or null when it could not be copied. */
    private static String copyDemo(Context context, boolean shouldReplace) {
        AssetManager assets = context.getAssets();
        File root = new File(context.getFilesDir(), DEMO_ASSETS);
        String identity = readIdentity(context, DEMO_IDENTITY_ASSET);
        if (identity.isEmpty()) return new File(root, "none").getPath();
        File directory = new File(root, identity);
        try {
            if (!shouldReplace && directory.isDirectory()) return directory.getPath();
            // One demo belongs to one installed app, so nothing else in this directory is needed any more.
            remove(root);
            File partial = new File(root, "partial");
            copy(assets, DEMO_ASSETS, partial);
            if (!partial.renameTo(directory)) throw new IOException("Could not rename " + partial);
            return directory.getPath();
        } catch (IOException error) {
            Log.e(TAG, "Could not copy the demo out of the app.", error);
            remove(root);
            return null;
        }
    }

    private static String readIdentity(Context context, String asset) {
        try (InputStream input = context.getAssets().open(asset)) {
            ByteArrayOutputStream bytes = new ByteArrayOutputStream();
            byte[] buffer = new byte[IDENTITY_LENGTH + 1];
            for (int count = input.read(buffer); count > 0 && bytes.size() <= IDENTITY_LENGTH; count = input.read(buffer)) {
                bytes.write(buffer, 0, count);
            }
            String text = new String(bytes.toByteArray(), StandardCharsets.US_ASCII);
            return text.matches("[0-9a-f]{" + IDENTITY_LENGTH + "}") ? text : "";
        } catch (IOException error) {
            return "";
        }
    }

    private static void copy(AssetManager assets, String asset, File destination) throws IOException {
        // AssetManager lists a file as an empty directory.
        String[] names = assets.list(asset);
        if (names != null && names.length != 0) {
            if (!destination.isDirectory() && !destination.mkdirs()) throw new IOException("Could not create " + destination);
            for (String name : names) copy(assets, asset + "/" + name, new File(destination, name));
            return;
        }
        try (InputStream input = assets.open(asset); OutputStream output = new FileOutputStream(destination)) {
            byte[] buffer = new byte[COPY_BYTES];
            for (int count = input.read(buffer); count > 0; count = input.read(buffer)) output.write(buffer, 0, count);
        }
    }

    private static void remove(File file) {
        File[] children = file.listFiles();
        if (children != null) {
            for (File child : children) remove(child);
        }
        if (file.exists() && !file.delete()) Log.w(TAG, "Could not remove " + file);
    }
}
