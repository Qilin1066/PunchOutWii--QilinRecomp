package io.github.qilin1066.punchout;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Paint;
import android.view.HapticFeedbackConstants;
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
    // The controls' size and opacity in percent of their usual look (the launcher's settings).
    static final int FAINTEST = 20;
    private final int size, opacity;
    private int shade(int alpha, int red, int green, int blue) { return Color.argb(alpha*opacity/100,red,green,blue); }
    // Out of the picture while a controller is played (GameActivity: its buttons, its sticks pushed),
    // back at the next touch: the overlay covered the corners of the picture for a player who wasn't
    // using it, until touch controls were switched off in the launcher and the game started again.
    private boolean idle;
    // Fingers that landed on the picture while another held a control: Android gives them to this
    // full-screen layer (it already has the gesture), so they are passed on to SDL here, as its surface
    // would (they were swallowed: no pointing or Tap-A while holding A, B or the stick).
    // Each with its device and where it was last, so that it can be let go (release).
    private static final class Finger {
        final int device;
        float x, y;
        Finger(int device, float x, float y) { this.device = device; this.x = x; this.y = y; }
    }
    private final java.util.Map<Integer, Finger> passed = new java.util.HashMap<>();
    private void pass(MotionEvent event, int i, int action) {
        float p = Math.min(event.getPressure(i), 1f);
        float x = getWidth() > 1 ? event.getX(i) / (getWidth() - 1) : .5f, y = getHeight() > 1 ? event.getY(i) / (getHeight() - 1) : .5f;
        // (A negative device, an emulator's or injected input, moved past -1 as SDL's own surface does: -1 is
        // SDL's id for touches it makes from the mouse, and those fingers were merged with them.)
        int device = event.getDeviceId();
        if (device < 0) device -= 1;
        int id = event.getPointerId(i);
        if (action == MotionEvent.ACTION_DOWN) passed.put(id, new Finger(device, x, y));
        else if (action == MotionEvent.ACTION_MOVE && passed.containsKey(id)) { passed.get(id).x = x; passed.get(id).y = y; }
        else passed.remove(id);
        org.libsdl.app.SDLActivity.onNativeTouch(device, id, action, x, y, p);
    }
    // A finger, not a mouse or a pen (SDL's surface makes those its mouse and its pen itself).
    private static boolean finger(MotionEvent event, int i) {
        int tool = event.getToolType(i);
        return tool == MotionEvent.TOOL_TYPE_FINGER || tool == MotionEvent.TOOL_TYPE_UNKNOWN;
    }
    TouchControls(Context context, boolean enabled, boolean tapA, int size, int opacity) {
        super(context); this.enabled=enabled; this.tapA=tapA; this.size=size;
        this.opacity=Math.max(FAINTEST,Math.min(100,opacity));
        setContentDescription("Game controls and settings");
        setFocusable(false);
        setVisibility(enabled ? VISIBLE : INVISIBLE);
    }
    private String places;

    void setPlaces(String value) { places = value; }

    // A short knock of the phone as a finger reaches a button (the launcher's "Feel each press").
    private boolean buzz;
    void setBuzz(boolean on) { buzz = on; }

    private void rebuild() {
        release();
        if (getWidth() <= 0 || getHeight() <= 0) return;
        layout = new TouchLayout(getWidth(),getHeight(),getResources().getDisplayMetrics().density,safe.left,safe.top,safe.right,safe.bottom,size);
        layout.applyPlaces(places);
        layout.tapA = tapA;
        layout.mode(enabled,menu);
    }
    // A controller in use: the overlay steps aside, unless a finger is on it (or passed through it) now.
    void controllerUsed() {
        if (idle || !enabled || !passed.isEmpty() || (layout != null && layout.holding())) return;
        idle = true;
        invalidate();
    }
    @Override public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        safe=insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        rebuild(); return super.onApplyWindowInsets(insets);
    }
    @Override protected void onSizeChanged(int w, int h, int oldw, int oldh) { super.onSizeChanged(w,h,oldw,oldh); rebuild(); }
    // Every control let go, and every finger passed on to SDL lifted there too: the settings menu opening,
    // or the game going to the background, left SDL holding a finger down (the pointer's A held on).
    void release() {
        if (layout != null) layout.clear();
        for (java.util.Map.Entry<Integer, Finger> f : passed.entrySet())
            org.libsdl.app.SDLActivity.onNativeTouch(f.getValue().device, f.getKey(), MotionEvent.ACTION_UP, f.getValue().x, f.getValue().y, 0f);
        passed.clear();
        GameActivity.nativeTouch(0,0,0); invalidate();
    }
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
        int action=event.getActionMasked(), at=event.getActionIndex(), held=layout.held;
        if (idle && action == MotionEvent.ACTION_DOWN) { idle=false; invalidate(); }  // (and the touch is taken as ever)
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            if (action == MotionEvent.ACTION_DOWN) passed.clear();
            if (!layout.down(event.getPointerId(at),event.getX(at),event.getY(at))) {
                // A first finger on the picture is this layer's too, passed on to SDL as its surface would:
                // given to the surface, the whole gesture was the surface's, so a thumb resting on the picture
                // kept every other finger off the buttons and the stick until it lifted.
                if (action == MotionEvent.ACTION_DOWN && !finger(event, at)) return false;
                pass(event, at, MotionEvent.ACTION_DOWN);
            }
        } else if (action == MotionEvent.ACTION_MOVE) {
            for (int i=0;i<event.getPointerCount();++i) {
                if (passed.containsKey(event.getPointerId(i))) pass(event, i, MotionEvent.ACTION_MOVE);
                else layout.move(event.getPointerId(i),event.getX(i),event.getY(i));
            }
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            if (passed.containsKey(event.getPointerId(at))) {
                pass(event, at, MotionEvent.ACTION_UP);
            } else {
                layout.move(event.getPointerId(at),event.getX(at),event.getY(at));
                layout.up(event.getPointerId(at));
            }
            if (action == MotionEvent.ACTION_UP) performClick();
        } else if (action == MotionEvent.ACTION_CANCEL) {
            layout.clear();
            for (int i=0;i<event.getPointerCount();++i)
                if (passed.containsKey(event.getPointerId(i))) pass(event, i, MotionEvent.ACTION_CANCEL);
            passed.clear();
        }
        if (layout.tapA != tapA) {  // Tap switched: kept for the next start too
            tapA=layout.tapA;
            ((GameActivity)getContext()).tapChanged(tapA);
        }
        send();  // (the game first)
        if (buzz && (layout.held & ~held) != 0) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
        invalidate(); return true;
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    // The buttons' labels in the player's language, looked up once each.
    private final java.util.Map<String, String> words = new java.util.HashMap<>();
    private String word(String label) { return words.computeIfAbsent(label, text -> Say.it(getContext(), text)); }
    private void button(Canvas canvas, TouchLayout.Button b, String english, boolean pressed) {
        String label = word(english);
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(pressed ? shade(215,70,145,110)
            : b.code == TouchLayout.ONE || b.code == TouchLayout.TWO || b.code == TouchLayout.HIGH_ONE || b.code == TouchLayout.HIGH_TWO ? shade(185,35,48,65) : shade(145,24,28,35));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(1.5f*layout.scale); paint.setColor(shade(210,240,240,245));
        canvas.drawCircle(b.x,b.y,b.radius,paint);
        if (label.isEmpty()) return;
        paint.setStyle(Paint.Style.FILL); paint.setTextAlign(Paint.Align.CENTER); paint.setTextSize(b.radius*.55f);
        float width=paint.measureText(label);
        if (width > b.radius*1.5f) paint.setTextSize(paint.getTextSize()*b.radius*1.5f/width);
        canvas.drawText(label,b.x,b.y-(paint.ascent()+paint.descent())/2,paint);
    }
    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (layout == null || !enabled || layout.menu || idle) return;
        button(canvas,layout.stick,"",false);
        paint.setColor(shade(200,220,225,235));
        canvas.drawCircle(layout.stick.x+layout.stickX/100f*layout.stick.radius*.6f,
                          layout.stick.y-layout.stickY/100f*layout.stick.radius*.6f,25*layout.scale,paint);
        button(canvas,layout.tap,layout.tapA ? "Tap: A" : "Tap: aim",false);
        for (TouchLayout.Button b : layout.buttons) button(canvas,b,b.label,(layout.held & b.code) != 0);
    }
    @Override protected void onDetachedFromWindow() { release(); super.onDetachedFromWindow(); }
}
