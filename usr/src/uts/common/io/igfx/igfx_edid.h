/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Minimal EDID base-block detailed-timing parser for the restricted igfx
 * display bring-up path.  Only explicit detailed timings are returned;
 * inferred/standard timings and extension blocks are not fabricated into
 * modes without verified timing totals.
 */

#ifndef _IGFX_EDID_H
#define	_IGFX_EDID_H

#include <sys/types.h>

#define	IGFX_EDID_MAX_MODES		16U
#define	IGFX_EDID_MODE_INTERLACED	0x00000001U
#define	IGFX_EDID_MODE_HSYNC_POSITIVE	0x00000002U
#define	IGFX_EDID_MODE_VSYNC_POSITIVE	0x00000004U
#define	IGFX_EDID_MODE_PREFERRED	0x00000008U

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
} igfx_edid_mode_t;

typedef struct igfx_edid_info {
	uint32_t	iei_mode_count;
	igfx_edid_mode_t iei_modes[IGFX_EDID_MAX_MODES];
} igfx_edid_info_t;

int igfx_edid_parse(const uint8_t *, uint32_t, igfx_edid_info_t *);

#endif /* _IGFX_EDID_H */
