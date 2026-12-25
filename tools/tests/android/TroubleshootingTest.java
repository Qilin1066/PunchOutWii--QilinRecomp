package io.github.qilin1066.punchout;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

// Troubleshooting's messages, on a desktop JVM (android_touch_test.py runs it).
public final class TroubleshootingTest {
    private static int failures;
    private static void check(boolean ok, String what) {
        System.out.println((ok ? "ok " : "FAIL ") + what);
        if (!ok) ++failures;
    }
    public static void main(String[] args) throws Exception {
        String identify = "\nDisc check\n{\"code\": 2, \"title\": \"\", \"plan\": \"\", \"message\": \"This is Punch-Out!! (USA, R7PE01): "
            + "this build is the European disc\\u2019s.\\nChoose it.\"}\n";
        String detail = Troubleshooting.failureDetail(identify.getBytes(StandardCharsets.UTF_8));
        check(detail.equals("This is Punch-Out!! (USA, R7PE01): this build is the European disc\u2019s. Choose it."),
              "the disc check's own reason is quoted: " + detail);
        check(Troubleshooting.failureDetail("compiling\nerror: out of memory\n\n".getBytes(StandardCharsets.UTF_8)).equals("error: out of memory"),
              "else the step's last line");
        String failure = Troubleshooting.stageFailure("Disc check", 2, detail);
        check(failure.startsWith("Disc check failed (exit code 2).\n\nThis is Punch-Out!!"), "the failure says why: " + failure);
        check(Troubleshooting.stageFailure("Game compiler", 137, "").contains("lack of memory"), "a compiler killed for memory is named");
        check(Troubleshooting.spaceShortfall(4L << 30, 8L << 30) == null, "a copy that fits");
        String short_ = Troubleshooting.spaceShortfall(4L << 30, 1L << 30);
        check(short_ != null && short_.contains("4352 MB") && short_.contains("1024 MB free"), "one that doesn't: " + short_);
        check(Troubleshooting.spaceShortfall(-1, 0) == null, "an unknown size isn't refused");
        check(Troubleshooting.errorText(new java.io.IOException("write failed: ENOSPC (No space left on device)")).contains("ran out of storage"),
              "a full phone named as such");
        // A build or a disc image short of room, and why an image can't be used.
        check(Troubleshooting.buildShortfall(1L << 30, 2L << 30) == null && Troubleshooting.buildShortfall(0, 0) == null
              && Troubleshooting.buildShortfall(1L << 30, 1L << 30).contains("build again"), "a build's room");
        check(Troubleshooting.imageShortfall(-1, 5) == null && Troubleshooting.imageShortfall(1L << 30, 0).contains("choose the image again"), "an image's room");
        check(Troubleshooting.unpackFailure(4, "disc-image.rvz is a Wii disc as an ISO image\n").contains("to .rvz in Dolphin"), "an encrypted image");
        check(Troubleshooting.unpackFailure(2, "\nthe image is cut short\n").equals("the image is cut short"), "another reason, in its own words");
        check(Troubleshooting.unpackFailure(137, "").contains("lack of memory"), "an unpacker killed for memory");
        byte[] iso = new byte[0x20];
        iso[0x18] = 0x5D; iso[0x19] = 0x1C; iso[0x1A] = (byte) 0x9E; iso[0x1B] = (byte) 0xA3;
        check(Troubleshooting.imageRefusal(new byte[] {'R', 'V', 'Z', 1, 0}) == null && Troubleshooting.imageRefusal(new byte[] {'W', 'I', 'A', 1}) == null, "an .rvz or .wia is taken");
        check(Troubleshooting.imageRefusal(iso).contains("encrypted") && Troubleshooting.imageRefusal(new byte[] {'W', 'B', 'F', 'S'}).contains("encrypted"), "an .iso or .wbfs told by its first bytes");
        check(Troubleshooting.imageRefusal(new byte[] {'P', 'K', 3, 4}).contains("isn't a disc image") && Troubleshooting.imageRefusal(new byte[0]) != null, "and any other file");
        Path log = Files.createTempFile("punchout-log", ".txt");
        try {
            Files.write(log, "0123456789".getBytes(StandardCharsets.UTF_8));
            check(new String(Troubleshooting.readEnd(log, 4), StandardCharsets.UTF_8).equals("6789"), "a log's end read");
            check(new String(Troubleshooting.readStart(log, 4), StandardCharsets.UTF_8).equals("0123") && Troubleshooting.readStart(log, 99).length == 10, "a file's start read");
            check(Troubleshooting.readEnd(log, 100).length == 10, "a short log read whole");
        } finally {
            Files.deleteIfExists(log);
        }
        if (failures != 0) System.exit(1);
    }
}
