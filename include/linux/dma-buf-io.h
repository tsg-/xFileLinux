/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __DMA_BUF_IO_H__
#define __DMA_BUF_IO_H__

#include <linux/dma-buf.h>

struct dma_buf_io_ctx;
struct dma_buf_io_map;

struct dma_buf_io_ops {
	/*
	 * Create a new map for the given ctx. Called with the reservation
	 * lock held.
	 */
	struct dma_buf_io_map *(*map)(struct dma_buf_io_ctx *ctx);

	/*
	 * Clean up device specific parts of the @map. Called with the
	 * reservation lock held.
	 */
	void (*unmap)(struct dma_buf_io_ctx *ctx, struct dma_buf_io_map *map);

	/*
	 * The user tries to destroy the ctx. Release all device specific
	 * parts of the token.
	 */
	void (*release)(struct dma_buf_io_ctx *);
};

struct dma_buf_io_map {
	/*
	 * Counts attached requests and other users. Device specific unmapping
	 * is deferred until all refs are dropped.
	 */
	struct percpu_ref		refs;
	unsigned			seg_shift;

	struct work_struct		release_work;
	struct dma_buf_io_ctx		*ctx;
};

struct dma_buf_io_ctx {
	struct dma_buf_io_map __rcu		*map;
	struct dma_buf				*dmabuf;
	enum dma_data_direction			dir;

	refcount_t				refs;
	/* synchronises map reassignment */
	struct mutex				map_mutex;
	struct mutex				map_create_mutex;
	/* Counts maps that may still be in use. */
	atomic_t				active_maps;
	struct wait_queue_head			active_maps_wq;

	/* set by the importer, matched against ->dma_buf_io_tag() */
	u64					importer_tag;

	void					*dev_priv;
	const struct dma_buf_io_ops		*dev_ops;
};

/* The tag can change after open, so check it for every I/O. */
static inline u64 dma_buf_io_file_tag(struct file *file)
{
	if (!file->f_op->dma_buf_io_tag || !(file->f_flags & O_DIRECT))
		return 0;
	return file->f_op->dma_buf_io_tag(file);
}

static inline bool dma_buf_io_file_compatible(const struct dma_buf_io_ctx *ctx,
					      struct file *file)
{
	u64 tag = dma_buf_io_file_tag(file);

	return tag && tag == ctx->importer_tag;
}

int dma_buf_io_ctx_create(struct file *file,
			   struct dma_buf *dmabuf,
			   enum dma_data_direction dir,
			   struct dma_buf_io_ctx **ctx);
void dma_buf_io_ctx_release(struct dma_buf_io_ctx *ctx);

struct dma_buf_io_map *dma_buf_io_create_map(struct dma_buf_io_ctx *ctx);

static inline struct dma_buf_io_map *
dma_buf_io_get_map(struct dma_buf_io_ctx *ctx)
{
	struct dma_buf_io_map *map;

	guard(rcu)();

	map = rcu_dereference(ctx->map);
	if (unlikely(!map || !percpu_ref_tryget_live_rcu(&map->refs)))
		return NULL;

	return map;
}

static inline void dma_buf_io_map_drop(struct dma_buf_io_map *map)
{
	percpu_ref_put(&map->refs);
}

/*
 * Device API
 */

void dma_buf_io_invalidate_mappings(struct dma_buf_io_ctx *ctx);
int dma_buf_io_init_map(struct dma_buf_io_ctx *ctx, struct dma_buf_io_map *map);

#endif
