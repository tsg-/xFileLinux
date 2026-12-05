# dma-buf direct I/O patches for the CentOS Stream 10 kernel

This branch holds 31 patches that add dma-buf direct I/O to the CentOS Stream 10 kernel at tag `kernel-6.12.0-264.el10`. It carries patches only and no kernel source, so it stays small. You apply them to the public kernel tree named below.

## What the patches do

The series lets an application register a dma-buf, for example GPU memory, as an io_uring fixed buffer and use it as the source or destination of direct I/O, so data moves between storage and the device without a copy through host memory. It adapts the dma-buf direct I/O work posted to the Linux kernel mailing lists to this kernel version. It covers:

- the dma-buf file I/O infrastructure and a new iov_iter type for dma-buf maps (patches 1 and 2);
- a dma-map backed bio type, raw block device support and the block layer guards (patches 3 to 7);
- NVMe over PCIe requests using PRP and SGL, a transport hook in nvme-core, RDMA dma-buf attachment and NVMe over RDMA requests (patches 8 to 15);
- XFS and ext4 support for dma-buf registered buffers, with iomap guards (patches 16 to 21);
- the io_uring registered-buffer interface and its feature flag (patches 22 to 28);
- later dma-buf fixes (patches 29 to 31).

Each patch keeps the author and the sign-offs of the original work. Each backport adds a section named `[el10 backport notes]`, `[el10 GA backport notes]` or `[v6.12 backport notes]` to the commit message that says where the patch differs from the original. The patches are kernel code under the licenses of the files they change.

## Patch list

0001. dma-buf: introduce initial file I/O infrastructure
0002. iov_iter: add iterator type for dmabuf maps
0003. block: always adjust bi_offset on bio_advance_iter
0004. block: introduce dma map backed bio type
0005. block: add dma-buf support for raw bdev
0006. block: reject dma-bufs larger than 4GiB
0007. block: don't use the bvec fast path for dma-buf bios
0008. nvme-pci: rename nvme_pci_sgl_set_data to nvme_pci_dma_iter_set_sgl
0009. nvme-pci: implement dma-buf backed requests
0010. nvme-pci: add SGL support for the dmabuf path
0011. nvme-pci: detach dma-bufs only on removal
0012. nvme: move dma-buf I/O context handling to nvme-core
0013. nvme: let transports provide the dma-buf attachment
0014. RDMA/core: Add ib_dma_buf_dynamic_attach()
0015. nvme-rdma: support dma-buf backed requests
0016. fix: expose bdev dma-buf context initializer
0017. fix: guard dma-buf iomap direct I/O paths
0018. xfs: support dma-buf registered buffers for direct I/O
0019. fix: refuse dma-buf I/O to a disk the buffer was not registered for
0020. ext4: support dmabuf I/O contexts on the block device
0021. iomap: step over holes past EOF in dma-buf reads
0022. io_uring/rsrc: replace reg buffer bit field with flags
0023. io_uring/rsrc: introduce buf registration structure
0024. io_uring/rsrc: extend buffer update
0025. io_uring/rsrc: add regbuf import flags
0026. io_uring/rsrc: add dmabuf backed registered buffers
0027. io_uring/dma-buf: allow cloning registered dma-bufs
0028. io_uring: add feature flag for dma-buf support
0029. dma-buf: validate the attachment before asserting its reservation lock
0030. dma-buf: Restore the scatterlist entry count before freeing
0031. dma-buf: Fix IOVA offset when linking phys vecs to sgt

## Base

The patches apply to the CentOS Stream 10 kernel, tag `kernel-6.12.0-264.el10`, from https://gitlab.com/redhat/centos-stream/src/kernel/centos-stream-10. Tag `-264` carries the block and NVMe interfaces the series relies on, such as `blk_dma_iter`, `bio_split_io_at`, the NVMe descriptor pools and `dma-buf-mapping.c`. The earlier `-130` tag does not.

## Apply the patches

```bash
git clone --filter=blob:none https://gitlab.com/redhat/centos-stream/src/kernel/centos-stream-10.git
cd centos-stream-10
git checkout -b dmabuf kernel-6.12.0-264.el10
git config user.name "Your Name"
git config user.email "you@example.com"
git am /path/to/this/branch/patches/*.patch
```

`git am` needs a name and an email address, and it applies the patches in the order of their file names. Replace the placeholder name and address with your own.

## Status

The kernel builds with gcc 14 using the tree's `redhat/configs`, through `vmlinux`, the modules and modpost, with no warnings. Each patch also builds the objects it touches. The patches have never been booted or run on hardware.

## Limits

- Namespaces with integrity metadata (protection information) are refused, because the check that rejects them depends on block-layer interfaces that tag `-264` does not have.
- There is no NVMe multipath head hook, so a multipath SSD falls back to the staged, copy-through-host path.
- The patches add no RH_KABI padding. They grow `file_operations`, `block_device_operations`, `struct bio` and `struct io_kiocb`, so any module built against the stock kernel must be rebuilt.
