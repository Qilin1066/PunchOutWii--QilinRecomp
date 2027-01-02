package io.github.qilin1066.punchout;

public final class TouchLayoutTest {
    static int checks;
    static void check(boolean value, String message) {
        ++checks;
        if (!value) throw new AssertionError(message);
    }
    static TouchLayout.Button button(TouchLayout l, int code) {
        for (TouchLayout.Button b : l.buttons) if (b.code == code) return b;
        throw new AssertionError("missing button " + code);
    }
    static TouchLayout.Button[] areas(TouchLayout l) {
        TouchLayout.Button[] all = new TouchLayout.Button[l.buttons.length + 2];
        System.arraycopy(l.buttons, 0, all, 0, l.buttons.length);
        all[l.buttons.length] = l.stick; all[l.buttons.length+1] = l.tap;
        return all;
    }
    public static void main(String[] args) {
        TouchLayout custom = new TouchLayout(1920, 1080, 3, 40, 0, 0, 24);
        TouchLayout.Button movable = custom.stick;
        float oldX = movable.x;
        custom.applyPlaces("malformed=NaN,0.2;");
        check(movable.x == oldX, "invalid saved positions leave the usual place");
        custom.moveButton(movable, 960, 480);
        String savedPosition = custom.placesWith(null, movable);
        TouchLayout restored = new TouchLayout(1920, 1080, 3, 40, 0, 0, 24);
        restored.applyPlaces(savedPosition);
        check(Math.abs(restored.stick.x - 960) < .01f && Math.abs(restored.stick.y - 480) < .01f,
            "saved positions use the same layout as gameplay");
        restored.moveButton(restored.stick, -50, -50);
        check(restored.stick.x - restored.stick.radius >= 39.99f && restored.stick.y - restored.stick.radius >= -.01f,
            "moved controls stay inside display insets");
        // The Settings button lies over the top right corner (96 x 48 dp, 8 and 12 dp in): a control put there took no touches.
        for (float[] at : new float[][] {{1920,0},{1700,0},{1920,200},{1560,100}}) {
            restored.moveButton(restored.stick, at[0], at[1]);
            check(restored.stick.x + restored.stick.radius < 1920-108*3 || restored.stick.y - restored.stick.radius > 56*3,
                "a moved control stays clear of Settings");
            check(restored.stick.x + restored.stick.radius <= 1920 && restored.stick.y + restored.stick.radius <= 1080-24, "and inside");
        }

        TouchLayout l=new TouchLayout(1920,1080,3,40,0,0,24);
        l.mode(true,false);
        TouchLayout.Button a=button(l,TouchLayout.A), one=button(l,TouchLayout.ONE), two=button(l,TouchLayout.TWO);
        for (int code : new int[] { TouchLayout.PLUS, TouchLayout.MINUS, TouchLayout.HOME, TouchLayout.HIGH_ONE, TouchLayout.HIGH_TWO })
            check(button(l,code) != null, "every remote button has a button");
        check(one.x < two.x && a.y < one.y, "held sideways: 1 left of 2, A above them");
        check(l.down(10,l.stick.x,l.stick.y),"first finger captures the stick");
        l.move(10,l.stick.x-l.stick.radius*2,l.stick.y);
        check(l.stickX == -100 && l.stickY == 0,"dragging beyond the stick clamps its range");
        check(l.down(21,one.x,one.y) && l.down(37,two.x,two.y),"other fingers can hold 1 and 2 together");
        check(l.held == (TouchLayout.ONE|TouchLayout.TWO) && l.stickX == -100,"stick and buttons coexist");
        l.down(99,a.x,a.y);
        check(l.held == (TouchLayout.A|TouchLayout.ONE|TouchLayout.TWO),"A with the others");
        l.up(99); check(l.held == (TouchLayout.ONE|TouchLayout.TWO),"releasing A preserves the other fingers");
        l.up(21); check(l.held == TouchLayout.TWO && l.stickX == -100,"releasing 1 preserves the other fingers");
        l.move(37,two.x,two.y-two.radius*3); check(l.held == 0,"dragging off a button releases it");
        l.move(37,two.x,two.y); check(l.held == TouchLayout.TWO,"dragging back onto a held button restores it");
        check(l.down(38,l.stick.x,l.stick.y) && l.holding() && l.stickX == -100,"a second finger on the held stick is taken and ignored");
        l.up(38); l.up(37); l.up(10);
        check(!l.holding(),"no finger left on the controls");
        check(l.held == 0 && l.stickX == 0,"every finger lifted, nothing is held");
        // Tap: the overlay's own setting, never the game's input; off (point only) at first.
        check(!l.tapA,"a tap on the picture only points at first");
        check(l.down(8,l.tap.x,l.tap.y) && l.tapA && l.held == 0,"Tap switches to A, holding nothing");
        l.up(8); l.down(9,l.tap.x,l.tap.y); l.up(9);
        check(!l.tapA,"Tap switches back");
        // The pointer: anywhere else goes through to SDL.
        // (3 pixels a dp here.)
        float foot=two.y+two.radius;
        check(l.down(30,two.x,foot+20) && l.held == TouchLayout.TWO,"a thumb just beside 2 means 2");
        l.move(30,two.x,foot+40); check(l.held == TouchLayout.TWO,"and holds it while it only rolls off a little");
        l.move(30,two.x,foot+60); check(l.held == 0,"further off it lets go");
        l.move(30,two.x,foot+20); check(l.held == 0,"and its edge alone is no second punch");
        l.up(30);
        check(l.down(33,l.stick.x,l.stick.y-l.stick.radius-20) && l.stickY == 100,"a thumb just beside the stick takes it");
        l.up(33);
        check(!l.down(11,960,500),"the picture's middle is the pointer's");
        l.mode(true,true); check(l.held == 0 && l.stickX == 0,"opening settings releases every finger");
        check(!l.down(1,a.x,a.y),"the overlay does not intercept settings taps at the A position");
        check(!l.down(3,l.stick.x,l.stick.y),"the stick area is transparent to settings too");
        l.mode(false,false);
        check(!l.down(4,two.x,two.y),"launcher toggle disables the hit areas");
        l.clear(); check(l.held == 0 && l.stickX == 0 && l.stickY == 0,"cancel/background cannot leave held input");
        for (int[] size : new int[][] {{1280,720,2},{1920,1080,3},{2560,1600,2},{800,480,1},{2400,1080,3},{1024,600,1}}) {
          for (int percent : new int[] { TouchLayout.SMALLEST, 100, TouchLayout.LARGEST }) {
            l=new TouchLayout(size[0],size[1],size[2],32,16,24,16,percent);
            check(Math.abs(l.scale - new TouchLayout(size[0],size[1],size[2],32,16,24,16).scale*percent/100) < 0.001f,"the size chosen");
            TouchLayout.Button[] all=areas(l);
            for (TouchLayout.Button x : all) {
                check(x.x-x.radius >= 32 && x.x+x.radius <= size[0]-24 && x.y-x.radius >= 16 && x.y+x.radius <= size[1]-16,
                      "buttons stay in the safe area");
                for (TouchLayout.Button y : all) if (x != y)
                    check(Math.hypot(x.x-y.x,x.y-y.y) > x.radius+y.radius,"hit areas do not overlap: " + x.label + " " + y.label);
            }
            // The Settings button (96 x 48 dp at the top right, 8 and 12 dp in) stays clear too.
            float density=size[2], left=size[0]-24-(12+96)*density, bottom=16+(8+48)*density;
            for (TouchLayout.Button x : all)
                check(x.x+x.radius < left || x.y-x.radius > bottom,"controls stay clear of Settings: " + x.label);
            for (TouchLayout.Button x : all)
                check(!x.contains(size[0]/2f,size[1]/2f),"the middle of the screen is the pointer's");
            l.mode(true,false);
            l.down(1,l.stick.x,l.stick.y); l.move(1,l.stick.x+l.stick.radius,l.stick.y-l.stick.radius);
            check(l.stickX > 0 && l.stickY > 0 && Math.hypot(l.stickX,l.stickY) <= 101,"diagonal stick keeps a circular range");
          }
        }
        // Half a screen and windows upright: every control a thumb wide (48 dp), apart, inside and clear of Settings.
        for (int[] window : new int[][] {{400,360},{360,800},{340,340},{420,700},{380,336},{500,420}}) for (float density : new float[] {1.5f,2,3.5f}) {
            l=new TouchLayout(window[0]*density,window[1]*density,density,0,0,0,0,100);
            l.mode(true,false);
            TouchLayout.Button[] narrow=areas(l);
            for (TouchLayout.Button spot : narrow) {
                check(spot.radius*2 >= 47.4f*density,"a thumb wide in a narrow window: " + spot.label);
                check(spot.x-spot.radius >= 0 && spot.x+spot.radius <= window[0]*density && spot.y-spot.radius >= 0 && spot.y+spot.radius <= window[1]*density,"inside a narrow window: " + spot.label);
                check(spot.x+spot.radius < (window[0]-108)*density || spot.y-spot.radius > 56*density,"clear of Settings in a narrow window: " + spot.label);
                for (TouchLayout.Button other : narrow) if (spot != other)
                    check(Math.hypot(spot.x-other.x,spot.y-other.y) > spot.radius+other.radius,"apart in a narrow window: " + spot.label + " " + other.label);
            }
        }
        check(new TouchLayout(800,720,2,0,0,0,0,60).stick.radius < new TouchLayout(800,720,2,0,0,0,0,100).stick.radius,"the player's size counts in a narrow window too");
        System.out.println("Touch layout: " + checks + " checks passed");
    }
}
