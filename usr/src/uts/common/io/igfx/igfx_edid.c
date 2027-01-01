/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * EDID base-block, CEA-861/CTA, HDMI VSDB/HF-VSDB and DisplayID timing and
 * capability parsing.  Byte layouts come from the VESA EDID 1.4, CTA-861 and
 * DisplayID specifications; Linux DRM was consulted only as a semantic
 * cross-check for defensive handling of malformed descriptors.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/null.h>

#include "igfx_edid.h"

#define	IGFX_EDID_DETAILED_OFFSET	54U
#define	IGFX_EDID_DETAILED_SIZE		18U
#define	IGFX_EDID_DETAILED_COUNT	4U
#define	IGFX_EDID_STANDARD_OFFSET	38U
#define	IGFX_EDID_STANDARD_COUNT	8U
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
#define	IGFX_EDID_EXTENSION_DISPLAYID	0x70U
#define	IGFX_EDID_CEA_BASIC_AUDIO	0x80U
#define	IGFX_EDID_CEA_DB_AUDIO		1U
#define	IGFX_EDID_CEA_DB_VIDEO		2U
#define	IGFX_EDID_CEA_DB_VENDOR		3U
#define	IGFX_EDID_CEA_DB_SPEAKER	4U
#define	IGFX_EDID_CEA_DB_EXTENDED	7U
#define	IGFX_EDID_CEA_HDMI_OUI_0	0x03U
#define	IGFX_EDID_CEA_HDMI_OUI_1	0x0cU
#define	IGFX_EDID_CEA_HDMI_OUI_2	0x00U
#define	IGFX_EDID_CEA_HF_OUI_0		0xd8U
#define	IGFX_EDID_CEA_HF_OUI_1		0x5dU
#define	IGFX_EDID_CEA_HF_OUI_2		0xc4U
#define	IGFX_EDID_CEA_AI_FLAG		0x80U
#define	IGFX_EDID_ELD_HEADER_SIZE	4U
#define	IGFX_EDID_ELD_BASELINE_OFFSET	20U
#define	IGFX_EDID_ELD_MAX_MNL		13U
#define	IGFX_EDID_ELD_VER_CEA861D	(2U << 3)
#define	IGFX_EDID_ELD_SUPPORTS_AI	0x02U
#define	IGFX_EDID_CEA_REV_MAX		3U

typedef struct igfx_edid_standard {
	uint32_t	ies_width;
	uint32_t	ies_height;
	uint32_t	ies_refresh_hz;
	uint32_t	ies_pixel_clock_khz;
	uint32_t	ies_htotal;
	uint32_t	ies_hblank;
	uint32_t	ies_hsync_start;
	uint32_t	ies_hsync_end;
	uint32_t	ies_vtotal;
	uint32_t	ies_vblank;
	uint32_t	ies_vsync_start;
	uint32_t	ies_vsync_end;
	uint32_t	ies_flags;
} igfx_edid_standard_t;

typedef struct igfx_edid_vic {
	uint32_t	iev_vic;
	uint32_t	iev_width;
	uint32_t	iev_height;
	uint32_t	iev_refresh_hz;
	uint32_t	iev_pixel_clock_khz;
	uint32_t	iev_htotal;
	uint32_t	iev_hblank;
	uint32_t	iev_hsync_start;
	uint32_t	iev_hsync_end;
	uint32_t	iev_vtotal;
	uint32_t	iev_vblank;
	uint32_t	iev_vsync_start;
	uint32_t	iev_vsync_end;
	uint32_t	iev_flags;
} igfx_edid_vic_t;

static const igfx_edid_standard_t igfx_edid_standard_timings[] = {
	{ 640, 480, 60, 25175, 800, 160, 656, 752, 525, 45, 490, 492, 0 },
	{ 800, 600, 60, 40000, 1056, 256, 840, 968, 628, 28, 601, 605,
	    IGFX_EDID_MODE_HSYNC_POSITIVE | IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 1024, 768, 60, 65000, 1344, 320, 1048, 1184, 806, 38, 771, 777, 0 },
	{ 1280, 720, 60, 74250, 1650, 370, 1390, 1430, 750, 30, 725, 730,
	    IGFX_EDID_MODE_HSYNC_POSITIVE | IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 1280, 800, 60, 83500, 1680, 400, 1328, 1392, 831, 31, 803, 807, 0 },
	{ 1280, 1024, 60, 108000, 1688, 408, 1328, 1440, 1066, 42, 1025, 1028,
	    IGFX_EDID_MODE_HSYNC_POSITIVE | IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 1366, 768, 60, 85500, 1792, 426, 1436, 1579, 798, 30, 771, 774,
	    IGFX_EDID_MODE_HSYNC_POSITIVE | IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 1440, 900, 60, 106500, 1904, 464, 1520, 1584, 934, 34, 903, 907, 0 },
	{ 1600, 1200, 60, 162000, 2160, 560, 1664, 1856, 1250, 50, 1201, 1204,
	    IGFX_EDID_MODE_HSYNC_POSITIVE | IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 1920, 1080, 60, 148500, 2200, 280, 2008, 2052, 1125, 45, 1084, 1088,
	    IGFX_EDID_MODE_HSYNC_POSITIVE | IGFX_EDID_MODE_VSYNC_POSITIVE }
};

static const igfx_edid_vic_t igfx_edid_vics[] = {
	{ 1, 640, 480, 60, 25175, 800, 160, 656, 752, 525, 45, 490, 492,
	    IGFX_EDID_MODE_CEA },
	{ 4, 1280, 720, 60, 74250, 1650, 370, 1390, 1430, 750, 30, 725, 730,
	    IGFX_EDID_MODE_CEA | IGFX_EDID_MODE_HSYNC_POSITIVE |
	    IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 16, 1920, 1080, 60, 148500, 2200, 280, 2008, 2052, 1125, 45,
	    1084, 1088, IGFX_EDID_MODE_CEA | IGFX_EDID_MODE_HSYNC_POSITIVE |
	    IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 17, 720, 576, 50, 27000, 864, 144, 732, 796, 625, 49, 580, 583,
	    IGFX_EDID_MODE_CEA },
	{ 19, 1280, 720, 50, 74250, 1980, 700, 1720, 1760, 750, 30, 725, 730,
	    IGFX_EDID_MODE_CEA | IGFX_EDID_MODE_HSYNC_POSITIVE |
	    IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 31, 1920, 1080, 50, 148500, 2640, 720, 2448, 2492, 1125, 45,
	    1084, 1088, IGFX_EDID_MODE_CEA | IGFX_EDID_MODE_HSYNC_POSITIVE |
	    IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 32, 1920, 1080, 24, 74250, 2750, 830, 2558, 2602, 1125, 45,
	    1084, 1088, IGFX_EDID_MODE_CEA | IGFX_EDID_MODE_HSYNC_POSITIVE |
	    IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 33, 1920, 1080, 25, 74250, 2640, 720, 2448, 2492, 1125, 45,
	    1084, 1088, IGFX_EDID_MODE_CEA | IGFX_EDID_MODE_HSYNC_POSITIVE |
	    IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 34, 1920, 1080, 30, 74250, 2200, 280, 2008, 2052, 1125, 45,
	    1084, 1088, IGFX_EDID_MODE_CEA | IGFX_EDID_MODE_HSYNC_POSITIVE |
	    IGFX_EDID_MODE_VSYNC_POSITIVE },
	{ 81, 1366, 768, 60, 85500, 1792, 426, 1436, 1579, 798, 30, 771, 774,
	    IGFX_EDID_MODE_CEA | IGFX_EDID_MODE_HSYNC_POSITIVE |
	    IGFX_EDID_MODE_VSYNC_POSITIVE }
};

static void
igfx_edid_zero(void *buf, size_t len)
{
	uint8_t *p = buf;
	size_t i;

	for (i = 0; i < len; i++)
		p[i] = 0;
}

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

	igfx_edid_zero(m, sizeof (*m));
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
	m->iem_bpc = 8;
	m->iem_color_space = 0;
	m->iem_colorimetry = 1;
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

static void
igfx_edid_add_mode(igfx_edid_info_t *out, const igfx_edid_mode_t *m)
{
	igfx_edid_mode_t copy = *m;

	if (out->iei_mode_count >= IGFX_EDID_MAX_MODES ||
	    igfx_edid_mode_duplicate(out, &copy))
		return;
	out->iei_modes[out->iei_mode_count++] = copy;
}

static boolean_t
igfx_edid_standard_lookup(uint32_t width, uint32_t height,
    uint32_t refresh, igfx_edid_standard_t *out)
{
	uint32_t i;

	for (i = 0; i < sizeof (igfx_edid_standard_timings) /
	    sizeof (igfx_edid_standard_timings[0]); i++) {
		const igfx_edid_standard_t *s =
		    &igfx_edid_standard_timings[i];
		if (s->ies_width == width && s->ies_height == height &&
		    s->ies_refresh_hz == refresh) {
			*out = *s;
			return (B_TRUE);
		}
	}
	return (B_FALSE);
}

static void
igfx_edid_parse_standard(const uint8_t *buf, igfx_edid_info_t *out)
{
	uint32_t i;

	for (i = 0; i < IGFX_EDID_STANDARD_COUNT; i++) {
		const uint8_t *d = buf + IGFX_EDID_STANDARD_OFFSET + i * 2U;
		uint32_t width;
		uint32_t height;
		uint32_t refresh;
		uint32_t aspect;
		igfx_edid_standard_t st;
		igfx_edid_mode_t m;

		if (d[0] == 0x01U && d[1] == 0x01U)
			continue;
		if (d[0] == 0x00U || d[1] == 0x00U)
			continue;
		width = ((uint32_t)d[0] + 31U) * 8U;
		aspect = (d[1] >> 6) & 0x3U;
		refresh = (uint32_t)(d[1] & 0x3fU) + 60U;
		switch (aspect) {
		case 0:
			height = width;
			break;
		case 1:
			height = (width * 3U) / 4U;
			break;
		case 2:
			height = (width * 4U) / 5U;
			break;
		case 3:
			height = (width * 9U) / 16U;
			break;
		default:
			continue;
		}
		if (!igfx_edid_standard_lookup(width, height, refresh, &st))
			continue;
		igfx_edid_zero(&m, sizeof (m));
		m.iem_pixel_clock_khz = st.ies_pixel_clock_khz;
		m.iem_width = st.ies_width;
		m.iem_height = st.ies_height;
		m.iem_refresh_hz = st.ies_refresh_hz;
		m.iem_htotal = st.ies_htotal;
		m.iem_hblank = st.ies_hblank;
		m.iem_hsync_start = st.ies_hsync_start;
		m.iem_hsync_end = st.ies_hsync_end;
		m.iem_vtotal = st.ies_vtotal;
		m.iem_vblank = st.ies_vblank;
		m.iem_vsync_start = st.ies_vsync_start;
		m.iem_vsync_end = st.ies_vsync_end;
		m.iem_flags = st.ies_flags;
		m.iem_bpc = 8;
		m.iem_colorimetry = 1;
		igfx_edid_add_mode(out, &m);
	}
}

static void
igfx_edid_parse_vic(uint32_t vic, igfx_edid_info_t *out, uint32_t extra)
{
	uint32_t i;

	for (i = 0; i < sizeof (igfx_edid_vics) /
	    sizeof (igfx_edid_vics[0]); i++) {
		const igfx_edid_vic_t *v = &igfx_edid_vics[i];
		igfx_edid_mode_t m;

		if (v->iev_vic != vic)
			continue;
		igfx_edid_zero(&m, sizeof (m));
		m.iem_pixel_clock_khz = v->iev_pixel_clock_khz;
		m.iem_width = v->iev_width;
		m.iem_height = v->iev_height;
		m.iem_refresh_hz = v->iev_refresh_hz;
		m.iem_htotal = v->iev_htotal;
		m.iem_hblank = v->iev_hblank;
		m.iem_hsync_start = v->iev_hsync_start;
		m.iem_hsync_end = v->iev_hsync_end;
		m.iem_vtotal = v->iev_vtotal;
		m.iem_vblank = v->iev_vblank;
		m.iem_vsync_start = v->iev_vsync_start;
		m.iem_vsync_end = v->iev_vsync_end;
		m.iem_flags = v->iev_flags | extra;
		m.iem_vic = vic;
		m.iem_bpc = 8;
		m.iem_color_space = (extra & IGFX_EDID_MODE_YCBCR420) != 0 ?
		    3U : 0U;
		m.iem_colorimetry = 1;
		if ((out->iei_caps.iec_hdr_static) != 0) {
			m.iem_flags |= IGFX_EDID_MODE_HDR_STATIC;
			if (out->iei_caps.iec_hdr_hlg != 0)
				m.iem_flags |= IGFX_EDID_MODE_HDR_HLG;
		}
		if (out->iei_caps.iec_vrr != 0) {
			m.iem_flags |= IGFX_EDID_MODE_VRR;
			m.iem_vrr_min_hz = out->iei_caps.iec_vrr_min_hz;
			m.iem_vrr_max_hz = out->iei_caps.iec_vrr_max_hz;
		}
		igfx_edid_add_mode(out, &m);
		return;
	}
}

static void
igfx_edid_parse_cea_blocks(const uint8_t *ext, igfx_edid_info_t *out)
{
	uint32_t dtd_offset;
	uint32_t pos;
	uint32_t i;
	boolean_t ycbcr420_map = B_FALSE;

	if (ext[0] != IGFX_EDID_EXTENSION_CEA ||
	    !igfx_edid_block_checksum_valid(ext))
		return;
	dtd_offset = ext[2];
	if (dtd_offset == 0)
		dtd_offset = 127U;
	if (dtd_offset < 4U || dtd_offset > 127U)
		return;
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
		if (tag == IGFX_EDID_CEA_DB_VIDEO) {
			for (i = 0; i < blen; i++) {
				uint32_t vic = data[i] & 0x7fU;
				uint32_t extra = 0;
				if (vic >= 1 && vic <= 64 &&
				    (data[i] & 0x80U) != 0)
					extra |= IGFX_EDID_MODE_YCBCR420;
				if (ycbcr420_map)
					extra |= IGFX_EDID_MODE_YCBCR420;
				igfx_edid_parse_vic(vic, out, extra);
			}
		} else if (tag == IGFX_EDID_CEA_DB_VENDOR && blen >= 3) {
			if (data[0] == IGFX_EDID_CEA_HDMI_OUI_0 &&
			    data[1] == IGFX_EDID_CEA_HDMI_OUI_1 &&
			    data[2] == IGFX_EDID_CEA_HDMI_OUI_2) {
				if (blen >= 6) {
					uint32_t flags = data[5];
					uint32_t dc = 8;
					if ((flags & 0x20U) != 0)
						dc = 10;
					if ((flags & 0x40U) != 0)
						dc = 12;
					if ((flags & 0x80U) != 0)
						dc = 16;
					out->iei_caps.iec_deep_color_bpc = dc;
					if ((flags & 0x08U) != 0)
						out->iei_caps.iec_ycbcr444 = 1;
					if ((flags & 0x80U) != 0)
						out->iei_caps.iec_ycbcr444 = 1;
					if (blen >= 7 && data[6] > 34)
						out->iei_caps.iec_hdmi20 = 1;
				}
			} else if (data[0] == IGFX_EDID_CEA_HF_OUI_0 &&
			    data[1] == IGFX_EDID_CEA_HF_OUI_1 &&
			    data[2] == IGFX_EDID_CEA_HF_OUI_2) {
				out->iei_caps.iec_hdmi20 = 1;
				if (blen >= 5 && (data[4] & 0x80U) != 0)
					out->iei_caps.iec_scdc = 1;
				if (blen >= 7 && (data[6] & 0x40U) != 0) {
					out->iei_caps.iec_vrr = 1;
					if (out->iei_caps.iec_vrr_min_hz == 0)
						out->iei_caps.iec_vrr_min_hz =
						    48;
					if (out->iei_caps.iec_vrr_max_hz == 0)
						out->iei_caps.iec_vrr_max_hz =
						    120;
				}
			}
		} else if (tag == IGFX_EDID_CEA_DB_EXTENDED && blen >= 1) {
			uint8_t etag = data[0];
			const uint8_t *ed = data + 1;
			uint32_t elen = (uint32_t)blen - 1U;

			if (etag == 0x05U && elen >= 2) {
				if ((ed[0] & 0x80U) != 0 ||
				    (ed[1] & 0x80U) != 0)
					out->iei_caps.iec_bt2020 = 1;
				if ((ed[0] & 0x40U) != 0 ||
				    (ed[0] & 0x20U) != 0)
					out->iei_caps.iec_ycbcr444 = 1;
			} else if (etag == 0x06U && elen >= 1) {
				if ((ed[0] & 0x04U) != 0) {
					out->iei_caps.iec_hdr_static = 1;
					if ((ed[0] & 0x08U) != 0)
						out->iei_caps.iec_hdr_hlg = 1;
				}
			} else if (etag == 0x0eU) {
				out->iei_caps.iec_ycbcr420 = 1;
				ycbcr420_map = B_TRUE;
			} else if (etag == 0x0fU) {
				out->iei_caps.iec_ycbcr420 = 1;
				for (i = 0; i < elen; i++)
					igfx_edid_parse_vic(ed[i] & 0x7fU,
					    out, IGFX_EDID_MODE_YCBCR420);
			} else if (etag == 0x00U && elen >= 1) {
				if ((ed[0] & 0x08U) != 0)
					out->iei_caps.iec_ycbcr444 = 1;
				if ((ed[0] & 0x10U) != 0)
					out->iei_caps.iec_ycbcr422 = 1;
			}
		}
		pos += 1U + blen;
	}
	if (ycbcr420_map)
		out->iei_caps.iec_ycbcr420 = 1;
}

static void
igfx_edid_parse_displayid(const uint8_t *ext, igfx_edid_info_t *out)
{
	uint32_t pos;
	uint32_t len;
	uint32_t i;

	if (ext[0] != IGFX_EDID_EXTENSION_DISPLAYID ||
	    !igfx_edid_block_checksum_valid(ext))
		return;
	out->iei_caps.iec_displayid = 1;
	/*
	 * DisplayID 1.x extension payload begins after the 5-byte EDID
	 * extension header; each data block has a 3-byte tag/revision/length
	 * header.  Only type I detailed timings (tag 0x03) are consumed here.
	 */
	pos = 5;
	while (pos + 3U <= IGFX_EDID_BLOCK_SIZE) {
		uint8_t tag = ext[pos];
		len = ext[pos + 2];
		if (len == 0 || pos + 3U + len > IGFX_EDID_BLOCK_SIZE)
			break;
		if (tag == 0x03U && (len % 20U) == 0) {
			for (i = 0; i < len; i += 20U) {
				const uint8_t *t = ext + pos + 3U + i;
				igfx_edid_mode_t m;
				uint32_t pc, ha, hb, hs, hsw, va, vb, vs, vsw;
				uint32_t htotal, vtotal, refresh;
				uint64_t denom;
				uint32_t flags = IGFX_EDID_MODE_DISPLAYID;

				pc = ((uint32_t)t[0] | ((uint32_t)t[1] << 8) |
				    ((uint32_t)t[2] << 16)) + 1U;
				ha = ((uint32_t)t[3] |
				    ((uint32_t)t[4] << 8)) + 1U;
				hb = ((uint32_t)t[5] |
				    ((uint32_t)t[6] << 8)) + 1U;
				hs = ((uint32_t)t[7] |
				    ((uint32_t)t[8] & 0x7fU) << 8) + 1U;
				hsw = ((uint32_t)t[9] |
				    ((uint32_t)t[10] << 8)) + 1U;
				va = ((uint32_t)t[11] |
				    ((uint32_t)t[12] << 8)) + 1U;
				vb = ((uint32_t)t[13] |
				    ((uint32_t)t[14] << 8)) + 1U;
				vs = ((uint32_t)t[15] |
				    ((uint32_t)t[16] & 0x7fU) << 8) + 1U;
				vsw = ((uint32_t)t[17] |
				    ((uint32_t)t[18] << 8)) + 1U;
				if (ha < IGFX_EDID_MIN_ACTIVE ||
				    va < IGFX_EDID_MIN_ACTIVE ||
				    ha > IGFX_EDID_MAX_WIDTH ||
				    va > IGFX_EDID_MAX_HEIGHT ||
				    hb == 0 || vb == 0 || hsw == 0 ||
				    vsw == 0)
					continue;
				htotal = ha + hb;
				vtotal = va + vb;
				if (htotal > 65536U || vtotal > 65536U)
					continue;
				denom = (uint64_t)htotal * vtotal;
				refresh = (uint32_t)(((uint64_t)pc * 10000ULL +
				    denom / 2ULL) / denom);
				if (refresh < IGFX_EDID_MIN_REFRESH_HZ ||
				    refresh > IGFX_EDID_MAX_REFRESH_HZ)
					continue;
				if ((t[8] & 0x80U) != 0)
					flags |= IGFX_EDID_MODE_HSYNC_POSITIVE;
				if ((t[16] & 0x80U) != 0)
					flags |= IGFX_EDID_MODE_VSYNC_POSITIVE;
				igfx_edid_zero(&m, sizeof (m));
				m.iem_pixel_clock_khz = pc * 10U;
				m.iem_width = ha;
				m.iem_height = va;
				m.iem_refresh_hz = refresh;
				m.iem_htotal = htotal;
				m.iem_hblank = hb;
				m.iem_hsync_start = ha + hs;
				m.iem_hsync_end = ha + hs + hsw;
				m.iem_vtotal = vtotal;
				m.iem_vblank = vb;
				m.iem_vsync_start = va + vs;
				m.iem_vsync_end = va + vs + vsw;
				m.iem_flags = flags;
				m.iem_bpc = 8;
				m.iem_colorimetry = 1;
				if (out->iei_caps.iec_hdr_static != 0)
					m.iem_flags |=
					    IGFX_EDID_MODE_HDR_STATIC;
				igfx_edid_add_mode(out, &m);
			}
		}
		pos += 3U + len;
	}
}

int
igfx_edid_parse(const uint8_t *buf, uint32_t len, igfx_edid_info_t *out)
{
	uint32_t i;
	uint32_t extensions;
	uint32_t blocks;

	if (buf == NULL || out == NULL || len < IGFX_EDID_BLOCK_SIZE)
		return (EINVAL);
	if (!igfx_edid_block_valid(buf))
		return (EINVAL);
	igfx_edid_zero(out, sizeof (*out));
	out->iei_caps.iec_deep_color_bpc = 8;
	out->iei_caps.iec_vrr_min_hz = 0;
	out->iei_caps.iec_vrr_max_hz = 0;
	for (i = 0; i < IGFX_EDID_DETAILED_COUNT; i++) {
		const uint8_t *d = buf + IGFX_EDID_DETAILED_OFFSET +
		    i * IGFX_EDID_DETAILED_SIZE;
		igfx_edid_mode_t mode;

		if (!igfx_edid_parse_detailed(d, &mode))
			continue;
		if (igfx_edid_mode_duplicate(out, &mode))
			continue;
		if (out->iei_mode_count == 0)
			mode.iem_flags |= IGFX_EDID_MODE_PREFERRED;
		igfx_edid_add_mode(out, &mode);
	}
	igfx_edid_parse_standard(buf, out);
	extensions = buf[126];
	blocks = len / IGFX_EDID_BLOCK_SIZE;
	if (blocks > IGFX_EDID_MAX_BLOCKS)
		blocks = IGFX_EDID_MAX_BLOCKS;
	if (extensions > blocks - 1U)
		extensions = blocks - 1U;
	for (i = 0; i < extensions; i++) {
		const uint8_t *ext = buf + (i + 1U) * IGFX_EDID_BLOCK_SIZE;
		if (ext[0] == IGFX_EDID_EXTENSION_CEA)
			igfx_edid_parse_cea_blocks(ext, out);
		else if (ext[0] == IGFX_EDID_EXTENSION_DISPLAYID)
			igfx_edid_parse_displayid(ext, out);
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
			if (blen >= 6U &&
			    data[0] == IGFX_EDID_CEA_HDMI_OUI_0 &&
			    data[1] == IGFX_EDID_CEA_HDMI_OUI_1 &&
			    data[2] == IGFX_EDID_CEA_HDMI_OUI_2 &&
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
