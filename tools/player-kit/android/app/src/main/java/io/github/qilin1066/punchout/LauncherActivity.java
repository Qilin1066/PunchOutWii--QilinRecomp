package io.github.qilin1066.punchout;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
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
        File dir = c.getExternalFilesDir(null);
        return new File(dir != null ? dir : c.getFilesDir(), "disc");
    }
    static File gameFolder(Context c) {
        File data = new File(discRoot(c), "DATA");
        return new File(data, "sys/main.dol").isFile() ? data : discRoot(c);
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
    }
    private File logFile() {
        String game = getString(R.string.qilin_game);
        File gameLog = new File(getFilesDir(), "qilin/" + game + "/" + game + ".log");
        return !DeviceBuild.installed(this) || gameLog.isFile() && DeviceBuild.ready(this)
            ? gameLog : DeviceBuild.log(this);
    }
    private void update() {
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
                    message("Could not build the game", e.getMessage());
                });
            }
        }, "device-build").start();
    }
    private void message(String title, String text) {
        new AlertDialog.Builder(this).setTitle(title).setMessage(text).setPositiveButton("OK", null).show();
    }
    private static void delete(File file) {
        File[] children = file.isDirectory() ? file.listFiles() : null;
        if (children != null) for (File child : children) delete(child);
        file.delete();
    }
    // One folder of the chosen tree, into `into`: its files and folders by their own names
    // (none starting with a dot, as a Mac's "._" files, and none that could leave the folder).
    private long copyTree(Uri tree, String id, File into, long copied) throws IOException {
        if (!into.isDirectory() && !into.mkdirs()) throw new IOException("Cannot create " + into);
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
        String[] columns = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE };
        try (Cursor c = getContentResolver().query(children, columns, null, null, null)) {
            if (c == null) throw new IOException("Cannot read the chosen folder.");
            while (c.moveToNext()) {
                String child = c.getString(0), name = c.getString(1), mime = c.getString(2);
                if (name == null || name.isEmpty() || name.startsWith(".") || name.contains("/")) continue;
                File target = new File(into, name);
                if (Document.MIME_TYPE_DIR.equals(mime)) { copied = copyTree(tree, child, target, copied); continue; }
                try (InputStream in = getContentResolver().openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, child));
                     OutputStream out = new FileOutputStream(target)) {
                    if (in == null) throw new IOException("Cannot open " + name);
                    byte[] buffer = new byte[1024 * 1024]; int n; long shown = copied / (64L << 20);
                    while ((n = in.read(buffer)) != -1) {
                        out.write(buffer, 0, n); copied += n;
                        if (copied / (64L << 20) != shown) {
                            shown = copied / (64L << 20);
                            long mb = copied >> 20;
                            runOnUiThread(() -> status.setText("Preparing your game… " + mb + " MB copied"));
                        }
                    }
                }
            }
        }
        return copied;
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
                    DeviceBuild.importImage(this, () -> {
                        File temporary = new File(discRoot(this).getParentFile(), "disc.importing");
                        try {
                            delete(temporary);
                            copyTree(uri, DocumentsContract.getTreeDocumentId(uri), temporary, 0);
                            File inside = new File(temporary, "DATA");
                            if (!complete(temporary) && !complete(inside))
                                throw new IOException("This folder isn't a whole extracted disc: it needs sys/main.dol, sys/boot.bin, "
                                    + "sys/fst.bin and files (or the DATA folder holding them). Extract the entire disc with Dolphin.");
                            delete(discRoot(this));
                            if (!temporary.renameTo(discRoot(this))) throw new IOException("Cannot keep the copied game.");
                        } finally {
                            delete(temporary);
                        }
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
                runOnUiThread(() -> { copying = false; update(); message("Could not complete the copy", e.toString()); });
            }
        }, "disc-copy").start();
    }
}
