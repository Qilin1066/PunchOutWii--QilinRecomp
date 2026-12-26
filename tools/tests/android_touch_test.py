#!/usr/bin/env python3
"""Run the actual Android overlay's pointer model, and the launcher's messages, on a desktop JVM."""
import argparse
from pathlib import Path
import subprocess
import tempfile

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--javac', default='javac')
p.add_argument('--java', default='java')
a=p.parse_args()
root=Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run([a.javac,'-encoding','UTF-8','-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/TouchLayout.java'),
                    str(root/'tools/tests/android/TouchLayoutTest.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/Troubleshooting.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/LostSource.java'),
                    str(root/'tools/tests/android/TroubleshootingTest.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/SaveArchive.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/WholeZip.java'),
                    str(root/'tools/tests/android/SaveArchiveTest.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/ObjectCache.java'),
                    str(root/'tools/tests/android/ObjectCacheTest.java')],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.punchout.TouchLayoutTest'],check=True)
    # The launcher's failure messages and free-space check (Troubleshooting.java).
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.punchout.TroubleshootingTest'],check=True)
    # The compiled files a build keeps for the next one (ObjectCache.java).
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.punchout.ObjectCacheTest'],check=True)
    # What a kept file is known by: never taken for other flags, another compiler, header or source (ObjectKeys).
    subprocess.run([a.javac,'-encoding','UTF-8','-cp',tmp,'-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/ObjectKeys.java'),
                    str(root/'tools/tests/android/ObjectKeysTest.java')],check=True)
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.punchout.ObjectKeysTest'],check=True)
    # The saves zip: exported, imported over other saves, undone, and foreign or unsafe zips refused (SaveArchive.java).
    subprocess.run([a.java,'-cp',tmp,'io.github.qilin1066.punchout.SaveArchiveTest'],check=True)
    # What a power cut or a program Android ends would spoil (Durable, WorkNote).
    subprocess.run([a.javac,'-encoding','UTF-8','-d',tmp,
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/Durable.java'),
                    str(root/'tools/player-kit/android/app/src/main/java/io/github/qilin1066/punchout/WorkNote.java'),
                    str(root/'tools/tests/android/DurableTest.java')],check=True)
    subprocess.run([a.java,'-Dqilin.pause=1','-cp',tmp,'io.github.qilin1066.punchout.DurableTest'],check=True)
