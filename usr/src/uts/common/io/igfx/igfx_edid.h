/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * EDID/CEA/DisplayID parser for igfx display discovery.  Modes are only
 * reported with explicit, verified timing totals from detailed timings,
 * standard-timing tables, CEA VIC tables or DisplayID type I blocks.
 */

#ifndef _IGFX_EDID_H
#define	_IGFX_EDID_H

#include <sys/types.h>

#define	IGFX_EDID_BLOCK_SIZE		128U
#define	IGFX_EDID_MAX_BLOCKS		4U
#define	IGFX_EDID_READ_SIZE		\
	(IGFX_EDID_BLOCK_SIZE * IGFX_EDID_MAX_BLOCKS)
#define	IGFX_EDID_MAX_MODES		48U
#define	IGFX_EDID_MAX_SADS		15U
#define	IGFX_EDID_ELD_MAX		96U
#define	IGFX_EDID_AUDIO_RATE_MASK	0x7fU
#define	IGFX_EDID_AUDIO_FORMATS_MASK	0x0000fffeU
#define	IGFX_EDID_AUDIO_SPEAKER_MASK	0x7fU
#define	IGFX_EDID_AUDIO_MAX_CHANNELS	32U
#define	IGFX_EDID_MODE_INTERLACED	0x00000001U
#define	IGFX_EDID_MODE_HSYNC_POSITIVE	0x00000002U
#define	IGFX_EDID_MODE_VSYNC_POSITIVE	0x00000004U
#define	IGFX_EDID_MODE_PREFERRED	0x00000008U
#define	IGFX_EDID_MODE_REDUCED_BLANKING	0x00000010U
#define	IGFX_EDID_MODE_YCBCR444		0x00000020U
#define	IGFX_EDID_MODE_YCBCR422		0x00000040U
#define	IGFX_EDID_MODE_YCBCR420		0x00000080U
#define	IGFX_EDID_MODE_HDR_STATIC	0x00000100U
#define	IGFX_EDID_MODE_HDR_HLG		0x00000200U
#define	IGFX_EDID_MODE_VRR		0x00000400U
#define	IGFX_EDID_MODE_CEA		0x00000800U
#define	IGFX_EDID_MODE_DISPLAYID		0x00001000U

typedef struct igfx_edid_mode {
	uint32_t	iem_pixel_clock_khz;
	uint32_t	iem_width;
	uint32_t	iem_height;
	uint32_t	iem_refresh_hz;
	uint32_t	iem_htotal;
	uint32_t	iem_hblank;
	uint32_t	iem_hsync_start;
	uint32_t	iem_hsync_end;
	uint32_t	iem_vtotal;
	uint32_t	iem_vblank;
	uint32_t	iem_vsync_start;
	uint32_t	iem_vsync_end;
	uint32_t	iem_flags;
	uint32_t	iem_vic;
	uint32_t	iem_bpc;
	uint32_t	iem_color_space;
	uint32_t	iem_colorimetry;
	uint32_t	iem_vrr_min_hz;
	uint32_t	iem_vrr_max_hz;
} igfx_edid_mode_t;

typedef struct igfx_edid_caps {
	uint32_t	iec_ycbcr444;
	uint32_t	iec_ycbcr422;
	uint32_t	iec_ycbcr420;
	uint32_t	iec_deep_color_bpc;
	uint32_t	iec_hdr_static;
	uint32_t	iec_hdr_hlg;
	uint32_t	iec_scdc;
	uint32_t	iec_hdmi20;
	uint32_t	iec_vrr;
	uint32_t	iec_vrr_min_hz;
	uint32_t	iec_vrr_max_hz;
	uint32_t	iec_displayid;
	uint32_t	iec_bt2020;
} igfx_edid_caps_t;

typedef struct igfx_edid_info {
	uint32_t	iei_mode_count;
	igfx_edid_mode_t iei_modes[IGFX_EDID_MAX_MODES];
	igfx_edid_caps_t iei_caps;
} igfx_edid_info_t;

typedef struct igfx_edid_audio {
	uint32_t	iea_present;
	uint32_t	iea_eld_valid;
	uint32_t	iea_eld_size;
	uint32_t	iea_sad_count;
	uint32_t	iea_speaker_mask;
	uint32_t	iea_max_channels;
	uint32_t	iea_sample_rates;
	uint32_t	iea_formats;
	uint8_t		iea_eld[IGFX_EDID_ELD_MAX];
} igfx_edid_audio_t;

int igfx_edid_parse(const uint8_t *, uint32_t, igfx_edid_info_t *);
int igfx_edid_parse_audio(const uint8_t *, uint32_t, igfx_edid_audio_t *);

#endif /* _IGFX_EDID_H */
