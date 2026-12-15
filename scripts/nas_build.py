import json
import os
import shutil
import stat
import subprocess
import zipfile

LOCAL_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
NAS_SHARE = r"\\TRUENAS\AgentsShare\SonataBrick"
NAS_MOUNT = "/mnt/HDD/AgentsShare/SonataBrick"
IMAGE = "ghcr.io/loveretro/tg5040-toolchain:latest"


def copy_lf(src, dst):
    with open(src, "rb") as f:
        data = f.read().replace(b"\r\n", b"\n")
    with open(dst, "wb") as f:
        f.write(data)


def _copy_tree(src_dir, dst_dir, lf_exts):
    if os.path.exists(dst_dir):
        shutil.rmtree(dst_dir)
    for root, _, files in os.walk(src_dir):
        rel = os.path.relpath(root, src_dir)
        tdir = os.path.join(dst_dir, rel) if rel != "." else dst_dir
        os.makedirs(tdir, exist_ok=True)
        for fname in files:
            s = os.path.join(root, fname)
            d = os.path.join(tdir, fname)
            if fname.endswith(lf_exts):
                copy_lf(s, d)
            else:
                shutil.copy2(s, d)


def sync_to_nas():
    os.makedirs(NAS_SHARE, exist_ok=True)
    for stale in ("build_status.json", "build.log"):
        p = os.path.join(NAS_SHARE, stale)
        if os.path.exists(p):
            os.remove(p)

    for fname in ("Makefile", "docker-build.sh"):
        copy_lf(os.path.join(LOCAL_ROOT, fname), os.path.join(NAS_SHARE, fname))

    _copy_tree(os.path.join(LOCAL_ROOT, "src"), os.path.join(NAS_SHARE, "src"),
               (".c", ".cpp", ".h", ".hpp"))
    _copy_tree(os.path.join(LOCAL_ROOT, "pkg"), os.path.join(NAS_SHARE, "pkg"),
               (".sh", ".json", ".ini", ".cfg", ".example"))
    tests_dir = os.path.join(LOCAL_ROOT, "tests")
    if os.path.isdir(tests_dir):
        _copy_tree(tests_dir, os.path.join(NAS_SHARE, "tests"),
                   (".c", ".cpp", ".h", ".hpp", ".sh", ".json", ".ini", ".cfg", ".example"))
    print(f"[sync] Synced SonataBrick to {NAS_SHARE}")


def run_build():
    cmd = (
        f"docker run --rm -e SKIP_ASSETS=1 -v {NAS_MOUNT}:/work:rw {IMAGE} "
        f"bash -o pipefail -c 'bash /work/docker-build.sh 2>&1 | tee /work/build.log'\n"
    ).encode("utf-8")
    p = subprocess.run(
        ["ssh", "-o", "ConnectTimeout=10", "-o", "BatchMode=yes", "truenas", "bash -s"],
        input=cmd, capture_output=True, timeout=900,
    )
    out = p.stdout.decode("utf-8", "replace")
    err = p.stderr.decode("utf-8", "replace")
    print(out[-5000:] if len(out) > 5000 else out)
    if err.strip():
        print("STDERR:", err[-1500:])
    if p.returncode != 0:
        raise RuntimeError(f"Docker build failed with rc={p.returncode}")

    st_path = os.path.join(NAS_SHARE, "build_status.json")
    with open(st_path, "r", encoding="utf-8") as f:
        st = json.load(f)
    print("[status]", json.dumps(st, ensure_ascii=False, indent=2))
    if st.get("exit_code") != 0:
        raise RuntimeError(f"build_status.json exit_code={st.get('exit_code')}")


def pull_dist():
    nas_dist = os.path.join(NAS_SHARE, "dist", "SonataBrick")
    local_dist_root = os.path.join(LOCAL_ROOT, "dist")
    local_dist = os.path.join(local_dist_root, "SonataBrick")
    if not os.path.isdir(nas_dist):
        raise RuntimeError(f"Missing NAS dist output: {nas_dist}")
    if os.path.exists(local_dist):
        shutil.rmtree(local_dist)
    os.makedirs(local_dist_root, exist_ok=True)
    shutil.copytree(nas_dist, local_dist)

    zip_path = os.path.join(local_dist_root, "SonataBrick.zip")
    if os.path.exists(zip_path):
        os.remove(zip_path)
    exec_names = {"vibe", "launch.sh", "ctl.sh", "usbmusic.sh", "yt-dlp", "qjs", "ffmpeg", "ffprobe"}
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for root, dirs, files in os.walk(local_dist):
            for dname in sorted(dirs):
                full_d = os.path.join(root, dname)
                arc_d = os.path.relpath(full_d, local_dist_root).replace("\\", "/") + "/"
                zi = zipfile.ZipInfo(arc_d)
                zi.external_attr = (stat.S_IFDIR | 0o755) << 16
                zf.writestr(zi, b"")
            for fname in sorted(files):
                full_f = os.path.join(root, fname)
                arc_f = os.path.relpath(full_f, local_dist_root).replace("\\", "/")
                zi = zipfile.ZipInfo(arc_f)
                mode = 0o755 if fname in exec_names else 0o644
                zi.external_attr = (stat.S_IFREG | mode) << 16
                with open(full_f, "rb") as f:
                    zf.writestr(zi, f.read())
    print(f"[dist] Copied to {local_dist} and created {zip_path} ({os.path.getsize(zip_path)} bytes)")


if __name__ == "__main__":
    sync_to_nas()
    run_build()
    pull_dist()
