// SPDX-License-Identifier: GPL-2.0
/*
 * dma-buf I/O for md arrays.
 *
 * A registration on an array holds one context per member device, all on the
 * same dma-buf. The array's map holds a reference on each member's map, and
 * the personality swaps in the member's map when it remaps a bio, so the
 * member driver sees a map of its own.
 *
 * Everything below runs under, or only ever touches state protected by, the
 * dma-buf reservation lock, which is the same for the array and its members.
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

/**
 * md_dmabuf_ctx_init - set up @ctx as a context over the given members
 * @mddev:	[in]	the array
 * @ctx:	[in]	context being created for the array
 * @rdevs:	[in]	the devices I/O to the array is submitted to
 * @nr:		[in]	number of entries in @rdevs
 *
 * For a personality's ->init_dma_buf_io_ctx. Fails with the first member's
 * error, so a member that cannot do dma-buf I/O makes the array
 * -EOPNOTSUPP.
 */
int md_dmabuf_ctx_init(struct mddev *mddev, struct dma_buf_io_ctx *ctx,
		       struct md_rdev **rdevs, int nr)
{
	struct md_dmabuf_ctx *mctx;
	int i, ret;

	if (nr <= 0 || nr > MD_DMABUF_MAX_MEMBERS)
		return -EOPNOTSUPP;

	mctx = kzalloc_flex(*mctx, member, nr);
	if (!mctx)
		return -ENOMEM;
	mctx->mddev = mddev;

	for (i = 0; i < nr; i++) {
		struct block_device *bdev = rdevs[i]->bdev;

		ret = bdev_dma_buf_io_ctx_create_child(bdev, ctx,
						       &mctx->member[i].ctx);
		if (ret)
			goto err;
		mctx->member[i].bdev = bdev;
		mctx->nr = i + 1;
	}

	atomic_inc(&mddev->dmabuf_ctxs);
	ctx->dev_priv = mctx;
	ctx->dev_ops = &md_dma_buf_io_ops;
	return 0;
err:
	md_dmabuf_put_members(mctx);
	kfree(mctx);
	return ret;
}
EXPORT_SYMBOL_GPL(md_dmabuf_ctx_init);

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
	struct md_personality *pers;
	int ret = -EOPNOTSUPP;

	if (!mddev || !percpu_ref_tryget_live(&mddev->active_io))
		return -EBUSY;

	/* the reference keeps the personality from changing under us */
	pers = READ_ONCE(mddev->pers);
	if (pers && pers->init_dma_buf_io_ctx &&
	    mddev->reshape_position == MaxSector &&
	    !test_bit(MD_BROKEN, &mddev->flags))
		ret = pers->init_dma_buf_io_ctx(mddev, ctx);

	percpu_ref_put(&mddev->active_io);
	return ret;
}

MODULE_IMPORT_NS("DMA_BUF");
