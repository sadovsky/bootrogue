#!/bin/sh
# Fetch and build everything the Makefile expects under .tools/, without root:
# Ubuntu packages are unpacked into a private prefix, and GRUB 2.12 is built
# from source for i386-pc. Takes a few minutes.
set -eu
T="$(cd "$(dirname "$0")/.." && pwd)/.tools"
mkdir -p "$T/debs" "$T/root" "$T/src" "$T/kernel"

cd "$T/debs"
apt-get download bison flex m4 xorriso libisoburn1 libisofs6 libburn4 libjte2 \
    mtools busybox-static qemu-system-x86 qemu-system-common qemu-system-data \
    seabios libpmem1 libfdt1 librdmacm1 libibverbs1 libslirp0 liburing2 \
    libndctl6 libdaxctl1 libnl-route-3-200 libnl-3-200
for d in *.deb; do dpkg -x "$d" "$T/root"; done

# Any kernel will do for the demo; this grabs the newest 5.15 generic one.
K=$(apt-cache search --names-only '^linux-image-unsigned-5\.15\.0-[0-9]+-generic$' \
    | sort -V | tail -1 | cut -d' ' -f1)
apt-get download "$K"
dpkg -x "$K"_*.deb "$T/kernel"
cp "$T"/kernel/boot/vmlinuz-* "$T/../boot/vmlinuz"

# For the browser build (make web): the v86 emulator and its BIOS images, and
# a 32-bit kernel and busybox from Alpine, since v86 emulates a 32-bit PC.
mkdir -p "$T/web32/k" "$T/web32/b" "$T/web32/v86"
cd "$T/web32"
A=https://dl-cdn.alpinelinux.org/alpine/v3.22/main/x86
for pkg in linux-virt busybox-static; do
    f=$(curl -sf "$A/" | grep -o "$pkg-[0-9][^\"]*\.apk" | head -1)
    curl -sfLO "$A/$f"
done
tar xzf linux-virt-*.apk -C k 2>/dev/null
tar xzf busybox-static-*.apk -C b 2>/dev/null
cd v86
npm pack v86 --silent && tar xzf v86-*.tgz
for f in seabios.bin vgabios.bin; do
    curl -sfLO "https://raw.githubusercontent.com/copy/v86/master/bios/$f"
done

export PATH="$T/root/usr/bin:$PATH"
export LD_LIBRARY_PATH="$T/root/usr/lib/x86_64-linux-gnu:$T/root/lib/x86_64-linux-gnu"
export BISON_PKGDATADIR="$T/root/usr/share/bison" M4="$T/root/usr/bin/m4"

cd "$T/src"
[ -f grub-2.12.tar.xz ] || curl -sSfLO https://ftp.gnu.org/gnu/grub/grub-2.12.tar.xz
[ -d grub-2.12 ] || tar xf grub-2.12.tar.xz
# The 2.12 tarball shipped without this generated file.
echo 'depends bli part_gpt' > grub-2.12/grub-core/extra_deps.lst
mkdir -p build-pc && cd build-pc
../grub-2.12/configure --prefix="$T/grub" --with-platform=pc --target=i386 \
    --disable-werror --disable-nls --disable-grub-mkfont \
    --disable-device-mapper --disable-libzfs
make -j"$(nproc)"
make install
echo "Done. Now run: make && make run"
