#!/usr/bin/env python3
"""Audit the downloadable kit and the cross-linked Android library."""
import argparse
from pathlib import Path, PurePosixPath
import re
import subprocess
import xml.etree.ElementTree as ET
import zipfile

JAVA = "io/github/qilin1066/punchout"
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('kit', type=Path)
p.add_argument('--library', type=Path, required=True, help="libpunchout_android_link_check.so")
p.add_argument('--readelf', type=Path, required=True)
a = p.parse_args()
with zipfile.ZipFile(a.kit) as z:
    names = z.namelist()
    tops = {PurePosixPath(n).parts[0] for n in names}
    assert len(tops) == 1, tops
    top = tops.pop() + '/'
    for n in ['lib/libpunchout_android_kit.a', 'include/qilin/rt/system.hpp', 'game.txt', 'plan.tsv', 'plans/R7PP01.tsv',
              'app/src/main/java/org/libsdl/app/SDLActivity.java', f'app/src/main/java/{JAVA}/GameActivity.java',
              'gradlew', 'gradlew.bat', 'gradle/wrapper/gradle-wrapper.jar', 'build-apk.py', 'VERSION',
              'README.txt', 'android_setup.py', 'dependencies.json', 'LICENSE.txt']:
        assert len(z.read(top + n)) > 0, n
    for n in names:
        path = PurePosixPath(n)
        assert '..' not in path.parts and not path.is_absolute(), n
        assert path.suffix.lower() not in ('.dol', '.rel', '.iso', '.wbfs', '.rvz', '.apk'), n
        assert 'generated' not in path.parts and not path.name.startswith('lifted_'), n
    # The game's step lifts with the build's own plan, from this kit's plans.
    text = z.read(top + 'game.txt').decode()
    assert re.search(r'^step\.1=\{qilin\} lift .*--plans \{kit\}/plans ', text, re.M), text
    ns = '{http://schemas.android.com/apk/res/android}'
    manifest = ET.fromstring(z.read(top + 'app/src/main/AndroidManifest.xml'))
    vulkan = next(x for x in manifest.findall('uses-feature') if x.get(ns+'name') == 'android.hardware.vulkan.version')
    assert int(vulkan.get(ns+'version'), 0) == (1 << 22) | (3 << 12)
    assert vulkan.get(ns+'required') == 'true'
    gradle = z.read(top + 'app/build.gradle').decode()
    assert "getOrElse('arm64-v8a') }" in gradle and 'minSdk 33' in gradle  # arm64-v8a unless -PqilinAbi says
prefix = 'Java_' + JAVA.replace('/', '_') + '_GameActivity_'
symbols = subprocess.check_output([a.readelf, '--dyn-syms', '--wide', a.library], text=True)
for name in ['JNI_OnLoad', 'SDL_main'] + [prefix + n for n in ('nativeTouch', 'nativeConfigure', 'nativeResumed',
                                                                'nativeUiState', 'nativeSettings', 'nativeSurface')]:
    assert re.search(r'\bGLOBAL\s+DEFAULT\s+(?!UND)\S+\s+' + name + r'\b', symbols), name
headers = subprocess.check_output([a.readelf, '--program-headers', '--wide', a.library], text=True)
for line in headers.splitlines():
    if line.lstrip().startswith('LOAD '):
        assert int(line.split()[-1], 16) >= 16384, line
print('Android kit: manifest, ARM64/API floor, plan, JNI exports, 16 KB ELF alignment and no game payload: passed')
