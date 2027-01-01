/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_AUDIO_H
#define	_SYS_GDI_GDI_AUDIO_H

#include <sys/gdi/gdi_provider.h>
#include <sys/gdi/gdi_display.h>

#define	GDI_AUDIO_CONSUMER_VERSION	1
#define	GDI_AUDIO_CONSUMER_OPS_VERSION	1
#define	GDI_AUDIO_ENDPOINT_VERSION	1
#define	GDI_AUDIO_CONFIG_VERSION	1
#define	GDI_AUDIO_CONSUMER_NAME_MAX	32

#define	GDI_AUDIO_FORMAT_LPCM		0x00000001U
#define	GDI_AUDIO_FORMATS_MASK		GDI_AUDIO_FORMAT_LPCM
/*
 * Controlled synthetic failure sources for enable/disable callback contract
 * testing; they are not hardware evidence and providers may ignore them.
 */
#define	GDI_AUDIO_CONFIG_FLAG_TEST_FAIL_ENABLE	0x00000001U
#define	GDI_AUDIO_CONFIG_FLAGS_MASK	\
	(GDI_AUDIO_CONFIG_FLAG_TEST_FAIL_ENABLE)
#define	GDI_AUDIO_DISABLE_FLAG_TEST_FAIL	0x00000001U
#define	GDI_AUDIO_DISABLE_FLAGS_MASK	\
	(GDI_AUDIO_DISABLE_FLAG_TEST_FAIL)

typedef struct gdi_audio_config {
	uint32_t	gac_size;
	uint32_t	gac_version;
	uint32_t	gac_sample_rate_hz;
	uint32_t	gac_channels;
	uint32_t	gac_format;
	uint32_t	gac_flags;
	uint32_t	gac_reserved0;
	uint32_t	gac_reserved1;
} gdi_audio_config_t;

typedef struct gdi_audio_endpoint {
	uint32_t	gae_size;
	uint32_t	gae_version;
	uint32_t	gae_connector_id;
	uint32_t	gae_reserved0;
	uint64_t	gae_id;
	char		gae_provider[GDI_PROVIDER_NAME_MAX];
	gdi_display_audio_desc_t gae_desc;
} gdi_audio_endpoint_t;

typedef struct gdi_audio_consumer_ops {
	uint32_t	gaco_size;
	uint32_t	gaco_version;
	void (*gaco_endpoint_add)(void *priv,
	    const gdi_audio_endpoint_t *endpoint);
	void (*gaco_endpoint_update)(void *priv,
	    const gdi_audio_endpoint_t *endpoint);
	void (*gaco_endpoint_remove)(void *priv,
	    const gdi_audio_endpoint_t *endpoint);
} gdi_audio_consumer_ops_t;

typedef struct gdi_audio_consumer {
	uint32_t	gac_size;
	uint32_t	gac_version;
	const char	*gac_name;
	const gdi_audio_consumer_ops_t *gac_ops;
	void		*gac_priv;
} gdi_audio_consumer_t;

#ifdef _KERNEL
extern int gdi_audio_consumer_register(const gdi_audio_consumer_t *);
extern int gdi_audio_consumer_unregister(const gdi_audio_consumer_t *);
extern int gdi_audio_consumer_bind(const gdi_audio_consumer_t *,
    uint64_t endpoint_id);
extern int gdi_audio_consumer_unbind(const gdi_audio_consumer_t *,
    uint64_t endpoint_id);
extern int gdi_audio_consumer_enable(const gdi_audio_consumer_t *,
    uint64_t endpoint_id, const gdi_audio_config_t *config);
extern int gdi_audio_consumer_disable(const gdi_audio_consumer_t *,
    uint64_t endpoint_id, uint32_t flags);
#endif

#endif /* _SYS_GDI_GDI_AUDIO_H */
