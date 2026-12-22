#!/usr/bin/env python3
"""Build the Split/Second: Revised Lua overlay mod zip.

    python3 build.py

Regenerates the bitmap assets with make_assets.py and packages
Scripts/main.lua + Assets/{font,hud,mapring}.dds into
build/revised/splitsecpclive-overlay-revised.zip.
Customize the output path with the first argument (a zip path or directory).
"""
import os
import shutil
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BUILD = os.path.join(ROOT, 'build', 'revised')
STAGE = os.path.join(BUILD, 'stage')
ASSETS = ('font.dds', 'hud.dds', 'mapring.dds')


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        BUILD, 'splitsecpclive-overlay-revised.zip')
    os.makedirs(BUILD, exist_ok=True)
    subprocess.run([sys.executable, os.path.join(HERE, 'make_assets.py'), BUILD],
                   check=True)
    if os.path.isdir(STAGE):
        shutil.rmtree(STAGE)
    os.makedirs(os.path.join(STAGE, 'Scripts'))
    os.makedirs(os.path.join(STAGE, 'Assets'))
    shutil.copyfile(os.path.join(HERE, 'main.lua'),
                    os.path.join(STAGE, 'Scripts', 'main.lua'))
    for name in ASSETS:
        shutil.copyfile(os.path.join(BUILD, name),
                        os.path.join(STAGE, 'Assets', name))
    if os.path.isdir(out):
        out = os.path.join(out, 'splitsecpclive-overlay-revised.zip')
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        z.write(os.path.join(STAGE, 'Scripts', 'main.lua'), 'Scripts/main.lua')
        for name in ASSETS:
            z.write(os.path.join(STAGE, 'Assets', name), 'Assets/' + name)
    print('wrote %s (%d bytes)' % (out, os.path.getsize(out)))


if __name__ == '__main__':
    main()
