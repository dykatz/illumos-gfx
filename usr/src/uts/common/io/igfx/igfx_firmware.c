/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Intel Gen9 GuC/HuC firmware image parsing and WOPCM layout helpers.
 *
 * The CSS header is validated defensively before any hardware transfer:
 * header/key/modulus/exponent sizes must describe exactly the 128-byte CSS
 * header, the uCode and RSA components must be present, and the DMA upload
 * size must fit the Gen9 WOPCM.  These checks are hardware-independent and
 * are covered by the synthetic igfx firmware test.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/null.h>

#ifdef _KERNEL
#include <sys/firmload.h>
#include <sys/kmem.h>
#include <sys/sunddi.h>
#else
#include <string.h>
#endif

#include "igfx_firmware.h"

#define	IGFX_FW_CSS_OFF_HEADER_SIZE	4U
#define	IGFX_FW_CSS_OFF_SIZE		24U
#define	IGFX_FW_CSS_OFF_KEY_SIZE	28U
#define	IGFX_FW_CSS_OFF_MODULUS_SIZE	32U
#define	IGFX_FW_CSS_OFF_EXPONENT_SIZE	36U
#define	IGFX_FW_CSS_OFF_SW_VERSION	64U
#define	IGFX_FW_CSS_OFF_VF_VERSION	68U
#define	IGFX_FW_CSS_OFF_PRIVATE_DATA	120U
#define	IGFX_FW_CSS_OFF_HEADER_INFO	124U

static uint32_t
igfx_fw_rd32(const uint8_t *p)
{
	return ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static void
igfx_fw_unpack_version(uint32_t value, uint8_t *major, uint8_t *minor,
    uint8_t *patch)
{
	*major = (uint8_t)((value >> 16) & 0xffU);
	*minor = (uint8_t)((value >> 8) & 0xffU);
	*patch = (uint8_t)(value & 0xffU);
}

static void
igfx_fw_submission_version(igfx_fw_image_t *image)
{
	uint8_t major = image->ifw_major;
	uint8_t minor = image->ifw_minor;

	if (image->ifw_kind != IGFX_FW_KIND_GUC)
		return;

	if (major >= 70) {
		if (minor >= 6) {
			igfx_fw_unpack_version(image->ifw_vf_version,
			    &image->ifw_submit_major,
			    &image->ifw_submit_minor,
			    &image->ifw_submit_patch);
		} else if (minor >= 3) {
			image->ifw_submit_major = 1;
			image->ifw_submit_minor = 1;
			image->ifw_submit_patch = 0;
		} else {
			image->ifw_submit_major = 1;
			image->ifw_submit_minor = 0;
			image->ifw_submit_patch = 0;
		}
	} else if (major >= 69) {
		image->ifw_submit_major = 0;
		image->ifw_submit_minor = 10;
		image->ifw_submit_patch = 0;
	} else {
		image->ifw_submit_major = 0;
		image->ifw_submit_minor = 1;
		image->ifw_submit_patch = 0;
	}
}

int
igfx_fw_parse(const void *data, size_t size, igfx_fw_kind_t kind,
    igfx_fw_image_t *out)
{
	const uint8_t *p = data;
	uint32_t header_dw;
	uint32_t size_dw;
	uint32_t key_dw;
	uint32_t modulus_dw;
	uint32_t exponent_dw;
	uint64_t component_dw;
	uint64_t ucode_dw;
	uint64_t ucode_size;
	uint64_t rsa_size;
	uint64_t upload_size;
	uint64_t required;
	uint32_t sw_version;
	uint32_t vf_version;

	if (data == NULL || out == NULL)
		return (EINVAL);
	if (kind != IGFX_FW_KIND_GUC && kind != IGFX_FW_KIND_HUC)
		return (EINVAL);
	if (size < IGFX_FW_CSS_HEADER_SIZE)
		return (ENODATA);
	if (size > IGFX_FW_MAX_IMAGE_SIZE)
		return (E2BIG);

	header_dw = igfx_fw_rd32(p + IGFX_FW_CSS_OFF_HEADER_SIZE);
	size_dw = igfx_fw_rd32(p + IGFX_FW_CSS_OFF_SIZE);
	key_dw = igfx_fw_rd32(p + IGFX_FW_CSS_OFF_KEY_SIZE);
	modulus_dw = igfx_fw_rd32(p + IGFX_FW_CSS_OFF_MODULUS_SIZE);
	exponent_dw = igfx_fw_rd32(p + IGFX_FW_CSS_OFF_EXPONENT_SIZE);

	if (key_dw == 0)
		return (ENOEXEC);
	component_dw = (uint64_t)key_dw + (uint64_t)modulus_dw +
	    (uint64_t)exponent_dw;
	if (component_dw > (uint64_t)header_dw ||
	    (uint64_t)header_dw - component_dw != IGFX_FW_CSS_HEADER_DW)
		return (EPROTO);
	if (size_dw <= header_dw)
		return (EPROTO);

	ucode_dw = (uint64_t)size_dw - (uint64_t)header_dw;
	ucode_size = ucode_dw * (uint64_t)sizeof (uint32_t);
	rsa_size = (uint64_t)key_dw * (uint64_t)sizeof (uint32_t);
	if (ucode_size > 0xffffffffULL || rsa_size > 0xffffffffULL)
		return (E2BIG);
	upload_size = (uint64_t)IGFX_FW_CSS_HEADER_SIZE + ucode_size;
	if (upload_size >= (uint64_t)IGFX_FW_WOPCM_SIZE)
		return (E2BIG);
	required = upload_size + rsa_size;
	if (required > (uint64_t)size)
		return (ENOEXEC);

	sw_version = igfx_fw_rd32(p + IGFX_FW_CSS_OFF_SW_VERSION);
	vf_version = igfx_fw_rd32(p + IGFX_FW_CSS_OFF_VF_VERSION);
	(void) memset(out, 0, sizeof (*out));
	out->ifw_kind = kind;
	out->ifw_image_size = (uint32_t)size;
	out->ifw_header_size_dw = header_dw;
	out->ifw_size_dw = size_dw;
	out->ifw_key_size_dw = key_dw;
	out->ifw_modulus_size_dw = modulus_dw;
	out->ifw_exponent_size_dw = exponent_dw;
	out->ifw_ucode_size = (uint32_t)ucode_size;
	out->ifw_rsa_size = (uint32_t)rsa_size;
	out->ifw_rsa_offset = (uint32_t)upload_size;
	out->ifw_upload_size = (uint32_t)upload_size;
	out->ifw_private_data_size =
	    igfx_fw_rd32(p + IGFX_FW_CSS_OFF_PRIVATE_DATA);
	out->ifw_header_info = igfx_fw_rd32(p + IGFX_FW_CSS_OFF_HEADER_INFO);
	out->ifw_sw_version = sw_version;
	out->ifw_vf_version = vf_version;
	igfx_fw_unpack_version(sw_version, &out->ifw_major,
	    &out->ifw_minor, &out->ifw_patch);
	igfx_fw_submission_version(out);
	return (0);
}

int
igfx_fw_version_match(const igfx_fw_image_t *image, uint8_t major,
    uint8_t minor, uint8_t patch)
{
	if (image == NULL)
		return (0);
	return (image->ifw_major == major && image->ifw_minor == minor &&
	    image->ifw_patch == patch);
}

int
igfx_fw_dmc_parse(const void *data, size_t size, igfx_fw_dmc_t *out)
{
	const uint8_t *p = data;
	uint32_t css_header_len;
	uint32_t css_size_dw;
	uint32_t sw_version;
	uint8_t pkg_len;
	uint8_t pkg_ver;
	uint32_t max_entries;
	uint32_t pkg_size;
	uint32_t num_entries;
	uint32_t i;
	uint32_t entry_base;
	uint32_t dmc_offset_dw;
	uint64_t header_offset;
	uint32_t dmc_header_len;
	uint8_t dmc_header_ver;
	uint32_t fw_size_dw;
	uint32_t mmio_count;
	uint64_t payload_size;
	uint64_t required;
	int found = 0;

	if (data == NULL || out == NULL)
		return (EINVAL);
	if (size < IGFX_FW_DMC_CSS_HEADER_SIZE)
		return (ENODATA);
	if (size > IGFX_FW_MAX_IMAGE_SIZE)
		return (E2BIG);

	css_header_len = igfx_fw_rd32(p + IGFX_FW_DMC_OFF_HEADER_LEN);
	css_size_dw = igfx_fw_rd32(p + IGFX_FW_DMC_OFF_SIZE);
	if (css_header_len != IGFX_FW_DMC_CSS_HEADER_SIZE / 4U)
		return (EPROTO);
	if (css_size_dw == 0 || (uint64_t)css_size_dw * 4U > size)
		return (ENOEXEC);
	if ((uint64_t)IGFX_FW_DMC_CSS_HEADER_SIZE +
	    IGFX_FW_DMC_PACKAGE_HEADER_SIZE > size)
		return (ENOEXEC);

	pkg_len = p[IGFX_FW_DMC_CSS_HEADER_SIZE];
	pkg_ver = p[IGFX_FW_DMC_CSS_HEADER_SIZE + 1U];
	if (pkg_ver == 1)
		max_entries = IGFX_FW_DMC_MAX_ENTRIES_V1;
	else if (pkg_ver == 2)
		max_entries = IGFX_FW_DMC_MAX_ENTRIES_V2;
	else
		return (EPROTO);
	pkg_size = IGFX_FW_DMC_PACKAGE_HEADER_SIZE +
	    max_entries * IGFX_FW_DMC_FW_INFO_SIZE;
	if ((uint32_t)pkg_len * 4U != pkg_size)
		return (EPROTO);
	if ((uint64_t)IGFX_FW_DMC_CSS_HEADER_SIZE + pkg_size > size)
		return (ENOEXEC);
	num_entries = igfx_fw_rd32(p + IGFX_FW_DMC_CSS_HEADER_SIZE +
	    12U);
	if (num_entries > max_entries)
		return (ENOEXEC);

	for (i = 0; i < num_entries; i++) {
		uint8_t dmc_id;
		uint8_t stepping;
		uint8_t substepping;

		entry_base = IGFX_FW_DMC_CSS_HEADER_SIZE +
		    IGFX_FW_DMC_PACKAGE_HEADER_SIZE +
		    i * IGFX_FW_DMC_FW_INFO_SIZE;
		dmc_id = p[entry_base + 1U];
		stepping = p[entry_base + 2U];
		substepping = p[entry_base + 3U];
		if (pkg_ver == 1 && dmc_id != 0)
			continue;
		if (pkg_ver == 2 && dmc_id != 0)
			continue;
		if (stepping != '*' || substepping != '*')
			continue;
		dmc_offset_dw = igfx_fw_rd32(p + entry_base + 4U);
		found = 1;
		break;
	}
	if (!found)
		return (ENOEXEC);

	header_offset = (uint64_t)IGFX_FW_DMC_CSS_HEADER_SIZE +
	    pkg_size + (uint64_t)dmc_offset_dw * 4U;
	if (header_offset > size ||
	    size - header_offset < IGFX_FW_DMC_HEADER_V1_SIZE)
		return (ENOEXEC);
	if (igfx_fw_rd32(p + header_offset) != IGFX_FW_DMC_SIGNATURE)
		return (EPROTO);
	dmc_header_len = p[header_offset + 4U];
	dmc_header_ver = p[header_offset + 5U];
	if (dmc_header_ver != 1U ||
	    dmc_header_len != IGFX_FW_DMC_HEADER_V1_SIZE)
		return (EPROTO);
	fw_size_dw = igfx_fw_rd32(p + header_offset + 12U);
	mmio_count = igfx_fw_rd32(p + header_offset + 20U);
	if (fw_size_dw == 0 || mmio_count > IGFX_FW_DMC_MAX_MMIO)
		return (EPROTO);
	payload_size = (uint64_t)fw_size_dw * 4U;
	if (payload_size > IGFX_FW_DMC_MAX_PAYLOAD_SIZE)
		return (E2BIG);
	required = header_offset + IGFX_FW_DMC_HEADER_V1_SIZE +
	    payload_size;
	if (required > size)
		return (ENOEXEC);
	for (i = 0; i < mmio_count; i++) {
		uint32_t addr = igfx_fw_rd32(p + header_offset + 24U +
		    i * 4U);

		if (addr < IGFX_FW_DMC_MMIO_START ||
		    addr > IGFX_FW_DMC_MMIO_END)
			return (EPROTO);
	}

	sw_version = igfx_fw_rd32(p + IGFX_FW_DMC_OFF_VERSION);
	(void) memset(out, 0, sizeof (*out));
	out->ifd_image_size = (uint32_t)size;
	out->ifd_sw_version = sw_version;
	out->ifd_major = (uint8_t)((sw_version >> 16) & 0xffU);
	out->ifd_minor = (uint8_t)(sw_version & 0xffffU);
	out->ifd_payload_offset = (uint32_t)(header_offset +
	    IGFX_FW_DMC_HEADER_V1_SIZE);
	out->ifd_payload_size = (uint32_t)payload_size;
	out->ifd_start_mmioaddr = IGFX_FW_DMC_START_MMIOADDR;
	out->ifd_mmio_count = mmio_count;
	for (i = 0; i < mmio_count; i++) {
		out->ifd_mmioaddr[i] = igfx_fw_rd32(p + header_offset +
		    24U + i * 4U);
		out->ifd_mmiodata[i] = igfx_fw_rd32(p + header_offset +
		    56U + i * 4U);
	}
	return (0);
}

int
igfx_fw_dmc_version_match(const igfx_fw_dmc_t *dmc, uint8_t major,
    uint8_t minor)
{
	if (dmc == NULL)
		return (0);
	return (dmc->ifd_major == major &&
	    (dmc->ifd_sw_version & 0xffffU) == (uint32_t)minor);
}

int
igfx_fw_wopcm_layout(uint32_t guc_upload, uint32_t huc_upload,
    igfx_fw_wopcm_t *out)
{
	uint32_t base;
	uint32_t size;
	uint32_t offset;
	uint64_t guc_required;

	if (out == NULL || guc_upload == 0 || huc_upload == 0)
		return (EINVAL);
	if (guc_upload >= IGFX_FW_WOPCM_SIZE ||
	    huc_upload >= IGFX_FW_WOPCM_SIZE)
		return (E2BIG);
	if (huc_upload > 0xffffffffU - IGFX_FW_WOPCM_RESERVED_SIZE)
		return (E2BIG);

	base = huc_upload + IGFX_FW_WOPCM_RESERVED_SIZE;
	if (base > 0xffffffffU - (IGFX_FW_GUC_WOPCM_OFFSET_ALIGN - 1U))
		return (E2BIG);
	base = (base + (IGFX_FW_GUC_WOPCM_OFFSET_ALIGN - 1U)) &
	    ~(IGFX_FW_GUC_WOPCM_OFFSET_ALIGN - 1U);
	if (base > IGFX_FW_WOPCM_SIZE)
		base = IGFX_FW_WOPCM_SIZE;
	size = (IGFX_FW_WOPCM_SIZE - base) &
	    ~(IGFX_FW_GUC_WOPCM_SIZE_ALIGN - 1U);

	guc_required = (uint64_t)guc_upload +
	    IGFX_FW_GUC_WOPCM_RESERVED + IGFX_FW_GUC_WOPCM_STACK_RESERVED;
	if ((uint64_t)size < guc_required)
		return (E2BIG);
	if ((uint64_t)base < (uint64_t)huc_upload +
	    IGFX_FW_WOPCM_RESERVED_SIZE)
		return (E2BIG);
	offset = base + IGFX_FW_GEN9_GUC_WOPCM_OFFSET;
	if (offset < base || offset > size ||
	    size - offset < sizeof (uint32_t))
		return (E2BIG);
	if (size < IGFX_FW_GUC_WOPCM_RESERVED ||
	    huc_upload > size - IGFX_FW_GUC_WOPCM_RESERVED)
		return (E2BIG);

	(void) memset(out, 0, sizeof (*out));
	out->ifw_wopcm_size = IGFX_FW_WOPCM_SIZE;
	out->ifw_guc_base = base;
	out->ifw_guc_size = size;
	out->ifw_guc_upload = guc_upload;
	out->ifw_huc_upload = huc_upload;
	return (0);
}

#ifdef _KERNEL
int
igfx_fw_load(const char *image, igfx_fw_kind_t kind, uint8_t major,
    uint8_t minor, uint8_t patch, igfx_fw_blob_t *blob)
{
	firmware_handle_t fh = NULL;
	off_t size;
	uint8_t *data;
	int rc;

	if (image == NULL || blob == NULL)
		return (EINVAL);
	(void) memset(blob, 0, sizeof (*blob));
	rc = firmware_open("igfx", image, &fh);
	if (rc != 0)
		return (rc > 0 ? rc : ENOENT);
	size = firmware_get_size(fh);
	if (size <= 0 || (uint64_t)size > IGFX_FW_MAX_IMAGE_SIZE) {
		(void) firmware_close(fh);
		return (E2BIG);
	}
	data = kmem_alloc((size_t)size, KM_SLEEP);
	if (data == NULL) {
		(void) firmware_close(fh);
		return (ENOMEM);
	}
	if (firmware_read(fh, 0, data, (size_t)size) != 0) {
		kmem_free(data, (size_t)size);
		(void) firmware_close(fh);
		return (EIO);
	}
	(void) firmware_close(fh);
	rc = igfx_fw_parse(data, (size_t)size, kind, &blob->ifb_image);
	if (rc == 0 && (major != 0 || minor != 0 || patch != 0) &&
	    !igfx_fw_version_match(&blob->ifb_image, major, minor, patch))
		rc = ENOEXEC;
	if (rc != 0) {
		kmem_free(data, (size_t)size);
		return (rc);
	}
	blob->ifb_data = data;
	blob->ifb_size = (size_t)size;
	return (0);
}

void
igfx_fw_unload(igfx_fw_blob_t *blob)
{
	if (blob == NULL)
		return;
	if (blob->ifb_data != NULL && blob->ifb_size != 0)
		kmem_free(blob->ifb_data, blob->ifb_size);
	(void) memset(blob, 0, sizeof (*blob));
}

int
igfx_fw_dmc_load(const char *image, uint8_t major, uint8_t minor,
    igfx_fw_blob_t *blob, igfx_fw_dmc_t *dmc)
{
	firmware_handle_t fh = NULL;
	off_t size;
	uint8_t *data;
	int rc;

	if (image == NULL || blob == NULL || dmc == NULL)
		return (EINVAL);
	(void) memset(blob, 0, sizeof (*blob));
	(void) memset(dmc, 0, sizeof (*dmc));
	rc = firmware_open("igfx", image, &fh);
	if (rc != 0)
		return (rc > 0 ? rc : ENOENT);
	size = firmware_get_size(fh);
	if (size <= 0 || (uint64_t)size > IGFX_FW_MAX_IMAGE_SIZE) {
		(void) firmware_close(fh);
		return (E2BIG);
	}
	data = kmem_alloc((size_t)size, KM_SLEEP);
	if (data == NULL) {
		(void) firmware_close(fh);
		return (ENOMEM);
	}
	if (firmware_read(fh, 0, data, (size_t)size) != 0) {
		kmem_free(data, (size_t)size);
		(void) firmware_close(fh);
		return (EIO);
	}
	(void) firmware_close(fh);
	rc = igfx_fw_dmc_parse(data, (size_t)size, dmc);
	if (rc == 0 && !igfx_fw_dmc_version_match(dmc, major, minor))
		rc = ENOEXEC;
	if (rc != 0) {
		kmem_free(data, (size_t)size);
		(void) memset(dmc, 0, sizeof (*dmc));
		return (rc);
	}
	blob->ifb_data = data;
	blob->ifb_size = (size_t)size;
	return (0);
}
#endif /* _KERNEL */
