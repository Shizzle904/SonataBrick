import json
import os
import shutil
import stat
import sys
import time
import zipfile
import socketio

LOCAL_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
STACK_NAME = "sonata-brick-builder"


def require_env(name):
    val = os.environ.get(name, "").strip()
    if not val:
        raise RuntimeError(
            f"Missing required environment variable: {name}. "
            "Set DOCKGE_URL, DOCKGE_USER, DOCKGE_PASS, NAS_SHARE, and NAS_HOST_MOUNT."
        )
    return val


def load_settings():
    return {
        "nas_share": require_env("NAS_SHARE"),
        "nas_host_mount": require_env("NAS_HOST_MOUNT"),
        "dockge_url": require_env("DOCKGE_URL"),
        "dockge_user": require_env("DOCKGE_USER"),
        "dockge_pass": require_env("DOCKGE_PASS"),
        "skip_assets": os.environ.get("SKIP_ASSETS", "0").strip(),
    }


def make_compose_yaml(nas_host_mount, skip_assets):
    return f"""services:
  builder:
    image: ghcr.io/loveretro/tg5040-toolchain:latest
    container_name: sonata-brick-builder
    working_dir: /work
    environment:
      - SKIP_ASSETS={skip_assets}
    volumes:
      - {nas_host_mount}:/work:rw
    command: ["bash", "-o", "pipefail", "-c", "bash /work/docker-build.sh 2>&1 | tee /work/build.log"]
    restart: "no"
"""


def sync_to_nas(nas_share):
    os.makedirs(nas_share, exist_ok=True)
    for stale in ("build_status.json", "build.log"):
        p = os.path.join(nas_share, stale)
        if os.path.exists(p):
            os.remove(p)

    for fname in ("Makefile", "docker-build.sh"):
        src = os.path.join(LOCAL_ROOT, fname)
        dst = os.path.join(nas_share, fname)
        with open(src, "rb") as f:
            data = f.read().replace(b"\r\n", b"\n")
        with open(dst, "wb") as f:
            f.write(data)

    src_dir = os.path.join(LOCAL_ROOT, "src")
    dst_src = os.path.join(nas_share, "src")
    if os.path.exists(dst_src):
        shutil.rmtree(dst_src)
    for root, _, files in os.walk(src_dir):
        rel = os.path.relpath(root, src_dir)
        target_dir = os.path.join(dst_src, rel) if rel != "." else dst_src
        os.makedirs(target_dir, exist_ok=True)
        for fname in files:
            s = os.path.join(root, fname)
            d = os.path.join(target_dir, fname)
            if fname.endswith((".c", ".cpp", ".h", ".hpp")):
                with open(s, "rb") as f:
                    data = f.read().replace(b"\r\n", b"\n")
                with open(d, "wb") as f:
                    f.write(data)
            else:
                shutil.copy2(s, d)

    pkg_dir = os.path.join(LOCAL_ROOT, "pkg")
    dst_pkg = os.path.join(nas_share, "pkg")
    for root, _, files in os.walk(pkg_dir):
        rel = os.path.relpath(root, pkg_dir)
        target_dir = os.path.join(dst_pkg, rel) if rel != "." else dst_pkg
        os.makedirs(target_dir, exist_ok=True)
        for fname in files:
            s = os.path.join(root, fname)
            d = os.path.join(target_dir, fname)
            if fname.endswith((".sh", ".json", ".ini", ".cfg", ".example")):
                with open(s, "rb") as f:
                    data = f.read().replace(b"\r\n", b"\n")
                with open(d, "wb") as f:
                    f.write(data)
            else:
                shutil.copy2(s, d)

    tests_dir = os.path.join(LOCAL_ROOT, "tests")
    dst_tests = os.path.join(nas_share, "tests")
    if os.path.isdir(tests_dir):
        if os.path.exists(dst_tests):
            shutil.rmtree(dst_tests)
        os.makedirs(dst_tests, exist_ok=True)
        for fname in os.listdir(tests_dir):
            s = os.path.join(tests_dir, fname)
            d = os.path.join(dst_tests, fname)
            if os.path.isfile(s):
                with open(s, "rb") as f:
                    data = f.read().replace(b"\r\n", b"\n")
                with open(d, "wb") as f:
                    f.write(data)
    print(f"[sync] Synced project to {nas_share}")


def package_local_dist(nas_share):
    nas_dist = os.path.join(nas_share, "dist", "SonataBrick")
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


def run_dockge_build(cfg):
    compose_yaml = make_compose_yaml(cfg["nas_host_mount"], cfg["skip_assets"])
    sio = socketio.Client(logger=False, engineio_logger=False)
    stacks = {}

    @sio.on("agent")
    def on_agent(*args):
        if len(args) < 2:
            return
        if args[0] in ("stackList", "terminalWrite", "terminalExit", "dockerStats"):
            subevent, rest = args[0], args[1:]
        else:
            subevent, rest = args[1], args[2:]

        if subevent == "stackList" and rest and isinstance(rest[0], dict):
            sl = rest[0].get("stackList", {})
            if isinstance(sl, dict):
                stacks.update(sl)
        elif subevent == "terminalWrite" and rest:
            data = rest[-1] if isinstance(rest[-1], str) else (
                rest[0].get("data", "") if isinstance(rest[0], dict) else ""
            )
            if data:
                try:
                    sys.stdout.write(data)
                    sys.stdout.flush()
                except Exception:
                    pass

    print(f"[dockge] Connecting to {cfg['dockge_url']}...")
    sio.connect(cfg["dockge_url"], transports=["websocket"])
    login_res = sio.call(
        "login",
        {"username": cfg["dockge_user"], "password": cfg["dockge_pass"]},
        timeout=15,
    )
    if not login_res or not login_res.get("ok"):
        raise RuntimeError(f"Dockge login failed: {login_res}")

    time.sleep(1.5)
    is_add = STACK_NAME not in stacks
    save_res = sio.call("agent", ("", "saveStack", STACK_NAME, compose_yaml, "", is_add), timeout=30)
    if not isinstance(save_res, dict) or not save_res.get("ok"):
        raise RuntimeError(f"saveStack failed: {save_res}")

    deploy_res = sio.call("agent", ("", "deployStack", STACK_NAME, compose_yaml, "", False), timeout=900)
    if not isinstance(deploy_res, dict) or not deploy_res.get("ok"):
        raise RuntimeError(f"deployStack failed: {deploy_res}")

    status_path = os.path.join(cfg["nas_share"], "build_status.json")
    log_path = os.path.join(cfg["nas_share"], "build.log")
    deadline = time.time() + 900
    last_log_size = 0
    while time.time() < deadline:
        if os.path.exists(log_path):
            try:
                sz = os.path.getsize(log_path)
                if sz > last_log_size:
                    with open(log_path, "r", encoding="utf-8", errors="replace") as f:
                        f.seek(last_log_size)
                        chunk = f.read()
                        last_log_size = f.tell()
                        if chunk:
                            print(chunk, end="", flush=True)
            except OSError:
                pass
        if os.path.exists(status_path):
            time.sleep(0.5)
            break
        time.sleep(1.0)

    sio.disconnect()

    if not os.path.exists(status_path):
        raise RuntimeError("Timed out waiting for build_status.json")

    with open(status_path, "r", encoding="utf-8") as f:
        st = json.load(f)
    print("\n[build_status]", json.dumps(st, ensure_ascii=False, indent=2))
    if st.get("exit_code", 1) != 0:
        raise RuntimeError(f"Container build failed with exit_code={st.get('exit_code')}")


if __name__ == "__main__":
    cfg = load_settings()
    sync_to_nas(cfg["nas_share"])
    run_dockge_build(cfg)
    package_local_dist(cfg["nas_share"])
