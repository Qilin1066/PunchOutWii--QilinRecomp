package io.github.qilin1066.punchout;

import android.app.ActivityManager;
import android.content.Context;
import android.os.SystemClock;
import android.os.storage.StorageManager;
import android.util.Log;
import java.io.BufferedInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.FileVisitResult;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.List;
import java.util.UUID;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorCompletionService;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.function.Consumer;
import java.util.stream.Collectors;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

final class DeviceBuild {
    // The CPU the app's libraries were installed for: ARM64 on a phone, x86_64 in CI's emulator
    // (the self-test APK). Everything the build compiles and links is for that CPU.
    private static final boolean X86_64 = System.getProperty("os.arch", "").contains("x86_64");
    private static final String TRIPLE = X86_64 ? "x86_64-linux-android" : "aarch64-linux-android";
    private static final String PLATFORM = TRIPLE + "33";
    // One compiler's most memory, as games.sh's compile_memory_mb has it, and the most run at once.
    private static final long COMPILE_MEMORY_MB = 1200;
    private static final int MOST_COMPILERS = 6;
    // What a build takes at its peak: the compiler's files, the game's C++, the compiled files and the library.
    private static final long BUILD_BYTES = 3L << 29;

    private DeviceBuild() {}

    static File tool(Context context, String name) {
        return new File(context.getApplicationInfo().nativeLibraryDir, "lib" + name + ".so");
    }

    static boolean installed(Context context) { return context.getPackageName().endsWith(".device"); }

    // The game runs in a process of its own (GameActivity's, ":game", in both kinds of APK), which ends
    // itself when the game's screen closes. Before the game starts, the last run's process, should it
    // still be ending, is waited for, and ended if it lingers: SDL never starts twice in one process (its
    // onCreate would System.exit, taking the new game screen with it). The wait outlasts the game's own
    // (GameActivity.EXIT_WAIT_MS, then SDL's 1 s), so that a game ending normally is never cut off.
    // False if it would not end.
    static boolean endGameProcess(Context context) throws InterruptedException {
        ActivityManager manager = context.getSystemService(ActivityManager.class);
        String name = context.getPackageName() + ":game";
        long deadline = SystemClock.uptimeMillis() + GameActivity.EXIT_WAIT_MS + 3000;
        boolean ended = false;
        for (;;) {
            int pid = 0;
            List<ActivityManager.RunningAppProcessInfo> processes = manager.getRunningAppProcesses();
            if (processes != null)
                for (ActivityManager.RunningAppProcessInfo process : processes)
                    if (name.equals(process.processName)) pid = process.pid;
            if (pid == 0) return true;
            if (SystemClock.uptimeMillis() >= deadline) {
                if (ended) return false;
                android.os.Process.killProcess(pid);
                ended = true;
                deadline = SystemClock.uptimeMillis() + 3000;
            }
            Thread.sleep(50);
        }
    }

    static File log(Context context) { return new File(context.getFilesDir(), "device-build.log"); }

    private static Path work(Context context) {
        return context.getDir("recompile", Context.MODE_PRIVATE).toPath();
    }

    static File library(Context context) { return work(context).resolve("libmain.so").toFile(); }

    private static String kitId(Context context) {
        File apk = new File(context.getApplicationInfo().sourceDir);
        return apk.getPath() + ":" + apk.length() + ":" + apk.lastModified();
    }

    private static String inputId(Context context) throws IOException {
        String selection = imageSelection(context);
        String apk = kitId(context);
        if (!selection.isEmpty()) apk += ":" + selection;
        File disc = DeviceRecipe.identityFile(context);
        return apk + ":" + disc.length() + ":" + disc.lastModified();
    }

    private static String readText(Path file) throws IOException {
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }

    private static void writeText(Path file, String contents) throws IOException {
        Files.write(file, contents.getBytes(StandardCharsets.UTF_8));
    }

    static boolean ready(Context context) {
        if (!installed(context)) return true;
        try {
            return DeviceRecipe.identityFile(context).exists() &&
                   Durable.whole(library(context).toPath(), work(context).resolve("complete"), inputId(context));
        } catch (IOException e) {
            return false;
        }
    }

    private static boolean kitComplete(Path kit) {
        return presentFile(kit.resolve("runtime.a")) && presentFile(kit.resolve("builtins.a")) &&
               presentFile(kit.resolve("sysroot/usr/lib").resolve(TRIPLE).resolve("33/crtbegin_so.o")) &&
               Files.isDirectory(kit.resolve("sysroot/usr/include/c++/v1")) &&
               Files.isDirectory(kit.resolve("clang/include")) && Files.isDirectory(kit.resolve("include"));
    }

    private static boolean presentFile(Path path) {
        File file = path.toFile();
        return file.isFile() && file.length() > 0;
    }

    private static void unpack(Context context, Path kit) throws IOException {
        Path marker = kit.resolve("apk-version");
        String version = kitId(context);
        if (presentFile(marker) && readText(marker).equals(version) && kitComplete(kit)) return;
        // An interrupted extraction or an APK update can leave files the new kit no longer supplies.
        clearTree(kit);
        try (ZipInputStream zip = new ZipInputStream(new BufferedInputStream(
                context.getAssets().open("device-kit.zip")))) {
            for (ZipEntry entry = zip.getNextEntry(); entry != null; entry = zip.getNextEntry()) {
                Path output = kit.resolve(entry.getName()).normalize();
                if (!output.startsWith(kit) || output.equals(marker) || output.equals(kit))
                    throw new IOException("Invalid path in the compiler kit");
                if (entry.isDirectory()) Files.createDirectories(output);
                else {
                    Files.createDirectories(output.getParent());
                    Files.copy(zip, output, StandardCopyOption.REPLACE_EXISTING);
                }
            }
        }
        if (!kitComplete(kit)) throw new IOException("The compiler kit is incomplete. Reinstall the app.");
        writeText(kit.resolve("compiler-id"), compilerId(context, kit));
        writeText(marker, version);
    }

    // What the compiled files depend on besides themselves: the compiler, and every header it may read,
    // by their contents (an app update that brings the same ones keeps the files).
    private static String compilerId(Context context, Path kit) throws IOException {
        List<String> parts = new ArrayList<>(List.of(ObjectCache.digest(tool(context, "qilin_clang").toPath())));
        for (String folder : List.of("include", "clang/include", "sysroot/usr/include")) {
            List<Path> headers;
            try (Stream<Path> found = Files.walk(kit.resolve(folder))) {
                headers = found.filter(Files::isRegularFile).sorted().collect(Collectors.toList());
            }
            for (Path header : headers) {
                parts.add(kit.relativize(header).toString());
                parts.add(ObjectCache.digest(header));
            }
        }
        return ObjectCache.key(parts);
    }

    // The bytes a folder holds (0 where there is none).
    private static long folderSize(Path folder) {
        if (!Files.isDirectory(folder)) return 0;
        try (Stream<Path> files = Files.walk(folder)) {
            return files.mapToLong(file -> file.toFile().isFile() ? file.toFile().length() : 0).sum();
        } catch (IOException | RuntimeException e) {
            return 0;
        }
    }

    interface Shortfall {
        String message(long size, long free);
    }

    // Room for `size` bytes, looked at before they are written. Android counts the space its cached data
    // holds (other apps', freed when asked) as taken: the free space alone refused a copy that fits once
    // that cache is cleared. What can be allocated is checked, then the system asked to free that much.
    static void makeRoom(Context context, File folder, long size, Shortfall shortfall) throws IOException {
        if (folder == null || size < 0) return;
        long usable = folder.getUsableSpace(), free = usable;
        StorageManager storage = context.getSystemService(StorageManager.class);
        UUID volume = null;
        if (storage != null) {
            try {
                volume = storage.getUuidForPath(folder);
                free = Math.max(free, storage.getAllocatableBytes(volume));
            } catch (IOException | RuntimeException e) {
                Log.w("QilinBuild", "Cannot ask what storage can be freed", e);
                volume = null;
            }
        }
        String message = shortfall.message(size, free);
        if (message != null) throw new IOException(message);
        long needed = size + Troubleshooting.SPARE;
        if (volume == null || usable >= needed) return;
        try {
            storage.allocateBytes(volume, needed);
        } catch (IOException | RuntimeException e) {  // (the copy or build says so itself if it runs out)
            Log.w("QilinBuild", "Cannot free the storage", e);
        }
    }

    static synchronized void appendLog(Context context, String text) throws IOException {
        Files.write(log(context).toPath(), text.getBytes(StandardCharsets.UTF_8),
            StandardOpenOption.CREATE, StandardOpenOption.APPEND);
    }

    static void run(Context context, Path directory, String stage, List<String> args)
            throws IOException, InterruptedException {
        appendLog(context, "\n" + stage + "\n");
        // Where this stage's output starts in the log: a failure quotes what the tool said (the disc
        // check's own reason: another game, another revision), not only its exit code.
        long outputStart = log(context).length();
        int code = start(context, directory, stage, args, null);
        if (code == 0) return;
        String text = Troubleshooting.stageFailure(stage, code, stageOutput(context, outputStart));
        throw code == Durable.KILLED ? new Durable.Killed(text) : new IOException(text);
    }

    // As run, for the long steps beside the compilers: one that Android ends for want of memory is started again (Durable).
    // `into`: the folder it writes its files to, or null.
    static void runAgain(Context context, Path directory, String stage, List<String> args, Path into)
            throws IOException, InterruptedException {
        Durable.again(stage, into, line -> appendLog(context, line), () -> run(context, directory, stage, args));
    }

    // One file compiled; false if Android ended the compiler for want of memory.
    private static boolean compileOne(Context context, Path stage, String name, List<String> command)
            throws IOException, InterruptedException {
        // Each compiler's words in a file of its own, then in the build log: several write at once.
        Path output = stage.resolve(name + ".txt");
        int code = start(context, stage, "Compiling " + name, command, output.toFile());
        byte[] said = Troubleshooting.readEnd(output, 64 * 1024);
        if (said.length > 0) appendLog(context, name + ": " + new String(said, StandardCharsets.UTF_8) + "\n");
        if (Troubleshooting.killed(code)) return false;
        if (code != 0) throw new IOException(Troubleshooting.stageFailure("Compiling " + name, code, Troubleshooting.failureDetail(said)));
        return true;
    }

    // The program's exit code, its output appended to the build log, or written to `output` if given.
    static int start(Context context, Path directory, String stage, List<String> args, File output)
            throws IOException, InterruptedException {
        // The self-test APK runs each program under its tracer (selftest-trace.c): a call the system
        // call filter refuses is named in the log.
        File tracer = tool(context, "qilin_trace");
        if (BuildConfig.DEBUG && tracer.exists()) {
            List<String> traced = new ArrayList<>(args);
            traced.add(0, tracer.getPath());
            args = traced;
        }
        ProcessBuilder process = new ProcessBuilder(args);
        process.directory(directory.toFile());
        process.environment().put("TMPDIR", directory.toString());
        // An app has no home folder; zig's compiler wants one, and its caches, somewhere it can write.
        String home = context.getFilesDir().getPath();
        process.environment().put("HOME", home);
        process.environment().put("ZIG_GLOBAL_CACHE_DIR", home + "/zig-cache");
        process.environment().put("ZIG_LOCAL_CACHE_DIR", home + "/zig-cache");
        process.redirectErrorStream(true);
        process.redirectOutput(output != null ? ProcessBuilder.Redirect.to(output) : ProcessBuilder.Redirect.appendTo(log(context)));
        Process child;
        try {
            child = process.start();
        } catch (IOException e) {
            throw new IOException(stage + " could not start: " + e.getMessage(), e);
        }
        try {
            return child.waitFor();
        } catch (InterruptedException e) {
            child.destroyForcibly();
            // Keep the job directory and lock until the native process has actually stopped.
            for (;;) {
                try {
                    child.waitFor();
                    break;
                } catch (InterruptedException repeated) {
                    e.addSuppressed(repeated);
                }
            }
            throw e;
        }
    }

    // What a failed stage wrote to the log from `start` (its last 64 KB at most), as one line.
    private static String stageOutput(Context context, long start) {
        try {
            Path file = log(context).toPath();
            long size = Files.size(file);
            return Troubleshooting.failureDetail(Troubleshooting.readEnd(file, Math.min(64 * 1024, Math.max(0, size - start))));
        } catch (IOException | RuntimeException e) {
            return "";
        }
    }

    static void checkDisc(Context context, File disc) throws IOException, InterruptedException {
        DeviceRecipe.checkDisc(context, work(context), disc);
    }

    interface LockedOperation {
        void run() throws IOException, InterruptedException;
    }

    private static void withBuildLock(Path root, LockedOperation operation) throws IOException, InterruptedException {
        try (FileChannel channel = FileChannel.open(root.resolve("build.lock"),
                StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             FileLock lock = channel.tryLock()) {
            if (lock == null) throw new IOException("A build or game import is already running.");
            operation.run();
        } catch (OverlappingFileLockException e) {
            throw new IOException("A build or game import is already running.", e);
        }
    }

    private static String imageSelection(Context context) throws IOException {
        try {
            String selection = readText(work(context).resolve("image-selection"));
            if (!selection.matches("[01]:[0-9a-f-]{36}")) throw new IOException("Invalid imported game selection.");
            return selection;
        } catch (NoSuchFileException e) {
            return "";  // An image installed before imports used two destinations.
        }
    }

    private static Path imagePath(File original, String selection) {
        Path primary = original.toPath();
        return selection.startsWith("1:") ? primary.resolveSibling(".qilin-alternate").resolve(primary.getFileName()) : primary;
    }

    static File importedImage(Context context, File original) {
        try {
            return imagePath(original, imageSelection(context)).toFile();
        } catch (IOException e) {
            Log.w("QilinImport", "Cannot read the imported game selection", e);
            return work(context).resolve("unavailable-image").toFile();
        }
    }

    interface ImportCopy {
        void copy(File temporary) throws IOException, InterruptedException;
    }

    static void importImage(Context context, File original, String stagingName, ImportCopy copy)
            throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            String selection = imageSelection(context);
            Path active = imagePath(original, selection);
            String nextSelection = (selection.startsWith("1:") ? "0:" : "1:") + UUID.randomUUID();
            Path next = imagePath(original, nextSelection);
            Path staged = next.resolveSibling(stagingName);
            Path receipt = root.resolve("image-selection.pending");
            Files.createDirectories(next.getParent());
            clearTree(staged);
            clearTree(next);

            boolean copied = false;
            try {
                copy.copy(staged.toFile());
                if (!Files.isDirectory(staged) && !presentFile(staged))
                    throw new IOException("The game copy is empty or missing.");
                Durable.force(staged);  // (the copy it replaces goes right after)
                Files.move(staged, next, StandardCopyOption.ATOMIC_MOVE);
                copied = true;
                writeText(receipt, nextSelection);
                Durable.force(receipt);
                Files.move(receipt, root.resolve("image-selection"), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (IOException | InterruptedException | RuntimeException error) {
                discardFailedImport(staged, error);
                discardFailedImport(receipt, error);
                if (copied) discardFailedImport(next, error);
                throw error;
            }
            try {
                clearTree(active);
            } catch (IOException e) {
                Log.w("QilinImport", "Cannot remove the previous game copy", e);
            }
        });
    }

    // What an import the app was closed in the middle of left behind: gigabytes, which only the next import
    // removed. `beside`: the disc image it was unpacking, if any.
    static boolean interruptedImport(Context context, File original, String stagingName, File beside) {
        return beside.exists() || imagePath(original, "0:").resolveSibling(stagingName).toFile().exists()
            || imagePath(original, "1:").resolveSibling(stagingName).toFile().exists();
    }
    static void clearInterruptedImports(Context context, File original, String stagingName, File beside) {
        try {
            withBuildLock(work(context), () -> {
                clearTree(imagePath(original, "0:").resolveSibling(stagingName));
                clearTree(imagePath(original, "1:").resolveSibling(stagingName));
                clearTree(beside.toPath());
            });
        } catch (IOException | InterruptedException | RuntimeException e) {
            Log.w("QilinImport", "An interrupted import's copy wasn't cleared now", e);
        }
    }

    // The disc's copy and what was built from it taken off the device (its saves are elsewhere, and stay).
    // The receipt goes first: whatever is left if this is cut short is never taken for a whole build.
    static void removeGame(Context context, File original) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            Files.deleteIfExists(root.resolve("complete"));
            Files.deleteIfExists(library(context).toPath());
            clearTree(root.resolve("objects"));
            clearTree(root.resolve("kit"));
            clearTree(imagePath(original, "0:"));
            clearTree(imagePath(original, "1:"));
            Files.deleteIfExists(root.resolve("image-selection"));
        });
    }

    private static void discardFailedImport(Path file, Exception failure) {
        try {
            clearTree(file);
        } catch (IOException error) {
            failure.addSuppressed(error);
        }
    }

    static void build(Context context, Consumer<String> progress) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            if (!ready(context)) buildLocked(context, root, progress);
        });
    }

    private static void clearTree(Path root) throws IOException {
        if (Files.notExists(root, LinkOption.NOFOLLOW_LINKS)) return;
        Files.walkFileTree(root, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Files.delete(file);
                return FileVisitResult.CONTINUE;
            }

            @Override public FileVisitResult postVisitDirectory(Path directory, IOException error) throws IOException {
                if (error != null) throw error;
                Files.delete(directory);
                return FileVisitResult.CONTINUE;
            }
        });
    }

    private static final class BuildJob implements AutoCloseable {
        private final Path stage;

        BuildJob(Path stage) throws IOException {
            clearTree(stage);
            this.stage = Files.createDirectory(stage);
        }

        @Override public void close() throws IOException {
            clearTree(stage);
        }
    }

    // How many compilers run at once: one per core, no more than fit in the memory Android can still
    // give before it starts closing apps (this one among them).
    private static int compilersAtOnce(Context context, int files) {
        ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        context.getSystemService(ActivityManager.class).getMemoryInfo(memory);
        long fit = (memory.availMem - memory.threshold) / (COMPILE_MEMORY_MB << 20);
        return (int) Math.max(1, Math.min(Math.min(fit, files), Math.min(MOST_COMPILERS, Runtime.getRuntime().availableProcessors())));
    }

    // The generated code compiled and linked with the runtime into libmain.so in the stage folder:
    // the same steps for the game and for the self-test (which keeps nothing: cache is null).
    private static Path compileAndLink(Context context, Path kit, Path stage, Path generated, ObjectCache cache, Consumer<String> progress)
            throws IOException, InterruptedException {
        List<Path> sources;
        try (Stream<Path> entries = Files.walk(generated)) {
            sources = entries.filter(file -> file.toString().endsWith(".cpp")).sorted()
                .collect(Collectors.toList());
        }
        if (sources.size() < 2) throw new IOException("The recompiler did not generate game code.");
        String clang = tool(context, "qilin_clang").getPath();
        Path include = kit.resolve("sysroot/usr/include");
        // Several at a time, the largest first, as many as the cores and the free memory allow (one
        // compiler's peak is COMPILE_MEMORY_MB).
        String[] objects = new String[sources.size()], keys = new String[sources.size()];
        List<Integer> order = new ArrayList<>();
        List<String> flags = new ArrayList<>(List.of("--target=" + PLATFORM,
            "-std=c++23", "-O2", "-DNDEBUG", "-fPIC", "-ffp-contract=off", "-w", "-nostdinc"));
        flags.addAll(DeviceRecipe.compilerFlags());
        List<String> common = new ArrayList<>(flags);
        if (cache != null) {
            common.add(readText(kit.resolve("compiler-id")));
            try (Stream<Path> entries = Files.walk(generated)) {
                for (Path header : entries.filter(file -> file.toString().endsWith(".hpp")).sorted().collect(Collectors.toList())) {
                    common.add(generated.relativize(header).toString());
                    common.add(ObjectCache.digest(header));
                }
            }
        }
        for (int i = 0; i < sources.size(); ++i) {
            if (cache != null) {
                List<String> parts = new ArrayList<>(common);
                parts.add(generated.relativize(sources.get(i)).toString());
                parts.add(ObjectCache.digest(sources.get(i)));
                keys[i] = ObjectCache.key(parts);
                Path kept = cache.find(keys[i]);
                if (kept != null) {
                    objects[i] = kept.toString();
                    continue;
                }
            }
            order.add(i);
        }
        final int kept = sources.size() - order.size();
        order.sort(java.util.Comparator.comparingLong((Integer i) -> -sources.get(i).toFile().length()));
        int jobs = compilersAtOnce(context, Math.max(1, order.size()));
        appendLog(context, "\nCompiling " + order.size() + " files, " + jobs + " at a time (" + kept + " kept from an earlier build)\n");
        progress.accept("Compiling " + kept + " of " + sources.size() + " files…");
        ExecutorService pool = Executors.newFixedThreadPool(jobs);
        try {
            // (Each says -1, or which file it was that Android ended the compiler of.)
            ExecutorCompletionService<Integer> compiles = new ExecutorCompletionService<>(pool);
            List<Integer> again = new ArrayList<>();
            List<List<String>> commands = new ArrayList<>(java.util.Collections.nCopies(sources.size(), null));
            for (int i : order) {
                String object = stage.resolve("chunk-" + i + ".o").toString();
                objects[i] = object;
                List<String> compile = new ArrayList<>(List.of(clang, "clang"));
                compile.addAll(flags);
                compile.addAll(List.of("-isystem", include.resolve("c++/v1").toString(),
                    "-isystem", kit.resolve("clang/include").toString(),
                    "-isystem", include.resolve(TRIPLE).toString(), "-isystem", include.toString(),
                    "-I", kit.resolve("include").toString()));
                compile.addAll(List.of("-c", sources.get(i).toString(), "-o", object));
                String name = sources.get(i).getFileName().toString();
                commands.set(i, compile);
                compiles.submit(() -> {
                    if (!compileOne(context, stage, name, compile)) return i;
                    if (cache != null) objects[i] = cache.keep(keys[i], new java.io.File(object).toPath()).toString();
                    return -1;
                });
            }
            int done = kept;
            for (int ended = 0; ended < order.size(); ++ended) {
                try {
                    int stopped = compiles.take().get();
                    if (stopped >= 0) {
                        again.add(stopped);
                        continue;
                    }
                } catch (ExecutionException e) {
                    if (e.getCause() instanceof IOException) throw (IOException) e.getCause();
                    throw new IOException("Compiling the game failed: " + e.getCause(), e);
                }
                progress.accept("Compiling " + ++done + " of " + sources.size() + " files…");
            }
            // Those whose compiler Android ended, beside the others, for want of memory: one at a time.
            for (int i : again) {
                String name = sources.get(i).getFileName().toString();
                appendLog(context, "\n" + name + ": its compiler was ended for want of memory; again on its own\n");
                if (!compileOne(context, stage, name, commands.get(i))) throw new IOException(Troubleshooting.stageFailure("Compiling " + name, 128 + 9, ""));
                if (cache != null) objects[i] = cache.keep(keys[i], new java.io.File(objects[i]).toPath()).toString();
                progress.accept("Compiling " + ++done + " of " + sources.size() + " files…");
            }
        } finally {
            // (After a failure: the compilers still running are ended, start's InterruptedException,
            // before the stage folder they write to is cleared.)
            pool.shutdownNow();
            pool.awaitTermination(60, TimeUnit.SECONDS);
        }
        progress.accept("Linking the game runtime…");
        Path abiLib = kit.resolve("sysroot/usr/lib").resolve(TRIPLE);
        Path apiLib = abiLib.resolve("33");
        Path output = stage.resolve("libmain.so");
        List<String> link = new ArrayList<>(List.of(clang, "ld.lld", "-m", X86_64 ? "elf_x86_64" : "aarch64linux",
            "-shared", "--no-undefined", "--eh-frame-hdr"));
        if (!X86_64) link.add("--fix-cortex-a53-843419");
        link.addAll(List.of("-z", "now", "-z", "relro", "-z", "max-page-size=16384", "-soname", "libmain.so",
            "-o", output.toString(), apiLib.resolve("crtbegin_so.o").toString()));
        link.addAll(List.of(objects));
        link.addAll(List.of("--whole-archive", kit.resolve("runtime.a").toString(),
            "--no-whole-archive", "-L" + apiLib, "-L" + abiLib,
            "-landroid", "-llog", "-lOpenSLES", "--start-group", "-l:libc++_static.a",
            "-l:libc++abi.a", "-l:libunwind.a", kit.resolve("builtins.a").toString(),
            "--end-group", "-ldl", "-lm", "-lc", apiLib.resolve("crtend_so.o").toString()));
        runAgain(context, stage, "Native linker", link, null);
        return output;
    }

    // The toolchain on this device, end to end, on a few instructions of a program that isn't the
    // game: the recompiler, the compiler and the linker, as a build runs them. CI runs it in an
    // emulator (a debug APK, LauncherActivity's qilin.selftest extra); no game data is needed.
    static void selfTest(Context context, Consumer<String> progress) throws IOException, InterruptedException {
        Path root = work(context);
        withBuildLock(root, () -> {
            writeText(log(context).toPath(), "Self-test\n");
            unpack(context, root.resolve("kit"));
            try (BuildJob job = new BuildJob(root.resolve("selftest"))) {
                // The compiler on its own first, from this app's process (Android's system call
                // filter applies to it, not to a debugging shell's).
                run(context, job.stage, "Self-test compiler version", List.of(tool(context, "qilin_clang").getPath(), "version"));
                Path generated = Files.createDirectory(job.stage.resolve("generated"));
                DeviceRecipe.selfTest(context, job.stage, generated);
                Path output = compileAndLink(context, root.resolve("kit"), job.stage, generated, null, progress);
                if (Files.size(output) == 0) throw new IOException("The self-test linked an empty library.");
            }
        });
    }

    private static void buildLocked(Context context, Path root, Consumer<String> progress)
            throws IOException, InterruptedException {
        Path kit = root.resolve("kit");
        Path done = root.resolve("complete");
        String input = inputId(context);
        writeText(log(context).toPath(), "Preparing the game on this device\n");
        File disc = DeviceRecipe.input(context);
        progress.accept("Checking your game image…");
        checkDisc(context, disc);
        // (Before the minutes a build takes, not after them; what is there already isn't needed again.)
        makeRoom(context, root.toFile(), Math.max(0, BUILD_BYTES - folderSize(kit) - folderSize(root.resolve("objects"))),
            Troubleshooting::buildShortfall);
        progress.accept("Preparing compiler files…");
        unpack(context, kit);
        try (BuildJob job = new BuildJob(root.resolve("job"))) {
            Path stage = job.stage;
            Path generated = Files.createDirectory(stage.resolve("generated"));
            progress.accept("Recompiling your game image…");
            DeviceRecipe.generate(context, disc, kit, stage, generated);
            // Kept outside the job's folder: a build stopped or cut short goes on from there, and an app
            // update compiles only what it changed.
            ObjectCache cache = new ObjectCache(root.resolve("objects"));
            Path output;
            try {
                output = compileAndLink(context, kit, stage, generated, cache, progress);
            } catch (IOException e) {
                // The compiler's files are unpacked again for the next try: some may be damaged (a phone that
                // went off just after they were written), and nothing else would ever replace them.
                Files.deleteIfExists(kit.resolve("apk-version"));
                throw e;
            }
            if (!input.equals(inputId(context))) throw new IOException("The game image changed during compilation.");
            if (Files.size(output) == 0 || !output.toFile().setReadOnly())
                throw new IOException("Could not make the game runtime read-only.");
            // On the storage before the receipt that vouches for it: a phone that went off just after the
            // build could keep the receipt and a cut library, "Ready" and never starting.
            Durable.force(output);
            Path receipt = stage.resolve("complete");
            writeText(receipt, Durable.receipt(input, output));
            Files.deleteIfExists(done);
            Files.move(output, library(context).toPath(), StandardCopyOption.REPLACE_EXISTING,
                StandardCopyOption.ATOMIC_MOVE);
            Files.move(receipt, done, StandardCopyOption.ATOMIC_MOVE);
            cache.trim();
        }
    }
}
