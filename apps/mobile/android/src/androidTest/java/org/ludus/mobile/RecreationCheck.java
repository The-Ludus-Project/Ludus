package org.ludus.mobile;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.View;
import java.util.ArrayList;
import java.util.concurrent.atomic.AtomicBoolean;

// Run on the packaged playable fixture. The native loop publishes the first
// instruction only after the replacement window is active and can tick.
public final class RecreationCheck extends Instrumentation {
    private static final long TIMEOUT_MILLISECONDS = 10000;
    private static final long POLL_MILLISECONDS = 50;
    private volatile Activity resumedActivity;

    @Override public void onCreate(Bundle arguments) {
        super.onCreate(arguments);
        start();
    }

    @Override public void callActivityOnResume(Activity activity) {
        super.callActivityOnResume(activity);
        resumedActivity = activity;
    }

    private boolean awaitInstruction(Activity previous) {
        long deadline = SystemClock.uptimeMillis() + TIMEOUT_MILLISECONDS;
        AtomicBoolean hasInstruction = new AtomicBoolean();
        while (SystemClock.uptimeMillis() < deadline) {
            runOnMainSync(() -> {
                Activity activity = resumedActivity;
                if (activity == null || activity == previous || !activity.hasWindowFocus()) return;
                ArrayList<View> matches = new ArrayList<>();
                activity.getWindow().getDecorView().findViewsWithText(
                        matches, "Hold the left arrow to move", View.FIND_VIEWS_WITH_TEXT);
                hasInstruction.set(!matches.isEmpty());
            });
            if (hasInstruction.get()) return true;
            SystemClock.sleep(POLL_MILLISECONDS);
        }
        return false;
    }

    @Override public void onStart() {
        Intent launch = new Intent(getTargetContext(), SmokeActivity.class);
        launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        Activity original = startActivitySync(launch);
        Bundle result = new Bundle();
        if (!awaitInstruction(null)) {
            result.putString("failure", "Missing initial instruction. Install the playable APK with a readable save.");
        } else {
            runOnMainSync(original::recreate);
            if (!awaitInstruction(original)) {
                result.putString("failure", "Missing replacement instruction. Check window focus and native ticks.");
            }
        }
        finish(result.isEmpty() ? Activity.RESULT_OK : Activity.RESULT_CANCELED, result);
    }
}
