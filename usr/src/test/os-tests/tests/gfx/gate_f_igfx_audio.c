/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Gate F igfx display-audio capability query: connector ELD/audio summary
 * contract, malformed ioctl rejection and ELD header validation.
 *
 * Requires the igfx driver attached with bringup_display=1.  This test is
 * display-side only; it does not exercise an audio driver or HDMI playback.
 */

#define	_XOPEN_SOURCE	600
#define	_FILE_OFFSET_BITS	64
#define	__EXTENSIONS__

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <unistd.h>
#include <libgfx.h>

static int
expect_ok(int rv, const char *what)
{
	if (rv != 0) {
		(void) fprintf(stderr, "%s: %s\n", what, strerror(errno));
		return (-1);
	}
	return (0);
}

static int
expect_errno(int rv, int err, const char *what)
{
	if (rv != 0 && errno == err)
		return (0);
	(void) fprintf(stderr, "%s: expected %s, got %s\n", what,
	    strerror(err), rv == 0 ? "success" : strerror(errno));
	return (-1);
}

static int
open_node(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		(void) fprintf(stderr, "open %s: %s\n", path,
		    strerror(errno));
	return (fd);
}

static int
validate_audio(const gdi_ioc_display_audio_t *a, uint32_t connector_id)
{
	uint32_t baseline;
	uint32_t mnl;
	uint32_t sads;
	uint32_t required;

	if (a->gda_size != sizeof (*a) ||
	    a->gda_version != GDI_DISPLAY_AUDIO_VERSION ||
	    a->gda_connector_id != connector_id ||
	    (a->gda_flags & ~GDI_DISPLAY_AUDIO_FLAGS_MASK) != 0 ||
	    a->gda_reserved0 != 0 || a->gda_reserved1 != 0 ||
	    a->gda_reserved2 != 0) {
		(void) fprintf(stderr,
		    "invalid audio query header connector=%u\n",
		    connector_id);
		return (-1);
	}
	if ((a->gda_flags & GDI_DISPLAY_AUDIO_FLAG_PRESENT) == 0) {
		if (a->gda_flags != 0 || a->gda_eld_size != 0 ||
		    a->gda_sad_count != 0 || a->gda_speaker_mask != 0 ||
		    a->gda_max_channels != 0 || a->gda_sample_rates != 0 ||
		    a->gda_formats != 0) {
			(void) fprintf(stderr,
			    "absent audio has fields connector=%u\n",
			    connector_id);
			return (-1);
		}
		return (0);
	}
	if ((a->gda_flags & GDI_DISPLAY_AUDIO_FLAG_ELD_VALID) == 0 ||
	    a->gda_eld_size < 4 ||
	    a->gda_eld_size > GDI_DISPLAY_AUDIO_ELD_MAX ||
	    (a->gda_eld_size & 3U) != 0 ||
	    (a->gda_eld[0] & 0xf8U) != (2U << 3)) {
		(void) fprintf(stderr,
		    "invalid audio ELD connector=%u flags=0x%x size=%u\n",
		    connector_id, a->gda_flags, a->gda_eld_size);
		return (-1);
	}
	baseline = a->gda_eld[2];
	mnl = a->gda_eld[4] & 0x1fU;
	sads = a->gda_eld[5] >> 4;
	if (baseline == 0 || 4U + baseline * 4U != a->gda_eld_size ||
	    mnl > 16U || sads != a->gda_sad_count || sads > 15U) {
		(void) fprintf(stderr,
		    "invalid ELD header connector=%u baseline=%u "
		    "mnl=%u sads=%u\n", connector_id, baseline, mnl, sads);
		return (-1);
	}
	required = 20U - 4U + mnl + sads * 3U;
	if ((required + 3U) / 4U != baseline ||
	    a->gda_speaker_mask != (a->gda_eld[7] & 0x7fU) ||
	    (a->gda_sample_rates & ~GDI_DISPLAY_AUDIO_RATE_MASK) != 0 ||
	    (a->gda_formats & ~GDI_DISPLAY_AUDIO_FORMATS_MASK) != 0 ||
	    a->gda_max_channels > GDI_DISPLAY_AUDIO_MAX_CHANNELS) {
		(void) fprintf(stderr,
		    "invalid ELD summary connector=%u\n", connector_id);
		return (-1);
	}
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *display_path = argc > 1 ? argv[1] :
	    "/dev/gfx/display0";
	gdi_ioc_display_topology_t topo;
	gdi_ioc_display_audio_t audio;
	gdi_ioc_display_audio_t bad;
	uint32_t i;
	uint32_t audio_count = 0;
	uint32_t max_sads = 0;
	uint32_t max_eld = 0;
	int connected_digital = 0;
	int display = -1;
	int rc = EXIT_FAILURE;

	(void) memset(&topo, 0, sizeof (topo));
	(void) memset(&audio, 0, sizeof (audio));
	(void) memset(&bad, 0, sizeof (bad));

	display = open_node(display_path);
	if (display < 0)
		goto out;
	if (expect_ok(gdi_display_topology(display, &topo),
	    "display topology") != 0 || topo.gdt_connector_count == 0)
		goto out;

	for (i = 0; i < topo.gdt_connector_count; i++) {
		const gdi_display_connector_desc_t *c =
		    &topo.gdt_connectors[i];
		uint32_t connector_id = c->gdcd_id;

		(void) memset(&audio, 0, sizeof (audio));
		if (expect_ok(gdi_display_audio(display, connector_id,
		    &audio), "display audio") != 0 ||
		    validate_audio(&audio, connector_id) != 0)
			goto out;
		if ((audio.gda_flags & GDI_DISPLAY_AUDIO_FLAG_PRESENT) != 0) {
			audio_count++;
			if (audio.gda_sad_count > max_sads)
				max_sads = audio.gda_sad_count;
			if (audio.gda_eld_size > max_eld)
				max_eld = audio.gda_eld_size;
		}
		if (c->gdcd_status == GDI_DISPLAY_CONNECTOR_CONNECTED &&
		    (c->gdcd_type == GDI_DISPLAY_CONNECTOR_HDMI ||
		    c->gdcd_type == GDI_DISPLAY_CONNECTOR_DISPLAYPORT)) {
			connected_digital++;
			if ((audio.gda_flags &
			    GDI_DISPLAY_AUDIO_FLAG_PRESENT) == 0 ||
			    (audio.gda_flags &
			    GDI_DISPLAY_AUDIO_FLAG_ELD_VALID) == 0 ||
			    audio.gda_sad_count == 0) {
				(void) fprintf(stderr,
				    "connected digital connector %u has no "
				    "audio ELD/SAD\n", connector_id);
				goto out;
			}
		}
	}
	if (connected_digital == 0 || audio_count == 0) {
		(void) fprintf(stderr,
		    "no connected digital audio endpoint found\n");
		goto out;
	}

	if (expect_errno(gdi_display_audio(display,
	    topo.gdt_connector_count + 100, &audio), ENOENT,
	    "invalid connector audio") != 0)
		goto out;

	(void) memset(&bad, 0, sizeof (bad));
	bad.gda_size = sizeof (bad);
	bad.gda_version = GDI_DISPLAY_AUDIO_VERSION;
	bad.gda_connector_id = topo.gdt_connectors[0].gdcd_id;
	bad.gda_reserved0 = 1;
	if (expect_errno(ioctl(display, GDI_IOC_DISPLAY_AUDIO, &bad),
	    EINVAL, "audio reserved field") != 0)
		goto out;
	bad.gda_reserved0 = 0;
	bad.gda_version = 0;
	if (expect_errno(ioctl(display, GDI_IOC_DISPLAY_AUDIO, &bad),
	    EINVAL, "audio version") != 0)
		goto out;
	bad.gda_version = GDI_DISPLAY_AUDIO_VERSION;
	bad.gda_size = 0;
	if (expect_errno(ioctl(display, GDI_IOC_DISPLAY_AUDIO, &bad),
	    EINVAL, "audio size") != 0)
		goto out;

	(void) printf("gate-f-igfx-audio: ok connectors=%u audio=%u "
	    "sads=%u eld=%u\n", topo.gdt_connector_count, audio_count,
	    max_sads, max_eld);
	rc = EXIT_SUCCESS;
out:
	if (display >= 0)
		(void) close(display);
	return (rc);
}
