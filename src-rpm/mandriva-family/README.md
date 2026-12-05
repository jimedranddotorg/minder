# Minder on Mageia, OpenMandriva Lx, and ROSA Linux

This packaging targets Mandriva-lineage distributions using `dkms-minder.spec`
(safe `%{?mkrel:...}` release macro and automatic macro fallbacks).

## Preparing the Tarball

```sh
./scripts/make-source-tarball.sh 2.0.0
mkdir -p ~/rpmbuild/SOURCES
cp dist/minder-2.0.0.tar.gz ~/rpmbuild/SOURCES/
```

## Mageia

```sh
sudo dnf install dkms kernel-desktop-devel gcc-c++ rpm-build
rpmbuild -ba src-rpm/mandriva-family/dkms-minder.spec
sudo dnf install ~/rpmbuild/RPMS/noarch/dkms-minder-*.noarch.rpm
```

## OpenMandriva Lx (GCC or Clang Kernels)

OpenMandriva ships Clang-built kernels (`kernel-desktop` with `CONFIG_CC_IS_CLANG=y`)
as well as GCC kernels. `Kbuild` auto-detects `CONFIG_CC_IS_CLANG` in
`${kernel_source_dir}/.config`:

- **Clang-built kernels:** ensure `clang` (provides `clang++`) is installed alongside
  `kernel-desktop-devel` and `dkms`.
- **GCC-built kernels:** install `gcc-c++`, `kernel-desktop-devel`, `dkms`.

```sh
sudo dnf install dkms clang gcc-c++ kernel-desktop-devel rpm-build
rpmbuild -ba src-rpm/mandriva-family/dkms-minder.spec
sudo dnf install ~/rpmbuild/RPMS/noarch/dkms-minder-*.noarch.rpm
```

## ROSA Linux

```sh
sudo dnf install dkms gcc-c++ kernel-devel rpm-build
rpmbuild -ba src-rpm/mandriva-family/dkms-minder.spec
sudo dnf install ~/rpmbuild/RPMS/noarch/dkms-minder-*.noarch.rpm
```
