# Minder on OpenBSD (Static Pseudo-Device)

OpenBSD does not load untrusted dynamic kernel modules by default (`securelevel`).
Minder integrates directly into the OpenBSD kernel build tree as a static
`pseudo-device minder` linked against a freestanding `libminder_core.a` archive.

## 1. Build `libminder_core.a`

```sh
cd pal/openbsd
make -f Makefile.core
```

This compiles `../../core/*.cpp` with `clang++ -std=gnu++17 -ffreestanding -fno-exceptions -fno-rtti` and produces `libminder_core.a` with zero C++ runtime symbols.

## 2. Integrate into `/usr/src/sys`

1. Copy sources into `/usr/src/sys/dev/minder/`:

   ```sh
   doas mkdir -p /usr/src/sys/dev/minder
   doas cp -r ../../include ../../core/* pal/openbsd/* /usr/src/sys/dev/minder/
   ```

2. Add the fragment in `files.minder` to `/usr/src/sys/conf/files`.

3. Register `cdev_minder_init(NMINDER, minder)` in your architecture's `conf.c`
   (e.g. `sys/arch/amd64/amd64/conf.c`) and include `cdev_decl(minder);`.

4. Add to your kernel config (e.g. `sys/arch/amd64/conf/GENERIC`):

   ```text
   pseudo-device minder
   makeoptions CPPFLAGS+="-I$S/dev/minder/include -I$S/dev/minder -DMINDER_KERNEL=1 -DMINDER_OS_OPENBSD=1"
   makeoptions LIBMINDER="$S/dev/minder/libminder_core.a"
   ```

5. Link `$(LIBMINDER)` into the kernel `Makefile.${MACHINE}` link line, then
   build and install the kernel via standard `config` + `make`.

## 3. Create Device Nodes

Replace `<MAJOR>` with the major number assigned to `cdev_minder_init` in `conf.c`:

```sh
doas mknod -m 0666 /dev/binder         c <MAJOR> 0
doas mknod -m 0666 /dev/hwbinder       c <MAJOR> 1
doas mknod -m 0666 /dev/vndbinder      c <MAJOR> 2
doas mknod -m 0600 /dev/binder-control c <MAJOR> 3
```
