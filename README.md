# DESCENT TO RING 0

A roguelike that runs inside the GRUB bootloader. The stairs on level 5 are
how you boot your kernel.

![Fighting a segfault on level 4, in the GRUB console](docs/dungeon.png)

Take the stairs on the last level, and only then:

![Linux booted, reporting the dungeon run](docs/booted.png)

It is a real GRUB module (`rogue.mod`, about 15 KB) that adds a `rogue`
command. The command returns success only if you take the stairs on the last
level, so `grub.cfg` can gate the boot on it:

```
menuentry "Linux (it is at the bottom of a dungeon)" {
    if rogue; then
        linux /boot/vmlinuz rogue.turns=$rogue_turns rogue.kills=$rogue_kills
        initrd /boot/initrd.img
        boot
    else
        echo "You $rogue_result on level $rogue_depth. The kernel remains unbooted."
    fi
}
```

Die or give up and you are back at the menu. Your score rides into Linux on
the kernel command line.

## Play it in a browser

**https://manvsmidi.com/play/bootrogue/** runs the same GRUB and the same
module on an emulated PC ([v86](https://github.com/copy/v86)). Win, and a
32-bit Linux boots in the tab.

## Play it locally

```
tools/setup.sh     # once: fetches QEMU, builds GRUB 2.12 into .tools/ (no root)
make               # builds rogue.mod and build/ring0.iso
make run           # play in this terminal over the emulated serial port
make run-gui       # or in a QEMU window, with color
tools/bot.py       # or watch a bot try to boot the machine
```

In `make run`, Ctrl-A then X quits QEMU.

Keys: `hjkl` or arrows move, `yubn` diagonals, walk into things to attack,
`q` quaff fsck, `r` read a man page, `>` take the stairs, `?` help, Esc give up.

## What is down there

| Depth | Place      | Residents                               |
|-------|------------|-----------------------------------------|
| 1     | MBR        | bit rot, zombie processes               |
| 2     | core.img   | orphaned inodes, segfaults              |
| 3     | /boot/grub | race conditions (fast), deadlocks       |
| 4     | initramfs  | bad sectors                             |
| 5     | vmlinuz    | OOM killers, and the KERNEL PANIC       |

Levels are random rooms and corridors with line-of-sight fog. Kills raise
your privilege level. `rogue --seed=N` fixes the dungeon; `rogue --depth=N`
changes how far down the kernel is.

## How it works

- `src/rogue.c` is the whole game. It draws through GRUB's terminal layer, so
  it works on the VGA console (in color), on gfxterm, and over serial.
- The Makefile compiles it out of tree with the same code generation flags as
  GRUB's own modules, then uses GRUB's `genmoddep.awk` and `genmod.sh` to turn
  it into a loadable `.mod`. `rogue: rogue` in `command.lst` makes GRUB load
  it on first use.
- `boot/grub.cfg` is the menu; `boot/init` is a tiny busybox userspace that
  proves Linux came up.
- `tools/bot.py` boots the ISO headless, parses the serial terminal, plays
  the game, and checks that the kernel booted afterwards.

## The browser build

`make web` fills `web/` with a static site: `index.html`, the v86 emulator,
and `ring0.iso` with a 32-bit kernel behind the stairs (v86 has no 64-bit
CPU). `tools/bot.py --v86` runs the bot against it under Node. `web/` is
checked in, binaries included, so it can be hosted without the toolchain; see
`web/NOTICE.md` for what those binaries are and where their source lives.

## Putting it on a real machine

Please think twice. If you still want to:

- A GRUB module only loads into the GRUB it was built for: same version, same
  platform. This builds for GRUB 2.12 on BIOS (`i386-pc`). A UEFI machine
  needs an `x86_64-efi` build, and Secure Boot will refuse an unsigned module.
- Copy `build/rogue.mod` to `/boot/grub/i386-pc/`, and add the menu entry
  above to `/etc/grub.d/40_custom` with your real `linux` and `initrd` lines.
- Keep an ordinary menu entry next to it. Permadeath is funnier when it is
  optional.

`build/ring0.iso` is a normal hybrid image, so writing it to a USB stick and
booting that is the safe way to try it on hardware.

## License

MIT; see [LICENSE](LICENSE). One wrinkle: GRUB is GPLv3+ and refuses to load a
module that does not declare a GPL-compatible license, so the module declares
`GPLv3+`. MIT is GPL-compatible, so the source here is MIT, while a compiled
`rogue.mod` (which links against GRUB) is effectively under GPLv3+.
