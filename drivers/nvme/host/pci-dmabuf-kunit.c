// SPDX-License-Identifier: GPL-2.0
/*
 * KUnit tests for nvme_dma_buf_io_map().
 *
 * Included from pci-dmabuf.c so the static function can be called directly.
 * The exporter is a fake whose map_dma_buf() returns a hand-built sg_table,
 * which real exporters cannot be made to produce, so no device or DMA
 * mapping is involved.
 */

#include <kunit/test.h>
#include <linux/device.h>

#define NVME_DMABUF_TEST_MAX_SEGS	4
#define NVME_DMABUF_TEST_SEG_STRIDE	SZ_16M

struct nvme_dmabuf_test {
	struct dma_buf *dmabuf;
	struct dma_buf_attachment *attach;
	struct dma_buf_io_ctx ctx;
	struct nvme_dma_buf_io_ctx nvme_ctx;
	struct sg_table sgt;
	struct scatterlist sgl[NVME_DMABUF_TEST_MAX_SEGS];
	size_t real_size;
	int maps;
	int unmaps;
};

static int nvme_dmabuf_test_pin(struct dma_buf_attachment *attach)
{
	return 0;
}

static void nvme_dmabuf_test_unpin(struct dma_buf_attachment *attach)
{
}

static struct sg_table *
nvme_dmabuf_test_map_dma_buf(struct dma_buf_attachment *attach,
			     enum dma_data_direction dir)
{
	struct nvme_dmabuf_test *t = attach->dmabuf->priv;

	t->maps++;
	return &t->sgt;
}

static void nvme_dmabuf_test_unmap_dma_buf(struct dma_buf_attachment *attach,
					   struct sg_table *sgt,
					   enum dma_data_direction dir)
{
	struct nvme_dmabuf_test *t = attach->dmabuf->priv;

	t->unmaps++;
}

static void nvme_dmabuf_test_release_dma_buf(struct dma_buf *dmabuf)
{
}

static const struct dma_buf_ops nvme_dmabuf_test_ops = {
	.pin		= nvme_dmabuf_test_pin,
	.unpin		= nvme_dmabuf_test_unpin,
	.map_dma_buf	= nvme_dmabuf_test_map_dma_buf,
	.unmap_dma_buf	= nvme_dmabuf_test_unmap_dma_buf,
	.release	= nvme_dmabuf_test_release_dma_buf,
};

static void nvme_dmabuf_test_unregister_dev(void *data)
{
	root_device_unregister(data);
}

static void nvme_dmabuf_test_cleanup(void *data)
{
	struct nvme_dmabuf_test *t = data;

	t->dmabuf->size = t->real_size;
	dma_buf_detach(t->dmabuf, t->attach);
	dma_buf_put(t->dmabuf);
}

/*
 * Segment i is placed at (i + 1) * 16 MiB, so every dma_list entry has a
 * distinct, predictable value. @size is what the exporter is created with.
 */
static struct nvme_dmabuf_test *
nvme_dmabuf_test_create(struct kunit *test, size_t size,
			const unsigned int *seg_len, int nr_segs)
{
	DEFINE_DMA_BUF_EXPORT_INFO(exp_info);
	struct nvme_dmabuf_test *t;
	struct device *dev;
	int i, ret;

	KUNIT_ASSERT_LE(test, nr_segs, NVME_DMABUF_TEST_MAX_SEGS);

	t = kunit_kzalloc(test, sizeof(*t), GFP_KERNEL);
	KUNIT_ASSERT_NOT_NULL(test, t);

	dev = root_device_register("nvme-dmabuf-kunit");
	KUNIT_ASSERT_FALSE(test, IS_ERR(dev));
	ret = kunit_add_action_or_reset(test, nvme_dmabuf_test_unregister_dev,
					dev);
	KUNIT_ASSERT_EQ(test, ret, 0);

	exp_info.ops = &nvme_dmabuf_test_ops;
	exp_info.size = size;
	exp_info.flags = O_RDWR;
	exp_info.priv = t;
	t->dmabuf = dma_buf_export(&exp_info);
	KUNIT_ASSERT_FALSE(test, IS_ERR(t->dmabuf));
	t->real_size = size;

	t->attach = dma_buf_dynamic_attach(t->dmabuf, dev,
					   &nvme_dmabuf_importer_ops, &t->ctx);
	if (IS_ERR(t->attach)) {
		dma_buf_put(t->dmabuf);
		KUNIT_ASSERT_FAILURE(test, "dma_buf_dynamic_attach: %pe",
				     t->attach);
	}
	ret = kunit_add_action_or_reset(test, nvme_dmabuf_test_cleanup, t);
	KUNIT_ASSERT_EQ(test, ret, 0);

	t->nvme_ctx.attach = t->attach;
	t->ctx.dmabuf = t->dmabuf;
	t->ctx.dir = DMA_BIDIRECTIONAL;
	t->ctx.dev_priv = &t->nvme_ctx;

	sg_init_table(t->sgl, nr_segs);
	for (i = 0; i < nr_segs; i++) {
		sg_dma_address(&t->sgl[i]) =
			(i + 1) * (dma_addr_t)NVME_DMABUF_TEST_SEG_STRIDE;
		sg_dma_len(&t->sgl[i]) = seg_len[i];
	}
	t->sgt.sgl = t->sgl;
	t->sgt.nents = nr_segs;
	t->sgt.orig_nents = nr_segs;
	return t;
}

/*
 * The size is changed after export so that the dma-buf object itself stays
 * small whatever size the importer is shown.
 */
static void nvme_dmabuf_test_set_size(struct nvme_dmabuf_test *t, u64 size)
{
	t->dmabuf->size = size;
}

static struct dma_buf_io_map *nvme_dmabuf_test_map(struct nvme_dmabuf_test *t)
{
	struct dma_buf_io_map *map;

	dma_resv_lock(t->dmabuf->resv, NULL);
	map = nvme_dma_buf_io_map(&t->ctx);
	dma_resv_unlock(t->dmabuf->resv);
	return map;
}

/* Mirrors what dma_buf_io_invalidate_mappings() does to a published map. */
static void nvme_dmabuf_test_drop_map(struct nvme_dmabuf_test *t,
				      struct dma_buf_io_map *map)
{
	dma_resv_lock(t->dmabuf->resv, NULL);
	percpu_ref_kill(&map->refs);
	wait_for_completion(&map->drained);
	percpu_ref_exit(&map->refs);
	nvme_dma_buf_io_unmap(&t->ctx, map);
	dma_resv_unlock(t->dmabuf->resv);
}

/*
 * @maps is how many times the exporter should have been asked for a table:
 * 0 when the size is refused up front, 1 when the table itself is refused.
 */
static void nvme_dmabuf_test_expect_einval(struct kunit *test,
					   struct nvme_dmabuf_test *t,
					   int maps)
{
	struct dma_buf_io_map *map = nvme_dmabuf_test_map(t);

	if (IS_ERR(map)) {
		KUNIT_EXPECT_EQ(test, PTR_ERR(map), -EINVAL);
	} else {
		KUNIT_FAIL(test, "mapping was accepted, expected -EINVAL");
		nvme_dmabuf_test_drop_map(t, map);
	}
	KUNIT_EXPECT_EQ(test, t->maps, maps);
	KUNIT_EXPECT_EQ(test, t->unmaps, t->maps);
}

static void nvme_dmabuf_map_accepts_exact_sgt(struct kunit *test)
{
	static const unsigned int segs[] = { SZ_8K, SZ_8K };
	struct nvme_dmabuf_test *t;
	struct nvme_dmabuf_map *map;
	struct dma_buf_io_map *base;
	int i;

	t = nvme_dmabuf_test_create(test, SZ_16K, segs, ARRAY_SIZE(segs));

	base = nvme_dmabuf_test_map(t);
	KUNIT_ASSERT_FALSE_MSG(test, IS_ERR(base), "map failed: %pe", base);
	map = to_nvme_dmabuf_map(base);

	KUNIT_EXPECT_EQ(test, map->nr_entries, 4U);
	for (i = 0; i < 4; i++) {
		dma_addr_t seg = (i / 2 + 1) * (dma_addr_t)NVME_DMABUF_TEST_SEG_STRIDE;

		KUNIT_EXPECT_EQ(test, map->dma_list[i],
				seg + (i % 2) * NVME_CTRL_PAGE_SIZE);
	}
	KUNIT_EXPECT_EQ(test, t->maps, 1);
	KUNIT_EXPECT_EQ(test, t->unmaps, 0);

	nvme_dmabuf_test_drop_map(t, base);
	KUNIT_EXPECT_EQ(test, t->unmaps, 1);
}

static void nvme_dmabuf_map_rejects_oversized_sgt(struct kunit *test)
{
	static const unsigned int segs[] = { SZ_8K, SZ_8K + NVME_CTRL_PAGE_SIZE };
	struct nvme_dmabuf_test *t;

	t = nvme_dmabuf_test_create(test, SZ_16K, segs, ARRAY_SIZE(segs));
	nvme_dmabuf_test_expect_einval(test, t, 1);
}

static void nvme_dmabuf_map_rejects_short_sgt(struct kunit *test)
{
	static const unsigned int segs[] = { SZ_8K };
	struct nvme_dmabuf_test *t;

	t = nvme_dmabuf_test_create(test, SZ_16K, segs, ARRAY_SIZE(segs));
	nvme_dmabuf_test_expect_einval(test, t, 1);
}

static void nvme_dmabuf_map_rejects_zero_size(struct kunit *test)
{
	static const unsigned int segs[] = { SZ_16K };
	struct nvme_dmabuf_test *t;

	t = nvme_dmabuf_test_create(test, SZ_16K, segs, ARRAY_SIZE(segs));
	nvme_dmabuf_test_set_size(t, 0);
	nvme_dmabuf_test_expect_einval(test, t, 0);
}

static void nvme_dmabuf_map_rejects_larger_than_uint_max(struct kunit *test)
{
	static const unsigned int segs[] = { SZ_16K };
	struct nvme_dmabuf_test *t;

	t = nvme_dmabuf_test_create(test, SZ_16K, segs, ARRAY_SIZE(segs));
	nvme_dmabuf_test_set_size(t, (u64)UINT_MAX + 1);
	nvme_dmabuf_test_expect_einval(test, t, 0);
}

/*
 * 16 TiB + 16 KiB: nr_entries truncated to 32 bits is 4, which a 16 KiB table
 * fills exactly, so without the size check this is accepted.
 */
static void nvme_dmabuf_map_rejects_wrapped_entry_count(struct kunit *test)
{
	static const unsigned int segs[] = { SZ_16K };
	struct nvme_dmabuf_test *t;

	t = nvme_dmabuf_test_create(test, SZ_16K, segs, ARRAY_SIZE(segs));
	nvme_dmabuf_test_set_size(t, (1ULL << 44) + SZ_16K);
	nvme_dmabuf_test_expect_einval(test, t, 0);
}

static void nvme_dmabuf_map_rejects_unaligned_size(struct kunit *test)
{
	static const unsigned int segs[] = { SZ_16K };
	struct nvme_dmabuf_test *t;

	t = nvme_dmabuf_test_create(test, SZ_16K + 512, segs,
				    ARRAY_SIZE(segs));
	nvme_dmabuf_test_expect_einval(test, t, 0);
}

static struct kunit_case nvme_dmabuf_map_cases[] = {
	KUNIT_CASE(nvme_dmabuf_map_accepts_exact_sgt),
	KUNIT_CASE(nvme_dmabuf_map_rejects_oversized_sgt),
	KUNIT_CASE(nvme_dmabuf_map_rejects_short_sgt),
	KUNIT_CASE(nvme_dmabuf_map_rejects_zero_size),
	KUNIT_CASE(nvme_dmabuf_map_rejects_larger_than_uint_max),
	KUNIT_CASE(nvme_dmabuf_map_rejects_wrapped_entry_count),
	KUNIT_CASE(nvme_dmabuf_map_rejects_unaligned_size),
	{}
};

static struct kunit_suite nvme_dmabuf_map_suite = {
	.name = "nvme-dmabuf-map",
	.test_cases = nvme_dmabuf_map_cases,
};

kunit_test_suites(&nvme_dmabuf_map_suite);
