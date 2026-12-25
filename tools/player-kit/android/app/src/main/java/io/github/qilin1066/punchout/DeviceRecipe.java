package io.github.qilin1066.punchout;

import android.content.Context;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;

final class DeviceRecipe {
    private DeviceRecipe() {}

    static File input(Context context) { return LauncherActivity.gameFolder(context); }
    static File identityFile(Context context) { return new File(input(context), "sys/main.dol"); }
    static List<String> compilerFlags() { return List.of(); }

    static void checkDisc(Context context, Path work, File disc) throws IOException, InterruptedException {
        DeviceBuild.run(context, work, "Disc check", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "identify", disc.getPath(), "--json", "--build", "Punch-Out!! (Europe, Australia)"));
    }

    static void generate(Context context, File disc, Path kit, Path stage, Path output)
            throws IOException, InterruptedException {
        DeviceBuild.runAgain(context, stage, "Game recompiler", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "lift", new File(disc, "sys/main.dol").getPath(), "-o", output.toString(), "--plans",
            kit.resolve("plans").toString(), "--files", "96"), output);
    }

    // DeviceBuild.selfTest's game: a main.dol of one function (li r3,0; blr), recompiled as a
    // build recompiles the game, into output.
    static void selfTest(Context context, Path stage, Path output) throws IOException, InterruptedException {
        ByteBuffer dol = ByteBuffer.allocate(0x120);  // big-endian, as the Wii's
        dol.putInt(0x00, 0x100);         // text section 0: its place in the file,
        dol.putInt(0x48, 0x80004000);    // its address
        dol.putInt(0x90, 0x20);          // and size
        dol.putInt(0xE0, 0x80004000);    // the entry point
        dol.putInt(0x100, 0x38600000);   // li r3,0
        dol.putInt(0x104, 0x4E800020);   // blr
        for (int at = 0x108; at < 0x120; at += 4) dol.putInt(at, 0x60000000);  // nop
        Path program = stage.resolve("main.dol");
        Files.write(program, dol.array());
        DeviceBuild.run(context, stage, "Self-test recompiler", List.of(DeviceBuild.tool(context, "qilin_lift").getPath(),
            "lift", program.toString(), "-o", output.toString(), "--files", "2"));
    }
}
