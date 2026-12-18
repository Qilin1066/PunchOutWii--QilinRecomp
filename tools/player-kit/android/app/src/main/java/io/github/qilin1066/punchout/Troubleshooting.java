package io.github.qilin1066.punchout;

import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;

// What the launcher tells the player when a step fails, and whether a copy fits. Plain Java, no
// Android classes: tools/tests/android/TroubleshootingTest.java runs it on a desktop JVM.
final class Troubleshooting {
    private Troubleshooting() {}

    // An error as the player reads it: its message, not "java.io.IOException: ...".
    static String errorText(Throwable error) {
        String text = error.getMessage();
        if (text != null && !text.trim().isEmpty()) {
            // Android's file errors read "write failed: ENOSPC (No space left on device)".
            if (text.contains("ENOSPC")) return "This phone ran out of storage space. Free some space, then try again.";
            return text.trim();
        }
        return error.getClass().getSimpleName();
    }

    // The last `limit` bytes of a file (all of it when shorter).
    static byte[] readEnd(Path file, long limit) throws IOException {
        try (RandomAccessFile in = new RandomAccessFile(file.toFile(), "r")) {
            long size = in.length(), from = Math.max(0, size - Math.max(0, limit));
            byte[] data = new byte[(int) (size - from)];
            in.seek(from);
            in.readFully(data);
            return data;
        }
    }

    // What a failed step said, as one line: the disc check's own reason (its JSON "message": another
    // game, another revision, a folder cut short), else its last line of output.
    static String failureDetail(byte[] output) {
        String text = new String(output, StandardCharsets.UTF_8);
        int key = text.lastIndexOf("\"message\": \"");
        if (key >= 0) {
            StringBuilder message = new StringBuilder();
            for (int i = key + 12; i < text.length(); ++i) {
                char c = text.charAt(i);
                if (c == '"') return clip(message.toString().trim());
                if (c == '\\' && i + 1 < text.length()) {
                    char e = text.charAt(++i);
                    if (e == 'u' && i + 4 < text.length()) {
                        try {
                            message.append((char) Integer.parseInt(text.substring(i + 1, i + 5), 16));
                            i += 4;
                            continue;
                        } catch (NumberFormatException ignored) {}
                    }
                    message.append(e == 'n' || e == 't' || e == 'r' ? ' ' : e);
                } else {
                    message.append(c);
                }
            }
        }
        String[] lines = text.split("\r?\n");
        for (int i = lines.length - 1; i >= 0; --i)
            if (!lines[i].trim().isEmpty()) return clip(lines[i].trim());
        return "";
    }
    private static String clip(String text) {
        return text.length() <= 400 ? text : text.substring(0, 397) + "...";
    }

    // A failed step: what it said (failed (2) alone told the player nothing; the reason was in the
    // build log), a compiler stopped by Android's low-memory killer named as such.
    static String stageFailure(String stage, int code, String detail) {
        String text;
        if (code == 137 || code == 9 || code == -9)
            text = stage + " was stopped by Android, most likely for lack of memory. Close other apps, then try again.";
        else if (code > 128 && code < 160)
            text = stage + " stopped on signal " + (code - 128) + ".";
        else
            text = stage + " failed (exit code " + code + ").";
        if (detail != null && !detail.isEmpty()) text += "\n\n" + detail;
        return text + "\n\nTap Save troubleshooting log for the whole log.";
    }

    // Room for a copy of `size` bytes with `free` bytes free, with 256 MB to spare (the game's own
    // files, the build): null when it fits (or a size isn't known), else what to tell the player.
    static final long SPARE = 256L * 1024 * 1024;
    static String spaceShortfall(long size, long free) {
        if (size < 0 || free < 0 || size + SPARE <= free) return null;
        return "Copying this disc needs about " + megabytes(size + SPARE) + " MB of free storage; this phone has "
            + megabytes(free) + " MB free. Free some space, then choose the folder again.";
    }
    static long megabytes(long bytes) { return (bytes + 1024 * 1024 - 1) / (1024 * 1024); }
    // The copy's progress: "N of M MB" when the whole is known.
    static String copyProgress(long copied, long size) {
        return "Preparing your game… " + (copied >> 20) + (size > 0 ? " of " + megabytes(size) : "") + " MB copied";
    }
}
