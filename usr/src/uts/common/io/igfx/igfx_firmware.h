/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Intel Gen9 GuC/HuC firmware image parsing and WOPCM layout helpers.
 * Firmware images are vendored under usr/src/uts/common/io/igfx/firmware
 * and installed under kernel/firmware/igfx; see THIRDPARTYLICENSE.i915.
 * The CSS header format is the public Intel uCode header layout; no Linux
 * implementation code is copied.
 */

#ifndef _IGFX_FIRMWARE_H
#define	_IGFX_FIRMWARE_H

#include <sys/types.h>

#define	IGFX_FW_CSS_HEADER_SIZE		128U
#define	IGFX_FW_CSS_HEADER_DW		32U
#define	IGFX_FW_MAX_IMAGE_SIZE		(4U * 1024U * 1024U)

/*
 * Kaby Lake display DMC firmware container constants (CSS header, package
 * header with fw_info entries, and DMC header v1).
 */
#define	IGFX_FW_DMC_CSS_HEADER_SIZE	128U
#define	IGFX_FW_DMC_OFF_HEADER_LEN	4U
#define	IGFX_FW_DMC_OFF_SIZE		24U
#define	IGFX_FW_DMC_OFF_VERSION		88U
#define	IGFX_FW_DMC_PACKAGE_HEADER_SIZE	16U
#define	IGFX_FW_DMC_FW_INFO_SIZE		12U
#define	IGFX_FW_DMC_MAX_ENTRIES_V1	20U
#define	IGFX_FW_DMC_MAX_ENTRIES_V2	32U
#define	IGFX_FW_DMC_HEADER_V1_SIZE	128U
#define	IGFX_FW_DMC_MAX_MMIO		8U
#define	IGFX_FW_DMC_SIGNATURE		0x40403e3eU
#define	IGFX_FW_DMC_START_MMIOADDR	0x80000U
#define	IGFX_FW_DMC_MMIO_START		0x80000U
#define	IGFX_FW_DMC_MMIO_END		0x8ffffU
#define	IGFX_FW_DMC_MAX_PAYLOAD_SIZE	0x40000U

/*
 * Gen9 WOPCM partition constants (1 MiB WOPCM, 16 KiB reserved areas and
 * the Gen9 128 KiB GuC firmware reservation).
 */
#define	IGFX_FW_WOPCM_SIZE		0x100000U
#define	IGFX_FW_WOPCM_RESERVED_SIZE	0x4000U
#define	IGFX_FW_GUC_WOPCM_RESERVED	0x4000U
#define	IGFX_FW_GUC_WOPCM_STACK_RESERVED	0x2000U
#define	IGFX_FW_GEN9_GUC_FW_RESERVED	0x20000U
#define	IGFX_FW_GEN9_GUC_WOPCM_OFFSET	\
	(IGFX_FW_GUC_WOPCM_RESERVED + IGFX_FW_GEN9_GUC_FW_RESERVED)
#define	IGFX_FW_GUC_WOPCM_OFFSET_ALIGN	0x4000U
#define	IGFX_FW_GUC_WOPCM_SIZE_ALIGN	0x1000U

typedef enum igfx_fw_kind {
	IGFX_FW_KIND_GUC = 0,
	IGFX_FW_KIND_HUC = 1
} igfx_fw_kind_t;

typedef struct igfx_fw_image {
	igfx_fw_kind_t	ifw_kind;
	uint32_t	ifw_image_size;
	uint32_t	ifw_header_size_dw;
	uint32_t	ifw_size_dw;
	uint32_t	ifw_key_size_dw;
	uint32_t	ifw_modulus_size_dw;
	uint32_t	ifw_exponent_size_dw;
	uint32_t	ifw_ucode_size;
	uint32_t	ifw_rsa_size;
	uint32_t	ifw_rsa_offset;
	uint32_t	ifw_upload_size;
	uint32_t	ifw_private_data_size;
	uint32_t	ifw_header_info;
	uint32_t	ifw_sw_version;
	uint32_t	ifw_vf_version;
	uint8_t		ifw_major;
	uint8_t		ifw_minor;
	uint8_t		ifw_patch;
	uint8_t		ifw_submit_major;
	uint8_t		ifw_submit_minor;
	uint8_t		ifw_submit_patch;
} igfx_fw_image_t;

typedef struct igfx_fw_wopcm {
	uint32_t	ifw_wopcm_size;
	uint32_t	ifw_guc_base;
	uint32_t	ifw_guc_size;
	uint32_t	ifw_guc_upload;
	uint32_t	ifw_huc_upload;
} igfx_fw_wopcm_t;

typedef struct igfx_fw_blob {
	igfx_fw_image_t	ifb_image;
	uint8_t		*ifb_data;
	size_t		ifb_size;
} igfx_fw_blob_t;

typedef struct igfx_fw_dmc {
	uint32_t	ifd_image_size;
	uint32_t	ifd_sw_version;
	uint8_t		ifd_major;
	uint8_t		ifd_minor;
	uint32_t	ifd_payload_offset;
	uint32_t	ifd_payload_size;
	uint32_t	ifd_start_mmioaddr;
	uint32_t	ifd_mmio_count;
	uint32_t	ifd_mmioaddr[IGFX_FW_DMC_MAX_MMIO];
	uint32_t	ifd_mmiodata[IGFX_FW_DMC_MAX_MMIO];
} igfx_fw_dmc_t;

int igfx_fw_parse(const void *, size_t, igfx_fw_kind_t, igfx_fw_image_t *);
int igfx_fw_dmc_parse(const void *, size_t, igfx_fw_dmc_t *);
int igfx_fw_wopcm_layout(uint32_t, uint32_t, igfx_fw_wopcm_t *);
int igfx_fw_version_match(const igfx_fw_image_t *, uint8_t, uint8_t, uint8_t);
int igfx_fw_dmc_version_match(const igfx_fw_dmc_t *, uint8_t, uint8_t);

#ifdef _KERNEL
int igfx_fw_load(const char *, igfx_fw_kind_t, uint8_t, uint8_t, uint8_t,
    igfx_fw_blob_t *);
int igfx_fw_dmc_load(const char *, uint8_t, uint8_t, igfx_fw_blob_t *,
    igfx_fw_dmc_t *);
void igfx_fw_unload(igfx_fw_blob_t *);
#endif

#endif /* _IGFX_FIRMWARE_H */
