import hashlib
import os
import posixpath
import paramiko

LOCAL_DIST = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "dist", "SonataBrick"))
REMOTE_APP = "/mnt/SDCARD/Apps/SonataBrick"

# Preserve user runtime settings, playlists, resume state, and library cache
SKIP_FILES = {"settings.cfg", "resume.cfg", "playlists.cfg", "app.log", "audio.log", "dl.log"}
SKIP_DIRS = {"cache"}


def require_env(name):
    val = os.environ.get(name, "").strip()
    if not val:
        raise RuntimeError(
            f"Missing required environment variable: {name}. "
            "Set BRICK_HOST, BRICK_USER, and BRICK_PASS."
        )
    return val


def run_ssh(client, cmd, timeout=30):
    _, out, err = client.exec_command(cmd, timeout=timeout)
    o = out.read().decode("utf-8", "replace")
    e = err.read().decode("utf-8", "replace")
    rc = out.channel.recv_exit_status()
    return rc, o, e


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(65536)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def upload_file_atomic(client, local_path, remote_path):
    tmp_path = remote_path + ".tmp"
    stdin, out, err = client.exec_command(f"cat > '{tmp_path}' && mv -f '{tmp_path}' '{remote_path}'", timeout=180)
    with open(local_path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            stdin.write(chunk)
    stdin.flush()
    stdin.channel.shutdown_write()
    rc = out.channel.recv_exit_status()
    if rc != 0:
        err_msg = err.read().decode("utf-8", "replace")
        run_ssh(client, f"rm -f '{tmp_path}'", timeout=10)
        raise RuntimeError(f"Failed uploading {remote_path}: {err_msg}")


def upload_dir(client, local_dir, remote_dir):
    rc, remote_listing, _ = run_ssh(
        client,
        f"mkdir -p '{remote_dir}' && find '{remote_dir}' -maxdepth 3 -type f -not -path '*/cache/*' -exec sha256sum {{}} + 2>/dev/null || true",
        timeout=20,
    )
    remote_hashes = {}
    if rc == 0:
        for line in remote_listing.splitlines():
            parts = line.strip().split(None, 1)
            if len(parts) == 2:
                remote_hashes[parts[1]] = parts[0]

    for root, dirs, files in os.walk(local_dir):
        dirs[:] = [d for d in sorted(dirs) if d not in SKIP_DIRS]
        rel = os.path.relpath(root, local_dir)
        r_cur = remote_dir if rel == "." else posixpath.join(remote_dir, rel.replace("\\", "/"))
        mkdirs = [f"mkdir -p '{r_cur}'"] + [f"mkdir -p '{posixpath.join(r_cur, d)}'" for d in dirs]
        run_ssh(client, " && ".join(mkdirs), timeout=15)
        for fname in sorted(files):
            if rel == "." and fname in SKIP_FILES:
                continue
            lpath = os.path.join(root, fname)
            rpath = posixpath.join(r_cur, fname)
            lhash = sha256_file(lpath)
            if remote_hashes.get(rpath) == lhash:
                print(f"[skip] {rpath} (sha256 match)")
                continue
            print(f"[put]  {rpath} ({os.path.getsize(lpath)} B)")
            upload_file_atomic(client, lpath, rpath)


def main():
    host = require_env("BRICK_HOST")
    user = require_env("BRICK_USER")
    password = require_env("BRICK_PASS")

    if not os.path.isdir(LOCAL_DIST):
        raise RuntimeError(f"Missing dist directory: {LOCAL_DIST}")

    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    print(f"[ssh] Connecting to {user}@{host}...")
    client.connect(host, username=user, password=password, timeout=15)

    upload_dir(client, LOCAL_DIST, REMOTE_APP)

    print("[verify] Checking remote permissions and dynamic dependencies...")
    verify_cmd = f"""
set -e
cd '{REMOTE_APP}'
chmod +x ./vibe ./launch.sh ./ctl.sh ./usbmusic.sh ./screentest.sh 2>/dev/null || true
sha256sum ./vibe ./launch.sh
LD_LIBRARY_PATH="/usr/trimui/lib:$PWD/lib" /lib/ld-linux-aarch64.so.1 --list ./vibe || true
"""
    rc, o, e = run_ssh(client, verify_cmd, timeout=20)
    print(o)
    if e:
        print("STDERR:", e)
    client.close()
    if rc != 0:
        raise RuntimeError(f"Verification failed with rc={rc}")
    print("[deploy] Done cleanly.")


if __name__ == "__main__":
    main()
