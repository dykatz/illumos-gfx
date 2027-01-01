/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Synthetic igfx EDID/CEA/ELD parser contract tests.  This test compiles the
 * in-tree igfx_edid.c parser directly and does not require hardware or loaded
 * kernel modules.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../../uts/common/io/igfx/igfx_edid.h"

static void
edid_checksum(uint8_t *block)
{
	uint32_t i;
	uint32_t sum = 0;

	for (i = 0; i < 127U; i++)
		sum += block[i];
	block[127] = (uint8_t)(0U - sum);
}

static void
build_edid(uint8_t *buf, int with_audio, int with_extension)
{
	static const uint8_t hdr[8] = {
		0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00
	};
	static const char name[] = "TEST MON";
	uint8_t *ext;
	uint32_t i;

	(void) memset(buf, 0, IGFX_EDID_READ_SIZE);
	(void) memcpy(buf, hdr, sizeof (hdr));
	buf[8] = 0x4c;
	buf[9] = 0x2d;
	buf[10] = 0x34;
	buf[11] = 0x12;
	buf[126] = with_extension ? 1 : 0;
	buf[54 + 3] = 0xfc;
	for (i = 0; i < sizeof (name) - 1; i++)
		buf[54 + 5 + i] = (uint8_t)name[i];
	edid_checksum(buf);

	if (!with_extension)
		return;
	ext = buf + IGFX_EDID_BLOCK_SIZE;
	ext[0] = 0x02;
	ext[1] = 3;
	ext[2] = 22;
	ext[3] = 0x80;
	if (with_audio) {
		ext[4] = 0x26;	/* audio data block, 6 bytes */
		ext[5] = 0x09;	/* LPCM, 2 channels */
		ext[6] = 0x07;	/* 32/44.1/48 kHz */
		ext[7] = 0x01;	/* 16-bit */
		ext[8] = 0x15;	/* AC-3, 6 channels */
		ext[9] = 0x04;	/* 48 kHz */
		ext[10] = 0x00;
		ext[11] = 0x83;	/* speaker allocation, 3 bytes */
		ext[12] = 0x01;	/* FL/FR */
		ext[13] = 0x00;
		ext[14] = 0x00;
		ext[15] = 0x66;	/* HDMI VSDB, 6 bytes */
		ext[16] = 0x03;
		ext[17] = 0x0c;
		ext[18] = 0x00;
		ext[19] = 0x00;
		ext[20] = 0x00;
		ext[21] = 0x80;	/* supports AI */
	} else {
		ext[4] = 0x43;	/* speaker allocation only */
		ext[5] = 0x01;
		ext[6] = 0x00;
		ext[7] = 0x00;
	}
	edid_checksum(ext);
}

static int
expect_int(int got, int want, const char *what)
{
	if (got == want)
		return (0);
	(void) fprintf(stderr, "%s: got %d want %d\n", what, got, want);
	return (-1);
}

int
main(void)
{
	uint8_t edid[IGFX_EDID_READ_SIZE];
	igfx_edid_audio_t audio;

	/* Valid base + CEA extension with SADs, speaker and HDMI VSDB. */
	build_edid(edid, 1, 1);
	if (igfx_edid_parse_audio(edid, sizeof (edid), &audio) != 0 ||
	    audio.iea_present != 1 || audio.iea_eld_valid != 1 ||
	    audio.iea_sad_count != 2 || audio.iea_speaker_mask != 1 ||
	    audio.iea_max_channels != 6 ||
	    audio.iea_sample_rates != 0x07 ||
	    audio.iea_formats != 0x06 ||
	    audio.iea_eld_size != 36 ||
	    audio.iea_eld[0] != 0x10 ||
	    audio.iea_eld[2] != 8 ||
	    audio.iea_eld[4] != 0x68 ||
	    audio.iea_eld[5] != 0x22 ||
	    audio.iea_eld[7] != 0x01 ||
	    audio.iea_eld[16] != 0x4c ||
	    audio.iea_eld[17] != 0x2d ||
	    audio.iea_eld[18] != 0x34 ||
	    audio.iea_eld[19] != 0x12 ||
	    memcmp(&audio.iea_eld[20], "TEST MON", 8) != 0 ||
	    audio.iea_eld[28] != 0x09 ||
	    audio.iea_eld[29] != 0x07 ||
	    audio.iea_eld[30] != 0x01 ||
	    audio.iea_eld[31] != 0x15 ||
	    audio.iea_eld[32] != 0x04 ||
	    audio.iea_eld[33] != 0x00) {
		(void) fprintf(stderr, "valid CEA audio parse mismatch\n");
		return (EXIT_FAILURE);
	}

	/* Base block without an extension has no audio endpoint. */
	build_edid(edid, 0, 0);
	if (igfx_edid_parse_audio(edid, sizeof (edid), &audio) != 0 ||
	    audio.iea_present != 0 || audio.iea_eld_size != 0) {
		(void) fprintf(stderr, "base-only audio parse mismatch\n");
		return (EXIT_FAILURE);
	}

	/* CEA extension without audio data or basic-audio flag has no audio. */
	build_edid(edid, 0, 1);
	edid[IGFX_EDID_BLOCK_SIZE + 3] = 0;
	edid_checksum(edid + IGFX_EDID_BLOCK_SIZE);
	if (igfx_edid_parse_audio(edid, sizeof (edid), &audio) != 0 ||
	    audio.iea_present != 0) {
		(void) fprintf(stderr, "no-audio extension parse mismatch\n");
		return (EXIT_FAILURE);
	}

	/* Bad base checksum and invalid arguments are rejected. */
	build_edid(edid, 1, 1);
	edid[127] ^= 0x01;
	if (expect_int(igfx_edid_parse_audio(edid, sizeof (edid),
	    &audio), EINVAL, "bad base checksum") != 0)
		return (EXIT_FAILURE);
	if (expect_int(igfx_edid_parse_audio(NULL, sizeof (edid),
	    &audio), EINVAL, "null buffer") != 0 ||
	    expect_int(igfx_edid_parse_audio(edid, 127, &audio),
	    EINVAL, "short buffer") != 0 ||
	    expect_int(igfx_edid_parse_audio(edid, sizeof (edid),
	    NULL), EINVAL, "null output") != 0)
		return (EXIT_FAILURE);

	/* Bad extension checksum is treated as no audio. */
	build_edid(edid, 1, 1);
	edid[IGFX_EDID_BLOCK_SIZE + 127] ^= 0x01;
	if (igfx_edid_parse_audio(edid, sizeof (edid), &audio) != 0 ||
	    audio.iea_present != 0) {
		(void) fprintf(stderr, "bad extension checksum mismatch\n");
		return (EXIT_FAILURE);
	}

	(void) printf("gate-f-igfx-edid: ok sads=2 eld=36\n");
	return (EXIT_SUCCESS);
}
