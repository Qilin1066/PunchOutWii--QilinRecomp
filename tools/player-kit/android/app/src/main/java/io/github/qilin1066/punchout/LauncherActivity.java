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
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.List;

// The app's first screen: the game's extracted disc copied in from the
// phone's storage (the folder the player extracted with Dolphin on their PC),
// Play, the touch controls' switch, help, and the last run's log.
public final class LauncherActivity extends Activity {
    private static final int IMPORT = 1, EXPORT_LOG = 2, EXPORT_SAVES = 3, IMPORT_SAVES = 4;
    private Button play, choose, log, saves, restore;
    // A copy, build or export under way, and what it says: the app's, not one screen's (main thread).
    // The work outlives the screen that started it (Back during a copy, then the app opened again
    // from its icon or the notification): kept per screen, a new one offered Play, a second copy or a
    // build over the files still being copied, and the old screen's progress and errors went nowhere.
    private static boolean copying;
    private static String working = "";
    private static LauncherActivity shown;  // the launcher on screen, if any
    // A copy or build starting (main thread): a foreground service (WorkService, its notification)
    // keeps the app's process going when the player switches app or the screen goes off; before, the
    // work ran on a plain thread Android could end with the app, a copy or build lost part way.
    private void begin(String text) {
        copying = true;
        working = text;
        WorkService.start(this, text);
        update();
    }
    private static final android.os.Handler main = new android.os.Handler(android.os.Looper.getMainLooper());
    private static void progress(String text) {  // (any thread)
        main.post(() -> {
            if (!copying) return;
            working = text;
            WorkService.progress(text);
            if (shown != null) shown.status.setText(text);
        });
    }
    // The work done (main thread): the screen showing now updated, and told of a failure.
    private static void end(String title, String text) {
        copying = false;
        working = "";
        WorkService.stop();
        if (shown == null) return;
        shown.update();
        if (title != null) shown.message(title, text);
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
    private boolean hasVulkan13() {
        for (FeatureInfo f : getPackageManager().getSystemAvailableFeatures())
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(f.name) && f.version >= 0x00403000) return true;
        return false;
    }
    private String title() { return getString(R.string.app_name); }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(20 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        TextView name = new TextView(this);
        name.setText(title()); name.setTextSize(28);
        name.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(name);
        TextView notice = new TextView(this);
        notice.setText("Experimental Android build\nAndroid 13+ · ARM64 · Vulkan 1.3");
        notice.setTextSize(14); notice.setPadding(0, 8, 0, pad); view.addView(notice);
        status = new TextView(this); status.setTextSize(18);
        status.setTypeface(null, android.graphics.Typeface.BOLD); view.addView(status);
        TextView instruction = new TextView(this);
        instruction.setText(DeviceBuild.installed(this)
            ? "Choose your own extracted disc folder. The app will copy it and build the game on this device."
            : "Choose the folder of your extracted disc: the same one you built this app from on your PC, "
              + "the folder holding sys and files. It is copied onto this phone, so allow space for a full copy.");
        instruction.setPadding(0, 8, 0, 12); view.addView(instruction);
        choose = new Button(this); choose.setAllCaps(false); view.addView(choose);
        choose.setOnClickListener(v -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), IMPORT));
        play = new Button(this); play.setText("Play"); play.setAllCaps(false); view.addView(play);
        play.setOnClickListener(v -> {
            if (DeviceBuild.ready(this)) startActivity(new Intent(this, GameActivity.class));
            else buildGame();
        });
        android.content.SharedPreferences preferences = getSharedPreferences("controls", MODE_PRIVATE);
        CheckBox touch = new CheckBox(this); touch.setText("Use touch controls");
        touch.setChecked(preferences.getBoolean("touch", true)); view.addView(touch);
        touch.setOnCheckedChangeListener((button, checked) -> preferences.edit().putBoolean("touch", checked).apply());
        Button help = new Button(this); help.setText("Controls & setup help"); help.setAllCaps(false); view.addView(help);
        help.setOnClickListener(v -> message("Playing " + title(),
            "Game folder: extract your own disc (Europe/Australia, R7PP01, revision 1) with Dolphin on your PC (right-click "
            + "the game, Properties, Filesystem, right-click the disc, Extract Entire Disc), copy that folder to this phone and "
            + "choose it here.\n\n"
            + "Touch controls: the Wii Remote held sideways, as the game is played. The stick on the left is the cross pad "
            + "(left and right dodge, up blocks, down ducks); 1 and 2 punch with the left and right hand; "
            + "A, above them, throws a star punch; −, Home and + are along the top. A touch on the picture moves the "
            + "pointer; switch Tap to A to have it press A too.\n\n"
            + "Tap Settings in-game for the touch-operated settings menu. Switch off touch controls to play with a controller; "
            + "Settings stays available either way.\n\n"
            + "The game's reset, and restoring a save, close the game for a moment and open it again. Device testing is still needed."));
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (!logFile().isFile()) { message("No log yet", "Build or start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, logFile().getName()), EXPORT_LOG);
        });
        // The saves (the game's flash, its Miis, the save history and the settings) in one zip the
        // player keeps where they like: the app's own folder is private (no backup, no file manager)
        // and goes with the app when it is uninstalled.
        saves = new Button(this); saves.setText("Export saves"); saves.setAllCaps(false); view.addView(saves);
        saves.setOnClickListener(v -> {
            if (!dataFolder().isDirectory()) { message("No saves yet", "Play the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("application/zip")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, getString(R.string.qilin_game) + "-saves.zip"), EXPORT_SAVES);
        });
        // And back: a zip Export saves wrote (after a reinstall, or from another phone), over the
        // saves here. Before, an exported zip could not be used on the phone at all.
        restore = new Button(this); restore.setText("Import saves"); restore.setAllCaps(false); view.addView(restore);
        restore.setOnClickListener(v -> new AlertDialog.Builder(this).setTitle("Import saves")
            .setMessage("Replace this phone's saves with those in a saves zip exported by this app? Saves the zip doesn't hold are kept.")
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Choose zip", (dialog, which) -> startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .setType("application/zip").addCategory(Intent.CATEGORY_OPENABLE), IMPORT_SAVES))
            .show());
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        shown = this;
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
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
        File restart = restartMarker(this);
        if (restart.isFile() && restart.delete() && !copying && hasVulkan13() && complete(gameFolder(this)) && DeviceBuild.ready(this)) {
            startActivity(new Intent(this, GameActivity.class));
            return;
        }
        update();
    }
    private void selfTest() {
        begin("Self-test…");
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
            main.post(() -> { end(null, null); if (shown != null) shown.status.setText(outcome); });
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
    private void update() {
        // A copy of several GB or a build: the screen stays on (a phone asleep stalls them).
        if (copying) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        choose.setEnabled(!copying); log.setEnabled(!copying); saves.setEnabled(!copying); restore.setEnabled(!copying);
        if (copying) { play.setEnabled(false); status.setText(working); return; }
        boolean supported = hasVulkan13(), imported = complete(gameFolder(this));
        boolean ready = imported && DeviceBuild.ready(this);
        status.setText(!supported ? "This device needs a Vulkan 1.3 driver to play."
            : ready ? "Ready to play" : imported ? "Ready to build your game" : "Choose your game's folder to get started");
        choose.setText(imported ? "Change game folder" : "Choose game folder");
        play.setText(DeviceBuild.installed(this) && !ready ? "Build game" : "Play");
        play.setEnabled(supported && imported);
    }
    private void buildGame() {
        begin("Starting the build…");
        final Context app = getApplicationContext();
        new Thread(() -> {
            try {
                DeviceBuild.build(app, LauncherActivity::progress);
                main.post(() -> end(null, null));
            } catch (Exception e) {
                main.post(() -> end("Could not build the game", Troubleshooting.errorText(e)));
            }
        }, "device-build").start();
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
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    // Room for the copy, before it starts. Android counts the space its cached data holds (other
    // apps', freed when asked) as taken: the free space alone refused a copy that fits once that
    // cache is cleared. What can be allocated is checked, then the system asked to free that much.
    private static void makeRoom(Context c, File destination, long size) throws IOException {
        if (destination == null || size < 0) return;
        long free = destination.getUsableSpace();
        android.os.storage.StorageManager storage = c.getSystemService(android.os.storage.StorageManager.class);
        java.util.UUID volume = null;
        if (storage != null) {
            try {
                volume = storage.getUuidForPath(destination);
                free = Math.max(free, storage.getAllocatableBytes(volume));
            } catch (IOException e) {
                android.util.Log.w("QilinImport", "Cannot ask what storage can be freed", e);
                volume = null;
            }
        }
        String shortfall = Troubleshooting.spaceShortfall(size, free);
        if (shortfall != null) throw new IOException(shortfall);
        long needed = size + Troubleshooting.SPARE;
        if (volume != null && destination.getUsableSpace() < needed) storage.allocateBytes(volume, needed);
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
        begin(request == IMPORT ? "Copying the game…" : request == EXPORT_SAVES ? "Exporting saves…"
              : request == IMPORT_SAVES ? "Importing saves…" : "Exporting log…");
        // The work keeps the app's context, not this screen's: it may outlive the screen.
        final Context app = getApplicationContext();
        final android.content.ContentResolver resolver = getContentResolver();
        final File saveFolder = dataFolder(), logSource = logFile();
        new Thread(() -> {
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
                    makeRoom(app, importDestination(app).getParentFile(), size);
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
                } else if (request == EXPORT_SAVES) {
                    try (OutputStream out = resolver.openOutputStream(uri)) {
                        if (out == null) throw new IOException("Cannot write the saves' file.");
                        SaveArchive.write(saveFolder, out);
                    }
                } else if (request == IMPORT_SAVES) {
                    try (InputStream in = resolver.openInputStream(uri)) {
                        if (in == null) throw new IOException("Cannot read the saves' file.");
                        int restored = SaveArchive.restore(in, saveFolder.toPath().getParent());
                        done = restored + (restored == 1 ? " file" : " files") + " restored. The game uses them the next time it starts.";
                    }
                } else if (request == EXPORT_LOG) {
                    try (InputStream in = new FileInputStream(logSource);
                         OutputStream out = resolver.openOutputStream(uri)) {
                        if (out == null) throw new IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                    }
                }
                final String outcome = done;
                main.post(() -> end(outcome != null ? "Saves imported" : null, outcome));
            } catch (Exception e) {
                String title = request == IMPORT ? "Could not copy the game's folder"
                    : request == EXPORT_SAVES ? "Could not export the saves"
                    : request == IMPORT_SAVES ? "Could not import the saves" : "Could not export the log";
                main.post(() -> end(title, Troubleshooting.errorText(e)));
            }
        }, "disc-copy").start();
    }
}
