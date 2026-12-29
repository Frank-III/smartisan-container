#!/usr/bin/env python3
"""
End-to-end verification of smtrt --init + Android 17 servicemanager + guest smt-composer
using the exact same memfd + SCM_RIGHTS + InputPacket protocol as libsmtbridge.so in the APK.
Captures live screenshots rendered by the guest container into build/shots/*.png.
"""
import array
import mmap
import os
import socket
import struct
import subprocess
import sys
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SMTRT = os.path.join(ROOT, "build/linux-x86_64/smtrt")
STAGE = os.path.join(ROOT, "build/stage-rootfs")
SHOTS = os.path.join(ROOT, "build/shots")

MAX_W, MAX_H = 1440, 3200
W, H = 720, 1560
HEADER_SZ = 64
SHM_SZ = HEADER_SZ + MAX_W * MAX_H * 4
DISPLAY_MAGIC = 0x534D4450


def write_png(path, width, height, rgba_bytes):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)  # filter type 0
        raw.extend(rgba_bytes[y * stride : (y + 1) * stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def main():
    os.makedirs(SHOTS, exist_ok=True)
    # Use the Linux-built or Android-x86_64-built guest smt-composer staged inside build/stage-rootfs!
    # Wait: stage-rootfs has Android-x86_64 smt-composer + Android 17 linker64 + libc.so,
    # which smtrt loads and executes natively on Linux x86_64!
    sock_name = f"smartisan_verify_{os.getpid()}"

    shm_fd = os.memfd_create("smt_display_fb", 0)
    os.ftruncate(shm_fd, SHM_SZ)
    mem = mmap.mmap(shm_fd, SHM_SZ, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE)
    struct.pack_into("<IIIIII", mem, 0, DISPLAY_MAGIC, W, H, W * 4, 0, 0)

    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(b"\x00" + sock_name.encode())
    srv.listen(4)
    srv.settimeout(10.0)

    env = os.environ.copy()
    env["SMT_DISPLAY_SOCK"] = sock_name
    proc = subprocess.Popen(
        [SMTRT, "--rootfs", STAGE, "--size", f"{W}x{H}", "--dpi", "320", "--init"],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )

    try:
        conn, _ = srv.accept()
        conn.settimeout(5.0)
        # Send framebuffer memfd via SCM_RIGHTS
        conn.sendmsg([b"\x01"], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [shm_fd]))])

        def wait_frame(out_name):
            b = conn.recv(64)
            assert len(b) > 0, f"disconnected waiting for {out_name}"
            time.sleep(0.05)
            pixels = mem[HEADER_SZ : HEADER_SZ + W * H * 4]
            out_path = os.path.join(SHOTS, out_name)
            write_png(out_path, W, H, pixels)
            seq = struct.unpack_from("<I", mem, 16)[0]
            print(f"Captured {out_path} (frame_seq={seq})")

        def tap(x, y):
            conn.sendall(struct.pack("<Iiii", 1, x, y, 0))  # INPUT_TOUCH_DOWN

        def key_home():
            conn.sendall(struct.pack("<Iiii", 11, 0, 0, 0))  # INPUT_KEY_HOME

        # 1. Home screen (Smartisan 9-grid)
        wait_frame("01-home.png")

        # 2. Tap Idea Pills dock button (slot 2 of 4 -> x ~ 5/8 W, y ~ H - 70)
        tap(W * 5 // 8, H - 70)
        wait_frame("02-ideapills.png")

        # 3. Dismiss pills & open One Step (slot 0 of 4 -> x ~ 1/8 W)
        key_home()
        wait_frame("02b-home.png")
        tap(W // 8, H - 70)
        wait_frame("03-onestep.png")

        # 4. Tap Big Bang (dock slot 1 -> x ~ 3/8 W)
        tap(W * 3 // 8, H - 70)
        wait_frame("04-bigbang.png")

        # 5. Return Home and tap System Inspector (dock slot 3 -> x ~ 7/8 W)
        key_home()
        wait_frame("04b-home.png")
        tap(W * 7 // 8, H - 70)
        wait_frame("05-system.png")

        conn.close()
    finally:
        proc.terminate()
        try:
            out, _ = proc.communicate(timeout=3)
            print("=== Container init log ===")
            print(out.decode("utf-8", "replace"))
        except subprocess.TimeoutExpired:
            proc.kill()
        srv.close()
        mem.close()
        os.close(shm_fd)


if __name__ == "__main__":
    main()
