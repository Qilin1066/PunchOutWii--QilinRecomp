package io.github.qilin1066.punchout;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

// The launcher's saves zip (Export saves, Import saves): the app's qilin/ folder (the game's flash,
// its Miis, the save history and the settings) as qilin/... entries. Plain Java, no Android classes:
// tools/tests/android/SaveArchiveTest.java runs it on a desktop JVM.
final class SaveArchive {
    private SaveArchive() {}

    static final String PREFIX = "qilin/";

    // What an export leaves out: logs, the pipeline cache (rebuilt by itself) and bug-report captures.
    static boolean kept(String name, boolean folder) {
        if (folder) return !name.equals("captures");
        return !name.endsWith(".log") && !name.startsWith("pipelines.");
    }

    static void write(File folder, OutputStream out) throws IOException {
        try (ZipOutputStream zip = new ZipOutputStream(out)) {
            add(folder, PREFIX, zip, new byte[65536]);
        }
    }
    private static void add(File folder, String prefix, ZipOutputStream out, byte[] buffer) throws IOException {
        File[] entries = folder.listFiles();
        if (entries == null) return;
        java.util.Arrays.sort(entries);
        for (File entry : entries) {
            String name = entry.getName();
            if (entry.isDirectory()) {
                if (kept(name, true)) add(entry, prefix + name + "/", out, buffer);
                continue;
            }
            if (!entry.isFile() || !kept(name, false)) continue;
            out.putNextEntry(new ZipEntry(prefix + name));
            try (InputStream in = new FileInputStream(entry)) {
                for (int n; (n = in.read(buffer)) != -1;) out.write(buffer, 0, n);
            }
            out.closeEntry();
        }
    }

    // Where an entry goes under `root` (the folder holding qilin/), or null for a name an export
    // never writes: outside qilin/, a path that climbs out (..), an absolute one, empty parts.
    static Path target(Path root, String name) {
        if (!name.startsWith(PREFIX) || name.contains("\\") || name.indexOf('\0') >= 0) return null;
        for (String part : name.split("/", -1))
            if (part.isEmpty() || part.equals(".") || part.equals("..")) return null;
        Path base = root.toAbsolutePath().normalize(), out = base.resolve(name).normalize();
        return out.startsWith(base.resolve("qilin")) && !out.equals(base.resolve("qilin")) ? out : null;
    }
    // A file an export leaves out (a log, the cache, a capture): not restored if a zip has one.
    static boolean leftOut(String name) {
        String[] parts = name.split("/");
        for (int i = 0; i < parts.length; ++i)
            if (!kept(parts[i], i < parts.length - 1)) return true;
        return false;
    }

    // An exported zip read back into `root`: every entry unpacked into a staging folder first, so a
    // damaged or foreign file changes nothing; then each file moved over the one it replaces (put, below).
    // Files the zip doesn't hold are left as they are. Returns how many files were restored.
    static int restore(InputStream in, Path root) throws IOException {
        Path staging = root.resolve(STAGING);
        clear(staging);
        java.util.Set<Path> files = new java.util.LinkedHashSet<>();  // (a name twice: the last one)
        try {
            try (ZipInputStream zip = new ZipInputStream(in)) {
                byte[] buffer = new byte[65536];
                for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                    if (entry.isDirectory()) continue;
                    Path out = target(root, entry.getName());
                    if (out == null) throw new IOException("This isn't a saves file exported by this app.");
                    if (leftOut(entry.getName())) continue;
                    Path relative = root.toAbsolutePath().normalize().relativize(out);
                    Path staged = staging.resolve(relative);
                    Files.createDirectories(staged.getParent());
                    try (OutputStream file = Files.newOutputStream(staged)) {
                        for (int n; (n = zip.read(buffer)) != -1;) file.write(buffer, 0, n);
                    }
                    files.add(relative);
                }
            }
            if (files.isEmpty()) throw new IOException("This saves file holds no saves.");
            put(root, staging, files);
            return files.size();
        } finally {
            clear(staging);
        }
    }

    private static final String STAGING = "qilin.restoring", REPLACED = "qilin.replaced", BEFORE = "qilin.before-import";

    // Each of `files` moved from `staging` to its place. What stood there is copied first, and put back if a
    // later file fails (a full disk); after a restore those copies stay in qilin.before-import, for undo.
    // (A restore of an old backup took the newer saves with it for good.)
    private static void put(Path root, Path staging, java.util.Set<Path> files) throws IOException {
        Path replaced = root.resolve(REPLACED);
        clear(replaced);
        java.util.ArrayDeque<Path> moved = new java.util.ArrayDeque<>();
        try {
            for (Path relative : files) {
                Path destination = root.resolve(relative), before = replaced.resolve(relative);
                Files.createDirectories(destination.getParent());
                if (Files.isDirectory(destination)) throw new IOException("A folder stands where the save " + relative + " goes.");
                if (Files.exists(destination)) {
                    Files.createDirectories(before.getParent());
                    Files.copy(destination, before);  // (a copy: ended half way, the save is still in its place)
                }
                moved.push(relative);
                Files.move(staging.resolve(relative), destination, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
            }
        } catch (IOException e) {
            for (Path relative : moved) {
                Path destination = root.resolve(relative), before = replaced.resolve(relative);
                try {
                    if (Files.exists(before)) Files.move(before, destination, StandardCopyOption.REPLACE_EXISTING);
                    else Files.deleteIfExists(destination);
                } catch (IOException one) {  // (the others are put back all the same, and this one's copy is kept)
                    e.addSuppressed(one);
                }
            }
            if (e.getSuppressed().length == 0) clear(replaced);
            throw e;
        }
        clear(root.resolve(BEFORE));
        if (Files.exists(replaced)) Files.move(replaced, root.resolve(BEFORE));
    }

    // Whether the last restore replaced anything that can be put back.
    static boolean canUndo(Path root) {
        return Files.isDirectory(root.resolve(BEFORE));
    }
    // What the last restore replaced, back in its place; what stands there now is kept the same way, so
    // that undoing twice changes nothing. Saves the restore only added stay. Returns how many files.
    static int undo(Path root) throws IOException {
        Path staging = root.resolve(STAGING), before = root.resolve(BEFORE);
        clear(staging);
        if (!canUndo(root)) return 0;
        java.util.Set<Path> files = new java.util.LinkedHashSet<>();
        try {
            try (Stream<Path> all = Files.walk(before)) {
                for (Path p : (Iterable<Path>) all.sorted()::iterator) {
                    if (!Files.isRegularFile(p)) continue;
                    Path relative = before.relativize(p), staged = staging.resolve(relative);
                    Files.createDirectories(staged.getParent());
                    Files.copy(p, staged);
                    files.add(relative);
                }
            }
            put(root, staging, files);
            return files.size();
        } finally {
            clear(staging);
        }
    }

    private static void clear(Path folder) throws IOException {
        if (!Files.exists(folder)) return;
        try (Stream<Path> all = Files.walk(folder)) {
            for (Path p : (Iterable<Path>) all.sorted(java.util.Comparator.reverseOrder())::iterator) Files.delete(p);
        }
    }
}
