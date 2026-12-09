# NVIDIA 610.57.04 open kernel modules on the drm-tip 7.4 kernel

`nvidia-610.57.04-drmtip-7.4.patch` lets the NVIDIA Open GPU Kernel Modules
610.57.04 build against the kernel on branch `drmtip-7.4-nvme-dmabuf-fs-v3`
(drm-tip of 2026-12-09, 7.4-rc6, commit `dd2d22edad5f`). The stock 610.57.04
source does not compile there because of driver-facing API changes in that
tree:

- `dma_buf_map_attachment()` and its unmap became `dma_buf_map_sgt()` and its unmap (`nvidia/nv-dmabuf.c`)
- `dmem_cgroup_init()` (`nvidia/os-interface.c`)
- `vma_is_mm_backed()` and `vma_is_hugetlb()` (`nvidia-uvm/uvm_hmm.c`)
- `drm_fb_helper.h` moved to `drm/clients/drm_fbdev_helper.h` (`conftest.sh`, `nvidia-drm/nvidia-drm-drv.c`)
- `.atomic_create_state` (`nvidia-drm/nvidia-drm-crtc.c`, `nvidia-drm/nvidia-drm-connector.c`)
- six-argument `dma_fence_init()` (`nvidia-drm/nvidia-drm-fence.c`)

Each change is guarded by `LINUX_VERSION_CODE >= KERNEL_VERSION(7, 4, 0)` or
`__has_include`, and the patched source was also built against 7.2.0-rc5.
Some of these APIs may exist only in drm-tip and not in mainline 7.4, in which
case the version guard selects the wrong call on a mainline 7.4 kernel. That
has not been checked. Treat this as a reference for that one kernel, not as a
supported driver.

Apply it to the DKMS source tree and rebuild:

```bash
cd /usr/src/nvidia-610.57.04
sudo patch -p1 < /path/to/nvidia-610.57.04-drmtip-7.4.patch
sudo dkms build -m nvidia -v 610.57.04 -k 7.4.0-rc6-drmtip-nvme-dmabuf-fs-v3+ --force
sudo dkms install -m nvidia -v 610.57.04 -k 7.4.0-rc6-drmtip-nvme-dmabuf-fs-v3+ --force
```

Tested on an NVIDIA A100-PCIE-40GB with libxfile: direct-path reads and
writes on XFS, and the unmodified NVIDIA `gdsio_verify` and `gdscp` against
libxfile.

`nvidia-fs` is not needed by libxfile. If it is installed, its
`nvidia_p2p_*` symbols can fail CRC checks against the rebuilt module; rebuild
it with `dkms ... --force` too if NVIDIA `libcufile` is still in use.

The patched files are from the NVIDIA open kernel modules, which are
dual-licensed MIT/GPLv2; this patch is under the same terms.
