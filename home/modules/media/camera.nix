{ pkgs, ... }:

let
  camera-watcher = pkgs.writeScriptBin "camera-watcher" ''
    #!${pkgs.python3}/bin/python3
    import os
    import sys
    import time
    import glob
    import fcntl
    import ctypes
    import struct
    import threading
    import subprocess

    libc = ctypes.CDLL("libc.so.6")
    inotify_init1 = libc.inotify_init1
    inotify_add_watch = libc.inotify_add_watch

    IN_OPEN = 0x00000020
    IN_CREATE = 0x00000100
    IN_DELETE_SELF = 0x00000400
    IN_IGNORED = 0x00008000

    # V4L2 ioctl constants for VIDIOC_QUERYCAP
    VIDIOC_QUERYCAP = 0x80685600
    V4L2_CAP_VIDEO_CAPTURE = 0x00000001
    V4L2_CAP_DEVICE_CAPS = 0x80000000

    lock = threading.Lock()
    in_progress = set()
    last_applied = {}
    COOLDOWN = 10.0

    def is_real_capture_device(dev_path):
        name = os.path.basename(dev_path)
        if not name.startswith("video"):
            return False
        # Skip virtual cameras (v4l2loopback)
        if os.path.exists(f"/sys/devices/virtual/video4linux/{name}"):
            return False
        try:
            fd = os.open(dev_path, os.O_RDONLY | os.O_NONBLOCK)
            try:
                buf = bytearray(104)
                fcntl.ioctl(fd, VIDIOC_QUERYCAP, buf)
                caps, dev_caps = struct.unpack_from("II", buf, 84)
                effective_caps = dev_caps if (caps & V4L2_CAP_DEVICE_CAPS) else caps
                return bool(effective_caps & V4L2_CAP_VIDEO_CAPTURE)
            finally:
                os.close(fd)
        except OSError:
            return False

    def apply_preset(device):
        now = time.monotonic()
        with lock:
            if device in in_progress:
                return
            if device in last_applied and (now - last_applied[device]) < COOLDOWN:
                return
            in_progress.add(device)
            last_applied[device] = now

        def _worker():
            try:
                # Delay 1.0s to allow WebRTC/Chromium initialization to finish
                time.sleep(1.0)
                print(f"[camera-watcher] Applying cameractrls preset_1 for {device}", flush=True)
                subprocess.run(["${pkgs.cameractrls-gtk4}/bin/cameractrls", "-d", device, "-c", "preset=load_1"], check=False)
                # Drain any IN_OPEN triggered by cameractrls itself before clearing in_progress
                time.sleep(0.5)
            except Exception as e:
                print(f"[camera-watcher] Error applying preset: {e}", flush=True)
            finally:
                with lock:
                    last_applied[device] = time.monotonic()
                    in_progress.discard(device)

        threading.Thread(target=_worker, daemon=True).start()

    def main():
        fd = inotify_init1(0)
        if fd < 0:
            sys.exit(1)

        libc.inotify_add_watch(fd, b"/dev", IN_CREATE)

        watches = {}
        watched_devs = set()
        for dev in sorted(glob.glob("/dev/video*")):
            if is_real_capture_device(dev):
                apply_preset(dev)
                wd = libc.inotify_add_watch(fd, dev.encode(), IN_OPEN | IN_DELETE_SELF)
                if wd >= 0:
                    watches[wd] = dev
                    watched_devs.add(dev)

        while True:
            try:
                buf = os.read(fd, 2048)
            except Exception:
                break
            if not buf:
                break
            pos = 0
            while pos + 16 <= len(buf):
                wd, mask, cookie, length = struct.unpack_from("iIII", buf, pos)
                pos += 16
                name = ""
                if length > 0:
                    name = buf[pos:pos+length].decode("utf-8", errors="ignore").rstrip("\x00")
                    pos += length

                if mask & IN_CREATE:
                    if name.startswith("video"):
                        dev = f"/dev/{name}"
                        if dev in watched_devs:
                            continue
                        time.sleep(0.5)
                        if is_real_capture_device(dev):
                            new_wd = libc.inotify_add_watch(fd, dev.encode(), IN_OPEN | IN_DELETE_SELF)
                            if new_wd >= 0:
                                watches[new_wd] = dev
                                watched_devs.add(dev)
                            apply_preset(dev)
                elif mask & (IN_DELETE_SELF | IN_IGNORED):
                    dev = watches.pop(wd, None)
                    if dev:
                        watched_devs.discard(dev)
                elif mask & IN_OPEN:
                    dev = watches.get(wd)
                    if dev:
                        apply_preset(dev)

    if __name__ == "__main__":
        main()
  '';

  cam-fix = pkgs.writeShellScriptBin "cam-fix" ''
    echo "Reloading camera settings from preset 1..."
    ${pkgs.cameractrls-gtk4}/bin/cameractrls -d /dev/video0 -c preset=load_1
    echo "Done!"
  '';
in
{
  home.packages = with pkgs; [
    cameractrls-gtk4
    camera-watcher
    cam-fix
  ];

  systemd.user.services.camera-watcher = {
    Unit = {
      Description = "Camera Settings Auto-Persistence Daemon";
      After = [ "graphical-session.target" ];
      PartOf = [ "graphical-session.target" ];
    };

    Service = {
      ExecStart = "${camera-watcher}/bin/camera-watcher";
      Restart = "always";
      RestartSec = "3s";
    };

    Install = {
      WantedBy = [ "graphical-session.target" ];
    };
  };
}
