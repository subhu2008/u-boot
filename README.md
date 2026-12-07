# Samsung M55XQ (SM7450) mainline U-Boot

**AI GENERATED README AND INSTRUCTIONS AS PER SUBHAM NAYAK REVIEW**

This branch is upstream U-Boot `main` plus the Samsung Galaxy M55 5G
(SM7450, "Diwali") bring-up.  ABL chainloads U-Boot from the phone's
`recovery` partition, and U-Boot provides a button-only menu that can boot
Android, boot the mainline Linux FIT appended to the U-Boot payload, show
the previous Linux boot's pstore/ramoops records, save that record to the
cache partition with an embedded reader, scan a USB stick for UEFI
applications, or serve a recovery-only fastboot gadget.

## Safety rules

* Flash only the `recovery` partition.
* Never write ABL, XBL, `boot`, `dtbo`, `misc`, `super`, `linux_root`,
  `userdata`, or the recovery backup at `/storage/emulated/0/recovery.img`.
* `linux_root` stays at its tested 1.5 GiB dm-linear extents.  Never
  recreate, reformat or resize it.
* Keep the tested v8r32 image on the phone as the rollback.  Phone staging
  holds only the current image and the rollback image.
* UEFI variables are stored on the USB ESP (`/ubootefi.var`).  The UEFI
  menu only mounts and reads USB filesystems; it never initialises or
  writes UFS.

## Build

Dependencies: an aarch64 GCC cross toolchain, `dtc`, `python3`, `mkimage`
and `dumpimage` (built by U-Boot), and `avbtool.py` for signing.  The Clang
build additionally needs Clang, LLD and `llvm-ar`, `llvm-nm`,
`llvm-objcopy`, `llvm-objdump`, `llvm-strip`, `llvm-readelf`.

The board configuration is split into the generic Qualcomm fragments plus
the M55XQ fragment in `board/qualcomm/`.  Apply them in this order.

GCC build:

```sh
export CROSS_COMPILE=aarch64-linux-gnu-
make O=build qcom_defconfig
make O=build qcom-phone.config
make O=build m55xq.config
make O=build -j"$(nproc)"
```

Clang/ThinLTO build:

```sh
MAKE="make O=build-clang CROSS_COMPILE=aarch64-linux-gnu- \
      CC=clang HOSTCC=clang HOSTCXX=clang++ \
      LD=ld.lld AR=llvm-ar NM=llvm-nm OBJCOPY=llvm-objcopy \
      OBJDUMP=llvm-objdump STRIP=llvm-strip READELF=llvm-readelf"
$MAKE qcom_defconfig
$MAKE qcom-phone.config
$MAKE m55xq.config
$MAKE m55xq-clang.config
$MAKE -j"$(nproc)" LTO_JOBS="$(nproc)"
```

The Android boot-image kernel is `build/u-boot-nodtb.bin`, without an
appended DTB.  ABL supplies the board DTB in its base-DTB slot, and an
appended DTB would take priority and discard ABL's memory-map fixups.

The M55XQ control DTS lives in `arch/arm/dts`
(`sm7450-samsung-m55xq-uboot.dts`, `sm7450.dtsi` and
`m55xq-reserved-memory.dtsi`) and is built by the board configuration.  At
run time U-Boot uses the DTB passed by ABL in its base-DTB slot; keep using
`u-boot-nodtb.bin`, because an appended control DTB would take priority and
discard ABL's memory-map fixups.

## Package the recovery image

`package.sh` performs the complete repack.  It needs:

| Variable | Meaning |
| --- | --- |
| `ORIG` | Stock recovery image used as the layout template (normally `/storage/emulated/0/recovery.img`) |
| `KERNEL` | `u-boot-nodtb.bin` from the build above |
| `MAINLINE` | Linux output directory containing `Image` and `sm7450-samsung-m55xq.dtb` |
| `INITRAMFS` | gzip-compressed cpio initramfs |
| `LINUX_DTB_MDSS_OFF` | Optional mdss-disabled DTB for the isolation configuration |
| `SAVER_KERNEL`, `SAVER_INITRAMFS`, `SAVER_DTB` | Optional pstore-reader payload for `conf-pstore-save`; all three are required together |
| `MKIMAGE`, `DUMPIMAGE` | Tools from the U-Boot build |
| `AVBTOOL`, `AVB_KEY` | `avbtool.py` and the AVB signing key; never commit the key |
| `VERSION`, `OUT`, `BUILD` | Package name and output/build directories |

```sh
VERSION=v8r43 \
ORIG=/path/to/recovery.img \
BUILD=build \
MAINLINE=/path/to/linux/out \
INITRAMFS=/path/to/initramfs.cpio.gz \
LINUX_DTB_MDSS_OFF=/path/to/sm7450-samsung-m55xq-mdss-off.dtb \
SAVER_KERNEL=/path/to/Image.v8r32 \
SAVER_INITRAMFS=/path/to/pstore-reader-initrd.img \
SAVER_DTB=/path/to/m55xq-noramoops.dtb \
./package.sh
```

The script:

1. Compresses the EFI-stub `Image` with `gzip -9 -n` so the FIT stays below
   ABL's base-DTB slot.
2. Builds a FIT with the kernel at `0xaa000000`, the ramdisk at
   `0xac000000` and the DTB at `0xad000000`.  The default configuration is
   the normal DTB; `conf-mdss-off` uses `LINUX_DTB_MDSS_OFF`, and
   `conf-pstore-save` uses the optional saver items above.
3. Appends the FIT at offset `+0x00800000` after `u-boot-nodtb.bin`.
4. Repacks the stock recovery boot image with that payload, an empty
   ramdisk, the board DTB and an empty command line.
5. Signs it with `avbtool add_hash_footer` to the fixed 112070656-byte
   recovery partition size (SHA256_RSA4096, test key, fixed salt,
   rollback index 1) and verifies the footer.
6. Writes `uboot-recovery-$VERSION.img`, `.tar` and `.tar.md5`.

Check that the combined payload stays below the 32 MiB FIT limit and the
`0x01e80000` payload limit enforced by `m55xq_bootmainline`.

## Flash

Only the recovery partition is written.

Odin: use `uboot-recovery-$VERSION.tar.md5` in the AP slot.  The user runs
Odin; do not automate the flash.

On-device, with the image copied to
`/storage/emulated/0/m55xq-uboot/`:

```sh
su -c 'dd if=/storage/emulated/0/m55xq-uboot/uboot-recovery-v8r43.img \
    of=/dev/block/by-name/recovery bs=4096 && sync'
su -c 'dd if=/dev/block/by-name/recovery bs=4096 count=27361 | sha256sum'
```

The read-back SHA256 must equal the image SHA256.

Rollback:

```sh
su -c 'sh /storage/emulated/0/m55xq-uboot/flash-v8r32.sh'
```

## Button menu

Buttons: Vol Up = Up, Vol Down = Down, Power = Enter.  UART5 is optional.
The menu is the only countdown; there is no separate U-Boot bootdelay.

| Entry | Action |
| --- | --- |
| 1 | Boot Android |
| 2 | Boot linux |
| 3 | Samsung download mode |
| 4 | U-Boot diagnostics |
| 5 | UFS diagnostics (read-only) |
| 6 | Power off |
| 7 | USB diagnostics (`usb reset`) |
| 8 | Fastboot (recovery only) |
| 9 | UEFI boot menu |
| 10 | Dump environment |
| 11 | PStore previous boot log (read-only display) |
| 12 | Boot linux (initcall debug) |
| 13 | Boot linux (mdss off) |
| 14 | Boot linux (mdss off, initcall debug) |
| 15 | Save pstore to cache |

Entry 2 is exactly `Boot linux` and entry 6 is `Power off`; existing entry
numbers never change.

## Test and capture

1. Power the phone off completely, then hold Vol Up + Power for the U-Boot
   menu.
2. Select entry 2 and let the boot run for at least 20 seconds.  The v8r43
   Linux DTB adds the SCM, SMEM and TCSR nodes, so this boot should bring
   up arm-smmu and msm-mdss.  If the panel stays dark, continue with the
   capture steps.
3. If it stops, warm-reset with Power + Vol Down immediately.  Do not cold
   power-off first: ramoops lives in DRAM and a cold boot destroys the
   record.
4. Optionally select entry 11 to read the record on the panel.  This is a
   non-destructive DRAM display and does not consume the record.
5. Select entry 15 and wait for `cache path: /cache/pstore-v5-*` and
   `cache: synced and unmounted`.  The saver kernel is booted from the FIT
   in DRAM; U-Boot itself never initialises UFS or writes cache.  The
   reader writes only the GPT `cache` partition (`sda31`), never Debian
   root, `super`, `linux_root` or `userdata`.
6. Reset with Power + Vol Down, select entry 1 to boot Android, and copy
   the capture out as root: `su -c 'cp -r /cache/pstore-v5-* /sdcard/'`.
7. Do not boot entry 2 or another Linux entry between the crash and entry
   15; a new kernel overwrites the ramoops region.

Fastboot fallback without reflashing: entry 8 exposes only the recovery
partition through the board allowlist; `fastboot oem run` can still set a
diagnostic command line, for example:

```sh
fastboot oem run:'setenv b console=tty0 loglevel=8 initcall_debug'
fastboot oem run:'setenv b ${b} initcall_blacklist=clk_disable_unused'
fastboot oem run:'setenv mainline_bootargs ${b} panic=0'
fastboot oem run:'run mainline'
```

Any phone button aborts the fastboot session.
