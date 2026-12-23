#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Stage an independent HAP that tests executable memory in an app process."""

import argparse
import json
from pathlib import Path
import shutil


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", type=Path, help="new staging directory")
    parser.add_argument("--bundle", default="app.hackeris.winetongjitprobe")
    args = parser.parse_args()
    stage = args.stage.resolve()
    app = Path(__file__).resolve().parents[1]
    stage.mkdir()
    for file in ("build-profile.json5", "hvigorfile.ts", "oh-package.json5"):
        shutil.copyfile(app / file, stage / file)
    shutil.copytree(app / "AppScope", stage / "AppScope")
    shutil.copytree(app / "hvigor", stage / "hvigor")
    shutil.copytree(app / "entry/src", stage / "entry/src", ignore=shutil.ignore_patterns("cpp", "rawfile"))
    for file in ("entry/build-profile.json5", "entry/hvigorfile.ts"):
        shutil.copyfile(app / file, stage / file)

    app_profile = stage / "AppScope/app.json5"
    config = json.loads(app_profile.read_text(encoding="utf-8"))
    config["app"]["bundleName"] = args.bundle
    app_profile.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")

    module_profile = stage / "entry/src/main/module.json5"
    config = json.loads(module_profile.read_text(encoding="utf-8"))
    config["module"]["deviceTypes"] = ["tablet", "2in1"]
    config["module"]["requestPermissions"] = [{"name": "ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY"}]
    module_profile.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")

    entry_manifest = {
        "name": "entry",
        "version": "1.0.0",
        "dependencies": {"libjit_probe.so": "file:./src/main/cpp/types/libjit_probe"},
    }
    (stage / "entry/oh-package.json5").write_text(json.dumps(entry_manifest, indent=2) + "\n", encoding="utf-8")

    cpp = stage / "entry/src/main/cpp"
    types = cpp / "types/libjit_probe"
    types.mkdir(parents=True)
    shutil.copyfile(app / "tests/jit-memory-probe.c", cpp / "jit-memory-probe.c")
    optimization = "ohos-native-optimization.cmake"
    shutil.copyfile(app.parent / "runtime" / optimization, cpp / optimization)
    (cpp / "CMakeLists.txt").write_text(
        """cmake_minimum_required(VERSION 3.16)
project(jit_probe LANGUAGES C)
include(ohos-native-optimization.cmake)
add_library(jit_probe SHARED jit-memory-probe.c)
target_compile_definitions(jit_probe PRIVATE WINETONG_JIT_HAP=1)
target_link_libraries(jit_probe PRIVATE libace_napi.z.so libhilog_ndk.z.so)
""",
        encoding="utf-8",
    )
    (types / "oh-package.json5").write_text(
        '{"name":"libjit_probe.so","version":"1.0.0","types":"./Index.d.ts"}\n',
        encoding="utf-8",
    )
    (types / "Index.d.ts").write_text("export function run(): boolean;\n", encoding="utf-8")
    (stage / "entry/src/main/ets/pages/Index.ets").write_text(
        """import { run } from 'libjit_probe.so';

@Entry
@Component
struct Index {
  @State result: string = 'Testing executable memory';

  aboutToAppear(): void {
    this.result = run() ? 'JIT memory available' : 'JIT memory unavailable';
  }

  build() {
    Column() {
      Text(this.result)
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.Center)
  }
}
""",
        encoding="utf-8",
    )


if __name__ == "__main__":
    main()
