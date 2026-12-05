# Minder — Clean-Room C++17 Android Binder IPC Driver (Linux & BSD)

[![CI](https://github.com/jimedranddotorg/minder/actions/workflows/ci.yml/badge.svg)](https://github.com/jimedranddotorg/minder/actions/workflows/ci.yml)
[![Release](https://github.com/jimedranddotorg/minder/actions/workflows/release.yml/badge.svg)](https://github.com/jimedranddotorg/minder/actions/workflows/release.yml)
[![Version](https://img.shields.io/badge/version-2.0.0-blue.svg)](https://github.com/jimedranddotorg/minder/releases)
[![License](https://img.shields.io/badge/license-GPL--2.0--only%20%2F%20BSD--3--Clause-green.svg)](LICENSE)

**Minder** ([github.com/jimedranddotorg/minder](https://github.com/jimedranddotorg/minder))
is a soft-fork of `choff/anbox-modules` replacing the legacy out-of-tree
binder module with a clean-room, freestanding **C++17** re-engineering of the
Linux 7.3.7 Rust Binder architecture (`drivers/android/binder/`), designed to
compile and ship cleanly as raw source, standalone kernel modules, DKMS,
openSUSE KMP, multi-distro RPMs, Debian DKMS, and BSD `.pkg`/`.tgz` packages.

```sh
git clone https://github.com/jimedranddotorg/minder.git
cd minder
```

Prebuilt Linux kernel module tarballs, BSD `.pkg`/`.tgz` archives, `.deb`, and
`.rpm` packages are published at
[github.com/jimedranddotorg/minder/releases](https://github.com/jimedranddotorg/minder/releases).

---

## Architecture

Minder enforces a strict boundary between a portable, OS-independent C++17
engine and pure C11 OS Platform Abstraction Layers (PALs):

```text
  +------------------------------------------------------------------------+
  |  include/minder_uapi.h   - Linux + BSD ioctl / command / return ABI     |
  |  include/minder_core.h   - Pure C ABI entrypoints (open, ioctl, mmap)  |
  |  include/minder_pal.h    - Pure C OS Platform Abstraction contract     |
  +------------------------------------------------------------------------+
                                      ^
                                      | Pure C ABI (zero C++ runtime)
                                      v
  +------------------------------------------------------------------------+
  |  core/*.hpp, core/*.cpp  (Freestanding C++17 Engine)                   |
  |  - Context manager, Process, Thread, Node, NodeRefInfo, Transaction     |
  |  - RangeAllocator & Allocation (scatter-gather, buffer/fd/fixup)        |
  |  - Freezing (BR_FROZEN_BINDER / TF_UPDATE_TXN) & Death notifications    |
  |  - Oneway spam detection + generic netlink & extended error reporting   |
  |  - Zero OS headers, zero STL, zero exceptions, zero RTTI/vtables,       |
  |    zero global .init_array constructors, zero __cxa_* / __gxx_* symbols |
  +------------------------------------------------------------------------+
          |               |             |            |            |
          v               v             v            v            v
     pal/linux/     pal/freebsd/   pal/netbsd/  pal/openbsd/ pal/dragonfly/
   Linux 6.1–7.3+   FreeBSD cdev  NetBSD uao/   OpenBSD uvm   DragonFly
    (minder.ko +    cdev_pager    fd_clone +    pseudo-dev   dev_ops +
   binder_linux)   + Linuxulator  COMPAT_LINUX  + kqueue     vm_object
```

Plus `pal/userspace/` + `tests/test_minder.cpp` for standalone host execution
with GCC, Clang, AddressSanitizer, LeakSanitizer, and UndefinedBehaviorSanitizer.

---

## Key Features & Linux 7.3.7 Parity

- **Binder protocol & UAPI compatibility:** `BC_*` / `BR_*` commands, `FLAT_BINDER_OBJECT`,
  `HANDLE`, `FD`, `FDA`, `PTR`, `BC_FREE_BUFFER`, `BC_INCREFS` / `BC_ACQUIRE` /
  `BC_RELEASE` / `BC_DECREFS`, `BC_REQUEST_DEATH_NOTIFICATION`, `BR_DEAD_BINDER`,
  `BR_SPAWN_LOOPER`, `BR_TRANSACTION_PENDING_FROZEN`, `TF_ONE_WAY`, `TF_UPDATE_TXN`,
  `BINDER_FREEZE`, `BINDER_GET_FROZEN_INFO`, `BINDER_ENABLE_ONEWAY_SPAM_DETECTION`,
  `BINDER_GET_EXTENDED_ERROR`, `BINDER_SET_CONTEXT_MGR_EXT`, `BINDER_GET_NODE_DEBUG_INFO`,
  `BINDER_GET_NODE_INFO_FOR_REF`.
- **Kernel module identity (`Linux`):** Builds **`minder.ko`** with
  `MODULE_ALIAS("binder_linux")` so existing tooling calling `modprobe binder_linux`
  loads Minder transparently.
- **Compiler support:** Builds with both **GCC** (`g++`) and **Clang/LLVM**
  (`clang++`), automatically matching the target kernel's `CONFIG_CC_IS_CLANG`.
- **Diagnostics:**
  - Linux: `binderfs` control/device nodes, debugfs stats/state/transactions/proc logs,
    generic netlink spam reports (`MINDER_GENL_NAME`), and tracepoints.
  - FreeBSD / NetBSD / DragonFly BSD: `sysctl debug.minder.{debug_mask,stats,state,transactions}`
    (or `kern.minder.*` on NetBSD).

---

## Repository Layout

- [include/](include/) — C UAPI & PAL contract headers (`minder_uapi.h`, `minder_pal.h`, `minder_core.h`)
- [core/](core/) — Freestanding C++17 binder engine
- [pal/linux/](pal/linux/) — Linux 6.1–7.3+ C11 PAL, binderfs, shrinker, trace, netlink, Kbuild helpers
- [pal/freebsd/](pal/freebsd/) — FreeBSD `<bsd.kmod.mk>` module + `cdev_pager` + Linuxulator ioctl compat
- [pal/netbsd/](pal/netbsd/) — NetBSD `<bsd.kmodule.mk>` module + UVM `uao` + `fd_clone` + `COMPAT_LINUX`
- [pal/openbsd/](pal/openbsd/) — OpenBSD static `pseudo-device minder` + `libminder_core.a`
- [pal/dragonfly/](pal/dragonfly/) — DragonFly BSD `<bsd.kmod.mk>` module + `vm_object` + `devfs`
- [pal/userspace/](pal/userspace/) & [tests/](tests/) — Host simulation PAL and 11-group C++17 test suite
- [packaging/](packaging/) — Hybrid Linux tarball installer (`tarball/`) & native BSD `.pkg`/`.tgz` builder (`bsd/`)
- [scripts/](scripts/) — Release helper, version sync (`2.0.0`), tarball & kernel build helpers
- [.github/workflows/](.github/workflows/) — CI verification, multi-distro/multi-arch kmod matrix, BSD VM builds & release automation
- [config/](config/) — Boot autoload (`minder.conf`) and permissions udev rules (`99-minder.rules`)
- [src-rpm/](src-rpm/) — RPM packaging for openSUSE, ALT Linux, PCLinuxOS, Mageia/OpenMandriva/ROSA, and generic RPM
- [debian/](debian/) — Debian / Ubuntu `minder-dkms` packaging

---

## Building & Installing on Linux

### 1. Prerequisites

Ensure kernel headers (`linux-headers` / `kernel-devel`), `make`, and a C++
compiler matching your kernel (`g++` for GCC kernels, `clang++` for LLVM kernels)
are installed.

### 2. Standalone Raw Source Compilation

```sh
# Build against the running kernel (auto-selects g++ or clang++ from KDIR/.config)
make modules

# Optional: explicitly specify kernel headers or LLVM=1
make KDIR=/lib/modules/6.12.0/build LLVM=1 modules

# Install minder.ko, /etc/modules-load.d/minder.conf, and udev rules
sudo make install
sudo modprobe minder   # or: sudo modprobe binder_linux
```

### 3. Linux Module Parameters & `binderfs`

Supported parameters (`modinfo minder`):
- `devices="binder,hwbinder,vndbinder"` — comma-separated static or binderfs device names
- `static_devices=1` (bool/uint) — also register static misc/char devices when binderfs is present
- `fs_name="binder"` — `binderfs` mount device prefix
- `debug_mask=0` — runtime debug logging bitmask

Mount `binderfs` manually if your init/container manager does not mount it:

```sh
sudo mkdir -p /dev/binderfs
sudo mount -t binder binder /dev/binderfs
```

### 4. Prebuilt Hybrid Kernel Module Tarballs (`install.sh` / `uninstall.sh`)

Download a matching `minder-kmod-<version>-<target>-<arch>-<kver>.tar.xz`
archive from GitHub Releases (or build one locally via `make kmod-tarball`):

```sh
tar -xf minder-kmod-2.0.0-<target>-<arch>-<kver>.tar.xz
cd minder-kmod-2.0.0-<target>-<arch>-<kver>
sudo ./install.sh
```

- Installs `prebuilt/minder.ko` directly if `uname -r` matches vermagic;
  otherwise automatically compiles from bundled `src/` against
  `/lib/modules/$(uname -r)/build` (`--binary-only` disables source fallback,
  `--source-only` forces local rebuild, `--force` overrides vermagic check).
- Auto-detects host kernel module compression (`.ko.zst`, `.ko.xz`, `.ko.gz`,
  or plain `.ko`) or accepts `--compress auto|none|zst|xz|gz`.
- Supports local Secure Boot MOK signing before compression:
  `sudo ./install.sh --sign-key MOK.priv --sign-cert MOK.der`.
- Remove cleanly with `sudo ./uninstall.sh` (`--all-kernels`, `--keep-config`).

### 5. DKMS Installer Script

```sh
sudo ./INSTALL.sh
# To remove cleanly:
sudo ./UNINSTALL.sh
```

### 6. Debian / Ubuntu (`minder-dkms`)

```sh
dpkg-buildpackage -us -uc -b
sudo apt install ../minder-dkms_2.0.0-1_all.deb
```

### 7. RPM Distributions (`src-rpm/`)

Generate a clean raw-source tarball in `dist/` first:

```sh
make tarball   # creates dist/minder-2.0.0.tar.gz and .tar.xz
```

See [src-rpm/README.md](src-rpm/README.md) and distro-specific guides:
- **openSUSE (KMP & DKMS):** [src-rpm/opensuse/](src-rpm/opensuse/)
- **ALT Linux (`kernel-source-minder`, `kernel-modules-minder`, `minder-dkms`):** [src-rpm/altlinux/README.md](src-rpm/altlinux/README.md)
- **PCLinuxOS (`dkms-minder`, SysVinit / `/etc/modprobe.preload.d/minder`, zero systemd):** [src-rpm/pclinuxos/README.md](src-rpm/pclinuxos/README.md)
- **Mageia / OpenMandriva Lx / ROSA (`dkms-minder`):** [src-rpm/mandriva-family/README.md](src-rpm/mandriva-family/README.md)
- **Generic Vendor-Macro-Free RPM (`minder-dkms`, `minder-source`):** [src-rpm/generic/README.md](src-rpm/generic/README.md)

---

## GitHub Actions CI & Release Automation

- **CI ([.github/workflows/ci.yml](.github/workflows/ci.yml)):** Runs host GCC/ASan+UBSan/Clang tests, freestanding ELF/symbol checks, `shellcheck`/`bash -n`, YAML & BSD manifest validation, RPM/DEB validation, and staged `install.sh`/`uninstall.sh` tests on `x86_64` and `arm64`.
- **Linux Kernel Module Matrix ([.github/workflows/build-kmod.yml](.github/workflows/build-kmod.yml)):** Callable and manually dispatchable multi-distro, gaming-kernel (CachyOS, XanMod, Liquorix), and upstream kernel.org (`6.1`, `6.6`, `6.12`, `latest`) builder across `x86_64`, `arm64`, `riscv64`, `s390x`, `ppc64le`, `ppc64`, `loongarch64`, `arm`, and `mips64el`.
- **BSD Packages Workflow ([.github/workflows/build-bsd.yml](.github/workflows/build-bsd.yml)):** Builds native BSD packages in QEMU VMs (`vmactions`) for **FreeBSD**, **DragonFly BSD**, **NetBSD**, and **OpenBSD** using [packaging/bsd/build-bsd-pkg.sh](packaging/bsd/build-bsd-pkg.sh).
- **Release Workflow ([.github/workflows/release.yml](.github/workflows/release.yml)) & Helper ([scripts/release-helper.sh](scripts/release-helper.sh)):**
  - Versioning starts at **`2.0.0`** using bare semver tags **without** a leading `v` prefix (e.g. `2.0.0`, `2.0.1`).
  - **Cutting a release from GitHub Actions UI (`workflow_dispatch`) after any Git update:**
    Enter an explicit `release_number` (e.g. `2.0.1`) OR leave `release_number` blank and choose `bump: patch | minor | major | current`. With `commit_and_tag: true`, `prepare-source` syncs all version files, commits `[skip ci]` to the branch, pushes the bare git tag, and triggers all Linux, DEB, RPM, and BSD builds from that exact commit.
  - **Cutting a release manually from CLI:**
    ```sh
    ./scripts/release-helper.sh prepare 2.0.1
    git commit -m "chore(release): prepare Minder 2.0.1"
    git tag -a 2.0.1 -m "Minder 2.0.1"
    git push origin HEAD 2.0.1
    ```
  - Produces hybrid Linux kmod tarballs, raw source tarballs, **FreeBSD / DragonFly / NetBSD / OpenBSD `.pkg` (and `.tgz`) packages**, `minder-dkms_*.deb`/`.dsc`, RPM/SRPM packages across all supported RPM families, `SHA256SUMS.txt`, and GitHub Artifact Attestations.

---

## Building & Installing on BSD Kernels

Prebuilt release packages (`.pkg`, plus native `.tgz` aliases for NetBSD/OpenBSD `pkg_add`) are attached to GitHub Releases and can also be packaged locally with `./scripts/release-helper.sh bsd-pkg <freebsd|dragonfly|netbsd|openbsd>`:

- **FreeBSD:**
  ```sh
  # Install release package:
  sudo pkg add minder-kmod-2.0.0-freebsd-*.pkg
  sudo kldload /boot/modules/minder.ko
  # Or build from raw source:
  cd pal/freebsd && make && sudo kldload ./minder.ko
  ```
  Exposes `/dev/binder`, `/dev/hwbinder`, `/dev/vndbinder`, `/dev/binder-control`
  (accepting both native BSD ioctls and FreeBSD Linuxulator ioctls) and
  `sysctl debug.minder`. If you upgrade your FreeBSD kernel later, run
  `sudo /usr/local/sbin/minder-freebsd-rebuild`.

- **DragonFly BSD:**
  ```sh
  # Install release package:
  sudo pkg add minder-kmod-2.0.0-dragonfly-*.pkg
  sudo kldload /boot/modules.local/minder.ko
  # Or build from raw source:
  cd pal/dragonfly && make && kldload ./minder.ko
  ```
  If you upgrade DragonFly later, run `sudo /usr/local/sbin/minder-dragonfly-rebuild`.

- **NetBSD:**
  ```sh
  # Install release package (.tgz for pkg_add; identical .pkg copy also shipped):
  pkg_add minder-kmod-2.0.0-netbsd-*.tgz
  modload minder
  # Or build from raw source:
  cd pal/netbsd && make && modload ./minder.kmod
  ```
  Creates `/dev/binder` nodes compatible with native and `COMPAT_LINUX` binaries
  and `sysctl kern.minder`.

- **OpenBSD:**
  ```sh
  # Install release package containing libminder_core.a + C11 PAL sources:
  doas pkg_add minder-kmod-2.0.0-openbsd-*.tgz
  doas /usr/local/sbin/minder-openbsd-integrate
  ```
  Then follow [pal/openbsd/README.md](pal/openbsd/README.md) to enable
  `pseudo-device minder` in your kernel config and create `/dev/{binder,hwbinder,vndbinder,binder-control}`.

---

## Running Host Verification Tests

No kernel headers are needed to run the userspace test suite (`tests/test_minder.cpp`),
which exercises UAPI layouts, range allocator, context manager, synchronous/nested
transactions, scatter-gather & FD passing, security context lookups, oneway spam &
netlink reporting, freezing & `TF_UPDATE_TXN`, death notifications & thread unwind,
extended errors, shrinker reclaim, and debug formatting:

```sh
make test        # GCC (-O2 -Wall -Wextra -Werror)
make test-asan   # GCC with AddressSanitizer + LeakSanitizer + UBSan
make test-clang  # Clang++ (-O2 -Wall -Wextra -Werror)
```

---

## Verifying Release Provenance & Checksums

```sh
sha256sum -c SHA256SUMS.txt
gh attestation verify minder-kmod-*.tar.xz -R jimedranddotorg/minder
```

---

## Licensing & Attribution

- **[include/](include/)**, **[core/](core/)**, **[pal/userspace/](pal/userspace/)**, **[tests/](tests/):** Dual-licensed `GPL-2.0-only OR BSD-3-Clause`.
- **BSD PALs ([pal/freebsd/](pal/freebsd/), [pal/netbsd/](pal/netbsd/), [pal/openbsd/](pal/openbsd/), [pal/dragonfly/](pal/dragonfly/)):** `BSD-3-Clause`.
- **[pal/linux/](pal/linux/) & linked `minder.ko`:** `GPL-2.0-only` (see [LICENSE](LICENSE)).
- **Maintainer:** James Ed Randson `<jimedrand@disroot.org>`.
- Soft-fork inspired by `choff/anbox-modules`, modeled cleanly after Linux 7.3.7 Rust Binder (`drivers/android/binder/`).
