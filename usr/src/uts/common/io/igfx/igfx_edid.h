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

#define	IGFX_EDID_BLOCK_SIZE		128U
#define	IGFX_EDID_READ_SIZE		256U
#define	IGFX_EDID_MAX_MODES		16U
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
