package io.github.qilin1066.punchout;

import java.util.HashMap;
import java.util.Map;

// Geometry and multi-pointer input without Android dependencies: the same
// implementation is exercised by the desktop JVM tests (tools/tests/android).
// The overlay is the Wii Remote held sideways, as the game plays it and the
// desktop's keys are: the cross pad as a stick on the left (the player's up,
// down, left and right), 1 and 2 on the right with A above them and a punch to
// the face (up with 1 or 2) at either side of it, and -,
// Home and + along the top. A touch anywhere else is the pointer (SDL's
// mouse), which presses A as well only when Tap is switched to A.
final class TouchLayout {
    // The Wii Remote's controls, as punchout/src/touch.hpp numbers them.
    static final int A = 1, ONE = 1 << 1, TWO = 1 << 2, PLUS = 1 << 3, MINUS = 1 << 4, HOME = 1 << 5,
        HIGH_ONE = 1 << 6, HIGH_TWO = 1 << 7;  // up and a punch at once
    // Areas that aren't one control: the stick, and Tap (the overlay's own setting).
    static final int STICK = -1, TAP = -4;
    static final class Button {
        final String label;
        final int code;
        float x, y;
        final float radius;
        Button(String label, int code, float x, float y, float radius) {
            this.label = label; this.code = code; this.x = x; this.y = y; this.radius = radius;
        }
        boolean contains(float px, float py) { return away(px,py) <= 0; }
        // How far outside the button a point is (under 0: on it).
        float away(float px, float py) { return (float)Math.hypot(px-x,py-y)-radius; }
    }
    private static final class Pointer {
        final Button button;
        float x, y;
        boolean on = true;
        Pointer(Button button, float x, float y) { this.button = button; this.x = x; this.y = y; }
    }
    // A window narrower than the controls' usual size asks for (split screen, a window upright): the same scale made
    // them half a thumb wide. Android advises 48 dp for one, so there they keep that and stand closer together.
    private static final float NARROW = .7f;
    // dp: a thumb that lands this far beside a control still means it, and one that rolls this far off a button still
    // holds it. At the very edge a thumb's own tremble let go and pressed again, each a punch of its own.
    private static final float NEAR = 10, ROLL = 16;
    final float scale;
    private final float areaLeft, areaTop, areaWidth, areaHeight, density;
    final Button stick, tap;
    final Button[] buttons;
    private final Map<Integer, Pointer> pointers = new HashMap<>();
    // tapA: off by default, as a tap on the picture pressing A (the star punch) mid-fight would surprise.
    boolean menu, enabled, tapA;
    int held, stickX, stickY;
    // The controls' size, in percent of their usual one, as the launcher offers it.
    static final int SMALLEST = 60, LARGEST = 140;
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom) {
        this(width, height, density, left, top, right, bottom, 100);
    }
    TouchLayout(float width, float height, float density, float left, float top, float right, float bottom, int size) {
        this.density = density;
        areaLeft = left;
        areaTop = top;
        areaWidth = width - left - right;
        areaHeight = height - top - bottom;
        float w = width-left-right, h = height-top-bottom, edge = height-bottom, end = width-right, middle = left+w/2;
        float part = Math.max(SMALLEST, Math.min(LARGEST, size))/100f, fit = Math.min(w/800, h/420);
        boolean narrow = fit > 0 && fit < NARROW*density;
        // (Narrow: a dp, times the player's size, as far as 340 by 222 of them fit.)
        float u = Math.min(density*part, Math.min(w/340, h/222));
        float s = scale = narrow ? .76f*u : Math.min(density*1.1f, fit) * part, row = top+32*(narrow ? u : s);
        if (narrow) {
            // Each in dp from its corner; the small ones in a row at the top, beside Settings.
            stick = new Button("", STICK, left+64*u, edge-64*u, 56*u);
            tap = new Button("", TAP, left+30*u, row, 24*u);
            buttons = new Button[] {
                new Button("2", TWO, end-40*u, edge-64*u, 32*u),
                new Button("1", ONE, end-112*u, edge-64*u, 32*u),
                new Button("A", A, end-76*u, edge-128*u, 26*u),
                new Button("\u2212", MINUS, left+82*u, row, 24*u),
                new Button("Home", HOME, left+134*u, row, 24*u),
                new Button("+", PLUS, left+186*u, row, 24*u),
                new Button("\u21911", HIGH_ONE, end-160*u, edge-118*u, 24*u),
                new Button("\u21912", HIGH_TWO, end-25*u, edge-126*u, 24*u)
            };
        } else {
            stick = new Button("", STICK, left+96*s, edge-104*s, 74*s);
            tap = new Button("", TAP, left+36*s, row, 26*s);
            buttons = new Button[] {
                new Button("2", TWO, end-74*s, edge-84*s, 44*s),
                new Button("1", ONE, end-184*s, edge-84*s, 44*s),
                new Button("A", A, end-129*s, edge-196*s, 34*s),
                new Button("\u2212", MINUS, middle-62*s, row, 24*s),
                new Button("Home", HOME, middle, row, 24*s),
                new Button("+", PLUS, middle+62*s, row, 24*s),
                new Button("\u21911", HIGH_ONE, end-235*s, edge-176*s, 30*s),
                new Button("\u21912", HIGH_TWO, end-38*s, edge-182*s, 30*s)
            };
        }
    }
    // Store each centre relative to the usable screen, independent of density and orientation.
    Button[] movableButtons() {
        Button[] fixed = {stick, tap};
        Button[] all = java.util.Arrays.copyOf(buttons, buttons.length + fixed.length);
        System.arraycopy(fixed, 0, all, buttons.length, fixed.length);
        return all;
    }

    private static String placeKey(Button button) { return Integer.toString(button.code); }

    void applyPlaces(String places) {
        if (places == null || places.isEmpty() || areaWidth <= 0 || areaHeight <= 0) return;
        Button[] controls = movableButtons();
        for (String item : places.split(";")) {
            int equals = item.indexOf('='), comma = item.indexOf(',', equals + 1);
            if (equals < 0 || comma < 0) continue;
            try {
                float x = Float.parseFloat(item.substring(equals + 1, comma));
                float y = Float.parseFloat(item.substring(comma + 1));
                if (!Float.isFinite(x) || !Float.isFinite(y) || x < 0 || y < 0 || x > 1 || y > 1) continue;
                String key = item.substring(0, equals);
                for (Button control : controls)
                    if (placeKey(control).equals(key)) moveButton(control, areaLeft + x * areaWidth, areaTop + y * areaHeight);
            } catch (NumberFormatException ignored) {
                // An unreadable position leaves the normal placement in use.
            }
        }
    }

    private static float inside(float coordinate, float start, float length, float radius) {
        if (length < radius * 2) return start + length / 2;
        return Math.max(start + radius, Math.min(start + length - radius, coordinate));
    }

    void moveButton(Button control, float x, float y) {
        control.x = inside(x, areaLeft, areaWidth, control.radius);
        control.y = inside(y, areaTop, areaHeight, control.radius);
        // Clear of the game's Settings button (GameActivity: 96 x 48 dp, 8 dp down and 12 dp in from the top right),
        // which lies over the controls and took their touches: beside it or under it, whichever is nearer.
        float r = control.radius + 1, beside = areaLeft + areaWidth - 108 * density - r, under = areaTop + 56 * density + r;
        if (control.x <= beside || control.y >= under) return;
        boolean left = beside - r >= areaLeft, down = under + r <= areaTop + areaHeight;
        if (left && (!down || control.x - beside <= under - control.y)) control.x = beside;
        else if (down) control.y = under;
    }

    String placesWith(String places, Button control) {
        if (areaWidth <= 0 || areaHeight <= 0) return places;
        String key = placeKey(control) + "=";
        StringBuilder updated = new StringBuilder();
        if (places != null)
            for (String item : places.split(";"))
                if (!item.isEmpty() && !item.startsWith(key)) updated.append(item).append(';');
        return updated.append(key).append((control.x - areaLeft) / areaWidth).append(',')
            .append((control.y - areaTop) / areaHeight).append(';').toString();
    }

    void mode(boolean enabled, boolean menu) {
        if (this.enabled != enabled || this.menu != menu) clear();
        this.enabled = enabled; this.menu = menu;
    }
    // Whether a finger holds any control.
    boolean holding() { return !pointers.isEmpty(); }
    private boolean free(Button area) { return pointers.values().stream().noneMatch(p -> p.button == area); }
    boolean down(int id, float x, float y) {
        Button found = null;
        boolean onHeldStick = false;
        if (enabled && !menu) {
            // The nearest: on it, or a thumb's slip beside it (Tap only on it).
            float nearest = NEAR*density;
            if (stick.away(x,y) <= nearest && free(stick)) { found = stick; nearest = Math.max(0,stick.away(x,y)); }
            else onHeldStick = stick.contains(x,y);
            for (Button b : buttons) if (b.away(x,y) <= nearest) { found = b; nearest = b.away(x,y); }
            if (tap.contains(x,y)) found = tap;
        }
        // A second finger on the stick another finger holds: taken and ignored (passed on, it pointed and,
        // with Tap: A, threw a star punch).
        if (found == null) return onHeldStick;
        if (found == tap) tapA = !tapA;
        pointers.put(id,new Pointer(found,x,y)); sample(); return true;
    }
    void move(int id, float x, float y) {
        Pointer p = pointers.get(id);
        if (p != null) { p.x=x; p.y=y; sample(); }
    }
    void up(int id) {
        pointers.remove(id);
        sample();
    }
    void clear() { pointers.clear(); held=stickX=stickY=0; }
    private void sample() {
        held=stickX=stickY=0;
        for (Pointer p : pointers.values()) {
            Button b = p.button;
            if (b == stick) {
                float x=(p.x-b.x)/b.radius, y=(b.y-p.y)/b.radius;
                float length=(float)Math.sqrt(x*x+y*y), divisor=Math.max(1,length);
                stickX=Math.round(x/divisor*100); stickY=Math.round(y/divisor*100);
            } else if (b.code > 0) {
                p.on = b.away(p.x,p.y) <= (p.on ? ROLL*density : 0);
                if (p.on) held |= b.code;
            }
        }
    }
}
