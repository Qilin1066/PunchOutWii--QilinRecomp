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
        if (LostSource.is(error)) return LostSource.TEXT;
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

    // The first `limit` bytes of a file (all of it when shorter).
    static byte[] readStart(Path file, int limit) throws IOException {
        try (RandomAccessFile in = new RandomAccessFile(file.toFile(), "r")) {
            byte[] data = new byte[(int) Math.min(limit, in.length())];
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
        if (killed(code))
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
    // The same for a build, which needs `size` bytes more at its peak.
    static String buildShortfall(long size, long free) {
        if (size <= 0 || free < 0 || size + SPARE <= free) return null;
        return "Building the game needs about " + megabytes(size + SPARE) + " MB of free storage; this phone has "
            + (free >> 20) + " MB free. Free some space, then build again.";
    }
    // And for a disc image's copy with the disc unpacked from it, `size` bytes together.
    static String imageShortfall(long size, long free) {
        if (size < 0 || free < 0 || size + SPARE <= free) return null;
        return "The disc image's copy and its unpacked disc need about " + megabytes(size + SPARE) + " MB of free storage; this phone has "
            + (free >> 20) + " MB free. Free some space, then choose the image again.";
    }

    private static final String ENCRYPTED = "This disc image keeps the game encrypted (an .iso, .wbfs, .gcz or .ciso), which this app can't read. "
        + "Convert it to .rvz in Dolphin on a computer (right-click the game, Convert File) and choose that.";
    // Why a file can't be the disc image to unpack, by its first bytes, or null: an .rvz or .wia starts
    // with its name, and so do the encrypted kinds (an .iso with the disc's own header).
    static String imageRefusal(byte[] start) {
        if (starts(start, 0, 'R', 'V', 'Z', 1) || starts(start, 0, 'W', 'I', 'A', 1)) return null;
        if (starts(start, 0, 'W', 'B', 'F', 'S') || starts(start, 0, 'C', 'I', 'S', 'O') || starts(start, 0, 0x01, 0xC0, 0x0B, 0xB1)
            || starts(start, 0x18, 0x5D, 0x1C, 0x9E, 0xA3)) return ENCRYPTED;
        return "This file isn't a disc image this app can read. Choose an .rvz or .wia image of your disc.";
    }
    private static boolean starts(byte[] data, int at, int... bytes) {
        if (data.length < at + bytes.length) return false;
        for (int i = 0; i < bytes.length; ++i)
            if ((data[at + i] & 0xFF) != bytes[i]) return false;
        return true;
    }

    // Why `qilin extract` stopped, for the player: its last line said why; exit 4 is an image whose
    // game is encrypted, which this project never decrypts.
    static String unpackFailure(int code, String output) {
        String reason = failureDetail(output.getBytes(StandardCharsets.UTF_8));
        if (code == 4) return ENCRYPTED;
        if (killed(code)) return stageFailure("Unpacking the disc image", code, "");
        return reason.isEmpty() ? "The disc image couldn't be unpacked (" + code + "). See the troubleshooting log." : reason;
    }
    // Whether a program's exit code is Android ending it (SIGKILL): memory ran short.
    static boolean killed(int code) { return code == 137 || code == 9 || code == -9; }

    static long megabytes(long bytes) { return (bytes + 1024 * 1024 - 1) / (1024 * 1024); }
    // The copy's progress: "N of M MB" when the whole is known.
    static String copyProgress(long copied, long size) {
        return "Preparing your game… " + (copied >> 20) + (size > 0 ? " of " + megabytes(size) : "") + " MB copied";
    }
}
