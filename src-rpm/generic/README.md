# Generic Vendor-Macro-Free RPM Packaging

These specs work on any standard RPM 4.x–6.x distribution without vendor
macros such as openSUSE `%kernel_module_package`, ALT `rpm-build-kernel`, or
Mandriva `%mkrel`.

## `minder-dkms.spec` (DKMS Auto-Build Package)

```sh
./scripts/make-source-tarball.sh 2.0.0
mkdir -p ~/rpmbuild/SOURCES
cp dist/minder-2.0.0.tar.gz ~/rpmbuild/SOURCES/
rpmbuild -ba src-rpm/generic/minder-dkms.spec
```

## `minder-source.spec` (Pure Raw Source Tree in `/usr/src/minder-2.0.0`)

Installs the complete source tree (Linux + BSD PALs, freestanding core, tests,
scripts) into `/usr/src/minder-2.0.0` with no DKMS dependency:

```sh
rpmbuild -ba src-rpm/generic/minder-source.spec
```

Build manually from `/usr/src/minder-2.0.0`:

```sh
make -C /usr/src/minder-2.0.0 modules
sudo make -C /usr/src/minder-2.0.0 install
```
