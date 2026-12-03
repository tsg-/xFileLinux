// SPDX-License-Identifier: GPL-2.0
/*
 * dma-buf I/O for md arrays.
 *
 * A registration on an array holds one context per member device, all on the
 * same dma-buf. The array's map holds a reference on each member's map, and
 * the personality swaps in the member's map when it remaps a bio, so the
 * member driver sees a map of its own.
 *
 * The map and unmap callbacks run under the dma-buf reservation lock, which is
 * the same for the array and its members. md_dmabuf_remap() reads only the
 * member list, which does not change once the context is set up, and the map
 * the bio holds a reference on. The member devices are pinned by dmabuf_ctxs,
 * which keeps the array from being stopped or changing level.
 */
#include <linux/blkdev.h>
#include <linux/dma-buf-io.h>
#include <linux/slab.h>

#include "md.h"

#define MD_DMABUF_MAX_MEMBERS	32

struct md_dmabuf_member {
	struct dma_buf_io_ctx	*ctx;
	struct block_device	*bdev;
};

struct md_dmabuf_ctx {
	struct mddev		*mddev;
	unsigned int		nr;
	struct md_dmabuf_member	member[];
};

struct md_dmabuf_map {
	struct dma_buf_io_map	base;
	struct dma_buf_io_map	*member[];
};

static const struct dma_buf_io_ops md_dma_buf_io_ops;

static struct dma_buf_io_map *md_dma_buf_io_map(struct dma_buf_io_ctx *ctx)
{
	struct md_dmabuf_ctx *mctx = ctx->dev_priv;
	unsigned int seg_shift = ~0U;
	struct md_dmabuf_map *map;
	unsigned int i;
	int ret;

	map = kzalloc_flex(*map, member, mctx->nr);
	if (!map)
		return ERR_PTR(-ENOMEM);

	for (i = 0; i < mctx->nr; i++) {
		struct dma_buf_io_map *m;

		m = dma_buf_io_create_map_locked(mctx->member[i].ctx);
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

static void md_dma_buf_io_unmap(struct dma_buf_io_ctx *ctx,
				struct dma_buf_io_map *base)
{
	struct md_dmabuf_ctx *mctx = ctx->dev_priv;
	struct md_dmabuf_map *map = container_of(base, struct md_dmabuf_map,
						 base);
	unsigned int i;

	for (i = 0; i < mctx->nr; i++)
		dma_buf_io_map_drop(map->member[i]);
	kfree(map);
}

static void md_dmabuf_put_members(struct md_dmabuf_ctx *mctx)
{
	unsigned int i;

	for (i = 0; i < mctx->nr; i++)
		if (mctx->member[i].ctx)
			dma_buf_io_ctx_release(mctx->member[i].ctx);
}

static void md_dma_buf_io_release(struct dma_buf_io_ctx *ctx)
{
	struct md_dmabuf_ctx *mctx = ctx->dev_priv;

	/* each member locks the reservation itself, ours is dropped by now */
	md_dmabuf_put_members(mctx);
	atomic_dec(&mctx->mddev->dmabuf_ctxs);
	kfree(mctx);
}

static const struct dma_buf_io_ops md_dma_buf_io_ops = {
	.map		= md_dma_buf_io_map,
	.unmap		= md_dma_buf_io_unmap,
	.release	= md_dma_buf_io_release,
};

/*
 * Attach a child context on each member. Each attach takes the dma-buf
 * reservation lock, and so does the unwind after a failed attach, so this
 * runs without an active_io reference: an exporter holding that lock can be
 * waiting for I/O to the array that a suspend, which waits for active_io,
 * holds up. Fails with the first member's error, so a member that cannot do
 * dma-buf I/O makes the array -EOPNOTSUPP.
 */
static struct md_dmabuf_ctx *md_dmabuf_attach(struct mddev *mddev,
					      struct dma_buf_io_ctx *ctx,
					      struct block_device **bdevs,
					      int nr)
{
	struct md_dmabuf_ctx *mctx;
	int i, ret;

	mctx = kzalloc_flex(*mctx, member, nr);
	if (!mctx)
		return ERR_PTR(-ENOMEM);
	mctx->mddev = mddev;
	mctx->nr = nr;
	for (i = 0; i < nr; i++)
		mctx->member[i].bdev = bdevs[i];

	for (i = 0; i < nr; i++) {
		ret = bdev_dma_buf_io_ctx_create_child(bdevs[i], ctx,
						       &mctx->member[i].ctx);
		if (ret) {
			md_dmabuf_put_members(mctx);
			kfree(mctx);
			return ERR_PTR(ret);
		}
	}
	return mctx;
}

/*
 * Read the members a dma-buf bio to @mddev can be remapped to, under a short
 * active_io reference that keeps the personality and its configuration from
 * changing, and count the registration in dmabuf_ctxs before the reference is
 * dropped. level_store() and STOP_ARRAY suspend the array and then refuse
 * while the count is nonzero, so the members stay put until the context is
 * released. A registration that took active_io before the suspend is counted
 * by then, and one that did not fails with -EBUSY.
 *
 * Return: the number of members, or a negative errno. A positive return
 * holds a count that the caller has to drop.
 */
static int md_dmabuf_members(struct mddev *mddev, struct block_device **bdevs)
{
	struct md_personality *pers;
	int nr = -EOPNOTSUPP;

	if (!percpu_ref_tryget_live(&mddev->active_io))
		return -EBUSY;

	pers = READ_ONCE(mddev->pers);
	if (pers && pers->dma_buf_io_members &&
	    mddev->reshape_position == MaxSector &&
	    !test_bit(MD_BROKEN, &mddev->flags))
		nr = pers->dma_buf_io_members(mddev, bdevs,
					      MD_DMABUF_MAX_MEMBERS);

	/* the personality must not report more members than there is room for */
	if (WARN_ON_ONCE(nr > MD_DMABUF_MAX_MEMBERS))
		nr = -EOPNOTSUPP;
	if (nr == 0)
		nr = -EOPNOTSUPP;
	if (nr > 0)
		atomic_inc(&mddev->dmabuf_ctxs);

	percpu_ref_put(&mddev->active_io);
	return nr;
}

/**
 * md_dmabuf_remap - point a dma-buf bio at the map of its new device
 * @bio:	[in]	bio carrying the array's map
 * @bdev:	[in]	member the personality is about to submit @bio to
 *
 * Return: false if @bio does not carry a map made for this array or @bdev is
 * not one of its members, in which case @bio must not be submitted.
 */
bool md_dmabuf_remap(struct bio *bio, struct block_device *bdev)
{
	struct dma_buf_io_map *base = bio->bi_dmabuf_map;
	struct md_dmabuf_ctx *mctx;
	struct md_dmabuf_map *map;
	unsigned int i;

	if (base->ctx->dev_ops != &md_dma_buf_io_ops)
		return false;

	mctx = base->ctx->dev_priv;
	map = container_of(base, struct md_dmabuf_map, base);
	for (i = 0; i < mctx->nr; i++) {
		if (mctx->member[i].bdev == bdev) {
			bio->bi_dmabuf_map = map->member[i];
			return true;
		}
	}
	return false;
}
EXPORT_SYMBOL_GPL(md_dmabuf_remap);

int md_init_dma_buf_io_ctx(struct block_device *bdev,
			   struct dma_buf_io_ctx *ctx)
{
	struct mddev *mddev = bdev->bd_disk->private_data;
	struct block_device *bdevs[MD_DMABUF_MAX_MEMBERS];
	struct md_dmabuf_ctx *mctx;
	int nr;

	if (!mddev)
		return -EBUSY;

	nr = md_dmabuf_members(mddev, bdevs);
	if (nr < 0)
		return nr;

	mctx = md_dmabuf_attach(mddev, ctx, bdevs, nr);
	if (IS_ERR(mctx)) {
		atomic_dec(&mddev->dmabuf_ctxs);
		return PTR_ERR(mctx);
	}

	ctx->dev_priv = mctx;
	ctx->dev_ops = &md_dma_buf_io_ops;
	return 0;
}

MODULE_IMPORT_NS("DMA_BUF");
