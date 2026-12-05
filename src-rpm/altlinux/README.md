# Minder on ALT Linux (p10 / p11 / Sisyphus)

ALT Linux separates kernel module packaging into an architecture-independent
`kernel-source-*` package (checked into `/usr/src/kernel/sources/`) and
per-flavour `kernel-modules-*-<flavour>` packages (`un-def`, `std-def`, `6.12`, etc.),
with DKMS also supported via `minder-dkms`.

## Option A: Native `rpm-build-kernel` Build (Hasher / Gear / rpmbuild)

1. Generate the upstream tarball and place it into `SOURCES`:

   ```sh
   ./scripts/make-source-tarball.sh 2.0.0
   cp dist/minder-2.0.0.tar.gz ~/RPM/SOURCES/
   ```

2. Build and install `kernel-source-minder`:

   ```sh
   rpmbuild -ba src-rpm/altlinux/kernel-source-minder.spec
   sudo apt-get install ~/RPM/RPMS/noarch/kernel-source-minder-2.0.0-alt1.noarch.rpm
   ```

3. Build `kernel-modules-minder-<flavour>` inside Hasher (`hsh`) or with
   `rpmbuild` for your target flavour (`un-def` or `std-def`):

   ```sh
   # Determine running flavour / kversion / krelease, e.g. 6.12.0-un-def-alt1
   rpmbuild -ba \
     --define "flavour un-def" \
     --define "kversion 6.12.0" \
     --define "krelease alt1" \
     --define "kcode 396288" \
     src-rpm/altlinux/kernel-modules-minder.spec
   ```

## Option B: ALT Linux DKMS (`minder-dkms`)

```sh
sudo apt-get install dkms gcc-c++ kernel-headers-modules-un-def
./scripts/make-source-tarball.sh 2.0.0
cp dist/minder-2.0.0.tar.gz ~/RPM/SOURCES/
rpmbuild -ba src-rpm/altlinux/minder-dkms.spec
sudo apt-get install ~/RPM/RPMS/noarch/minder-dkms-2.0.0-alt1.noarch.rpm
```
