package io.github.qilin1066.punchout;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Paint;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;

// The touch controls over the game (TouchLayout's geometry). A finger that
// lands on none of them goes through to SDL's surface: the pointer.
final class TouchControls extends View {
    private final boolean enabled;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private Insets safe = Insets.NONE;
    private TouchLayout layout;
    private boolean menu, tapA;
    TouchControls(Context context, boolean enabled, boolean tapA) {
        super(context); this.enabled=enabled; this.tapA=tapA;
        setContentDescription("Game controls and settings");
        setFocusable(false);
        setVisibility(enabled ? VISIBLE : INVISIBLE);
    }
    private void rebuild() {
        release();
        if (getWidth() <= 0 || getHeight() <= 0) return;
        layout = new TouchLayout(getWidth(),getHeight(),getResources().getDisplayMetrics().density,safe.left,safe.top,safe.right,safe.bottom);
        layout.tapA = tapA;
        layout.mode(enabled,menu);
    }
    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        safe=insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        rebuild(); return super.onApplyWindowInsets(insets);
    }
    @Override protected void onSizeChanged(int w, int h, int oldw, int oldh) { super.onSizeChanged(w,h,oldw,oldh); rebuild(); }
    void release() { if (layout != null) layout.clear(); GameActivity.nativeTouch(0,0,0); invalidate(); }
    void setState(boolean open) {
        boolean changed=menu != open;
        if (changed) { menu=open; release(); }
        // The Settings button stays visible. Making this layer invisible also
        // lets new fingers reach SDL's menu surface even if another finger
        // was holding the stick.
        setVisibility(enabled && !open ? VISIBLE : INVISIBLE);
        if (layout != null) layout.mode(enabled,open);
        if (changed) { send(); invalidate(); }
    }
    private void send() { if (layout != null) GameActivity.nativeTouch(layout.held,layout.stickX,layout.stickY); }
    @Override public boolean onTouchEvent(MotionEvent event) {
        if (layout == null) return false;
        layout.mode(enabled,menu);
        int action=event.getActionMasked(), at=event.getActionIndex();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            if (!layout.down(event.getPointerId(at),event.getX(at),event.getY(at)) && action == MotionEvent.ACTION_DOWN) return false;
        } else if (action == MotionEvent.ACTION_MOVE) {
            for (int i=0;i<event.getPointerCount();++i) layout.move(event.getPointerId(i),event.getX(i),event.getY(i));
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            layout.move(event.getPointerId(at),event.getX(at),event.getY(at));
            layout.up(event.getPointerId(at));
            if (action == MotionEvent.ACTION_UP) performClick();
        } else if (action == MotionEvent.ACTION_CANCEL) layout.clear();
        if (layout.tapA != tapA) {  // Tap switched: kept for the next start too
            tapA=layout.tapA;
            ((GameActivity)getContext()).tapChanged(tapA);
        }
        send(); invalidate(); return true;
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    private void button(Canvas canvas, TouchLayout.Button b, String label, boolean pressed) {
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(pressed ? Color.argb(215,70,145,110)
            : b.code == TouchLayout.ONE || b.code == TouchLayout.TWO ? Color.argb(185,35,48,65) : Color.argb(145,24,28,35));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(1.5f*layout.scale); paint.setColor(Color.argb(210,240,240,245));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        if (label.isEmpty()) return;
        paint.setStyle(Paint.Style.FILL); paint.setTextAlign(Paint.Align.CENTER); paint.setTextSize(b.radius*.55f);
        float width=paint.measureText(label);
        if (width > b.radius*1.5f) paint.setTextSize(paint.getTextSize()*b.radius*1.5f/width);
        canvas.drawText(label,b.x,b.y-(paint.ascent()+paint.descent())/2,paint);
    }
    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (layout == null || !enabled || layout.menu) return;
        button(canvas,layout.stick,"",false);
        paint.setColor(Color.argb(200,220,225,235));
        canvas.drawCircle(layout.stick.x+layout.stickX/100f*layout.stick.radius*.6f,
                          layout.stick.y-layout.stickY/100f*layout.stick.radius*.6f,25*layout.scale,paint);
        button(canvas,layout.tap,layout.tapA ? "Tap: A" : "Tap: aim",false);
        for (TouchLayout.Button b : layout.buttons) button(canvas,b,b.label,(layout.held & b.code) != 0);
    }
    @Override protected void onDetachedFromWindow() { release(); super.onDetachedFromWindow(); }
}
