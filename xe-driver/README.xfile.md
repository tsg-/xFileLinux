# xe-driver

An unmodified copy of the out-of-tree Intel Xe driver package from
https://github.com/intel-gpu/xekmd-backports, tag `xebr_v7.3.25_261118.19`
(commit `0f0a0f264c63`), plus one commit that makes it build on Linux 6.6. The
kernel build does not build it. The first 20 commits of this branch are the
6.6 kernel patches it needs.

## Build

Build against the build directory of the kernel you will boot. The host needs
`automake` and `autoconf`. `oot-build.sh` exits 0 even when `make` fails, so
count the `.ko` files; if `/lib/modules/$(uname -r)/build` is absent, export
`KLIB` and `KLIB_BUILD` as well.

    cd xe-driver && ./oot-build.sh compile "/path/to/kernel/build/dir"
    find src -name '*.ko' | wc -l     # expect 26, including xe.ko

## Kernel options

`src/drivers/gpu/drm/xe/Kconfig` lists what the kernel must provide, among them
`DRM_TTM`, `DRM_SCHED`, `VMAP_PFN`, `AUXILIARY_BUS`, `RELAY`, `SYNC_FILE`,
`MMU_NOTIFIER`, `ZONE_DEVICE`, `DEVICE_PRIVATE`, `INTEL_VSEC`, `INTEL_PMT_*` and
`INTEL_MEI*` as modules. Leave `DAMON` off. On 6.6.142 with gcc 15.2 the build
also needed `CONFIGFS_FS`; `PCI_IOV`, `MTD`, `SPI`, `GPIOLIB` (for
`xe-vfio-pci`, `mtd_intel_dg`, `mei-vsc`); `DRM_RADEON=m` (it selects
`DRM_SUBALLOC_HELPER`, which provides `drm_suballoc_*`); and `WERROR` off,
because three warnings (unused functions in `drm_gpuvm.c` and `xe_configfs.c`,
a `u32` passed to `%llx` in `xe_pci_rebar.c`) are errors.

## Firmware

This release expects `xe/cri_guc_70.82.0.bin` (Crescent Island GuC) and refuses
any other GuC version. Public linux-firmware provides only `xe/cri_guc_70.bin`,
GuC 70.83.0 (first in release tag 20261124). A pre-release firmware package
that contains `cri_guc_70.82.0.bin`, installed under `/lib/firmware/updates/xe/`,
satisfies the driver without a patch. For a test setup with the public file,
change `mmp_ver(xe, guc, cri, 70, 82, 0)` in `src/drivers/gpu/drm/xe/xe_uc_fw.c`
to `70, 83, 0`, rebuild, and link `/lib/firmware/xe/cri_guc_70.83.0.bin` to
`cri_guc_70.bin` (a newer GuC than the release was built for).
