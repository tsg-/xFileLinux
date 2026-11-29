.. SPDX-License-Identifier: GPL-2.0

====================
Linux NVMe multipath
====================

This document describes NVMe multipath and its path selection policies supported
by the Linux NVMe host driver.


Introduction
============

The NVMe multipath feature in Linux integrates namespaces with the same
identifier into a single block device. Using multipath enhances the reliability
and stability of I/O access while improving bandwidth performance. When a user
sends I/O to this merged block device, the multipath mechanism selects one of
the underlying block devices (paths) according to the configured policy.
Different policies result in different path selections.


Policies
========

All policies follow the ANA (Asymmetric Namespace Access) mechanism, meaning
that when an optimized path is available, it will be chosen over a non-optimized
one. Current the NVMe multipath policies include numa(default), round-robin and
queue-depth.

To set the desired policy (e.g., round-robin), use one of the following methods:
   1. echo -n "round-robin" > /sys/module/nvme_core/parameters/iopolicy
   2. or add the "nvme_core.iopolicy=round-robin" to cmdline.


NUMA
----

The NUMA policy selects the path closest to the NUMA node of the current CPU for
I/O distribution. This policy maintains the nearest paths to each NUMA node
based on network interface connections.

When to use the NUMA policy:
  1. Multi-core Systems: Optimizes memory access in multi-core and
     multi-processor systems, especially under NUMA architecture.
  2. High Affinity Workloads: Binds I/O processing to the CPU to reduce
     communication and data transfer delays across nodes.


Round-Robin
-----------

The round-robin policy distributes I/O requests evenly across all paths to
enhance throughput and resource utilization. Each I/O operation is sent to the
next path in sequence.

When to use the round-robin policy:
  1. Balanced Workloads: Effective for balanced and predictable workloads with
     similar I/O size and type.
  2. Homogeneous Path Performance: Utilizes all paths efficiently when
     performance characteristics (e.g., latency, bandwidth) are similar.


Queue-Depth
-----------

The queue-depth policy manages I/O requests based on the current queue depth
of each path, selecting the path with the least number of in-flight I/Os.

When to use the queue-depth policy:
  1. High load with small I/Os: Effectively balances load across paths when
     the load is high, and I/O operations consist of small, relatively
     fixed-sized requests.


dma-buf I/O
===========

A dma-buf registered for io_uring I/O on a multipath node is bound to one path
when it is registered. The node takes the path that the I/O policy selects for
the registering CPU if that path is usable and its transport supports dma-buf
I/O. Otherwise it takes the first such path that is ANA optimized, or failing
that the first non-optimized one. A path is usable for registration only if its
controller is live and its ANA state is optimized or non-optimized. Its
namespace must also be ready and not waiting for an ANA log update. All I/O
that uses the registration goes to the bound path, whatever the I/O policy.

Registration fails with -EOPNOTSUPP if usable paths exist but none supports
dma-buf I/O, and with -ENODEV if no path is usable. If the selected controller
starts a reset or deletion while the buffer is being registered, the
registration may still bind to it. It then behaves as if the buffer had been
registered just before the reset or deletion began. If the controller has
already stopped accepting registrations, the node selects a path once more, and
registration can still fail with -ENODEV. Registering again may then succeed,
and may bind the buffer to a different path.

I/O fails at once with -ENOLINK if the bound path is not usable, and does not
wait for a path. This holds even when delayed_removal_secs is set. The bound
path is not usable when its controller state is neither "live" nor "deleting",
or when its ANA state is anything other than optimized or non-optimized (ANA
change included). It is also not usable while an ANA log update is pending
after an ANA error. The same applies while its namespace is not ready, for
example during path revalidation after a capacity change. A completion that is
not retryable keeps the error its NVMe status maps to: -EIO for an ANA error,
but -EOPNOTSUPP for an invalid namespace, for example. A race with namespace or
queue teardown can end with -EIO. Once the path is usable again, the same
registration works.

While the bound controller is being deleted, I/O still goes to it until
namespace removal begins and the controller state changes to
"deleting (no IO)". From then on I/O fails with -ENOLINK. On a PCI surprise
removal the controller is "dead" from the start, so I/O fails with -ENOLINK.
Once the deletion detaches the registration, I/O fails at submission with
-ENOENT, and the buffer must be registered again.

If the bound namespace is removed while its controller stays, I/O returns
-ENOLINK until the namespace returns on that controller. After an RDMA
controller reconnects through a different RDMA device, I/O returns -ENOLINK
until it reconnects through the original device. An application that keeps
seeing -ENOLINK should register the buffer again. The new registration binds to
a usable path if one exists, and otherwise fails as described above.

During a controller reset, new I/O fails with -ENOLINK. A request that passed
path selection just before the reset began can still wait. On nvme-pci it waits
until the reset finishes. On nvme-rdma it waits until a reconnect sets up the
I/O queues again or the controller is deleted. That can take up to
ctrl_loss_tmo, with no bound when ctrl_loss_tmo is -1, and fast_io_fail_tmo
does not shorten it. I/O also waits while the multipath node or path queue is
frozen with the path usable. Examples are a format or sanitize command, a
namespace revalidation and an nvme-pci suspend. The buffer stays mapped while
the I/O waits.

On a filesystem, metadata and log I/O follow the normal multipath rules. An
invalidation of the buffer by its exporter can therefore wait for a dma-buf
request that is blocked behind such I/O.

How long the multipath node holds metadata and log I/O depends on why no path
is usable. During a controller reset, and while a live controller reports the
ANA change state, I/O is held whatever ctrl_loss_tmo, fast_io_fail_tmo and
fail_on_ctrl_loss are set to. The ANA change state ends after 2 * ANATT at
most, when the controller is reset. While a fabrics controller reconnects, I/O
is held until the controller reconnects or ctrl_loss_tmo deletes it, with no
bound when ctrl_loss_tmo is -1. fast_io_fail_tmo and fail_on_ctrl_loss make it
fail earlier. If delayed_removal_secs is set, I/O is also held without a bound
while every live path is ANA inaccessible or in persistent loss. It is held as
well for delayed_removal_secs after the last path is removed, even when
fast_io_fail_tmo is set. fail_on_ctrl_loss makes the node fail I/O in both of
these cases. ctrl_loss_tmo and fast_io_fail_tmo apply to fabrics controllers
only. How long the filesystem keeps the request waiting after its metadata or
log I/O fails depends on how the filesystem handles that error.
