# Minder on PCLinuxOS (SysVinit + DKMS)

PCLinuxOS boots with SysVinit and preloads kernel modules via
`/etc/modprobe.preload.d/` rather than unit-based loaders. The
`dkms-minder.spec` package contains zero systemd dependencies or macros and
installs `/etc/modprobe.preload.d/minder` alongside udev rules.

## Prerequisites

```sh
su -
apt-get update
apt-get install dkms task-c++-devel kernel-devel rpm-build
```

## Build & Install

```sh
./scripts/make-source-tarball.sh 2.0.0
mkdir -p ~/rpmbuild/SOURCES
cp dist/minder-2.0.0.tar.gz ~/rpmbuild/SOURCES/
rpmbuild -ba src-rpm/pclinuxos/dkms-minder.spec

su -c 'apt-get install ~/rpmbuild/RPMS/noarch/dkms-minder-2.0.0-1pclos2026.noarch.rpm'
```

## Verify

```sh
lsmod | grep minder
modinfo minder
ls -l /dev/binder /dev/hwbinder /dev/vndbinder
```
