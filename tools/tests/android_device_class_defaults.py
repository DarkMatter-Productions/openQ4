#!/usr/bin/env python3
"""Verify AND-04.5 device-class default text scale (phone, tablet, handheld):
text size starts from the device class once on a fresh profile and never
overwrites a saved preference. Runs both a pure C++ unit test against
src/ui/retained/InterfaceVariant.h and (when --client is present) live
fresh + saved profile launches on all three device classes."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]

CPP = r'''
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "src/ui/retained/InterfaceVariant.h"

static int checks = 0;
static void Check(bool cond, const char* msg) {
    ++checks;
    if (!cond) { std::fprintf(stderr, "FAIL: %s\n", msg); std::exit(1); }
}
static bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

int main() {
    using namespace openq4::ui;
    InterfaceSignals phone;
    phone.mobileBuild = true;
    phone.smallestWidthDp = 384.0f;
    Check(ResolveInterfaceDeviceClass(phone) == InterfaceDeviceClass::Phone, "phone class");
    Check(Near(DefaultTextScaleForDeviceClass(ResolveInterfaceDeviceClass(phone)), 1.5f), "phone default text scale 1.5");

    InterfaceSignals tabletByWidth;
    tabletByWidth.mobileBuild = true;
    tabletByWidth.smallestWidthDp = 600.0f;
    Check(ResolveInterfaceDeviceClass(tabletByWidth) == InterfaceDeviceClass::Tablet, "tablet class at 600dp");
    Check(Near(DefaultTextScaleForDeviceClass(ResolveInterfaceDeviceClass(tabletByWidth)), 1.25f), "tablet default text scale 1.25");

    InterfaceSignals tabletBySdl;
    tabletBySdl.mobileBuild = true;
    tabletBySdl.sdlTablet = true;
    tabletBySdl.smallestWidthDp = 412.0f;
    Check(ResolveInterfaceDeviceClass(tabletBySdl) == InterfaceDeviceClass::Tablet, "tablet class via SDL_IsTablet");
    Check(Near(DefaultTextScaleForDeviceClass(ResolveInterfaceDeviceClass(tabletBySdl)), 1.25f), "SDL tablet default text scale 1.25");

    InterfaceSignals handheld;
    handheld.steamDeck = true;
    Check(ResolveInterfaceDeviceClass(handheld) == InterfaceDeviceClass::Handheld, "handheld class");
    Check(Near(DefaultTextScaleForDeviceClass(ResolveInterfaceDeviceClass(handheld)), 1.25f), "handheld default text scale 1.25");

    InterfaceSignals desk;
    Check(ResolveInterfaceDeviceClass(desk) == InterfaceDeviceClass::Desk, "desk class");
    Check(Near(DefaultTextScaleForDeviceClass(ResolveInterfaceDeviceClass(desk)), 1.0f), "desk default text scale 1.0");

    std::printf("PASS: DeviceClassDefaults unit checks (%d checks passed)\n", checks);
    return 0;
}
'''


def run_unit(cxx: str) -> None:
    (ROOT / '.tmp').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='android-device-defaults-unit-', dir=ROOT / '.tmp') as tmp:
        scratch = Path(tmp)
        src = scratch / 'unit.cpp'
        exe = scratch / ('unit.exe' if os.name == 'nt' else 'unit')
        src.write_text(CPP, encoding='utf-8')
        if Path(cxx).stem.lower() == 'cl':
            cmd = [cxx, '/nologo', '/std:c++20', '/EHsc', '/W4', f'/I{ROOT}', str(src), f'/Fe:{exe}']
        else:
            cmd = [cxx, '-std=c++20', '-O1', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT), str(src), '-o', str(exe)]
        subprocess.run(cmd, cwd=scratch, check=True)
        subprocess.run([str(exe)], cwd=scratch, check=True)


def run_live_case(client: Path, save_root: Path, device_class: str, saved_value: str | None) -> float:
    base = save_root / 'baseoq4'
    base.mkdir(parents=True, exist_ok=True)
    if saved_value is not None:
        (base / 'openQ4Config.cfg').write_text(f'seta ui_retainedTextScale "{saved_value}"\n', encoding='utf-8')
    # Query the cvar after startup configs and print an unambiguous marker.
    (base / 'probe_defaults.cfg').write_text(
        'echo AND04_BEGIN\nui_retainedTextScale\necho AND04_END\nquit\n',
        encoding='utf-8',
    )
    cmd = [
        str(client),
        '+set', 'win_allowMultipleInstances', '1',
        '+set', 'r_hiddenWindow', '1',
        '+set', 's_noSound', '1',
        '+set', 'r_renderApi', 'gl',
        '+set', 'ui_retained', '1',
        '+set', 'fs_savepath', str(save_root),
        '+set', 'logFile', '2',
        '+set', 'logFileName', 'logs/openq4.log',
        '+set', 'ui_interfaceTestDevices', device_class,
        '+exec', 'probe_defaults.cfg',
    ]
    subprocess.run(cmd, cwd=client.parent, check=True, timeout=90,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    log_path = base / 'logs' / 'openq4.log'
    text = log_path.read_text(encoding='utf-8', errors='replace')
    m = re.search(r'"ui_retainedTextScale"\s+is:\s*"([0-9.]+)"', text)
    if not m:
        raise AssertionError(f'ui_retainedTextScale not logged for {device_class} (saved={saved_value}); log tail:\n{text[-1200:]}')
    return float(m.group(1))


def run_live(client: Path) -> None:
    expected_fresh = {'phone': 1.5, 'tablet': 1.25, 'handheld': 1.25}
    (ROOT / '.tmp').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='android-device-defaults-live-', dir=ROOT / '.tmp') as tmp:
        scratch = Path(tmp)
        for cls, expected in expected_fresh.items():
            fresh = run_live_case(client, scratch / f'fresh-{cls}', cls, None)
            assert abs(fresh - expected) < 1e-3, f'fresh {cls}: expected {expected}, got {fresh}'
            for saved in ('1.0', '1.8'):
                got = run_live_case(client, scratch / f'saved-{cls}-{saved}', cls, saved)
                assert abs(got - float(saved)) < 1e-3, f'saved {cls} ({saved}): expected {saved}, got {got}'
            print(f'PASS live AND-04.5 {cls}: fresh={fresh:.2f}, saved 1.0->1.00, saved 1.8->1.80')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cxx', default=os.environ.get('CXX') or shutil.which('clang++') or shutil.which('g++') or shutil.which('cl'))
    parser.add_argument('--client', type=Path, default=ROOT / '.install/openQ4-client_x64.exe')
    parser.add_argument('--skip-live', action='store_true')
    args = parser.parse_args()
    if not args.cxx:
        parser.error('a C++ compiler is required')
    run_unit(args.cxx)
    if not args.skip_live and args.client.is_file():
        run_live(args.client)


if __name__ == '__main__':
    main()
