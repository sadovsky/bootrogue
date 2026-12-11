# Third-party binaries in this directory

`index.html` is part of this project (MIT). The rest is other people's work,
redistributed unmodified, under its own licenses:

| File | What | License | Source |
|---|---|---|---|
| `libv86.js`, `v86.wasm` | v86 x86 emulator 0.5.494 | BSD-2-Clause | https://github.com/copy/v86 |
| `seabios.bin`, `vgabios.bin` | SeaBIOS and its VGA BIOS, as shipped by v86 | LGPL-3.0 | https://www.seabios.org |

`ring0.iso` is built by `make web` and contains:

| Part | License | Source |
|---|---|---|
| GNU GRUB 2.12 (i386-pc) | GPL-3.0-or-later | https://ftp.gnu.org/gnu/grub/grub-2.12.tar.xz |
| `rogue.mod`, this project's module, linked against GRUB | GPL-3.0-or-later as built; source is MIT | `../src/rogue.c` |
| Linux 6.12.121 (`linux-virt`, x86, Alpine 3.22) | GPL-2.0 | https://gitlab.alpinelinux.org/alpine/aports (main/linux-lts), https://kernel.org |
| BusyBox 1.37.0 (`busybox-static`, Alpine 3.22) | GPL-2.0 | https://busybox.net, Alpine aports main/busybox |
| `init` | MIT | `../boot/init` |
