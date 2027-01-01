/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * EDID base-block detailed-timing parsing.  The EDID byte layout and sync
 * flag definitions come from the VESA EDID 1.4 specification; Linux DRM
 * was consulted only as a semantic cross-check for defensive handling of
 * malformed descriptors.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/null.h>

#include "igfx_edid.h"

#define	IGFX_EDID_BLOCK_SIZE		128U
#define	IGFX_EDID_DETAILED_OFFSET	54U
#define	IGFX_EDID_DETAILED_SIZE		18U
#define	IGFX_EDID_DETAILED_COUNT	4U
#define	IGFX_EDID_MAX_WIDTH		4096U
#define	IGFX_EDID_MAX_HEIGHT		2160U
#define	IGFX_EDID_MIN_ACTIVE		64U
#define	IGFX_EDID_MIN_REFRESH_HZ	10U
#define	IGFX_EDID_MAX_REFRESH_HZ	300U
#define	IGFX_EDID_PT_STEREO		0x20U
#define	IGFX_EDID_PT_SEPARATE_SYNC	0x18U
#define	IGFX_EDID_PT_HSYNC_POSITIVE	0x02U
#define	IGFX_EDID_PT_VSYNC_POSITIVE	0x04U
#define	IGFX_EDID_PT_INTERLACED		0x80U
#define	IGFX_EDID_DESCRIPTOR_MONITOR_NAME	0xfcU
#define	IGFX_EDID_EXTENSION_CEA		0x02U
#define	IGFX_EDID_CEA_BASIC_AUDIO	0x80U
#define	IGFX_EDID_CEA_DB_AUDIO		1U
#define	IGFX_EDID_CEA_DB_VENDOR		3U
#define	IGFX_EDID_CEA_DB_SPEAKER	4U
#define	IGFX_EDID_CEA_HDMI_OUI_0	0x03U
#define	IGFX_EDID_CEA_HDMI_OUI_1	0x0cU
#define	IGFX_EDID_CEA_HDMI_OUI_2	0x00U
#define	IGFX_EDID_CEA_AI_FLAG		0x80U
#define	IGFX_EDID_ELD_HEADER_SIZE	4U
#define	IGFX_EDID_ELD_BASELINE_OFFSET	20U
#define	IGFX_EDID_ELD_MAX_MNL		13U
#define	IGFX_EDID_ELD_VER_CEA861D	(2U << 3)
#define	IGFX_EDID_ELD_SUPPORTS_AI	0x02U
#define	IGFX_EDID_CEA_REV_MAX		3U

static boolean_t
igfx_edid_block_checksum_valid(const uint8_t *buf)
{
	uint32_t i;
	uint32_t sum = 0;

	for (i = 0; i < IGFX_EDID_BLOCK_SIZE; i++)
		sum += buf[i];
	return ((sum & 0xffU) == 0);
}

static boolean_t
igfx_edid_block_valid(const uint8_t *buf)
{
	static const uint8_t hdr[8] = {
		0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00
	};
	uint32_t i;

	for (i = 0; i < sizeof (hdr); i++) {
		if (buf[i] != hdr[i])
			return (B_FALSE);
	}
	return (igfx_edid_block_checksum_valid(buf));
}

static boolean_t
igfx_edid_parse_detailed(const uint8_t *d, igfx_edid_mode_t *m)
{
	uint32_t pixel_clock;
	uint32_t hactive;
	uint32_t hblank;
	uint32_t vactive;
	uint32_t vblank;
	uint32_t hsync_offset;
	uint32_t hsync_width;
	uint32_t vsync_offset;
	uint32_t vsync_width;
	uint32_t htotal;
	uint32_t vtotal;
	uint32_t hsync_start;
	uint32_t hsync_end;
	uint32_t vsync_start;
	uint32_t vsync_end;
	uint32_t refresh;
	uint64_t denom;
	uint32_t flags = 0;

	pixel_clock = ((uint32_t)d[0] | ((uint32_t)d[1] << 8)) * 10U;
	if (pixel_clock == 0)
		return (B_FALSE);
	if ((d[17] & IGFX_EDID_PT_STEREO) != 0)
		return (B_FALSE);
	if ((d[17] & IGFX_EDID_PT_SEPARATE_SYNC) !=
	    IGFX_EDID_PT_SEPARATE_SYNC)
		return (B_FALSE);
	/*
	 * Interlaced timing register semantics require half-line handling
	 * that this restricted progressive path does not implement yet.
	 */
	if ((d[17] & IGFX_EDID_PT_INTERLACED) != 0)
		return (B_FALSE);

	hactive = (uint32_t)d[2] | (((uint32_t)d[4] & 0xf0U) << 4);
	hblank = (uint32_t)d[3] | (((uint32_t)d[4] & 0x0fU) << 8);
	vactive = (uint32_t)d[5] | (((uint32_t)d[7] & 0xf0U) << 4);
	vblank = (uint32_t)d[6] | (((uint32_t)d[7] & 0x0fU) << 8);
	hsync_offset = (uint32_t)d[8] |
	    (((uint32_t)d[11] & 0xc0U) << 2);
	hsync_width = (uint32_t)d[9] |
	    (((uint32_t)d[11] & 0x30U) << 4);
	vsync_offset = ((uint32_t)d[10] >> 4) |
	    (((uint32_t)d[11] & 0x0cU) << 2);
	vsync_width = ((uint32_t)d[10] & 0x0fU) |
	    (((uint32_t)d[11] & 0x03U) << 4);

	if (hactive < IGFX_EDID_MIN_ACTIVE ||
	    vactive < IGFX_EDID_MIN_ACTIVE ||
	    hactive > IGFX_EDID_MAX_WIDTH ||
	    vactive > IGFX_EDID_MAX_HEIGHT ||
	    hblank == 0 || vblank == 0 ||
	    hsync_width == 0 || vsync_width == 0)
		return (B_FALSE);

	htotal = hactive + hblank;
	vtotal = vactive + vblank;
	if (htotal > 65536U || vtotal > 65536U)
		return (B_FALSE);
	hsync_start = hactive + hsync_offset;
	hsync_end = hsync_start + hsync_width;
	vsync_start = vactive + vsync_offset;
	vsync_end = vsync_start + vsync_width;
	if (hsync_end > htotal || vsync_end > vtotal)
		return (B_FALSE);

	denom = (uint64_t)htotal * (uint64_t)vtotal;
	refresh = (uint32_t)(((uint64_t)pixel_clock * 1000ULL +
	    denom / 2ULL) / denom);
	if (refresh < IGFX_EDID_MIN_REFRESH_HZ ||
	    refresh > IGFX_EDID_MAX_REFRESH_HZ)
		return (B_FALSE);

	if ((d[17] & IGFX_EDID_PT_HSYNC_POSITIVE) != 0)
		flags |= IGFX_EDID_MODE_HSYNC_POSITIVE;
	if ((d[17] & IGFX_EDID_PT_VSYNC_POSITIVE) != 0)
		flags |= IGFX_EDID_MODE_VSYNC_POSITIVE;

	m->iem_pixel_clock_khz = pixel_clock;
	m->iem_width = hactive;
	m->iem_height = vactive;
	m->iem_refresh_hz = refresh;
	m->iem_htotal = htotal;
	m->iem_hblank = hblank;
	m->iem_hsync_start = hsync_start;
	m->iem_hsync_end = hsync_end;
	m->iem_vtotal = vtotal;
	m->iem_vblank = vblank;
	m->iem_vsync_start = vsync_start;
	m->iem_vsync_end = vsync_end;
	m->iem_flags = flags;
	return (B_TRUE);
}

static boolean_t
igfx_edid_mode_duplicate(const igfx_edid_info_t *out,
    const igfx_edid_mode_t *m)
{
	uint32_t i;

	for (i = 0; i < out->iei_mode_count; i++) {
		const igfx_edid_mode_t *e = &out->iei_modes[i];

		if (e->iem_width == m->iem_width &&
		    e->iem_height == m->iem_height &&
		    e->iem_pixel_clock_khz == m->iem_pixel_clock_khz &&
		    e->iem_refresh_hz == m->iem_refresh_hz &&
		    e->iem_htotal == m->iem_htotal &&
		    e->iem_vtotal == m->iem_vtotal)
			return (B_TRUE);
	}
	return (B_FALSE);
}

int
igfx_edid_parse(const uint8_t *buf, uint32_t len, igfx_edid_info_t *out)
{
	uint32_t i;

	if (buf == NULL || out == NULL || len < IGFX_EDID_BLOCK_SIZE)
		return (EINVAL);
	if (!igfx_edid_block_valid(buf))
		return (EINVAL);

	out->iei_mode_count = 0;
	for (i = 0; i < IGFX_EDID_DETAILED_COUNT; i++) {
		const uint8_t *d = buf + IGFX_EDID_DETAILED_OFFSET +
		    i * IGFX_EDID_DETAILED_SIZE;
		igfx_edid_mode_t mode;

		if (!igfx_edid_parse_detailed(d, &mode))
			continue;
		if (igfx_edid_mode_duplicate(out, &mode))
			continue;
		if (out->iei_mode_count >= IGFX_EDID_MAX_MODES)
			break;
		if (out->iei_mode_count == 0)
			mode.iem_flags |= IGFX_EDID_MODE_PREFERRED;
		out->iei_modes[out->iei_mode_count++] = mode;
	}
	return (0);
}


static uint32_t
igfx_edid_monitor_name(const uint8_t *buf, uint8_t *name)
{
	uint32_t i;
	uint32_t j;

	for (i = 0; i < IGFX_EDID_DETAILED_COUNT; i++) {
		const uint8_t *d = buf + IGFX_EDID_DETAILED_OFFSET +
		    i * IGFX_EDID_DETAILED_SIZE;

		if (d[0] != 0 || d[1] != 0 || d[2] != 0 ||
		    d[3] != IGFX_EDID_DESCRIPTOR_MONITOR_NAME)
			continue;
		for (j = 0; j < IGFX_EDID_ELD_MAX_MNL; j++) {
			if (d[5 + j] == 0x0aU || d[5 + j] == 0)
				break;
			name[j] = d[5 + j];
		}
		return (j);
	}
	return (0);
}

int
igfx_edid_parse_audio(const uint8_t *buf, uint32_t len,
    igfx_edid_audio_t *out)
{
	const uint8_t *ext;
	uint8_t sads[IGFX_EDID_MAX_SADS * 3U];
	uint8_t name[IGFX_EDID_ELD_MAX_MNL];
	uint8_t cea_rev;
	uint32_t extensions;
	uint32_t dtd_offset;
	uint32_t pos;
	uint32_t sad_count = 0;
	uint32_t speaker_mask = 0;
	uint32_t max_channels = 0;
	uint32_t sample_rates = 0;
	uint32_t formats = 0;
	uint32_t mnl;
	uint32_t baseline_bytes;
	uint32_t baseline_dwords;
	uint32_t eld_size;
	uint32_t i;
	uint32_t j;
	uint8_t *raw = (uint8_t *)out;
	boolean_t basic_audio = B_FALSE;
	boolean_t supports_ai = B_FALSE;

	if (buf == NULL || out == NULL || len < IGFX_EDID_BLOCK_SIZE)
		return (EINVAL);
	if (!igfx_edid_block_valid(buf))
		return (EINVAL);
	for (i = 0; i < sizeof (*out); i++)
		raw[i] = 0;

	extensions = buf[126];
	if (extensions == 0 || len < 2U * IGFX_EDID_BLOCK_SIZE)
		return (0);
	ext = buf + IGFX_EDID_BLOCK_SIZE;
	if (!igfx_edid_block_checksum_valid(ext) ||
	    ext[0] != IGFX_EDID_EXTENSION_CEA)
		return (0);
	dtd_offset = ext[2];
	if (dtd_offset == 0)
		dtd_offset = 127U;
	if (dtd_offset < 4U || dtd_offset > 127U)
		return (0);
	basic_audio = (ext[3] & IGFX_EDID_CEA_BASIC_AUDIO) != 0;
	cea_rev = ext[1];
	if (cea_rev > IGFX_EDID_CEA_REV_MAX)
		cea_rev = IGFX_EDID_CEA_REV_MAX;

	pos = 4;
	while (pos < dtd_offset) {
		uint8_t hdr = ext[pos];
		uint8_t tag;
		uint8_t blen;
		const uint8_t *data;

		if (hdr == 0)
			break;
		tag = hdr >> 5;
		blen = hdr & 0x1fU;
		if ((uint32_t)blen > dtd_offset - pos - 1U)
			break;
		data = ext + pos + 1U;
		if (tag == IGFX_EDID_CEA_DB_AUDIO) {
			for (j = 0; j + 2U < blen; j += 3U) {
				uint8_t fmt = (data[j] >> 3) & 0xfU;
				uint32_t ch = (data[j] & 0x7U) + 1U;

				if (fmt == 0 ||
				    sad_count >= IGFX_EDID_MAX_SADS)
					continue;
				sads[sad_count * 3U] = data[j];
				sads[sad_count * 3U + 1U] = data[j + 1U];
				sads[sad_count * 3U + 2U] = data[j + 2U];
				sad_count++;
				if (ch > max_channels)
					max_channels = ch;
				sample_rates |= data[j + 1U] & 0x7fU;
				formats |= 1U << fmt;
			}
		} else if (tag == IGFX_EDID_CEA_DB_SPEAKER) {
			if (blen >= 1U)
				speaker_mask = data[0] & 0x7fU;
		} else if (tag == IGFX_EDID_CEA_DB_VENDOR) {
			if (blen >= 5U &&
			    data[0] == IGFX_EDID_CEA_HDMI_OUI_0 &&
			    data[1] == IGFX_EDID_CEA_HDMI_OUI_1 &&
			    data[2] == IGFX_EDID_CEA_HDMI_OUI_2 &&
			    blen >= 6U &&
			    (data[5] & IGFX_EDID_CEA_AI_FLAG) != 0)
				supports_ai = B_TRUE;
		}
		pos += 1U + blen;
	}

	if (!basic_audio && sad_count == 0)
		return (0);
	mnl = igfx_edid_monitor_name(buf, name);
	out->iea_present = 1;
	out->iea_eld_valid = 1;
	out->iea_sad_count = sad_count;
	out->iea_speaker_mask = speaker_mask;
	out->iea_max_channels = max_channels;
	out->iea_sample_rates = sample_rates;
	out->iea_formats = formats;
	out->iea_eld[0] = IGFX_EDID_ELD_VER_CEA861D;
	out->iea_eld[4] = (uint8_t)((cea_rev << 5) | (mnl & 0x1fU));
	out->iea_eld[5] = (uint8_t)((sad_count << 4) |
	    (supports_ai ? IGFX_EDID_ELD_SUPPORTS_AI : 0));
	out->iea_eld[7] = (uint8_t)(speaker_mask & 0x7fU);
	out->iea_eld[16] = buf[8];
	out->iea_eld[17] = buf[9];
	out->iea_eld[18] = buf[10];
	out->iea_eld[19] = buf[11];
	for (i = 0; i < mnl; i++)
		out->iea_eld[IGFX_EDID_ELD_BASELINE_OFFSET + i] = name[i];
	for (i = 0; i < sad_count * 3U; i++) {
		out->iea_eld[IGFX_EDID_ELD_BASELINE_OFFSET + mnl + i] =
		    sads[i];
	}
	baseline_bytes = IGFX_EDID_ELD_BASELINE_OFFSET -
	    IGFX_EDID_ELD_HEADER_SIZE + mnl + sad_count * 3U;
	baseline_dwords = (baseline_bytes + 3U) / 4U;
	out->iea_eld[2] = (uint8_t)baseline_dwords;
	eld_size = IGFX_EDID_ELD_HEADER_SIZE + baseline_dwords * 4U;
	if (eld_size > IGFX_EDID_ELD_MAX) {
		for (i = 0; i < sizeof (*out); i++)
			raw[i] = 0;
		return (0);
	}
	out->iea_eld_size = eld_size;
	return (0);
}
