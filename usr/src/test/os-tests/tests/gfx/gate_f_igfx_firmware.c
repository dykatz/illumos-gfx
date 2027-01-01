/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Synthetic igfx GuC/HuC CSS header parser and WOPCM layout tests.  This
 * test compiles the in-tree igfx_firmware.c helpers directly and does not
 * require hardware, loaded kernel modules or firmware files.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../../uts/common/io/igfx/igfx_firmware.h"

static void
put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffU);
	p[1] = (uint8_t)((v >> 8) & 0xffU);
	p[2] = (uint8_t)((v >> 16) & 0xffU);
	p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void
build_fw(uint8_t *buf, size_t len, uint32_t sw_version, uint32_t vf_version,
    uint32_t ucode_bytes, uint32_t key_dw, uint32_t modulus_dw,
    uint32_t exponent_dw, uint32_t private_data)
{
	uint32_t header_dw;
	uint32_t size_dw;

	(void) memset(buf, 0, len);
	header_dw = IGFX_FW_CSS_HEADER_DW + key_dw + modulus_dw + exponent_dw;
	size_dw = header_dw + ucode_bytes / 4U;
	put32(buf + 4, header_dw);
	put32(buf + 24, size_dw);
	put32(buf + 28, key_dw);
	put32(buf + 32, modulus_dw);
	put32(buf + 36, exponent_dw);
	put32(buf + 64, sw_version);
	put32(buf + 68, vf_version);
	put32(buf + 120, private_data);
	put32(buf + 124, 0x12345678U);
}

static int
expect_int(int got, int want, const char *what)
{
	if (got == want)
		return (0);
	(void) fprintf(stderr, "%s: got %d want %d\n", what, got, want);
	return (-1);
}

static int
test_parse(void)
{
	uint8_t buf[4096];
	igfx_fw_image_t img;
	igfx_fw_image_t bad;

	build_fw(buf, sizeof (buf), 0x00460101U, 0x00010203U, 256U,
	    64U, 16U, 8U, 0x40U);
	if (expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_GUC, &img), 0, "guc parse") != 0)
		return (-1);
	if (img.ifw_kind != IGFX_FW_KIND_GUC ||
	    img.ifw_image_size != sizeof (buf) ||
	    img.ifw_header_size_dw != 120U ||
	    img.ifw_size_dw != 184U ||
	    img.ifw_key_size_dw != 64U ||
	    img.ifw_modulus_size_dw != 16U ||
	    img.ifw_exponent_size_dw != 8U ||
	    img.ifw_ucode_size != 256U ||
	    img.ifw_rsa_size != 256U ||
	    img.ifw_rsa_offset != 384U ||
	    img.ifw_upload_size != 384U ||
	    img.ifw_private_data_size != 0x40U ||
	    img.ifw_header_info != 0x12345678U ||
	    img.ifw_sw_version != 0x00460101U ||
	    img.ifw_vf_version != 0x00010203U ||
	    img.ifw_major != 70U || img.ifw_minor != 1U ||
	    img.ifw_patch != 1U ||
	    img.ifw_submit_major != 1U ||
	    img.ifw_submit_minor != 0U ||
	    img.ifw_submit_patch != 0U ||
	    !igfx_fw_version_match(&img, 70, 1, 1) ||
	    igfx_fw_version_match(&img, 70, 1, 2)) {
		(void) fprintf(stderr, "guc parse fields mismatch\n");
		return (-1);
	}

	/* GuC >= 70.6 uses the CSS vf_version for the submission API. */
	build_fw(buf, sizeof (buf), 0x00460600U, 0x00010203U, 256U,
	    64U, 0U, 0U, 0U);
	if (expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_GUC, &img), 0, "guc vf parse") != 0 ||
	    img.ifw_submit_major != 1U || img.ifw_submit_minor != 2U ||
	    img.ifw_submit_patch != 3U) {
		(void) fprintf(stderr, "guc submission version mismatch\n");
		return (-1);
	}

	build_fw(buf, sizeof (buf), 0x00040000U, 0U, 512U,
	    64U, 0U, 0U, 0U);
	if (expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_HUC, &img), 0, "huc parse") != 0 ||
	    img.ifw_kind != IGFX_FW_KIND_HUC ||
	    img.ifw_ucode_size != 512U ||
	    img.ifw_upload_size != 640U ||
	    img.ifw_major != 4U || img.ifw_minor != 0U ||
	    img.ifw_patch != 0U ||
	    img.ifw_submit_major != 0U) {
		(void) fprintf(stderr, "huc parse mismatch\n");
		return (-1);
	}

	/* Invalid arguments and malformed headers. */
	if (expect_int(igfx_fw_parse(NULL, sizeof (buf),
	    IGFX_FW_KIND_GUC, &img), EINVAL, "null data") != 0 ||
	    expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_GUC, NULL), EINVAL, "null out") != 0 ||
	    expect_int(igfx_fw_parse(buf, sizeof (buf),
	    (igfx_fw_kind_t)7, &img), EINVAL, "bad kind") != 0 ||
	    expect_int(igfx_fw_parse(buf, 127U,
	    IGFX_FW_KIND_GUC, &img), ENODATA, "short header") != 0 ||
	    expect_int(igfx_fw_parse(buf, (size_t)IGFX_FW_MAX_IMAGE_SIZE + 1U,
	    IGFX_FW_KIND_GUC, &img), E2BIG, "oversize image") != 0)
		return (-1);

	build_fw(buf, sizeof (buf), 0x00460101U, 0U, 256U,
	    64U, 16U, 8U, 0U);
	put32(buf + 4, 119U);
	if (expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_GUC, &img), EPROTO, "header dw mismatch") != 0)
		return (-1);

	build_fw(buf, sizeof (buf), 0x00460101U, 0U, 0U,
	    64U, 0U, 0U, 0U);
	if (expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_GUC, &img), EPROTO, "zero ucode") != 0)
		return (-1);

	build_fw(buf, sizeof (buf), 0x00460101U, 0U, 256U,
	    0U, 0U, 0U, 0U);
	if (expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_GUC, &img), ENOEXEC, "zero rsa") != 0)
		return (-1);

	build_fw(buf, sizeof (buf), 0x00460101U, 0U, 256U,
	    64U, 16U, 8U, 0U);
	if (expect_int(igfx_fw_parse(buf, 128U + 256U + 256U - 1U,
	    IGFX_FW_KIND_GUC, &img), ENOEXEC, "truncated rsa") != 0)
		return (-1);

	/* Upload size equal to WOPCM is rejected before component checks. */
	build_fw(buf, sizeof (buf), 0x00460101U, 0U, 256U,
	    64U, 0U, 0U, 0U);
	put32(buf + 24, 96U + (IGFX_FW_WOPCM_SIZE / 4U));
	if (expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_GUC, &img), E2BIG, "upload too large") != 0)
		return (-1);

	/* Output must not be trusted after a failure. */
	(void) memset(&bad, 0x5a, sizeof (bad));
	build_fw(buf, sizeof (buf), 0x00460101U, 0U, 256U,
	    64U, 16U, 8U, 0U);
	put32(buf + 4, 119U);
	if (expect_int(igfx_fw_parse(buf, sizeof (buf),
	    IGFX_FW_KIND_GUC, &bad), EPROTO, "bad output") != 0)
		return (-1);
	return (0);
}

static int
test_wopcm(void)
{
	igfx_fw_wopcm_t wopcm;

	if (expect_int(igfx_fw_wopcm_layout(0x40000U, 0x10000U,
	    &wopcm), 0, "typical layout") != 0 ||
	    wopcm.ifw_wopcm_size != IGFX_FW_WOPCM_SIZE ||
	    wopcm.ifw_guc_base != 0x14000U ||
	    wopcm.ifw_guc_size != 0xec000U ||
	    wopcm.ifw_guc_upload != 0x40000U ||
	    wopcm.ifw_huc_upload != 0x10000U) {
		(void) fprintf(stderr, "typical wopcm mismatch\n");
		return (-1);
	}

	if (expect_int(igfx_fw_wopcm_layout(0x50000U, 0x20000U,
	    &wopcm), 0, "aligned layout") != 0 ||
	    wopcm.ifw_guc_base != 0x24000U ||
	    wopcm.ifw_guc_size != 0xdc000U) {
		(void) fprintf(stderr, "aligned wopcm mismatch\n");
		return (-1);
	}

	if (expect_int(igfx_fw_wopcm_layout(0U, 0x10000U,
	    &wopcm), EINVAL, "zero guc") != 0 ||
	    expect_int(igfx_fw_wopcm_layout(0x40000U, 0U,
	    &wopcm), EINVAL, "zero huc") != 0 ||
	    expect_int(igfx_fw_wopcm_layout(0x40000U, 0x10000U,
	    NULL), EINVAL, "null layout") != 0 ||
	    expect_int(igfx_fw_wopcm_layout(IGFX_FW_WOPCM_SIZE,
	    0x10000U, &wopcm), E2BIG, "guc too big") != 0 ||
	    expect_int(igfx_fw_wopcm_layout(0x40000U,
	    IGFX_FW_WOPCM_SIZE, &wopcm), E2BIG, "huc too big") != 0 ||
	    expect_int(igfx_fw_wopcm_layout(0xf0000U, 0x10000U,
	    &wopcm), E2BIG, "guc no space") != 0 ||
	    expect_int(igfx_fw_wopcm_layout(0x40000U, 0x80000U,
	    &wopcm), E2BIG, "huc no space") != 0 ||
	    expect_int(igfx_fw_wopcm_layout(0x40000U, 0xf8000U,
	    &wopcm), E2BIG, "huc clamp no space") != 0)
		return (-1);

	return (0);
}

int
main(void)
{
	if (test_parse() != 0 || test_wopcm() != 0)
		return (EXIT_FAILURE);
	(void) printf("gate-f-igfx-firmware: ok parse wopcm\n");
	return (EXIT_SUCCESS);
}
