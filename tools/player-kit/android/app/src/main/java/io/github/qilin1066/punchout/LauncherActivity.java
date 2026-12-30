package io.github.qilin1066.punchout;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.util.List;

// The app's first screen: the game's disc copied in from the phone's storage (a
// disc image, or the folder the player extracted with Dolphin on their PC),
// Play, the touch controls' switches, help, the saves, and the last run's log.
public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2, EXPORT_SAVES = 3, IMPORT_SAVES = 4, IMPORT_IMAGE = 5, NOTIFY = 6;
    // The most a disc image unpacks to: a single-layer disc, which this game's is.
    private static final long DISC_BYTES = 4699979776L;
    private Button play, choose, image, stop, log, saves, restore, remove;
    // A copy, build or export under way, and what it says: the app's, not one screen's (main thread).
    // The work outlives the screen that started it (Back during a copy, then the app opened again
    // from its icon or the notification): kept per screen, a new one offered Play, a second copy or a
    // build over the files still being copied, and the old screen's progress and errors went nowhere.
    private static boolean copying;
    private static String working = "";
    private static LauncherActivity shown;  // the launcher on screen, if any
    private static Thread worker;  // what Stop ends, while something that can be stopped goes on
    private static volatile boolean stopping;
    private static String[] pending;  // a message no screen was there for: title, text
    private static File noted;  // where the copy or build under way is noted (WorkNote), if one is
    private boolean resumed;  // in front of the player
    // A copy or build starting (main thread): a foreground service (WorkService, its notification)
    // keeps the app's process going when the player switches app or the screen goes off; before, the
    // work ran on a plain thread Android could end with the app, a copy or build lost part way.
    private void begin(String text, String what) {
        copying = true;
        stopping = false;
        working = text;
        if (checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED)
            requestPermissions(new String[] { android.Manifest.permission.POST_NOTIFICATIONS }, NOTIFY);
        WorkService.begin(getApplicationContext(), text);
        noted = getFilesDir();
        WorkNote.begin(noted, what);
        update();
    }
    // The same for work of a moment, or that only this screen waits for: no notification.
    private void beginQuietly(String text) {
        copying = true;
        stopping = false;
        working = text;
        update();
    }
    // Work that Stop can end: a copy or a build.
    private void run(Runnable job, String name) {
        worker = new Thread(job, name);
        update();
        worker.start();
    }
    private static final android.os.Handler main = new android.os.Handler(android.os.Looper.getMainLooper());
    private static void progress(String text) {  // (any thread)
        main.post(() -> {
            if (!copying || stopping) return;
            working = text;
            WorkService.say(text);
            if (shown != null) shown.status.setText(Say.it(shown, text));
        });
    }
    // The work done (main thread): the screen showing now updated, and told of a failure. A player who
    // is elsewhere gets a notification of how a copy or build ended (`outcome`), and the message later.
    private static void end(String title, String text) { end(null, title, text, null); }
    // True if it ended because the player stopped it: what it said as it ended isn't a failure then.
    private static boolean end(Context app, String title, String text, String outcome) {
        boolean stopped = stopping && title != null;
        stopping = false;
        copying = false;
        working = "";
        worker = null;
        WorkService.end();
        if (noted != null) WorkNote.end(noted);
        noted = null;
        if (app != null && !stopped && (shown == null || !shown.resumed))
            WorkService.done(app, title != null ? title : app.getString(R.string.app_name), title != null ? text : outcome);
        if (shown == null) {
            if (title != null && !stopped) pending = new String[] { title, text };
            return stopped;
        }
        shown.update();
        if (stopped) shown.status.setText(Say.it(app, "Stopped"));
        else if (title != null) shown.message(title, text);
        return stopped;
    }
    private TextView status;
    // The copied disc: <the app's external files>/disc, holding sys and files
    // (or the DATA folder Dolphin's "Extract Entire Disc" makes, inside it).
    static File discRoot(Context c) {
        return DeviceBuild.importedImage(c, importDestination(c));
    }
    private static File importDestination(Context c) {
        File dir = c.getExternalFilesDir(null);
        return new File(dir != null ? dir : c.getFilesDir(), "disc");
    }
    static File gameFolder(Context c) {
        File data = new File(discRoot(c), "DATA");
        return complete(data) ? data : discRoot(c);
    }
    private static boolean complete(File folder) {
        return new File(folder, "sys/main.dol").isFile() && new File(folder, "sys/boot.bin").isFile()
            && new File(folder, "sys/fst.bin").isFile() && new File(folder, "files").isDirectory();
    }
    // A chosen disc image's copy while it is unpacked. (Named as an image: the recompiler tells one by
    // its name first, then reads what kind it is from the file itself.)
    private static File imageCopy(Context c) { return new File(importDestination(c).getParentFile(), "disc-image.rvz"); }
    private boolean hasVulkan13() {
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name) && f.version >= 0x00403000) return true;
        return false;
    }
    private String title() { return getString(R.string.app_name); }
    // Android's own screens for choosing a file: a few devices have none.
    private void pick(Intent intent, int request) {
        try {
            startActivityForResult(intent, request);
        } catch (android.content.ActivityNotFoundException e) {
            message("No file picker", "This device has no app to choose files with. Install a file manager that can, then try again.");
        }
    }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView name = new TextView(this);
        name.setText(Say.it(this, title())); name.setTextSize(28);
        name.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(name);
        TextView notice = new TextView(this);
        notice.setText(Say.it(this, "Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3"));
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText(Say.it(this, DeviceBuild.installed(this)
            ? "Choose your own disc: an .rvz or .wia image of it, or the folder you extracted it into. The app will copy it "
              + "and build the game on this device."
            : "Choose the folder of your extracted disc: the same one you built this app from on your PC, "
              + "the folder holding sys and files. It is copied onto this phone, so allow space for a full copy."));
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), IMPORT));
        // A disc image read on the phone itself (an .rvz or .wia, which keep the game's partition as it is: the
        // others keep it encrypted, which nothing here undoes). (The app built on a PC has no recompiler in it.)
        if (DeviceBuild.installed(this)) {
            image = new Button(this); image.setText(Say.it(this, "Choose a disc image (.rvz or .wia)")); image.setAllCaps(false); view.addView(image);
            image.setOnClickListener(v -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")
                .addCategory(Intent.CATEGORY_OPENABLE), IMPORT_IMAGE));
        }
        play = new Button(this); play.setText(Say.it(this, "Play")); play.setAllCaps(false); view.addView(play);
        play.setOnClickListener(v -> {
            if (copying) return;
            if (DeviceBuild.ready(this)) startGame();
            else buildGame();
        });
        stop = new Button(this); stop.setText(Say.it(this, "Stop")); stop.setAllCaps(false); view.addView(stop);
        stop.setOnClickListener(v -> {
            if (worker == null || stopping) return;
            stopping = true;
            working = "Stopping…";
            update();
            worker.interrupt();
        });
        android.content.SharedPreferences preferences = getSharedPreferences("controls", MODE_PRIVATE);
        CheckBox touch = new CheckBox(this); touch.setText(Say.it(this, "Use touch controls"));
        touch.setChecked(preferences.getBoolean("touch", true)); view.addView(touch);
        touch.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch", checked).apply());
        slider(view, preferences, "Touch controls' size", GameActivity.TOUCH_SIZE, TouchLayout.SMALLEST, TouchLayout.LARGEST);
        slider(view, preferences, "Touch controls' opacity", GameActivity.TOUCH_OPACITY, TouchControls.FAINTEST, 100);
        CheckBox buzz = new CheckBox(this); buzz.setText(Say.it(this, "Feel each press"));
        buzz.setChecked(preferences.getBoolean("touch-buzz", false)); view.addView(buzz);
        buzz.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch-buzz", checked).apply());
        Button arrange = new Button(this);
        arrange.setText(R.string.arrange_touch_controls);
        arrange.setAllCaps(false);
        arrange.setOnClickListener(v -> startActivity(new Intent(this, ArrangeActivity.class)));
        view.addView(arrange);
        Button help = new Button(this); help.setText(Say.it(this, "Controls & setup help")); help.setAllCaps(false); view.addView(help);
        help.setOnClickListener(v -> message("Playing " + title(),
            (DeviceBuild.installed(this)
                ? "Disc image: an .rvz or .wia of your own disc (Europe/Australia, R7PP01, revision 1) is unpacked by this app. "
                  + "Other images (.iso, .wbfs, .gcz, .ciso) keep the game encrypted: convert them to .rvz with Dolphin on your PC "
                  + "(right-click the game, Convert File).\n\n" : "")
            + "Game folder: extract your own disc (Europe/Australia, R7PP01, revision 1) with Dolphin on your PC (right-click "
            + "the game, Properties, Filesystem, right-click the disc, Extract Entire Disc), copy that folder to this phone and "
            + "choose it here.\n\n"
            + "Touch controls: the Wii Remote held sideways, as the game is played. The stick on the left is the cross pad "
            + "(left and right dodge, up blocks, down ducks); 1 and 2 punch with the left and right hand; "
            + "A, above them, throws a star punch; −, Home and + are along the top. A touch on the picture moves the "
            + "pointer; switch Tap to A to have it press A too.\n\n"
            + "Tap Settings in-game, or go Back, for the touch-operated settings menu, which has Quit the game too. "
            + "The touch controls step aside when you use a controller and come back at the next touch; they can also be "
            + "switched off here. Settings stays available either way.\n\n"
            + "The game's reset, and restoring a save, close the game for a moment and open it again."));
        log = new Button(this); log.setText(Say.it(this, "Save troubleshooting log")); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (!logFile().isFile()) { message("No log yet", "Build or start the game first."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, logFile().getName()), EXPORT_LOG);
        });
        // The saves (the game's flash, its Miis, the save history and the settings) in one zip the
        // player keeps where they like: the app's own folder is private (no backup, no file manager)
        // and goes with the app when it is uninstalled.
        saves = new Button(this); saves.setText(Say.it(this, "Export saves")); saves.setAllCaps(false); view.addView(saves);
        saves.setOnClickListener(v -> {
            if (!dataFolder().isDirectory()) { message("No saves yet", "Play the game first."); return; }
            pick(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, getString(R.string.qilin_game) + "-saves.zip"), EXPORT_SAVES);
        });
        // And back: a zip Export saves wrote (after a reinstall, or from another phone), over the
        // saves here. Before, an exported zip could not be used on the phone at all.
        restore = new Button(this); restore.setText(Say.it(this, "Import saves")); restore.setAllCaps(false); view.addView(restore);
        restore.setOnClickListener(v -> {
            AlertDialog.Builder ask = new AlertDialog.Builder(this).setTitle(Say.it(this, "Import saves"))
                .setMessage(Say.it(this, "Replace this phone's saves with those in a saves zip exported by this app? Saves the zip doesn't hold "
                    + "are kept, and those it replaces are kept aside until the next import: Undo the last import puts them back."))
                .setNegativeButton(Say.it(this, "Cancel"), null)
                .setPositiveButton(Say.it(this, "Choose zip"), (dialog, which) -> pick(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                    .setType("application/zip").addCategory(Intent.CATEGORY_OPENABLE), IMPORT_SAVES));
            if (SaveArchive.canUndo(getFilesDir().toPath()))
                ask.setNeutralButton(Say.it(this, "Undo the last import"), (dialog, which) -> undoImport());
            ask.show();
        });
        // The disc's copy and the build take gigabytes: they can be taken off the device, its saves kept.
        remove = new Button(this); remove.setText(Say.it(this, "Remove the game from this device…")); remove.setAllCaps(false); view.addView(remove);
        remove.setOnClickListener(v -> new AlertDialog.Builder(this).setTitle(Say.it(this, "Remove the game?"))
            .setMessage(Say.it(this, "Its disc copy" + (DeviceBuild.installed(this) ? " and the built game are" : " is") + " taken off this device. "
                + "Your saves and settings are kept: choose the disc again to play on where you were."))
            .setNegativeButton(Say.it(this, "Cancel"), null)
            .setPositiveButton(Say.it(this, "Remove"), (dialog, which) -> removeGame()).show());
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        // Android 15 draws apps under the status bar, the navigation bar and a camera's cut-out.
        scroll.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            v.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return WindowInsets.CONSUMED;
        });
        if (android.os.Build.VERSION.SDK_INT >= 35) {  // the bars' own icons, white on this light screen
            int dark = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
            getWindow().getInsetsController().setSystemBarsAppearance(dark, dark);
        }
        shown = this;
        // A copy or a build that the app was ended in the middle of.
        if (!copying && pending == null) pending = WorkNote.left(getFilesDir());
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        boolean check = BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false);
        if (!copying && DeviceBuild.interruptedImport(this, importDestination(this), "disc.importing", imageCopy(this))) clearImports(check);
        else if (check) selfTest();
    }
    // A copy the app was closed in the middle of: its gigabytes are removed as the app is next opened, off
    // the main thread (Android ends an app whose screen doesn't answer for some seconds).
    private void clearImports(boolean thenCheck) {
        beginQuietly("Getting ready…");
        Context app = getApplicationContext();
        new Thread(() -> {
            DeviceBuild.clearInterruptedImports(app, importDestination(app), "disc.importing", imageCopy(app));
            main.post(() -> {
                end(null, null);
                if (thenCheck && shown != null) shown.selfTest();
            });
        }, "clear-imports").start();
    }
    // A percentage kept in the launcher's settings, for the game when it next starts.
    private void slider(LinearLayout view, android.content.SharedPreferences preferences, String what, String key, int least, int most) {
        TextView text = new TextView(this); view.addView(text);
        SeekBar bar = new SeekBar(this); bar.setMin(least); bar.setMax(most); bar.setContentDescription(Say.it(this, what));
        bar.setProgress(preferences.getInt(key, 100)); view.addView(bar);
        text.setText(Say.it(LauncherActivity.this, what + ": " + bar.getProgress() + "%"));
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar b, int percent, boolean byPlayer) {
                text.setText(Say.it(LauncherActivity.this, what + ": " + percent + "%"));
                preferences.edit().putInt(key, percent).apply();
            }
            @Override public void onStartTrackingTouch(SeekBar b) {}
            @Override public void onStopTrackingTouch(SeekBar b) {}
        });
    }
    // The game in a new :game process: the last run's, should it still be ending, ends first
    // (DeviceBuild.endGameProcess), as SDL can't start twice in one process.
    private void startGame() {
        beginQuietly("Starting the game…");
        Context app = getApplicationContext();
        new Thread(() -> {
            boolean ended;
            try {
                ended = DeviceBuild.endGameProcess(app);
            } catch (InterruptedException e) {
                ended = false;
            }
            boolean go = ended;
            main.post(() -> {
                end(go ? null : "Could not start the game", go ? null : "The last game is still closing. Try again in a moment.");
                if (!go || shown == null || !shown.resumed) return;
                // (Until this screen is back: a second tap before the game's screen came up ended the game again.)
                shown.play.setEnabled(false);
                android.content.SharedPreferences chosen = shown.getSharedPreferences("controls", MODE_PRIVATE);
                shown.startActivity(new Intent(shown, GameActivity.class).putExtra(GameActivity.TOUCH, chosen.getBoolean("touch", true))
                    .putExtra(ArrangeActivity.PLACES, chosen.getString("touch-places", null))
                    .putExtra(GameActivity.TOUCH_BUZZ, chosen.getBoolean("touch-buzz", false))
                    .putExtra(GameActivity.TOUCH_SIZE, chosen.getInt(GameActivity.TOUCH_SIZE, 100))
                    .putExtra(GameActivity.TOUCH_OPACITY, chosen.getInt(GameActivity.TOUCH_OPACITY, 100)));
            });
        }, "game-start").start();
    }
    // (A game still running keeps its saves in memory and its disc open: it ends first.)
    private static void needGameClosed(Context app) throws IOException, InterruptedException {
        if (!DeviceBuild.endGameProcess(app)) throw new IOException("The game is still closing. Try again in a moment.");
    }
    private void undoImport() {
        if (copying) return;
        beginQuietly("Putting the saves back…");
        Context app = getApplicationContext();
        new Thread(() -> {
            try {
                needGameClosed(app);
                int files = SaveArchive.undo(app.getFilesDir().toPath());
                main.post(() -> end("Import undone", files + (files == 1 ? " file" : " files") + " put back as before the last import. "
                    + "The game uses them the next time it starts."));
            } catch (Exception e) {
                main.post(() -> end("Could not undo the import", Troubleshooting.errorText(e)));
            }
        }, "saves-undo").start();
    }
    private void removeGame() {
        if (copying) return;
        beginQuietly("Removing the game…");
        Context app = getApplicationContext();
        new Thread(() -> {
            try {
                needGameClosed(app);
                DeviceBuild.removeGame(app, importDestination(app));
                main.post(() -> end(null, null));
            } catch (Exception e) {
                main.post(() -> end("Could not remove the game", Troubleshooting.errorText(e)));
            }
        }, "game-remove").start();
    }
    // A game that ended by itself left the player here without a word: why, once, as Android tells it.
    private void tellGameExit() {
        if (!resumed) return;
        List<android.app.ApplicationExitInfo> runs = GameExit.last(this);
        if (runs.isEmpty()) return;
        android.app.ApplicationExitInfo run = runs.get(0);
        android.content.SharedPreferences told = getSharedPreferences("launcher", MODE_PRIVATE);
        if (run.getTimestamp() <= told.getLong("exit", 0)) return;
        told.edit().putLong("exit", run.getTimestamp()).apply();
        String text = GameExit.text(run.getReason(), run.getStatus(), run.getImportance());
        if (!text.isEmpty() && System.currentTimeMillis() - run.getTimestamp() < 10 * 60 * 1000) message("The game stopped", text);
    }
    @Override protected void onPause() {
        resumed = false;
        super.onPause();
    }
    // The game's reset (or a save restore) ends the game's process after writing this file
    // (punchout/src/restart.cpp): the game is opened again rather than leaving the player here.
    static File restartMarker(Context c) { return new File(c.getFilesDir(), "restart-game"); }
    @Override protected void onDestroy() {
        if (shown == this) shown = null;
        super.onDestroy();
    }
    @Override protected void onResume() {
        super.onResume();
        shown = this;
        resumed = true;
        WorkService.seen(this);
        if (pending != null) {
            message(pending[0], pending[1]);
            pending = null;
        }
        File restart = restartMarker(this);
        if (!copying && restart.isFile() && restart.delete() && hasVulkan13() && complete(gameFolder(this)) && DeviceBuild.ready(this)) {
            startGame();
            return;
        }
        update();
        status.postDelayed(this::tellGameExit, 1000);  // (Android notes a process's end a moment after it)
    }
    private void selfTest() {
        beginQuietly("Self-test…");
        final Context app = getApplicationContext();
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(app, LauncherActivity::progress);
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(app).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (IOException ignored) {}
            String outcome = result.trim();
            main.post(() -> { end(null, null); if (shown != null) shown.status.setText(Say.it(this, outcome)); });
        }, "self-test").start();
    }
    // The game's data folders: qilin/<game> and the Miis it shares (qilin/miis).
    private File dataFolder() { return new File(getFilesDir(), "qilin"); }
    private File logFile() {
        String game = getString(R.string.qilin_game);
        File gameLog = new File(getFilesDir(), "qilin/" + game + "/" + game + ".log");
        if (!DeviceBuild.installed(this)) return gameLog;
        // The one written last: a failed disc check or build after an earlier game was built is in
        // the build's log, which the game's (older) log hid.
        File buildLog = DeviceBuild.log(this);
        if (!gameLog.isFile()) return buildLog;
        if (!buildLog.isFile()) return gameLog;
        return buildLog.lastModified() > gameLog.lastModified() ? buildLog : gameLog;
    }
    // The game was built here and its disc's copy is on the shared storage, which Android doesn't give now. The app
    // asked for the disc again, as if it had never been there.
    private boolean storageAway() {
        return getExternalFilesDir(null) == null && DeviceBuild.library(this).isFile();
    }
    static final String STORAGE_AWAY = "The device's storage isn't available right now, and the game is on it. If this stays so, restart the device.";
    private void update() {
        // A copy of several GB or a build: the screen stays on (a phone asleep stalls them).
        if (copying) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        choose.setEnabled(!copying); if (image != null) image.setEnabled(!copying); log.setEnabled(!copying); saves.setEnabled(!copying); restore.setEnabled(!copying);
        stop.setVisibility(copying && worker != null ? android.view.View.VISIBLE : android.view.View.GONE); stop.setEnabled(!stopping);
        if (copying) { remove.setEnabled(false); play.setEnabled(false); status.setText(Say.it(this, working)); return; }
        boolean supported = hasVulkan13(), imported = complete(gameFolder(this));
        boolean ready = imported && DeviceBuild.ready(this), away = !imported && storageAway();
        if (away) { choose.setEnabled(false); if (image != null) image.setEnabled(false); }
        status.setText(Say.it(this, !supported ? "This device needs a Vulkan 1.3 driver to play."
            : ready ? "Ready to play" : imported ? "Ready to build your game" : away ? STORAGE_AWAY : image != null ? "Choose your disc to get started" : "Choose your game's folder to get started"));
        choose.setText(Say.it(this, imported ? "Change game folder" : "Choose game folder"));
        play.setText(Say.it(this, DeviceBuild.installed(this) && !ready ? "Build game" : "Play"));
        play.setEnabled(supported && imported);
        remove.setEnabled(imported);
    }
    private void buildGame() {
        begin("Starting the build…", WorkNote.BUILD);
        final Context app = getApplicationContext();
        run(() -> {
            try {
                DeviceBuild.build(app, LauncherActivity::progress);
                main.post(() -> end(app, null, null, "The game is built: ready to play."));
            } catch (Exception e) {
                main.post(() -> {
                    if (end(app, "Could not build the game", Troubleshooting.errorText(e), null) && shown != null)
                        shown.status.setText(Say.it(this, "Build stopped. What is already compiled is kept."));
                });
            }
        }, "device-build");
    }
    private static boolean discAt(List<DocumentTree.Entry> entries) {
        boolean sys = false, files = false;
        for (DocumentTree.Entry entry : entries) {
            if (entry.folder && entry.name.equals("sys")) sys = true;
            if (entry.folder && entry.name.equals("files")) files = true;
        }
        return sys && files;
    }
    private void message(String title, String text) {
        // A copy or build that ends after the player left the app: no window to show it in (show()
        // on a finished activity throws and closes the app).
        if (isFinishing() || isDestroyed()) return;
        new AlertDialog.Builder(this).setTitle(Say.it(this, title)).setMessage(Say.it(this, text)).setPositiveButton("OK", null).show();
    }
    private static long copyTree(android.content.ContentResolver resolver, Uri tree, String id, File into, long copied, long size)
            throws IOException {
        return DocumentTree.copy(resolver, tree, id, into, copied, true, 64L << 20,
            total -> progress(Troubleshooting.copyProgress(total, size)));
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (copying) return;
        Uri uri = data.getData();
        final boolean disc = request == IMPORT || request == IMPORT_IMAGE;
        if (disc) begin("Copying the game…", WorkNote.COPY);
        else beginQuietly(request == EXPORT_SAVES ? "Exporting saves…" : request == IMPORT_SAVES ? "Importing saves…" : "Exporting log…");
        // The work keeps the app's context, not this screen's: it may outlive the screen.
        final Context app = getApplicationContext();
        final android.content.ContentResolver resolver = getContentResolver();
        final File saveFolder = dataFolder(), logSource = logFile();
        Runnable job = () -> {
            String done = null;
            try {
                if (request == IMPORT) {
                    // Looked at before anything is copied: a wrong folder (files, Download) was copied
                    // whole, gigabytes perhaps, before it was found not to be a disc. With Dolphin's
                    // whole-disc folder, only its DATA partition is copied.
                    String root = DocumentsContract.getTreeDocumentId(uri);
                    List<DocumentTree.Entry> top = DocumentTree.children(resolver, uri, root, true);
                    String inner = null;
                    if (!discAt(top)) {
                        for (DocumentTree.Entry entry : top)
                            if (entry.folder && entry.name.equalsIgnoreCase("DATA")
                                && discAt(DocumentTree.children(resolver, uri, entry.id, true))) inner = entry.id;
                        if (inner == null)
                            throw new IOException("This folder isn't a whole extracted disc: it needs sys and files (or the DATA "
                                + "folder holding them). Extract the entire disc with Dolphin, then choose that folder.");
                    }
                    final String partition = inner;
                    // Room for the whole copy, looked at first: the old copy stays until the new one is
                    // complete, and a phone that filled part way through failed after minutes of copying.
                    final long size = DocumentTree.size(resolver, uri, partition == null ? root : partition, true);
                    DeviceBuild.makeRoom(app, importDestination(app).getParentFile(), size, Troubleshooting::spaceShortfall);
                    DeviceBuild.importImage(app, importDestination(app), "disc.importing", temporary -> {
                        if (partition == null) {
                            copyTree(resolver, uri, root, temporary, 0, size);
                        } else {
                            java.nio.file.Files.createDirectory(temporary.toPath());
                            copyTree(resolver, uri, partition, new File(temporary, "DATA"), 0, size);
                        }
                        File inside = new File(temporary, "DATA");
                        if (!complete(temporary) && !complete(inside))
                            throw new IOException("This folder isn't a whole extracted disc: it needs sys/main.dol, sys/boot.bin, "
                                + "sys/fst.bin and files (or the DATA folder holding them). Extract the entire disc with Dolphin.");
                        if (DeviceBuild.installed(app))
                            DeviceBuild.checkDisc(app, complete(inside) ? inside : temporary);
                    });
                } else if (request == IMPORT_IMAGE) {
                    importDiscImage(app, uri);
                } else if (request == EXPORT_SAVES) {
                    try (OutputStream out = resolver.openOutputStream(uri, "wt")) {  // (cut to nothing first: a longer old file kept its tail)
                        if (out == null) throw new IOException("Cannot write the saves' file.");
                        SaveArchive.write(saveFolder, out);
                    }
                } else if (request == IMPORT_SAVES) {
                    needGameClosed(app);
                    try (InputStream in = resolver.openInputStream(uri)) {
                        if (in == null) throw new IOException("Cannot read the saves' file.");
                        int restored = SaveArchive.restore(in, saveFolder.toPath().getParent());
                        done = restored + (restored == 1 ? " file" : " files") + " restored. The game uses them the next time it starts. "
                            + "What they replaced is kept: Import saves, Undo the last import puts it back.";
                    }
                } else if (request == EXPORT_LOG) {
                    try (InputStream in = new FileInputStream(logSource);
                         OutputStream out = resolver.openOutputStream(uri, "wt")) {
                        if (out == null) throw new IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                    }
                }
                final String outcome = done;
                main.post(() -> {
                    if (disc) end(app, null, null, "Your disc is copied" + (DeviceBuild.installed(app) ? ": ready to build the game." : ": ready to play."));
                    else end(outcome != null ? "Saves imported" : null, outcome);
                });
            } catch (Exception e) {
                String title = request == IMPORT ? "Could not copy the game's folder"
                    : request == IMPORT_IMAGE ? "Could not use this disc image"
                    : request == EXPORT_SAVES ? "Could not export the saves"
                    : request == IMPORT_SAVES ? "Could not import the saves" : "Could not export the log";
                main.post(() -> end(disc ? app : null, title, Troubleshooting.errorText(e), null));
            }
        };
        if (disc) run(job, "disc-copy");  // (which Stop can end)
        else new Thread(job, "disc-copy").start();
    }
    // The chosen image copied onto the phone (the recompiler runs as its own process, which can't read
    // the picker's document), checked to be this game in seconds, and unpacked by the recompiler (qilin
    // extract); the copy is removed after. An encrypted image is said so (Troubleshooting.unpackFailure).
    private static void importDiscImage(Context app, Uri uri) throws IOException, InterruptedException {
        android.content.ContentResolver resolver = app.getContentResolver();
        long told = -1;
        try (android.database.Cursor c = resolver.query(uri, new String[] { android.provider.OpenableColumns.SIZE }, null, null, null)) {
            if (c != null && c.moveToFirst() && !c.isNull(0)) told = c.getLong(0);
        }
        final long size = told;
        final File copy = imageCopy(app), folder = copy.getParentFile();
        DeviceBuild.importImage(app, importDestination(app), "disc.importing", temporary -> {
            try {
                if (size > 0) DeviceBuild.makeRoom(app, folder, size + DISC_BYTES, Troubleshooting::imageShortfall);
                long copied = 0;
                try (InputStream in = resolver.openInputStream(uri); OutputStream out = new FileOutputStream(copy)) {
                    if (in == null) throw new IOException("Cannot open the disc image.");
                    byte[] buffer = new byte[1 << 20];
                    boolean looked = false;
                    for (int n; (n = in.read(buffer)) != -1;) {
                        if (Thread.currentThread().isInterrupted()) throw new InterruptedIOException("Stopped.");
                        out.write(buffer, 0, n);
                        long before = copied >> 26;
                        copied += n;
                        // What it is, by its first bytes: another game's disc, or an image that can't be read
                        // here, is told before the gigabytes are copied, not after.
                        if (!looked && copied >= 1 << 20) {
                            looked = true;
                            String refusal = Troubleshooting.imageRefusal(Troubleshooting.readStart(copy.toPath(), 0x20));
                            if (refusal != null) throw new IOException(refusal);
                            DeviceBuild.checkDisc(app, copy);
                        }
                        if (copied >> 26 != before) progress(Troubleshooting.copyProgress(copied, size));
                    }
                }
                if (size > 0 && copied != size) throw new IOException("The disc image was cut short while copying: choose it again.");
                progress("Checking which game it is…");
                DeviceBuild.checkDisc(app, copy);
                progress("Unpacking the disc image…");
                // The unpacker's own words kept apart from the log, so that the player is told why it stopped.
                File said = new File(app.getCacheDir(), "disc-unpack.txt");
                int code;
                String output;
                try {
                    code = DeviceBuild.start(app, folder.toPath(), "Disc unpack", List.of(DeviceBuild.tool(app, "qilin_lift").getPath(),
                        "extract", copy.getPath(), "--out", temporary.getPath()), said);
                    output = new String(java.nio.file.Files.readAllBytes(said.toPath()), java.nio.charset.StandardCharsets.UTF_8);
                    DeviceBuild.appendLog(app, "\nDisc unpack\n" + output + "\n");
                } finally {
                    java.nio.file.Files.deleteIfExists(said.toPath());
                }
                if (code != 0) throw new IOException(Troubleshooting.unpackFailure(code, output));
                File inside = new File(temporary, "DATA");
                if (!complete(temporary) && !complete(inside)) throw new IOException("The disc image holds no whole disc. Choose another copy of it.");
                progress("Checking your game…");
                DeviceBuild.checkDisc(app, complete(inside) ? inside : temporary);
            } finally {
                java.nio.file.Files.deleteIfExists(copy.toPath());
            }
        });
    }
}
