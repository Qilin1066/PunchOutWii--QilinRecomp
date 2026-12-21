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
        Path log = Files.createTempFile("punchout-log", ".txt");
        try {
            Files.write(log, "0123456789".getBytes(StandardCharsets.UTF_8));
            check(new String(Troubleshooting.readEnd(log, 4), StandardCharsets.UTF_8).equals("6789"), "a log's end read");
            check(Troubleshooting.readEnd(log, 100).length == 10, "a short log read whole");
        } finally {
            Files.deleteIfExists(log);
        }
        if (failures != 0) System.exit(1);
    }
}
