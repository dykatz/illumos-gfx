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

#define	GDI_DISPLAY_PROVIDER_VERSION	5
#define	GDI_DISPLAY_OPS_VERSION		7

#define	GDI_DISPLAY_COMPLETE_OK		0U
#define	GDI_DISPLAY_COMPLETE_ERROR	1U

typedef struct gdi_display_state_plane {
	uint32_t gdsp_plane_id;
	uint32_t gdsp_head_id;
	uint32_t gdsp_format;
	uint32_t gdsp_flags;
	uint32_t gdsp_bo_id;
	uint32_t gdsp_mode_id;
	uint32_t gdsp_src_x;
	uint32_t gdsp_src_y;
	uint32_t gdsp_width;
	uint32_t gdsp_height;
	uint32_t gdsp_dst_x;
	uint32_t gdsp_dst_y;
	uint32_t gdsp_dst_width;
	uint32_t gdsp_dst_height;
	uint32_t gdsp_rotation;
	uint32_t gdsp_alpha;
	uint32_t gdsp_zorder;
	uint32_t gdsp_color_space;
	uint32_t gdsp_colorimetry;
	uint32_t gdsp_transfer;
	uint32_t gdsp_bpc;
	uint32_t gdsp_reserved_align;
	uint64_t gdsp_stride;
	uint64_t gdsp_offset;
	uint64_t gdsp_modifier;
	uint64_t gdsp_bo_size;
	void *gdsp_bo_kvaddr;
	char gdsp_domain[GDI_MEMORY_DOMAIN_NAME_MAX];
	uint32_t gdsp_reserved[4];
} gdi_display_state_plane_t;

typedef struct gdi_display_state {
	uint32_t gds_head_count;
	uint32_t gds_plane_count;
	uint32_t gds_reserved0;
	uint32_t gds_reserved1;
	gdi_display_head_state_t gds_heads[GDI_DISPLAY_MAX_HEADS];
	gdi_display_state_plane_t gds_planes[GDI_DISPLAY_MAX_PLANES];
} gdi_display_state_t;

typedef struct gdi_display_ops gdi_display_ops_t;
typedef struct gdi_display_provider gdi_display_provider_t;

/*
 * Display provider callbacks are invoked with the core lock held.  They must
 * not sleep, allocate blocking memory or call any gfx core entry point.
 * Commit completion is reported asynchronously through
 * gdi_display_commit_complete(), which is safe from thread or high-level
 * interrupt context; late, duplicate or post-reset completions are ignored.
 *
 * Optional gdo_suspend and gdo_resume (either both or none) follow the same
 * execution rules as the accelerator role callbacks: invoked with the core
 * lock held, must not sleep or call core entry points, return 0 only after
 * display quiescence/resume, and return ENOTSUP for unsupported shared-power
 * combinations without changing role state.  Any other suspend failure marks
 * the display role WEDGED; resume failure wedges the role.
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
	int (*gdo_get_modes)(void *priv, uint32_t connector_id,
	    gdi_display_mode_desc_t *modes, uint32_t max_modes,
	    uint32_t *countp);
	int (*gdo_get_audio)(void *priv, uint32_t connector_id,
	    gdi_display_audio_desc_t *desc);
	int (*gdo_audio_enable)(void *priv, uint32_t connector_id,
	    const gdi_audio_config_t *config);
	int (*gdo_audio_disable)(void *priv, uint32_t connector_id,
	    uint32_t flags);
	int (*gdo_suspend)(void *priv, uint32_t flags);
	int (*gdo_resume)(void *priv, uint32_t flags);
};

struct gdi_display_provider {
	uint32_t gdp_size;
	uint32_t gdp_version;
	const char *gdp_name;
	uint32_t gdp_capabilities;
	const gdi_display_connector_desc_t *gdp_connectors;
	uint32_t gdp_connector_count;
	const gdi_display_encoder_desc_t *gdp_encoders;
	uint32_t gdp_encoder_count;
	const gdi_display_head_desc_t *gdp_heads;
	uint32_t gdp_head_count;
	const gdi_display_plane_desc_t *gdp_planes;
	uint32_t gdp_plane_count;
	const gdi_display_ops_t *gdp_ops;
	void *gdp_priv;
	uint32_t gdp_display_flags;
	uint32_t gdp_reserved[4];
};

#ifdef _KERNEL
extern int gdi_display_provider_register(
    const gdi_display_provider_t *);
extern int gdi_display_provider_unregister(
    const gdi_display_provider_t *);
extern int gdi_display_provider_connector_changed(
    const gdi_display_provider_t *, uint32_t, uint32_t);
extern int gdi_display_commit_complete(const gdi_display_provider_t *,
    uint64_t, uint32_t);
extern int gdi_display_provider_event(const gdi_display_provider_t *,
    const gdi_provider_event_t *);
#endif

#endif /* _SYS_GDI_GDI_DISPLAY_PROVIDER_H */
