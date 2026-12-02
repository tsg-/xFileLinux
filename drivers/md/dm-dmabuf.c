// SPDX-License-Identifier: GPL-2.0
/*
 * dma-buf I/O for bio-based device mapper devices.
 *
 * A registration on a mapped device holds one child context per device the
 * live table maps to, all on the same dma-buf, and holds each of those
 * devices open. A map of the mapped device holds a reference on a map of
 * each child, and dm_submit_bio_remap() points a clone at the map of the
 * child for its device, so the device driver sees a map of its own.
 *
 * Only a table whose targets all set DM_TARGET_DMABUF can be registered. A
 * table swap that changes the set of devices, or loads a table that cannot
 * do dma-buf I/O, revokes every registration on the device: their bios fail
 * with BLK_STS_NOTSUPP and the application has to register again. Children
 * are never rebuilt at resume, because attaching one takes the dma-buf
 * reservation lock, and an exporter holding that lock can be waiting for
 * I/O to the suspended device.
 */
#include <linux/blkdev.h>
#include <linux/dma-buf-io.h>
#include <linux/file.h>
#include <linux/slab.h>

#include "dm-core.h"

#define DM_MSG_PREFIX "dmabuf"

#define DM_DMABUF_MAX_MEMBERS	64

struct dm_dmabuf_member {
	struct dma_buf_io_ctx	*ctx;
	struct block_device	*bdev;
	struct file		*file;
};

struct dm_dmabuf_ctx {
	struct mapped_device	*md;
	unsigned int		gen;
	unsigned int		nr;
	struct dm_dmabuf_member	member[];
};

struct dm_dmabuf_map {
	struct dma_buf_io_map	base;
	struct dma_buf_io_map	*member[];
};

struct dm_dmabuf_devs {
	unsigned int		nr;
	struct block_device	*bdev[DM_DMABUF_MAX_MEMBERS];
};

static const struct dma_buf_io_ops dm_dma_buf_io_ops;

static struct dma_buf_io_map *dm_dma_buf_io_map(struct dma_buf_io_ctx *ctx)
{
	struct dm_dmabuf_ctx *dctx = ctx->dev_priv;
	unsigned int seg_shift = ~0U;
	struct dm_dmabuf_map *map;
	unsigned int i;
	int ret;

	map = kzalloc_flex(*map, member, dctx->nr);
	if (!map)
		return ERR_PTR(-ENOMEM);

	for (i = 0; i < dctx->nr; i++) {
		struct dma_buf_io_map *m;

		m = dma_buf_io_create_map_locked(dctx->member[i].ctx);
		if (IS_ERR(m)) {
			ret = PTR_ERR(m);
			goto err;
		}
		map->member[i] = m;
		seg_shift = min(seg_shift, m->min_seg_shift);
	}

	ret = dma_buf_io_init_map_shift(ctx, &map->base, seg_shift);
	if (ret)
		goto err;
	return &map->base;
err:
	while (i--)
		dma_buf_io_map_drop(map->member[i]);
	kfree(map);
	return ERR_PTR(ret);
}

static void dm_dma_buf_io_unmap(struct dma_buf_io_ctx *ctx,
				struct dma_buf_io_map *base)
{
	struct dm_dmabuf_ctx *dctx = ctx->dev_priv;
	struct dm_dmabuf_map *map = container_of(base, struct dm_dmabuf_map,
						 base);
	unsigned int i;

	for (i = 0; i < dctx->nr; i++)
		dma_buf_io_map_drop(map->member[i]);
	kfree(map);
}

static void dm_dmabuf_put_members(struct dm_dmabuf_ctx *dctx)
{
	unsigned int i;

	for (i = 0; i < dctx->nr; i++) {
		if (dctx->member[i].ctx)
			dma_buf_io_ctx_release(dctx->member[i].ctx);
		fput(dctx->member[i].file);
	}
	kfree(dctx);
}

static void dm_dma_buf_io_release(struct dma_buf_io_ctx *ctx)
{
	/* each member locks the reservation itself, ours is dropped by now */
	dm_dmabuf_put_members(ctx->dev_priv);
}

static const struct dma_buf_io_ops dm_dma_buf_io_ops = {
	.map		= dm_dma_buf_io_map,
	.unmap		= dm_dma_buf_io_unmap,
	.release	= dm_dma_buf_io_release,
};

/*
 * A bio is split at target boundaries and at max_io_len, and the split
 * point becomes a dma-buf offset, which has to be a multiple of 4 KiB.
 */
static bool dm_target_supports_dmabuf_io(struct dm_target *ti)
{
	sector_t mask = (SZ_4K >> SECTOR_SHIFT) - 1;

	return dm_target_supports_dmabuf(ti->type) &&
	       !(ti->begin & mask) && !(ti->len & mask) &&
	       !(ti->max_io_len & mask);
}

/* return the first target of @t that cannot do dma-buf I/O, or NULL */
static struct dm_target *dm_table_dmabuf_refuser(struct dm_table *t)
{
	unsigned int i;

	for (i = 0; i < t->num_targets; i++) {
		struct dm_target *ti = dm_table_get_target(t, i);

		if (!dm_target_supports_dmabuf_io(ti))
			return ti;
	}
	return NULL;
}

/* whether every device @a maps to is also one @b maps to */
static bool dm_table_devices_within(struct dm_table *a, struct dm_table *b)
{
	struct dm_dev_internal *da, *db;

	list_for_each_entry(da, dm_table_get_devices(a), list) {
		bool found = false;

		list_for_each_entry(db, dm_table_get_devices(b), list)
			if (db->bdev == da->bdev)
				found = true;
		if (!found)
			return false;
	}
	return true;
}

/**
 * dm_dmabuf_bind - revoke dma-buf registrations a table swap invalidates
 * @md: mapped device
 * @old: table being replaced, or NULL
 * @t: table being bound
 *
 * Called by __bind() with suspend_lock held, before @t goes live. A bio
 * mapped through @t is only remapped for a registration made with the
 * same generation, so a new generation revokes every registration. The
 * offsets a table maps to do not matter: a child context maps the
 * dma-buf for the whole device, not for a range of it.
 */
void dm_dmabuf_bind(struct mapped_device *md, struct dm_table *old,
		    struct dm_table *t)
{
	if (!old || dm_table_dmabuf_refuser(t) ||
	    !dm_table_devices_within(t, old) ||
	    !dm_table_devices_within(old, t))
		md->dmabuf_gen++;
	t->dmabuf_gen = md->dmabuf_gen;
}

/**
 * dm_dmabuf_remap - point a dma-buf clone at the map of its new device
 * @t: table the clone was mapped through
 * @clone: clone carrying a map of the mapped device
 *
 * Return: false if @clone does not carry a map made for this device and
 * table generation, or its device is not one of the registered ones, in
 * which case @clone must not be submitted.
 */
bool dm_dmabuf_remap(struct dm_table *t, struct bio *clone)
{
	struct dma_buf_io_map *base = clone->bi_dmabuf_map;
	struct dm_dmabuf_ctx *dctx;
	struct dm_dmabuf_map *map;
	unsigned int i;

	if (base->ctx->dev_ops != &dm_dma_buf_io_ops)
		return false;

	dctx = base->ctx->dev_priv;
	if (dctx->md != t->md || dctx->gen != t->dmabuf_gen)
		return false;

	map = container_of(base, struct dm_dmabuf_map, base);
	for (i = 0; i < dctx->nr; i++) {
		if (dctx->member[i].bdev == clone->bi_bdev) {
			clone->bi_dmabuf_map = map->member[i];
			return true;
		}
	}
	return false;
}

static int dm_dmabuf_add_dev(struct dm_target *ti, struct dm_dev *dev,
			     sector_t start, sector_t len, void *data)
{
	struct dm_dmabuf_devs *devs = data;
	unsigned int i;

	for (i = 0; i < devs->nr; i++)
		if (devs->bdev[i] == dev->bdev)
			return 0;
	if (devs->nr == DM_DMABUF_MAX_MEMBERS)
		return -EOPNOTSUPP;
	devs->bdev[devs->nr++] = dev->bdev;
	return 0;
}

/*
 * Read the devices the live table maps to, and its generation. Runs under
 * the live table reference only; nothing here blocks.
 */
static int dm_dmabuf_devs(struct mapped_device *md,
			  struct dm_dmabuf_devs *devs, unsigned int *gen)
{
	struct dm_target *refuser;
	struct dm_table *map;
	unsigned int i;
	int srcu_idx, ret = -EOPNOTSUPP;

	devs->nr = 0;
	map = dm_get_live_table(md, &srcu_idx);
	if (!map || !map->num_targets)
		goto out;
	refuser = dm_table_dmabuf_refuser(map);
	if (refuser) {
		DMWARN_LIMIT("%s: target %s cannot do dma-buf I/O",
			     dm_device_name(md), refuser->type->name);
		goto out;
	}

	for (i = 0; i < map->num_targets; i++) {
		struct dm_target *ti = dm_table_get_target(map, i);

		if (!ti->type->iterate_devices) {
			ret = -EOPNOTSUPP;
			goto out;
		}
		ret = ti->type->iterate_devices(ti, dm_dmabuf_add_dev, devs);
		if (ret)
			goto out;
	}
	ret = devs->nr ? 0 : -EOPNOTSUPP;
	*gen = map->dmabuf_gen;
out:
	dm_put_live_table(md, srcu_idx);
	return ret;
}

int dm_init_dma_buf_io_ctx(struct block_device *bdev,
			   struct dma_buf_io_ctx *ctx)
{
	struct mapped_device *md = bdev->bd_disk->private_data;
	struct dm_dmabuf_devs *devs;
	struct dm_dmabuf_ctx *dctx;
	unsigned int i, j, gen, now;
	int ret;

	/* a member context cannot have children of its own */
	if (ctx->parent)
		return -EOPNOTSUPP;

	devs = kmalloc_obj(*devs);
	if (!devs)
		return -ENOMEM;

	ret = dm_dmabuf_devs(md, devs, &gen);
	if (ret)
		goto out;

	dctx = kzalloc_flex(*dctx, member, devs->nr);
	if (!dctx) {
		ret = -ENOMEM;
		goto out;
	}
	dctx->md = md;
	dctx->gen = gen;

	/*
	 * Hold each device open, so that a table swap during or after the
	 * registration cannot free it, and attach a child context on it.
	 * The attach takes the dma-buf reservation lock, so it runs without
	 * the live table reference that suspending the device waits for.
	 */
	for (i = 0; i < devs->nr; i++) {
		struct dm_dmabuf_member *m = &dctx->member[i];

		m->file = bdev_file_open_by_dev(devs->bdev[i]->bd_dev,
						BLK_OPEN_READ, NULL, NULL);
		if (IS_ERR(m->file)) {
			ret = PTR_ERR(m->file);
			goto err;
		}
		m->bdev = file_bdev(m->file);
		dctx->nr = i + 1;

		ret = bdev_dma_buf_io_ctx_create_child(m->bdev, ctx, &m->ctx);
		if (ret)
			goto err;
	}

	/*
	 * The generation only stays the same across swaps that keep every
	 * device, so the devices were held open by a table the whole time
	 * and the ones opened above are the same.
	 */
	ret = dm_dmabuf_devs(md, devs, &now);
	if (!ret && (now != gen || devs->nr != dctx->nr))
		ret = -EBUSY;
	for (i = 0; !ret && i < dctx->nr; i++) {
		for (j = 0; j < devs->nr; j++)
			if (devs->bdev[j] == dctx->member[i].bdev)
				break;
		if (j == devs->nr)
			ret = -EBUSY;
	}
	if (ret)
		goto err;

	ctx->dev_priv = dctx;
	ctx->dev_ops = &dm_dma_buf_io_ops;
	goto out;
err:
	dm_dmabuf_put_members(dctx);
out:
	kfree(devs);
	return ret;
}

MODULE_IMPORT_NS("DMA_BUF");
