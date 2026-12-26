package io.github.qilin1066.punchout;

import java.io.EOFException;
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
import java.util.zip.ZipException;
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
            try (WholeZip zip = new WholeZip(in)) {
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
                zip.check();
            } catch (EOFException | IllegalArgumentException | ZipException e) {  // (the second: a name in no encoding it knows)
                throw new IOException("The saves file can't be read: it is damaged, or wasn't copied whole.", e);
            }
            if (files.isEmpty()) throw new IOException("This saves file holds no saves.");
            put(root, staging, files, new java.util.LinkedHashSet<>());
            return files.size();
        } finally {
            clear(staging);
        }
    }

    private static final String STAGING = "qilin.restoring", REPLACED = "qilin.replaced", BEFORE = "qilin.before-import";
    private static final String ADDED = "added.txt";

    // Each of `files` moved from `staging` to its place, and each of `gone` removed. Everything that
    // stands there is copied before anything is replaced, and all of it is put back if one fails (a full
    // phone, a folder in a save's place); after a restore the copies stay in qilin.before-import, for
    // undo, with the names of the files that weren't there before in ADDED.
    // (A restore of an old backup took the newer saves with it for good.)
    private static void put(Path root, Path staging, java.util.Set<Path> files, java.util.Set<Path> gone) throws IOException {
        Path replaced = root.resolve(REPLACED);
        clear(replaced);
        java.util.ArrayDeque<Path> moved = new java.util.ArrayDeque<>();
        try {
            StringBuilder added = new StringBuilder();
            for (Path relative : files) {
                if (Files.isDirectory(root.resolve(relative))) throw new IOException("A folder stands where the file " + relative + " goes.");
                if (!copyAside(root, replaced, relative)) added.append(relative.toString().replace('\\', '/')).append('\n');
            }
            for (Path relative : gone) copyAside(root, replaced, relative);
            if (added.length() != 0) {
                Files.createDirectories(replaced);
                Files.write(replaced.resolve(ADDED), added.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
            }
            for (Path relative : files) {
                Path destination = root.resolve(relative);
                Files.createDirectories(destination.getParent());
                moved.push(relative);
                Files.move(staging.resolve(relative), destination, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
            }
            for (Path relative : gone) {
                if (!Files.isRegularFile(root.resolve(relative))) continue;
                moved.push(relative);
                Files.delete(root.resolve(relative));
            }
        } catch (IOException e) {
            for (Path relative : moved) {
                Path destination = root.resolve(relative), before = replaced.resolve(relative);
                try {  // (one that can't be put back doesn't keep the others from it)
                    if (Files.exists(before)) Files.move(before, destination, StandardCopyOption.REPLACE_EXISTING);
                    else Files.deleteIfExists(destination);
                } catch (IOException again) {
                    e.addSuppressed(again);
                }
            }
            if (e.getSuppressed().length == 0) clear(replaced);  // (else the copies are all there is of them)
            throw e;
        }
        clear(root.resolve(BEFORE));
        if (Files.exists(replaced)) Files.move(replaced, root.resolve(BEFORE));
    }
    // A copy, so that the save stays in its place whatever happens; false where there is none.
    private static boolean copyAside(Path root, Path replaced, Path relative) throws IOException {
        Path file = root.resolve(relative), copy = replaced.resolve(relative);
        if (!Files.isRegularFile(file)) return false;
        Files.createDirectories(copy.getParent());
        Files.copy(file, copy);
        return true;
    }

    // Whether there is a last restore to undo.
    static boolean canUndo(Path root) {
        return Files.isDirectory(root.resolve(BEFORE));
    }
    // The files as they were before the last restore: those it replaced back in their place, those it added
    // removed. What stands there now is kept the same way, so that undoing twice changes nothing. Returns
    // how many files.
    static int undo(Path root) throws IOException {
        Path staging = root.resolve(STAGING), before = root.resolve(BEFORE);
        clear(staging);
        if (!canUndo(root)) return 0;
        java.util.Set<Path> files = new java.util.LinkedHashSet<>(), gone = new java.util.LinkedHashSet<>();
        try {
            Path added = before.resolve(ADDED), base = root.toAbsolutePath().normalize();
            if (Files.isRegularFile(added)) {  // (none where an earlier version of the app restored)
                for (String name : new String(Files.readAllBytes(added), java.nio.charset.StandardCharsets.UTF_8).split("\n")) {
                    Path file = target(root, name);
                    if (file != null) gone.add(base.relativize(file));
                }
            }
            try (Stream<Path> all = Files.walk(before)) {
                for (Path p : (Iterable<Path>) all.sorted()::iterator) {
                    if (!Files.isRegularFile(p) || p.equals(added)) continue;
                    Path relative = before.relativize(p), staged = staging.resolve(relative);
                    Files.createDirectories(staged.getParent());
                    Files.copy(p, staged);
                    files.add(relative);
                }
            }
            put(root, staging, files, gone);
            return files.size() + gone.size();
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
