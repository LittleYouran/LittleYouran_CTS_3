from datetime import datetime
from pathlib import Path
import os
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build"
BUILD.mkdir(exist_ok=True)
DIST = ROOT / "dist"

INCLUDE = ROOT / "include"
TARGET = "--target=aarch64-linux-android27"

# surfaceflinger 需要自建可执行映射，且只能加载系统库目录
SEPOLICY = """allow surfaceflinger surfaceflinger process execmem
allow surfaceflinger surfaceflinger process execmod
allow surfaceflinger system_file file { read open execute getattr }
allow surfaceflinger shell_data_file file { read open execute getattr }
"""


def find_ndk():
    """探测 Android NDK：环境变量优先，其次扫 C/D/E 盘。"""
    for key in ("ANDROID_NDK_HOME", "ANDROID_NDK"):
        value = os.environ.get(key)
        if value:
            path = Path(value)
            if (path / "toolchains" / "llvm" / "prebuilt").exists():
                return path
    for drive in "ABCDEFGHIJKLMNOPQRSTUVWXYZ":
        base = Path(f"{drive}:\\")
        if not base.exists():
            continue
        try:
            dirs = [base] + [d for d in base.iterdir() if d.is_dir()]
        except (PermissionError, OSError):
            continue
        for directory in dirs:
            try:
                for candidate in directory.glob("android-ndk-*"):
                    if (candidate / "toolchains" / "llvm" / "prebuilt").exists():
                        return candidate
            except (PermissionError, OSError):
                continue
    return None


def build(name, command):
    """跑一次编译，失败就停下。"""
    print(f"--- 编译 {name} ---")
    result = subprocess.run(command)
    if result.returncode != 0:
        raise SystemExit(f"{name} 编译失败，退出码 {result.returncode}")
    print(f"    {name} 完成")


def main() -> None:
    ndk = find_ndk()
    if ndk is None:
        raise SystemExit(
            "找不到 Android NDK。请设置 ANDROID_NDK_HOME，或把 NDK 放到 C:/D:/E: 盘（目录名含 android-ndk）。"
        )

    prebuilt = ndk / "toolchains" / "llvm" / "prebuilt" / "windows-x86_64"
    clang = prebuilt / "bin" / "clang.exe"
    clangxx = prebuilt / "bin" / "clang++.exe"
    sysroot = prebuilt / "sysroot"
    if not clangxx.exists():
        raise SystemExit(f"找不到 NDK 编译器: {clangxx}")

    sysroot_flag = f"--sysroot={sysroot}"

    # 主程序：静态链接
    main_flags = [
        TARGET, sysroot_flag, "-std=c++23",
        "-static", "-s", "-O3", "-flto", "-ffast-math",
        "-funroll-loops", "-frtti", "-fexceptions", "-finline-functions",
        "-fomit-frame-pointer", "-Wall", "-Wextra", "-Wshadow", "-fPIE",
    ]
    build("Littleyouran", [
        str(clangxx), *main_flags, "-I", str(INCLUDE),
        str(ROOT / "src" / "main.cpp"), "-o", str(BUILD / "Littleyouran"),
    ])

    # 帧探针：注入 surfaceflinger 的共享库
    dobby = ROOT / "lib" / "aarch64" / "libdobby.a"
    if not dobby.exists():
        raise SystemExit(f"缺少 Dobby 静态库: {dobby}")

    hook_flags = [
        TARGET, sysroot_flag, "-std=c11",
        "-shared", "-fPIC", "-O2", "-s", "-Wall", "-I", str(INCLUDE),
    ]
    build("libfas_hook.so", [
        str(clang), *hook_flags, str(ROOT / "hook" / "FasHook.c"),
        str(dobby), "-llog", "-ldl", "-o", str(BUILD / "libfas_hook.so"),
    ])

    # 注入器：ptrace 投放 .so
    injector_flags = [
        TARGET, sysroot_flag, "-std=c++23",
        "-static", "-O2", "-s", "-fPIE", "-I", str(INCLUDE),
    ]
    build("fas-injector", [
        str(clangxx), *injector_flags,
        str(ROOT / "injector" / "FasInjector.cpp"),
        "-o", str(BUILD / "fas-injector"),
    ])

    print(f"\n{datetime.now():%Y-%m-%d %H:%M:%S} 三个产物编译成功")
    for item in ("Littleyouran", "libfas_hook.so", "fas-injector"):
        path = BUILD / item
        print(f"    {item:20} {path.stat().st_size:>10} 字节")

    # 模块部署目录：hook 必须落在系统库路径
    lib_dir = DIST / "system" / "lib64"
    lib_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(BUILD / "libfas_hook.so", lib_dir / "libfas_hook.so")
    for item in ("Littleyouran", "fas-injector"):
        shutil.copy2(BUILD / item, DIST / item)
    (DIST / "sepolicy.rule").write_text(SEPOLICY, encoding="utf-8")

    module_lib_dir = ROOT / "magisk" / "system" / "lib64"
    module_lib_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(BUILD / "libfas_hook.so", module_lib_dir / "libfas_hook.so")
    for item in ("Littleyouran", "fas-injector"):
        shutil.copy2(BUILD / item, ROOT / "magisk" / item)

    print(f"\n部署目录 {DIST}")
    print(f"    system/lib64/libfas_hook.so  {lib_dir.joinpath('libfas_hook.so').stat().st_size:>10} 字节")


if __name__ == "__main__":
    main()
