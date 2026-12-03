"""Extract GameCube ISO FST + sys/boot.bin directly into a tar stream over SSH.

Sanitized copy of the author's own ``stream_iso_data.py`` (run on
November 27, 2026 to extract the US G8ME01 disc). The extraction logic
is unchanged; only the credentials were removed:

- The original hardcoded the box address and the SSH password.
  This version takes them from the command line or from environment
  variables, and never defaults a password:
  ``--host`` / ``STV_SSH_HOST`` and ``--password`` /
  ``STV_SSH_PASSWORD``. If no password is given, it is asked
  interactively (no echo) instead.
- It still needs the ``console/ssh_client`` module (``SSHClient``,
  ``SSHConfig``) from the STV-2000-Port-Engine console folder, which
  is NOT in this repo. Point ``--console-dir`` / ``STV_CONSOLE_DIR``
  at that folder (default: a ``console/`` folder in the current
  working directory, as in the original). If you do not have that
  module, replace the SSH part with plain ``ssh`` piping into
  ``tar xmof - -C <remote_dir>`` on the box — the tar stream this
  script produces is standard.

What it does: reads the first 0x440 bytes of the ISO for
``sys/boot.bin``, reads the FST offsets (0x424 / 0x428) to walk the
file table, and streams every ``files/...`` entry as a tar over SSH
straight into the box, so nothing is written locally. The reference
run streamed 3,557 entries with exit code 0.

Usage (from the project root, with your own legally obtained ISO):

    export STV_SSH_HOST=<box-ip-or-hostname>
    export STV_SSH_PASSWORD=<box-ssh-password>
    python3 tools/stream_iso_data.py "<ISO>" /storage/roms/ports/paper-mario-ttyd/data

Or pass them as arguments:

    python3 tools/stream_iso_data.py --host <box-ip> \\
        "<ISO>" /storage/roms/ports/paper-mario-ttyd/data
"""
import getpass
import io
import os
import struct
import subprocess
import sys
import tarfile

import argparse


def _console_dir(args):
    return args.console_dir or os.environ.get(
        "STV_CONSOLE_DIR", os.path.abspath("console")
    )


def _ssh_settings(args):
    host = args.host or os.environ.get("STV_SSH_HOST")
    if not host:
        sys.exit("error: no SSH host given (use --host or STV_SSH_HOST)")
    password = args.password or os.environ.get("STV_SSH_PASSWORD")
    if password is None:
        password = getpass.getpass(f"SSH password for {host}: ")
    return host, password


def be32(b, off):
    return struct.unpack(">I", b[off : off + 4])[0]


def main():
    parser = argparse.ArgumentParser(
        description="Stream a GameCube ISO's files + sys/boot.bin to the box over SSH."
    )
    parser.add_argument("iso_path", help="path to your own US G8ME01 ISO")
    parser.add_argument("remote_dir", help="destination dir on the box")
    parser.add_argument("--host", help="box SSH host (or STV_SSH_HOST)")
    parser.add_argument("--password", default=None, help="box SSH password (or STV_SSH_PASSWORD)")
    parser.add_argument("--console-dir", default=None, help="folder with ssh_client.py (or STV_CONSOLE_DIR)")
    parser.add_argument("--timeout", type=int, default=15, help="SSH timeout in seconds (default: 15)")
    args = parser.parse_args()

    iso_path = args.iso_path
    remote_dir = args.remote_dir
    host, password = _ssh_settings(args)

    sys.path.insert(0, _console_dir(args))
    from ssh_client import SSHClient, SSHConfig

    cfg = SSHConfig(host=host, password=password, timeout=args.timeout)
    client = SSHClient(cfg)
    askpass, env = client._make_askpass()
    try:
        cmd = client._base_args() + [f"mkdir -p '{remote_dir}' && tar xmof - -C '{remote_dir}'"]
        proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        tf = tarfile.open(fileobj=proc.stdin, mode="w|")

        with open(iso_path, "rb") as f:
            boot = f.read(0x440)
            fst_off = be32(boot, 0x424)
            fst_sz = be32(boot, 0x428)

            # sys/boot.bin
            ti = tarfile.TarInfo("sys/boot.bin")
            ti.size = len(boot)
            tf.addfile(ti, io.BytesIO(boot))

            f.seek(fst_off)
            fst = f.read(fst_sz)
            cnt = be32(fst, 8)
            names_off = cnt * 12
            names = fst[names_off:]

            def get_name(off):
                end = names.find(b"\x00", off)
                return names[off:end].decode("ascii", "replace")

            stack = []  # (end_idx, path)
            sent_bytes = 0
            for i in range(1, cnt):
                while stack and i >= stack[-1][0]:
                    stack.pop()
                entry = fst[i * 12 : (i + 1) * 12]
                is_dir = entry[0] != 0
                name_off = (entry[1] << 16) | (entry[2] << 8) | entry[3]
                val1 = be32(entry, 4)
                val2 = be32(entry, 8)
                name = get_name(name_off)
                rel = "/".join([p for _, p in stack] + [name])
                if is_dir:
                    stack.append((val2, name))
                else:
                    ti = tarfile.TarInfo(f"files/{rel}")
                    ti.size = val2
                    f.seek(val1)
                    remaining = val2
                    buf = io.BytesIO()
                    while remaining > 0:
                        chunk = f.read(min(remaining, 1 << 20))
                        if not chunk:
                            break
                        buf.write(chunk)
                        remaining -= len(chunk)
                    buf.seek(0)
                    tf.addfile(ti, buf)
                    sent_bytes += val2
                    if i % 400 == 0:
                        print(f"streamed {i}/{cnt} ({sent_bytes / 1e6:.1f} MB)...", flush=True)

        tf.close()
        proc.stdin.close()
        out, err = proc.communicate()
        print("rc:", proc.returncode, out.decode("utf-8", "replace"), err.decode("utf-8", "replace"))
        sys.exit(proc.returncode)
    finally:
        if askpass:
            try:
                os.remove(askpass)
            except OSError:
                pass


if __name__ == "__main__":
    main()
