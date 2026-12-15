#!/usr/bin/env python3
"""将 macOS 编译产物 ST-Player.app 打包为零外部 Homebrew 依赖的自包含 .app，并生成只读 .dmg 镜像。"""

import argparse
import os
import shutil
import stat
import subprocess
import sys
import tempfile


REQUIRED_PLUGINS = [
    "platforms/libqcocoa.dylib",
    "styles/libqmacstyle.dylib",
    "tls/libqsecuretransportbackend.dylib",
    "tls/libqopensslbackend.dylib",
    "tls/libqcertonlybackend.dylib",
    "imageformats/libqgif.dylib",
    "imageformats/libqico.dylib",
    "imageformats/libqicns.dylib",
    "imageformats/libqjpeg.dylib",
    "imageformats/libqwebp.dylib",
    "imageformats/libqtiff.dylib",
    "networkinformation/libqapplenetworkinformation.dylib",
]


def run(cmd, check=True):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=check)


def is_macho(path):
    if os.path.islink(path) or not os.path.isfile(path):
        return False
    try:
        with open(path, "rb") as f:
            magic = f.read(4)
        return magic in (
            b"\xcf\xfa\xed\xfe",
            b"\xfe\xed\xfa\xcf",
            b"\xca\xfe\xba\xbe",
            b"\xbe\xba\xfe\xca",
        )
    except OSError:
        return False


def otool_entries(path):
    out = run(["otool", "-L", path]).stdout.splitlines()[1:]
    entries = [line.strip().split(" (", 1)[0].strip() for line in out if line.strip()]
    d_out = [ln.strip() for ln in run(["otool", "-D", path]).stdout.splitlines()[1:] if ln.strip()]
    self_id = d_out[0] if d_out else None
    deps = [e for e in entries if e != self_id]
    return self_id, deps


def otool_rpaths(path):
    out = run(["otool", "-l", path]).stdout.splitlines()
    rpaths = []
    for i, line in enumerate(out):
        if "cmd LC_RPATH" in line:
            for j in range(i + 1, min(i + 6, len(out))):
                if "path " in out[j]:
                    rpaths.append(out[j].strip().split("path ", 1)[1].split(" (", 1)[0].strip())
                    break
    return rpaths


def ensure_writable(path):
    st = os.stat(path)
    if not (st.st_mode & stat.S_IWUSR):
        os.chmod(path, st.st_mode | stat.S_IWUSR)


def add_rpath_if_missing(binary, rpath):
    if rpath not in otool_rpaths(binary):
        ensure_writable(binary)
        run(["install_name_tool", "-add_rpath", rpath, binary], check=False)


def all_machos(bundle):
    result = []
    for root, _, files in os.walk(bundle):
        for fn in files:
            p = os.path.join(root, fn)
            if is_macho(p):
                result.append(p)
    return result


def generate_icns(icon_png, out_icns):
    if not icon_png or not os.path.isfile(icon_png):
        return
    with tempfile.TemporaryDirectory(prefix="stplayer_icon_") as td:
        iconset = os.path.join(td, "ST-Player.iconset")
        os.makedirs(iconset, exist_ok=True)
        for sz in (16, 32, 64, 128, 256):
            run(["sips", "-z", str(sz), str(sz), icon_png, "--out", os.path.join(iconset, f"icon_{sz}x{sz}.png")])
            sz2 = sz * 2
            if sz2 <= 512:
                run(["sips", "-z", str(sz2), str(sz2), icon_png, "--out", os.path.join(iconset, f"icon_{sz}x{sz}@2x.png")])
        os.makedirs(os.path.dirname(out_icns), exist_ok=True)
        run(["iconutil", "-c", "icns", iconset, "-o", out_icns])


def bundle_dependencies(bundle, qt_plugins_dir, qt_libs_dir):
    frameworks_dir = os.path.join(bundle, "Contents", "Frameworks")
    plugins_dir = os.path.join(bundle, "Contents", "PlugIns")
    resources_dir = os.path.join(bundle, "Contents", "Resources")
    main_bin = os.path.join(bundle, "Contents", "MacOS", "ST-Player")

    os.makedirs(frameworks_dir, exist_ok=True)
    os.makedirs(plugins_dir, exist_ok=True)
    os.makedirs(resources_dir, exist_ok=True)

    with open(os.path.join(resources_dir, "qt.conf"), "w", encoding="utf-8") as f:
        f.write("[Paths]\nPlugins = PlugIns\n")

    copied_plugins = 0
    for rel in REQUIRED_PLUGINS:
        src = os.path.join(qt_plugins_dir, rel)
        if not os.path.exists(src):
            continue
        dst = os.path.join(plugins_dir, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(os.path.realpath(src), dst)
        copied_plugins += 1

    search_dirs = [
        qt_libs_dir,
        "/opt/homebrew/opt/qtbase/lib",
        "/opt/homebrew/opt/qt/lib",
        "/opt/homebrew/opt/ffmpeg/lib",
        "/opt/homebrew/opt/sdl3/lib",
        "/opt/homebrew/opt/openssl@3/lib",
        "/opt/homebrew/lib",
        "/usr/local/lib",
    ]

    def resolve_external(dep, owner_dir=None):
        if dep.startswith(("/opt/homebrew/", "/usr/local/")):
            if os.path.exists(dep):
                return os.path.realpath(dep)
        if dep.startswith("@loader_path/") and owner_dir:
            cand = os.path.normpath(os.path.join(owner_dir, dep[len("@loader_path/"):]))
            if os.path.exists(cand):
                return os.path.realpath(cand)
        if dep.startswith("@rpath/"):
            rel = dep[len("@rpath/"):]
            for base in search_dirs:
                cand = os.path.join(base, rel)
                if os.path.exists(cand):
                    return os.path.realpath(cand)
        return None

    def copy_framework(real_bin_path):
        marker = ".framework/"
        idx = real_bin_path.index(marker)
        fw_root = real_bin_path[:idx + len(".framework")]
        fw_name = os.path.basename(fw_root)
        rel_inside = real_bin_path[idx + len(marker):]
        dst_fw_root = os.path.join(frameworks_dir, fw_name)
        dst_bin = os.path.join(dst_fw_root, rel_inside)
        new_ref = f"@rpath/{fw_name}/{rel_inside}"
        if not os.path.exists(dst_bin):
            if os.path.exists(dst_fw_root):
                shutil.rmtree(dst_fw_root)
            shutil.copytree(
                fw_root,
                dst_fw_root,
                symlinks=True,
                ignore=shutil.ignore_patterns("Headers", "PrivateHeaders", "*.prl", "*.a"),
            )
            ensure_writable(dst_bin)
            run(["install_name_tool", "-id", new_ref, dst_bin])
            return dst_bin, new_ref, True
        return dst_bin, new_ref, False

    def copy_dylib(real_path, dep_basename):
        dst = os.path.join(frameworks_dir, dep_basename)
        new_ref = f"@rpath/{dep_basename}"
        if not os.path.exists(dst):
            shutil.copy2(real_path, dst)
            ensure_writable(dst)
            run(["install_name_tool", "-id", new_ref, dst])
            return dst, new_ref, True
        return dst, new_ref, False

    add_rpath_if_missing(main_bin, "@executable_path/../Frameworks")
    for root, _, files in os.walk(plugins_dir):
        for fn in files:
            p = os.path.join(root, fn)
            if is_macho(p):
                add_rpath_if_missing(p, "@loader_path/../../Frameworks")
                add_rpath_if_missing(p, "@executable_path/../Frameworks")

    orig_dirs = {}
    copied_frameworks = set()
    copied_dylibs = set()

    for _ in range(24):
        changed = False
        for binary in all_machos(bundle):
            self_id, deps = otool_entries(binary)
            if self_id and self_id.startswith(("/opt/homebrew/", "/usr/local/")):
                rel = os.path.relpath(binary, frameworks_dir).replace("\\", "/")
                new_id = f"@rpath/{rel}" if not rel.startswith("..") else f"@rpath/{os.path.basename(binary)}"
                ensure_writable(binary)
                run(["install_name_tool", "-id", new_id, binary])
                changed = True

            to_rewrite = []
            owner_dir = orig_dirs.get(binary)
            for dep in deps:
                if dep.startswith(("/System/", "/usr/lib/", "@executable_path/")):
                    continue
                if dep.startswith("@rpath/"):
                    rel = dep[len("@rpath/"):]
                    if os.path.exists(os.path.join(frameworks_dir, rel)):
                        continue
                    real = resolve_external(dep, owner_dir)
                    if not real:
                        continue
                    if ".framework/" in real:
                        dst_bin, new_ref, added = copy_framework(real)
                        if added:
                            orig_dirs[dst_bin] = os.path.dirname(real)
                            copied_frameworks.add(os.path.basename(real))
                            changed = True
                    else:
                        dst_bin, new_ref, added = copy_dylib(real, os.path.basename(rel))
                        if added:
                            orig_dirs[dst_bin] = os.path.dirname(real)
                            copied_dylibs.add(os.path.basename(rel))
                            changed = True
                    if dep != new_ref:
                        to_rewrite.append((dep, new_ref))
                    continue

                if dep.startswith("@loader_path/"):
                    local_cand = os.path.normpath(os.path.join(os.path.dirname(binary), dep[len("@loader_path/"):]))
                    if os.path.exists(local_cand):
                        continue
                    real = resolve_external(dep, owner_dir)
                    if not real:
                        continue
                    dst_name = os.path.basename(dep)
                    dst_bin, new_ref, added = copy_dylib(real, dst_name)
                    if added:
                        orig_dirs[dst_bin] = os.path.dirname(real)
                        copied_dylibs.add(dst_name)
                        changed = True
                    to_rewrite.append((dep, new_ref))
                    continue

                if dep.startswith(("/opt/homebrew/", "/usr/local/")):
                    real = resolve_external(dep, owner_dir)
                    if not real:
                        raise RuntimeError(f"找不到依赖库: {dep} (被 {binary} 引用)")
                    if ".framework/" in real:
                        dst_bin, new_ref, added = copy_framework(real)
                        if added:
                            orig_dirs[dst_bin] = os.path.dirname(real)
                            copied_frameworks.add(os.path.basename(real))
                            changed = True
                    else:
                        dst_name = os.path.basename(dep)
                        dst_bin, new_ref, added = copy_dylib(real, dst_name)
                        if added:
                            orig_dirs[dst_bin] = os.path.dirname(real)
                            copied_dylibs.add(dst_name)
                            changed = True
                    to_rewrite.append((dep, new_ref))

            if to_rewrite:
                ensure_writable(binary)
                if binary.startswith(frameworks_dir):
                    add_rpath_if_missing(binary, "@loader_path")
                    add_rpath_if_missing(binary, "@executable_path/../Frameworks")
                for old_dep, new_dep in to_rewrite:
                    run(["install_name_tool", "-change", old_dep, new_dep, binary])
                changed = True
        if not changed:
            break

    leaks = []
    for binary in all_machos(bundle):
        for rp in otool_rpaths(binary):
            if rp.startswith(("/opt/homebrew", "/usr/local")):
                ensure_writable(binary)
                run(["install_name_tool", "-delete_rpath", rp, binary], check=False)
        self_id, deps = otool_entries(binary)
        if self_id and self_id.startswith(("/opt/homebrew/", "/usr/local/")):
            leaks.append((binary, f"[ID] {self_id}"))
        for dep in deps:
            if dep.startswith(("/opt/homebrew/", "/usr/local/")):
                leaks.append((binary, dep))
            elif dep.startswith("@rpath/"):
                rel = dep[len("@rpath/"):]
                if not os.path.exists(os.path.join(frameworks_dir, rel)):
                    leaks.append((binary, f"[缺失 @rpath] {dep}"))

    if leaks:
        for b, d in leaks[:20]:
            print(f"残留或缺失依赖: {b} -> {d}", file=sys.stderr)
        sys.exit(2)

    print(
        f"自包含打包完成：内嵌 {copied_plugins} 个 Qt 插件、{len(copied_frameworks)} 个 Qt Framework、"
        f"{len(copied_dylibs)} 个第三方动态库，全包零外部依赖且 @rpath 全部闭环。"
    )


def sign_bundle(bundle, sign_id):
    plugins_dir = os.path.join(bundle, "Contents", "PlugIns")
    frameworks_dir = os.path.join(bundle, "Contents", "Frameworks")
    if os.path.isdir(plugins_dir):
        for root, _, files in os.walk(plugins_dir):
            for fn in files:
                if fn.endswith(".dylib"):
                    run(["codesign", "--force", "--sign", sign_id, os.path.join(root, fn)])
    if os.path.isdir(frameworks_dir):
        for root, _, files in os.walk(frameworks_dir):
            for fn in files:
                if fn.endswith(".dylib"):
                    run(["codesign", "--force", "--sign", sign_id, os.path.join(root, fn)])
        for entry in os.listdir(frameworks_dir):
            if entry.endswith(".framework"):
                run(["codesign", "--force", "--sign", sign_id, os.path.join(frameworks_dir, entry)])
    run(["codesign", "--force", "--deep", "--sign", sign_id, bundle])
    run(["codesign", "--verify", "--deep", "--strict", bundle])


def main():
    parser = argparse.ArgumentParser(description="制作自包含 macOS ST-Player .dmg 镜像")
    parser.add_argument("--app", required=True, help="源 ST-Player.app 路径")
    parser.add_argument("--version", required=True, help="应用版本号，如 0.2.26")
    parser.add_argument("--out", required=True, help="输出 .dmg 文件路径")
    parser.add_argument("--icon", default="", help="源 PNG 图标路径（可选）")
    parser.add_argument("--qmake", default="/opt/homebrew/opt/qt/bin/qmake", help="Qt qmake 路径")
    parser.add_argument("--sign", default="-", help="代码签名证书名，默认 ad-hoc '-'")
    args = parser.parse_args()

    qt_plugins_dir = run([args.qmake, "-query", "QT_INSTALL_PLUGINS"]).stdout.strip()
    qt_libs_dir = run([args.qmake, "-query", "QT_INSTALL_LIBS"]).stdout.strip()

    with tempfile.TemporaryDirectory(prefix="stplayer_dmg_") as td:
        bundle = os.path.join(td, "ST-Player.app")
        shutil.copytree(args.app, bundle, symlinks=True)
        if args.icon:
            generate_icns(args.icon, os.path.join(bundle, "Contents", "Resources", "ST-Player.icns"))
        bundle_dependencies(bundle, qt_plugins_dir, qt_libs_dir)
        sign_bundle(bundle, args.sign)

        dmg_root = os.path.join(td, "dmg-root")
        os.makedirs(dmg_root, exist_ok=True)
        shutil.copytree(bundle, os.path.join(dmg_root, "ST-Player.app"), symlinks=True)
        os.symlink("/Applications", os.path.join(dmg_root, "Applications"))

        out_path = os.path.abspath(args.out)
        os.makedirs(os.path.dirname(out_path), exist_ok=True)
        if os.path.exists(out_path):
            os.remove(out_path)
        run([
            "hdiutil", "create",
            "-volname", f"ST-Player {args.version}",
            "-srcfolder", dmg_root,
            "-ov",
            "-format", "UDZO",
            out_path,
        ])
        size_mb = os.path.getsize(out_path) / (1024 * 1024)
        print(f"生成安装镜像完成：{out_path} ({size_mb:.2f} MB)")


if __name__ == "__main__":
    main()
