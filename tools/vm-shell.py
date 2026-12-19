"""Boots an Arctic image with the serial console on a socket and runs shell
commands in the development shell (arctic#) that arctic-init keeps there.

usage: python tools/vm-shell.py [--iso FILE] [--append "kernel params"] [--after SECONDS]
                                [--put LOCAL:REMOTE] [--keep] "command" ["command" ...]

--put copies a local file into the VM (base64 over the console) before the commands.

Each command's output is printed. The VM is stopped at the end unless --keep.
--attach uses the VM a --keep run left: no boot, the console only, the VM
stays. One VM, then a rebuilt DLL tried in seconds:
    python tools/vm-shell.py --keep --disk tests.img "#wait 1"
    python tools/vm-shell.py --attach --put x.dll:/tmp/x.dll "mount --bind ..." "#wait 20"
"""
import argparse
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = os.path.join(ROOT, "tools", "qemu", "qemu-system-x86_64.exe")
PORT = 4461

parser = argparse.ArgumentParser()
parser.add_argument("--iso", default=os.path.join(ROOT, "out", "arctic-local.iso"))
parser.add_argument("--append", default="")
parser.add_argument("--kernel", help="a vmlinuz to boot in place of the image's (with --append)")
parser.add_argument("--after", type=int, default=60, help="seconds to let it boot first")
parser.add_argument("--keep", action="store_true")
parser.add_argument("--attach", action="store_true", help="the VM a --keep run left: its console, no boot")
parser.add_argument("--timeout", type=float, default=6, help="seconds to read after each command")
parser.add_argument("--port", type=int, default=int(os.environ.get("VM_SHELL_PORT", "4461")),
                    help="the console's port (--attach after a chardev-change; VM_SHELL_PORT)")
parser.add_argument("--memory", type=int, default=4096, help="MB of RAM")
parser.add_argument("--put", action="append", default=[], help="LOCAL:REMOTE")
parser.add_argument("--password", default="0000",
                    help="the password of the Linux gate, which the development console asks for")
parser.add_argument("--disk", action="append", default=[], help="a raw disk image attached as an internal disk")
parser.add_argument("--stick", action="append", default=[], help="a raw disk image attached as a USB stick")
parser.add_argument("--monitors", type=int, default=1, help="how many monitors the card has (virtio-gpu above one)")
parser.add_argument("--sound", action="store_true", help="an HD Audio card that plays through this PC's speakers")
parser.add_argument("commands", nargs="*")
args = parser.parse_args()
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
PORT = args.port

# kernel-irqchip=on as vm-test.py: with off, WinHvPlatform on KVM stops the VM
# at once ("WHPX: Unexpected VP exit code 5", 2026-11-22)
cmd = [QEMU, "-accel", "whpx,kernel-irqchip=on", "-accel", "tcg", "-m", str(args.memory), "-smp", "4",
       "-drive", "if=none,id=cd,media=cdrom,format=raw,readonly=on,file=" + args.iso,
       "-device", "ide-cd,drive=cd,bootindex=1", "-display", "gtk", "-name", "Arctic",
       "-device", "qemu-xhci,id=xhci", "-device", "usb-tablet", "-device", "usb-kbd",  # a USB keyboard, as real PCs have: the kernel repeats its keys
      
       "-serial", "tcp:127.0.0.1:%d,server=on,wait=on" % PORT,
       "-qmp", "tcp:127.0.0.1:4455,server=on,wait=off"]  # for tools/vmscript.py meanwhile
# One monitor is the standard VGA card, which is what a plain PC has; more
# than one needs virtio-gpu, whose heads QEMU shows as separate monitors.
if args.monitors > 1:
    cmd += ["-device", "virtio-gpu-pci,id=gpu,max_outputs=%d" % args.monitors, "-vga", "none"]
else:
    cmd += ["-vga", "std"]

if args.sound:
    cmd += ["-audiodev", "dsound,id=snd0", "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd0"]
for disk in args.disk:
    cmd += ["-drive", "if=virtio,format=raw,file=" + os.path.abspath(disk)]
for i, stick in enumerate(args.stick):
    cmd += ["-drive", "if=none,id=stick%d,format=raw,file=%s" % (i, os.path.abspath(stick)),
            "-device", "usb-storage,drive=stick%d,bus=xhci.0,removable=on" % i]
if args.append:
    kdir = os.path.join(ROOT, "out", "test-local", "kernel")
    os.makedirs(kdir, exist_ok=True)
    subprocess.run(["C:/Program Files/7-Zip/7z.exe", "e", "-y", "-bso0", "-o" + kdir, args.iso,
                    "arctic/vmlinuz", "arctic/initrd.img"], check=True)
    cmd += ["-kernel", args.kernel or os.path.join(kdir, "vmlinuz"), "-initrd", os.path.join(kdir, "initrd.img"),
            "-append", "console=ttyS0,115200 loglevel=6 arctic.dev=1 " + args.append]
vm = None
if not args.attach:
    vm = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                          stderr=open(os.path.join(ROOT, "out", "test-local", "qemu-shell.log"), "w"))
for _ in range(50):
    try:
        sock = socket.create_connection(("127.0.0.1", PORT))
        break
    except OSError:
        time.sleep(0.2)
else:
    sys.exit("no VM console on port %d%s" % (PORT, " (is the --keep VM still running?)" if args.attach else ""))
sock.settimeout(0.5)
log = open(os.path.join(ROOT, "out", "test-local", "shell-serial.log"), "ab" if args.attach else "wb")


def read_for(seconds):
    data = b""
    end = time.time() + seconds
    while time.time() < end:
        try:
            chunk = sock.recv(65536)
            if not chunk:
                break
            data += chunk
            log.write(chunk)
        except socket.timeout:
            pass
    return data.decode("utf-8", "replace")


boot = read_for(1 if args.attach else args.after)
if args.attach:
    sock.sendall(b"\n")
    boot += read_for(1)
# The development console asks for the Linux gate's password before it gives
# the shell (docs/linux-gate.md, section 7); with the password off it asks
# for Enter, which the same line answers.
if "підсистеми Linux" in boot and "arctic#" not in boot:
    sock.sendall(args.password.encode() + b"\n")
    answer = read_for(5)
    print("### the development console: " +
          ("the password was not taken" if "Неправильний пароль" in answer else "unlocked"))

for spec in args.put:
    local, remote = spec.rsplit(":", 1)
    import base64
    data = base64.encodebytes(open(local, "rb").read()).decode()
    sock.sendall(("busybox base64 -d > '%s' <<'__END__'\n" % remote).encode())
    for i in range(0, len(data), 4096):
        sock.sendall(data[i:i + 4096].encode())
        read_for(0.05)
    sock.sendall(b"__END__\n")
    read_for(3)
    print("### put %s -> %s" % (local, remote))
for c in args.commands:
    if c.startswith("#wait "):  # only read the console for that many seconds
        print(read_for(float(c.split()[1])))
        continue
    sock.sendall(c.encode() + b"\n")
    print("### " + c)
    print(read_for(args.timeout))
if vm and not args.keep:
    vm.kill()
sock.close()
