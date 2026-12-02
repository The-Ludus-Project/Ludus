package org.ludus.mobile;

import android.os.Bundle;
import android.os.Process;
import android.util.Log;
import android.view.Gravity;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import com.google.androidgamesdk.GameActivity;

public final class SmokeActivity extends GameActivity {
    static { System.loadLibrary("ludus_mobile"); }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        Button stop = new Button(this);
        stop.setText("Ludus M1 · End session");
        stop.setOnClickListener(view -> finish());
        addContentView(stop, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL));
        Log.i("LudusM1", "event=shell pid=" + Process.myPid() + " ms=" + System.currentTimeMillis());
    }
}
