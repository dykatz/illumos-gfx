/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_DISPLAY_PROVIDER_H
#define	_SYS_GDI_GDI_DISPLAY_PROVIDER_H

#include <sys/gdi/gdi_provider.h>
#include <sys/gdi/gdi_display.h>
#include <sys/gdi/gdi_audio.h>
#include <sys/gdi/gdi_memory_provider.h>

#define	GDI_DISPLAY_PROVIDER_VERSION	4
#define	GDI_DISPLAY_OPS_VERSION		6

#define	GDI_DISPLAY_COMPLETE_OK		0U
#define	GDI_DISPLAY_COMPLETE_ERROR	1U

/*
 * Validated plane state handed to display provider callbacks.  It contains
 * core object identity, mode identity, layout and the core-owned BO kernel
 * mapping needed for scanout; providers never receive user handles or
 * pointers to other providers' private structures.  The mapping remains
 * valid only while the core holds the commit or scanout reference and must
 * not be retained after completion or scanout release.
 */
typedef struct gdi_display_state_plane {
	uint32_t gdsp_plane_id;
	uint32_t gdsp_head_id;
	uint32_t gdsp_format;
	uint32_t gdsp_flags;
	uint32_t gdsp_bo_id;
	uint32_t gdsp_width;
	uint32_t gdsp_height;
	uint32_t gdsp_mode_id;
	uint64_t gdsp_stride;
	uint64_t gdsp_offset;
	uint64_t gdsp_bo_size;
	void *gdsp_bo_kvaddr;
	char gdsp_domain[GDI_MEMORY_DOMAIN_NAME_MAX];
} gdi_display_state_plane_t;

typedef struct gdi_display_state {
	uint32_t gds_plane_count;
	uint32_t gds_reserved0;
	gdi_display_state_plane_t gds_planes[GDI_DISPLAY_MAX_PLANES];
} gdi_display_state_t;

typedef struct gdi_display_state_plane_v2 {
	uint32_t gdsp2_plane_id;
	uint32_t gdsp2_head_id;
	uint32_t gdsp2_format;
	uint32_t gdsp2_flags;
	uint32_t gdsp2_bo_id;
	uint32_t gdsp2_mode_id;
	uint32_t gdsp2_src_x;
	uint32_t gdsp2_src_y;
	uint32_t gdsp2_src_width;
	uint32_t gdsp2_src_height;
	uint32_t gdsp2_dst_x;
	uint32_t gdsp2_dst_y;
	uint32_t gdsp2_dst_width;
	uint32_t gdsp2_dst_height;
	uint32_t gdsp2_rotation;
	uint32_t gdsp2_alpha;
	uint32_t gdsp2_zorder;
	uint32_t gdsp2_color_space;
	uint32_t gdsp2_colorimetry;
	uint32_t gdsp2_transfer;
	uint32_t gdsp2_bpc;
	uint32_t gdsp2_reserved_align;
	uint64_t gdsp2_stride;
	uint64_t gdsp2_offset;
	uint64_t gdsp2_modifier;
	uint64_t gdsp2_bo_size;
	void *gdsp2_bo_kvaddr;
	char gdsp2_domain[GDI_MEMORY_DOMAIN_NAME_MAX];
	uint32_t gdsp2_reserved[4];
} gdi_display_state_plane_v2_t;

typedef struct gdi_display_state_v2 {
	uint32_t gds2_head_count;
	uint32_t gds2_plane_count;
	uint32_t gds2_reserved0;
	uint32_t gds2_reserved1;
	gdi_display_head_v2_state_t
	    gds2_heads[GDI_DISPLAY_V2_MAX_HEADS];
	gdi_display_state_plane_v2_t
	    gds2_planes[GDI_DISPLAY_V2_MAX_PLANES];
} gdi_display_state_v2_t;

typedef struct gdi_display_ops gdi_display_ops_t;
typedef struct gdi_display_provider gdi_display_provider_t;

/*
 * Display provider callbacks are invoked with the core lock held.  They must
 * not sleep, allocate blocking memory or call any gfx core entry point.
 * Commit completion is reported asynchronously through
 * gdi_display_commit_complete(), which is safe from thread or high-level
 * interrupt context; late, duplicate or post-reset completions are ignored.
 */
struct gdi_display_ops {
	uint32_t gdo_size;
	uint32_t gdo_version;
	int (*gdo_validate)(void *priv, const gdi_display_state_t *state);
	int (*gdo_commit)(void *priv, uint64_t commit_id,
	    const gdi_display_state_t *state, uint32_t flags,
	    uint64_t delay_ns);
	void (*gdo_cancel)(void *priv, uint64_t commit_id);
	int (*gdo_disable_scanout)(void *priv);
	int (*gdo_set_power)(void *priv, uint32_t on);
	int (*gdo_reset)(void *priv);
	/*
	 * Optional connector mode query; invoked with the core lock held and
	 * must not sleep, allocate blocking memory or call core entry points.
	 */
	int (*gdo_get_modes)(void *priv, uint32_t connector_id,
	    gdi_display_mode_desc_t *modes, uint32_t max_modes,
	    uint32_t *countp);
	/*
	 * Optional connector display-audio capability query.  Invoked with
	 * the core lock held; must not sleep, allocate blocking memory or
	 * call core entry points.  The provider fills a zeroed descriptor
	 * with current ELD/audio summary state for the connector.
	 */
	int (*gdo_get_audio)(void *priv, uint32_t connector_id,
	    gdi_display_audio_desc_t *desc);
	/*
	 * Optional connector display-audio enable/disable callbacks.  Both
	 * callbacks must be supplied together, and only after gdo_get_audio
	 * is present.  Invoked with the core lock held; must not sleep,
	 * allocate blocking memory or call core entry points.  On failure
	 * the core keeps the endpoint disabled/enabled state unchanged.
	 */
	int (*gdo_audio_enable)(void *priv, uint32_t connector_id,
	    const gdi_audio_config_t *config);
	int (*gdo_audio_disable)(void *priv, uint32_t connector_id,
	    uint32_t flags);
	/*
	 * Full display contract v2 callbacks.  All three must be supplied
	 * together.  gdo_get_modes_v2 supports a zero modes/max_modes query
	 * to return only the total mode count.
	 */
	int (*gdo_get_modes_v2)(void *priv, uint32_t connector_id,
	    uint32_t offset, gdi_display_mode_v2_desc_t *modes,
	    uint32_t max_modes, uint32_t *totalp);
	int (*gdo_validate_v2)(void *priv,
	    const gdi_display_state_v2_t *state);
	int (*gdo_commit_v2)(void *priv, uint64_t commit_id,
	    const gdi_display_state_v2_t *state, uint32_t flags,
	    uint64_t delay_ns);
};

struct gdi_display_provider {
	uint32_t gdp_size;
	uint32_t gdp_version;
	const char *gdp_name;
	uint32_t gdp_capabilities;
	const gdi_display_connector_desc_t *gdp_connectors;
	uint32_t gdp_connector_count;
	const gdi_display_head_desc_t *gdp_heads;
	uint32_t gdp_head_count;
	const gdi_display_plane_desc_t *gdp_planes;
	uint32_t gdp_plane_count;
	const gdi_display_ops_t *gdp_ops;
	void *gdp_priv;
	/*
	 * Full display contract v2 topology.  Providers may supply both the
	 * v1 compatibility arrays and the v2 arrays; core registers the v2
	 * path only when the v2 arrays and v2 callbacks are present.
	 */
	const gdi_display_connector_v2_desc_t *gdp_connectors_v2;
	uint32_t gdp_connector_count_v2;
	const gdi_display_encoder_v2_desc_t *gdp_encoders_v2;
	uint32_t gdp_encoder_count_v2;
	const gdi_display_head_v2_desc_t *gdp_heads_v2;
	uint32_t gdp_head_count_v2;
	const gdi_display_plane_v2_desc_t *gdp_planes_v2;
	uint32_t gdp_plane_count_v2;
	uint32_t gdp_display_flags;
	uint32_t gdp_reserved[4];
};

#ifdef _KERNEL
extern int gdi_display_provider_register(
    const gdi_display_provider_t *);
extern int gdi_display_provider_unregister(
    const gdi_display_provider_t *);
/*
 * Report a connector status change from provider taskq/process context (not
 * from a core-locked provider callback).  Updates topology and may quiesce an
 * active scanout; returns EIO if scanout restore fails.
 */
extern int gdi_display_provider_connector_changed(
    const gdi_display_provider_t *, uint32_t, uint32_t);
extern int gdi_display_commit_complete(const gdi_display_provider_t *,
    uint64_t, uint32_t);
#endif

#endif /* _SYS_GDI_GDI_DISPLAY_PROVIDER_H */
