package io.github.qilin1066.punchout;

import org.libsdl.app.SDLActivity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.graphics.Insets;
import android.graphics.Color;
import android.content.res.ColorStateList;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.RelativeLayout;

// SDL's activity, with the touch controls over it and a Settings button for
// the game's settings menu (punchout/src/android_touch.cpp has the natives).
public final class GameActivity extends SDLActivity {
    static native void nativeTouch(int buttons, int x, int y);
    static native void nativeConfigure(boolean touch, boolean tapA);
    static native void nativeResumed(boolean resumed);
    static native int nativeUiState();
    static native void nativeSettings();
    private TouchControls controls;
    private Button settings;
    private boolean touch;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable refresh = new Runnable() {
        @Override public void run() {
            if (controls == null || isFinishing()) return;
            int state=nativeUiState();
            boolean open = (state & 1) != 0;
            controls.setState(open);
            String caption=open ? "Close" : "Settings";
            if (!caption.contentEquals(settings.getText())) settings.setText(caption);
            handler.postDelayed(this,33);
        }
    };
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (mLayout == null) return;
        android.content.SharedPreferences preferences = getSharedPreferences("controls", MODE_PRIVATE);
        touch = preferences.getBoolean("touch", true);
        boolean tapA = preferences.getBoolean("tapA", false);  // (a tap on the picture only points: A is the star punch)
        nativeConfigure(touch, tapA);
        controls = new TouchControls(this, touch, tapA);
        mLayout.addView(controls, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        float density=getResources().getDisplayMetrics().density;
        settings=new Button(this); settings.setText("Settings"); settings.setAllCaps(false); settings.setTextSize(12);
        settings.setFocusable(false); settings.setTextColor(Color.WHITE);
        settings.setBackgroundTintList(ColorStateList.valueOf(Color.argb(185,24,28,35)));
        RelativeLayout.LayoutParams position=new RelativeLayout.LayoutParams(Math.round(96*density),Math.round(48*density));
        position.addRule(RelativeLayout.ALIGN_PARENT_TOP); position.addRule(RelativeLayout.ALIGN_PARENT_RIGHT);
        position.topMargin=Math.round(8*density); position.rightMargin=Math.round(12*density);
        mLayout.addView(settings,position);
        settings.setOnClickListener(view -> { controls.release(); nativeSettings(); });
        settings.setOnApplyWindowInsetsListener((view,insets) -> {
            Insets safe=insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            RelativeLayout.LayoutParams p=(RelativeLayout.LayoutParams)view.getLayoutParams();
            p.topMargin=safe.top+Math.round(8*density); p.rightMargin=safe.right+Math.round(12*density);
            view.setLayoutParams(p); return insets;
        });
    }
    // The overlay's Tap: whether a touch on the picture presses A, kept for the next start.
    void tapChanged(boolean tapA) {
        getSharedPreferences("controls", MODE_PRIVATE).edit().putBoolean("tapA", tapA).apply();
        nativeConfigure(touch, tapA);
    }
    @Override protected void onResume() {
        super.onResume();
        if (controls != null) { nativeResumed(true); handler.post(refresh); }
    }
    @Override protected void onPause() {
        handler.removeCallbacks(refresh);
        if (controls != null) { controls.release(); nativeResumed(false); }
        super.onPause();
    }
    @Override protected void onDestroy() {
        super.onDestroy();
        if (isFinishing() && DeviceBuild.installed(this)) android.os.Process.killProcess(android.os.Process.myPid());
    }
    @Override protected String[] getLibraries() { return new String[] { "main" }; }
    @Override public void loadLibraries() {
        if (DeviceBuild.installed(this)) System.load(getMainSharedObject());
        else super.loadLibraries();
    }
    @Override protected String getMainSharedObject() {
        return DeviceBuild.installed(this) ? DeviceBuild.library(this).getAbsolutePath() : super.getMainSharedObject();
    }
    @Override protected String[] getArguments() {
        return new String[] { LauncherActivity.gameFolder(this).getAbsolutePath() };
    }
}
