"""Compile, link and package a standalone mod with only the exported API."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

project = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('archive', type=Path)
parser.add_argument('--registry', action='store_true',
                    help='Restore the published version without installing the local QPKG')
args = parser.parse_args()
archive = args.archive.resolve()
with zipfile.ZipFile(archive) as package:
    metadata = json.loads(package.read('qpm2.qpkg.json'))['config']
    assert metadata == json.loads((project / 'qpm2.shared.json').read_text())['config']
    assert metadata['version'] == json.loads((project / 'qpm2.json').read_text())['version']
    assert package.read('shared/Overrides.hpp') == (project / 'shared/Overrides.hpp').read_bytes()
    assert package.read('shared/Passthrough.hpp') == (project / 'shared/Passthrough.hpp').read_bytes()
    binary = package.read('bin/libgraphicstweaks.so')
    assert binary == (project / 'build/libgraphicstweaks.so').read_bytes()

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    def write(name, data):
        (root / name).write_text(json.dumps(data, indent=2) + '\n')

    def run(*args):
        subprocess.run(args, cwd=root, check=True)

    # Never install the candidate in the developer's normal package cache.
    write('qpm.settings.json', {'cache': (root / 'packages').as_posix(), 'symlink': True})
    version = metadata['version']
    constraint = ('=' if args.registry else '^') + version
    write('qpm2.json', {
        'configVersion': '2.0.0', 'id': 'gt-consumer', 'version': '0.1.0',
        'dependenciesDirectory': 'extern', 'sharedDirectory': 'shared', 'additionalData': {},
        'workspace': {'toolchainOut': 'toolchain.json', 'cmake': True,
                      'outBinaries': ['build/libgt-consumer.so']},
        'dependencies': {'graphicstweaks': {'versionRange': constraint, 'qmod': 'required'}},
        'qmod': {'id': 'gt-consumer', 'template': 'mod.template.json',
                 'output': 'consumer.qmod', 'searchDirs': ['./build', './extern/libs']},
    })
    write('mod.template.json', {
        '_QPVersion': '1.1.0', 'name': 'GT consumer', 'id': 'gt-consumer',
        'author': 'Test', 'version': '0.1.0', 'packageId': 'com.beatgames.beatsaber',
        'packageVersion': '1.47.0_38915', 'modloader': 'Scotland2', 'dependencies': [],
        'modFiles': [], 'lateModFiles': ['libgt-consumer.so'], 'libraryFiles': [],
    })
    if not args.registry:
        run('qpm2', 'install', '--path', str(archive))
    run('qpm2', 'restore')
    assert (root / 'extern/libs/libgraphicstweaks.so').read_bytes() == binary
    assert (root / 'extern/includes/graphicstweaks/Overrides.hpp').read_bytes() == (project / 'shared/Overrides.hpp').read_bytes()
    lock = json.loads((root / 'qpm2.shared.json').read_text())
    assert lock['restoredDependencies']['graphicstweaks']['restoredVersion'] == version
    shutil.copy(project / 'cmake/qpm-toolchain.cmake', root)
    (root / 'CMakeLists.txt').write_text("""
cmake_minimum_required(VERSION 3.25)
set(ANDROID_ABI arm64-v8a)
set(ANDROID_PLATFORM 29)
set(ANDROID_STL c++_static)
project(gt-consumer)
include(qpm-toolchain.cmake)
add_library(gt-consumer SHARED consumer.cpp)
target_link_options(gt-consumer PRIVATE -Wl,--no-undefined)
qpm_apply_toolchain(gt-consumer)
""")
    (root / 'consumer.cpp').write_text("""
#include <graphicstweaks/Overrides.hpp>
#include <graphicstweaks/Passthrough.hpp>
using namespace GraphicsTweaks::API;
extern "C" __attribute__((visibility("default"))) bool test_api() {
    GraphicsTweaks::Passthrough::GraphicsTweaks_OnSeeThroughPassthroughChanged(0);
    Snapshot state{};
    Handle layer = 0;
    Override patch[] = {{Field::GameResolution, 0.9}, {Field::Mirror, 1}};
    if (GT_GetStateV1(&state) != Status::Ok) return false;
    if (GT_SetOverridesV1(&layer, patch, 2) != Status::Ok) return false;
    return GT_ClearOverridesV1(layer) == Status::Ok;
}
""")
    ndk_file = project / 'ndkpath.txt'
    ndk = Path(ndk_file.read_text().strip() if ndk_file.exists() else
               os.environ.get('ANDROID_NDK_HOME') or os.environ['ANDROID_NDK_LATEST_HOME'])
    run('cmake', '-G', 'Ninja', '-S', '.', '-B', 'build',
        '-DCMAKE_TOOLCHAIN_FILE=' + (ndk / 'build/cmake/android.toolchain.cmake').as_posix())
    run('cmake', '--build', 'build')
    readelf = next((ndk / 'toolchains/llvm/prebuilt').glob('*/bin/llvm-readelf*'))
    deps = subprocess.check_output([readelf, '-d', root / 'build/libgt-consumer.so'], text=True)
    assert 'Shared library: [libgraphicstweaks.so]' in deps
    run('qpm2', 'qmod', 'zip', '--skip_build', '--offline')
    with zipfile.ZipFile(root / 'consumer.qmod') as package:
        assert 'libgraphicstweaks.so' not in package.namelist()
        info = json.loads(package.read('mod.json'))
        dep, = [d for d in info['dependencies'] if d['id'] == 'graphicstweaks']
        assert dep['required'] and dep['version'] == constraint
        url = f'https://github.com/FrozenAlex/GraphicsTweaks/releases/download/v{version}/GraphicsTweaks.qmod'
        assert dep['downloadIfMissing'] == url
        print('Consumer verified', dep)
