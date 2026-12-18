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
    private static final int IMPORT = 1, EXPORT_LOG = 2;
    private Button play, choose, log;
    private boolean copying;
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
            + "The game's reset, and restoring a save, close the app. Open it again to restart. Device testing is still needed."));
        log = new Button(this); log.setText("Save troubleshooting log"); log.setAllCaps(false); view.addView(log);
        log.setOnClickListener(v -> {
            if (!logFile().isFile()) { message("No log yet", "Build or start the game first."); return; }
            startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT).setType("text/plain")
                .addCategory(Intent.CATEGORY_OPENABLE).putExtra(Intent.EXTRA_TITLE, logFile().getName()), EXPORT_LOG);
        });
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(view); setContentView(scroll);
        update();
        // CI's check of the toolchain in an emulator (a debug APK only): see DeviceBuild.selfTest.
        // Once per launch: not again when the activity is recreated (a rotation, say).
        if (BuildConfig.DEBUG && state == null && getIntent().getBooleanExtra("qilin.selftest", false)) selfTest();
    }
    private void selfTest() {
        copying = true; update();
        new Thread(() -> {
            String result;
            try {
                DeviceBuild.selfTest(this, value -> runOnUiThread(() -> status.setText(value)));
                result = "SELFTEST OK\n";
            } catch (Exception e) {
                result = "SELFTEST FAILED: " + e + "\n";
            }
            try {
                java.nio.file.Files.write(DeviceBuild.log(this).toPath(), result.getBytes(java.nio.charset.StandardCharsets.UTF_8),
                    java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND);
            } catch (IOException ignored) {}
            String shown = result.trim();
            runOnUiThread(() -> { copying = false; update(); status.setText(shown); });
        }, "self-test").start();
    }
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
        choose.setEnabled(!copying); log.setEnabled(!copying);
        if (copying) { play.setEnabled(false); return; }
        boolean supported = hasVulkan13(), imported = complete(gameFolder(this));
        boolean ready = imported && DeviceBuild.ready(this);
        status.setText(!supported ? "This device needs a Vulkan 1.3 driver to play."
            : ready ? "Ready to play" : imported ? "Ready to build your game" : "Choose your game's folder to get started");
        choose.setText(imported ? "Change game folder" : "Choose game folder");
        play.setText(DeviceBuild.installed(this) && !ready ? "Build game" : "Play");
        play.setEnabled(supported && imported);
    }
    private void buildGame() {
        copying = true;
        update();
        new Thread(() -> {
            try {
                DeviceBuild.build(this, value -> runOnUiThread(() -> status.setText(value)));
                runOnUiThread(() -> { copying = false; update(); });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    copying = false;
                    update();
                    message("Could not build the game", shown(e));
                });
            }
        }, "device-build").start();
    }
    // An error as the player reads it: its message, not "java.io.IOException: ...".
    private static String shown(Exception e) {
        String text = e.getMessage();
        return text != null && !text.isEmpty() ? text : e.toString();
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
    private long copyTree(Uri tree, String id, File into, long copied) throws IOException {
        return DocumentTree.copy(getContentResolver(), tree, id, into, copied, true, 64L << 20,
            total -> runOnUiThread(() -> status.setText("Preparing your game… " + (total >> 20) + " MB copied")));
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (copying) return;
        Uri uri = data.getData();
        copying = true; update();
        status.setText(request == IMPORT ? "Copying the game…" : "Exporting log…");
        new Thread(() -> {
            try {
                if (request == IMPORT) {
                    // Looked at before anything is copied: a wrong folder (files, Download) was copied
                    // whole, gigabytes perhaps, before it was found not to be a disc. With Dolphin's
                    // whole-disc folder, only its DATA partition is copied.
                    String root = DocumentsContract.getTreeDocumentId(uri);
                    List<DocumentTree.Entry> top = DocumentTree.children(getContentResolver(), uri, root, true);
                    String data = null;
                    if (!discAt(top)) {
                        for (DocumentTree.Entry entry : top)
                            if (entry.folder && entry.name.equalsIgnoreCase("DATA")
                                && discAt(DocumentTree.children(getContentResolver(), uri, entry.id, true))) data = entry.id;
                        if (data == null)
                            throw new IOException("This folder isn't a whole extracted disc: it needs sys and files (or the DATA "
                                + "folder holding them). Extract the entire disc with Dolphin, then choose that folder.");
                    }
                    final String partition = data;
                    DeviceBuild.importImage(this, importDestination(this), "disc.importing", temporary -> {
                        if (partition == null) {
                            copyTree(uri, root, temporary, 0);
                        } else {
                            java.nio.file.Files.createDirectory(temporary.toPath());
                            copyTree(uri, partition, new File(temporary, "DATA"), 0);
                        }
                        File inside = new File(temporary, "DATA");
                        if (!complete(temporary) && !complete(inside))
                            throw new IOException("This folder isn't a whole extracted disc: it needs sys/main.dol, sys/boot.bin, "
                                + "sys/fst.bin and files (or the DATA folder holding them). Extract the entire disc with Dolphin.");
                        if (DeviceBuild.installed(this))
                            DeviceBuild.checkDisc(this, complete(inside) ? inside : temporary);
                    });
                } else if (request == EXPORT_LOG) {
                    try (InputStream in = new FileInputStream(logFile());
                         OutputStream out = getContentResolver().openOutputStream(uri)) {
                        if (out == null) throw new IOException("Cannot write the log.");
                        byte[] buffer = new byte[65536]; int n;
                        while ((n = in.read(buffer)) != -1) out.write(buffer, 0, n);
                    }
                }
                runOnUiThread(() -> { copying = false; update(); });
            } catch (Exception e) {
                String title = request == IMPORT ? "Could not copy the game's folder" : "Could not export the log";
                runOnUiThread(() -> { copying = false; update(); message(title, shown(e)); });
            }
        }, "disc-copy").start();
    }
}
