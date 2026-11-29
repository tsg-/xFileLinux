/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2026 Pavel Begunkov <asml.silence@gmail.com>
 */

#ifndef _NVME_DMABUF_H
#define _NVME_DMABUF_H

#include <linux/dma-buf-io.h>

#include "nvme.h"

struct nvme_dma_buf_list {
	struct list_head ctxs;
	struct mutex lock;
	bool dead;
};

struct nvme_dma_buf_io_ctx {
	struct dma_buf_attachment *attach;
	struct nvme_dma_buf_list *buf_list;
	struct dma_buf_io_ctx *base;
	struct nvme_ctrl *ctrl;
	/* transport-specific device identifier */
	void *owner;
	struct list_head list;
};

struct nvme_dmabuf_map {
	struct dma_buf_io_map base;
	struct sg_table *sgt;
	unsigned nr_entries;
	dma_addr_t dma_list[] __counted_by(nr_entries);
};

static inline struct nvme_dmabuf_map *to_nvme_dmabuf_map(
	struct dma_buf_io_map *map)
{
	return container_of(map, struct nvme_dmabuf_map, base);
}

static inline struct nvme_dmabuf_map *nvme_req_to_map(struct request *req)
{
	struct dma_buf_io_map *map = req->bio->bi_dmabuf_map;

	return to_nvme_dmabuf_map(map);
}

extern const struct dma_buf_attach_ops nvme_dmabuf_importer_ops;
extern const struct dma_buf_io_ops nvme_dma_buf_io_ops;

/*
 * Return the nvme context of a REQ_DMABUF bio, or NULL if its map was not
 * created by an nvme transport.
 */
static inline struct nvme_dma_buf_io_ctx *nvme_bio_dmabuf_ctx(struct bio *bio)
{
	struct dma_buf_io_ctx *ctx;

	if (!IS_ENABLED(CONFIG_DMA_SHARED_BUFFER))
		return NULL;
	ctx = bio->bi_dmabuf_map->ctx;
	if (ctx->dev_ops != &nvme_dma_buf_io_ops)
		return NULL;
	return ctx->dev_priv;
}

/*
 * A map holds DMA addresses for the device of the controller it was created
 * for, so a dma-buf request may only be issued on that controller.
 */
static inline bool nvme_dmabuf_rq_owned(struct request *req)
{
	struct nvme_dma_buf_io_ctx *nctx = nvme_bio_dmabuf_ctx(req->bio);

	return nctx && nctx->ctrl == nvme_req(req)->ctrl;
}

static inline blk_status_t nvme_dmabuf_rq_refuse(struct request *req)
{
	if (req->cmd_flags & REQ_NVME_MPATH)
		return BLK_STS_TRANSPORT;
	return BLK_STS_IOERR;
}

void __nvme_remove_dmabufs(struct nvme_dma_buf_list *list);
bool __nvme_dmabufs_use_owner(struct nvme_dma_buf_list *list, void *owner);
int __nvme_init_dma_buf_io_ctx(struct nvme_ctrl *ctrl,
		struct nvme_dma_buf_list *buf_list,
		struct dma_buf_attachment *attach,
		struct dma_buf_io_ctx *ctx);
int __nvme_init_dma_buf_io_ctx_locked(struct nvme_ctrl *ctrl,
		struct nvme_dma_buf_list *buf_list,
		struct dma_buf_attachment *attach, void *owner,
		struct dma_buf_io_ctx *ctx)
	__must_hold(&buf_list->lock);

static inline void nvme_remove_dmabufs(struct nvme_dma_buf_list *list)
{
	if (IS_ENABLED(CONFIG_DMA_SHARED_BUFFER))
		__nvme_remove_dmabufs(list);
}

static inline bool nvme_dmabufs_use_owner(struct nvme_dma_buf_list *list,
		void *owner)
{
	if (!IS_ENABLED(CONFIG_DMA_SHARED_BUFFER))
		return false;
	return __nvme_dmabufs_use_owner(list, owner);
}

static inline int nvme_init_dma_buf_io_ctx(struct nvme_ctrl *ctrl,
		struct nvme_dma_buf_list *buf_list,
		struct dma_buf_attachment *attach,
		struct dma_buf_io_ctx *ctx)
{
	if (!IS_ENABLED(CONFIG_DMA_SHARED_BUFFER))
		return -EOPNOTSUPP;
	return __nvme_init_dma_buf_io_ctx(ctrl, buf_list, attach, ctx);
}

static inline int nvme_init_dma_buf_io_ctx_locked(struct nvme_ctrl *ctrl,
		struct nvme_dma_buf_list *buf_list,
		struct dma_buf_attachment *attach, void *owner,
		struct dma_buf_io_ctx *ctx)
	__must_hold(&buf_list->lock)
{
	if (!IS_ENABLED(CONFIG_DMA_SHARED_BUFFER))
		return -EOPNOTSUPP;
	return __nvme_init_dma_buf_io_ctx_locked(ctrl, buf_list, attach, owner,
						 ctx);
}

static inline void nvme_init_buf_list(struct nvme_dma_buf_list *buf_list)
{
	INIT_LIST_HEAD(&buf_list->ctxs);
	mutex_init(&buf_list->lock);
	buf_list->dead = false;
}


#endif /* _NVME_DMABUF_H */
