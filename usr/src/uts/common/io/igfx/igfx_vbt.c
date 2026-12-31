/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Read-only Intel VBT discovery and child-device enumeration.
 *
 * VBT is platform firmware data.  This initial display bring-up step only
 * locates the VBT image in the PCI expansion ROM, validates the VBT/BDB
 * headers and logs the child-device table.  It does not program display
 * registers or publish a display provider role.
 */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/kmem.h>
#include <sys/cmn_err.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/pci.h>
#include <sys/ddimapreq.h>
#include <sys/ddi_impldefs.h>

#include "igfx_vbt.h"

#define	IGFX_VBT_ROM_MAX_SIZE		(16U * 1024U * 1024U)
#define	IGFX_VBT_HEADER_MIN		48U
#define	IGFX_VBT_BDB_HEADER_MIN		22U
#define	IGFX_VBT_BDB_SIG		"BIOS_DATA_BLOCK"
#define	IGFX_VBT_BDB_SIG_LEN		15U
#define	IGFX_VBT_SECTION_GENERAL_DEFS	2U
#define	IGFX_VBT_CHILD_MIN		33U
#define	IGFX_PCI_ASLS			0xfc
#define	IGFX_OPREGION_SIZE		32768U
#define	IGFX_OPREGION_SIG		"IntelGraphicsMem"
#define	IGFX_OPREGION_SIG_LEN		16U

typedef struct igfx_phys_map {
	pci_regspec_t	ipm_rs;
	ddi_map_req_t	ipm_req;
	caddr_t		ipm_base;
	size_t		ipm_len;
	boolean_t	ipm_mapped;
} igfx_phys_map_t;

static uint16_t
igfx_vbt_rd16(const uint8_t *p)
{
	return ((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t
igfx_vbt_rd32(const uint8_t *p)
{
	return ((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static int
igfx_vbt_map_phys(dev_info_t *dip, uint64_t phys, size_t len,
    igfx_phys_map_t *map)
{
	int *regs = NULL;
	uint_t nregs = 0;
	uint32_t bdfr;
	int rc;

	if (dip == NULL || map == NULL || len == 0 ||
	    phys > 0xffffffffULL || len > 0xffffffffULL)
		return (-1);
	(void) memset(map, 0, sizeof (*map));
	if (ddi_prop_lookup_int_array(DDI_DEV_T_ANY, dip,
	    DDI_PROP_DONTPASS, "reg", &regs, &nregs) != DDI_PROP_SUCCESS)
		return (-1);
	if (nregs < 5) {
		ddi_prop_free(regs);
		return (-1);
	}
	bdfr = (uint32_t)regs[0] & PCI_REG_BDFR_M;
	bdfr &= ~(uint32_t)PCI_REG_REG_M;
	ddi_prop_free(regs);

	/*
	 * Mark the address relocatable so the PCI nexus does not substitute
	 * the device's reg-property BAR address for the physical OpRegion
	 * address.  We are mapping firmware system memory, not a device BAR.
	 */
	map->ipm_rs.pci_phys_hi = PCI_ADDR_MEM32 | PCI_REG_REL_M | bdfr;
	map->ipm_rs.pci_phys_mid = 0;
	map->ipm_rs.pci_phys_low = (uint_t)phys;
	map->ipm_rs.pci_size_hi = 0;
	map->ipm_rs.pci_size_low = (uint_t)len;
	map->ipm_req.map_op = DDI_MO_MAP_LOCKED;
	map->ipm_req.map_type = DDI_MT_REGSPEC;
	map->ipm_req.map_obj.rp = (struct regspec *)&map->ipm_rs;
	map->ipm_req.map_flags = DDI_MF_KERNEL_MAPPING;
	map->ipm_req.map_prot = PROT_READ | PROT_WRITE;
	map->ipm_req.map_vers = DDI_MAP_VERSION;
	rc = ddi_map(dip, &map->ipm_req, 0, len, &map->ipm_base);
	if (rc != DDI_SUCCESS || map->ipm_base == NULL) {
		cmn_err(CE_WARN,
		    "igfx: vbt ddi_map rc=%d base=%p phys=0x%llx size=0x%lx",
		    rc, map->ipm_base, (u_longlong_t)phys,
		    (ulong_t)len);
		return (-1);
	}
	map->ipm_len = len;
	map->ipm_mapped = B_TRUE;
	return (0);
}

static void
igfx_vbt_unmap_phys(dev_info_t *dip, igfx_phys_map_t *map)
{
	if (map == NULL || !map->ipm_mapped)
		return;
	map->ipm_req.map_op = DDI_MO_UNMAP;
	(void) ddi_map(dip, &map->ipm_req, 0, map->ipm_len,
	    &map->ipm_base);
	map->ipm_mapped = B_FALSE;
	map->ipm_base = NULL;
}

static uint32_t
igfx_vbt_rom_size(ddi_acc_handle_t cfg, uint32_t orig)
{
	uint32_t mask;
	uint32_t size;

	pci_config_put32(cfg, PCI_CONF_ROM, 0xffffffffU);
	mask = pci_config_get32(cfg, PCI_CONF_ROM);
	pci_config_put32(cfg, PCI_CONF_ROM, orig);
	if ((mask & PCI_BASE_ROM_ADDR_M) == 0)
		return (0);
	size = (~(mask & PCI_BASE_ROM_ADDR_M)) + 1U;
	if (size < 512 || size > IGFX_VBT_ROM_MAX_SIZE)
		return (0);
	return (size);
}

static void
igfx_vbt_parse_children(igfx_vbt_info_t *info, const uint8_t *bdb,
    uint32_t bdb_size, uint32_t bdb_header_size)
{
	uint32_t index;
	const uint8_t *data;
	uint32_t size;
	uint32_t child_size;
	uint32_t count;
	uint32_t i;

	if (bdb_header_size >= bdb_size)
		return;
	index = bdb_header_size;
	while (index + 3 <= bdb_size) {
		uint8_t id = bdb[index];
		uint16_t section_size = igfx_vbt_rd16(bdb + index + 1);

		data = bdb + index + 3;
		size = section_size;
		if (size > bdb_size - (index + 3))
			return;
		if (id == IGFX_VBT_SECTION_GENERAL_DEFS && size >= 5) {
			child_size = data[4];
			info->ivi_child_size = child_size;
			if (child_size < IGFX_VBT_CHILD_MIN)
				return;
			count = (size - 5) / child_size;
			if (count > IGFX_VBT_MAX_CHILDREN)
				count = IGFX_VBT_MAX_CHILDREN;
			info->ivi_child_count = count;
			for (i = 0; i < count; i++) {
				const uint8_t *c = data + 5 + i * child_size;
				igfx_vbt_child_t *out = &info->ivi_children[i];
				uint32_t j;

				out->ivc_handle = igfx_vbt_rd16(c + 0);
				out->ivc_device_type = igfx_vbt_rd16(c + 2);
				for (j = 0; j < 10; j++) {
					uint8_t ch = c[4 + j];

					if (ch < 0x20 || ch > 0x7e)
						ch = '.';
					out->ivc_device_id[j] = (char)ch;
				}
				out->ivc_device_id[10] = '\0';
				out->ivc_dvo_port = c[16];
				out->ivc_i2c_pin = c[17];
				out->ivc_slave_addr = c[18];
				out->ivc_ddc_pin = c[19];
				out->ivc_capabilities = c[27];
				out->ivc_dvo_wiring = c[28];
				out->ivc_extended_type = igfx_vbt_rd16(c + 30);
			}
			return;
		}
		index += 3 + size;
	}
}

static int
igfx_vbt_find_parse(igfx_vbt_info_t *info, const uint8_t *base,
    uint32_t len, boolean_t from_opregion)
{
	uint32_t off;
	uint32_t vbt_size;
	uint32_t bdb_offset;
	uint32_t bdb_size;
	uint32_t bdb_header_size;
	const uint8_t *bdb;

	for (off = 0; off + 4 <= len; off++) {
		if (base[off] == '$' && base[off + 1] == 'V' &&
		    base[off + 2] == 'B' && base[off + 3] == 'T')
			break;
	}
	if (off + 4 > len)
		return (-1);
	if (off + IGFX_VBT_HEADER_MIN > len)
		return (-1);
	info->ivi_found = B_TRUE;
	info->ivi_from_opregion = from_opregion;
	info->ivi_vbt_offset = off;
	info->ivi_vbt_version = igfx_vbt_rd16(base + off + 20);
	vbt_size = igfx_vbt_rd16(base + off + 24);
	info->ivi_vbt_size = vbt_size;
	if (vbt_size < IGFX_VBT_HEADER_MIN || vbt_size > len - off) {
		cmn_err(CE_WARN,
		    "igfx: vbt invalid size off=0x%x version=%u "
		    "size=0x%x len=0x%x", off, info->ivi_vbt_version,
		    vbt_size, len);
		return (-1);
	}
	bdb_offset = igfx_vbt_rd32(base + off + 28);
	info->ivi_bdb_offset = bdb_offset;
	if (bdb_offset < IGFX_VBT_HEADER_MIN ||
	    bdb_offset + IGFX_VBT_BDB_HEADER_MIN > vbt_size) {
		cmn_err(CE_WARN,
		    "igfx: vbt invalid bdb offset off=0x%x "
		    "bdb_off=0x%x size=0x%x", off, bdb_offset,
		    vbt_size);
		return (-1);
	}
	bdb = base + off + bdb_offset;
	if (memcmp(bdb, IGFX_VBT_BDB_SIG, IGFX_VBT_BDB_SIG_LEN) != 0) {
		cmn_err(CE_WARN,
		    "igfx: vbt invalid bdb signature off=0x%x "
		    "bdb_off=0x%x head=%08x %08x %08x %08x",
		    off, bdb_offset, igfx_vbt_rd32(bdb),
		    igfx_vbt_rd32(bdb + 4), igfx_vbt_rd32(bdb + 8),
		    igfx_vbt_rd32(bdb + 12));
		return (-1);
	}
	info->ivi_bdb_found = B_TRUE;
	info->ivi_bdb_version = igfx_vbt_rd16(bdb + 16);
	bdb_header_size = igfx_vbt_rd16(bdb + 18);
	bdb_size = igfx_vbt_rd16(bdb + 20);
	info->ivi_bdb_size = bdb_size;
	if (bdb_header_size < IGFX_VBT_BDB_HEADER_MIN ||
	    bdb_size < bdb_header_size ||
	    bdb_offset + bdb_size > vbt_size)
		return (-1);
	igfx_vbt_parse_children(info, bdb, bdb_size, bdb_header_size);
	return (0);
}

int
igfx_vbt_probe(dev_info_t *dip, ddi_acc_handle_t cfg, igfx_vbt_info_t *info)
{
	igfx_phys_map_t map;
	uint32_t orig;
	uint32_t rom_addr;
	uint32_t rom_size;
	uint32_t asls;
	uint32_t opregion_addr;
	uint32_t opregion_off;
	uint32_t map_len;
	uint32_t region_len;
	uint32_t i;
	const uint8_t *region;
	int rc = -1;

	if (info == NULL)
		return (-1);
	(void) memset(info, 0, sizeof (*info));
	if (dip == NULL || cfg == NULL)
		return (-1);

	/*
	 * Prefer the VBIOS expansion ROM when it is assigned; otherwise use
	 * the ACPI OpRegion ASL storage address.
	 */
	orig = pci_config_get32(cfg, PCI_CONF_ROM);
	rom_addr = orig & PCI_BASE_ROM_ADDR_M;
	if (rom_addr != 0) {
		rom_size = igfx_vbt_rom_size(cfg, orig);
		if (rom_size != 0) {
			info->ivi_rom_addr = rom_addr;
			info->ivi_rom_size = rom_size;
			pci_config_put32(cfg, PCI_CONF_ROM,
			    orig | PCI_BASE_ROM_ENABLE);
			if (igfx_vbt_map_phys(dip, rom_addr, rom_size,
			    &map) == 0) {
				rc = igfx_vbt_find_parse(info,
				    (const uint8_t *)map.ipm_base, rom_size,
				    B_FALSE);
				igfx_vbt_unmap_phys(dip, &map);
			} else {
				cmn_err(CE_WARN,
				    "igfx: vbt cannot map PCI ROM "
				    "phys=0x%x size=0x%x", rom_addr,
				    rom_size);
			}
			pci_config_put32(cfg, PCI_CONF_ROM, orig);
			if (rc == 0)
				return (0);
		}
	}

	asls = pci_config_get32(cfg, IGFX_PCI_ASLS);
	opregion_off = asls & (uint32_t)(PAGESIZE - 1);
	opregion_addr = asls - opregion_off;
	if (opregion_addr == 0)
		return (-1);
	info->ivi_opregion_addr = asls;
	map_len = opregion_off + IGFX_OPREGION_SIZE;
	if (igfx_vbt_map_phys(dip, opregion_addr, map_len, &map) != 0) {
		cmn_err(CE_WARN,
		    "igfx: vbt cannot map OpRegion phys=0x%x size=0x%x",
		    opregion_addr, map_len);
		return (-1);
	}
	region = (const uint8_t *)map.ipm_base;
	region_len = (uint32_t)map.ipm_len;
	for (i = 0; i + IGFX_OPREGION_SIG_LEN <= region_len; i++) {
		if (memcmp(region + i, IGFX_OPREGION_SIG,
		    IGFX_OPREGION_SIG_LEN) == 0)
			break;
	}
	if (i + IGFX_OPREGION_SIG_LEN > region_len) {
		cmn_err(CE_WARN,
		    "igfx: OpRegion signature missing phys=0x%x "
		    "asls=0x%x", opregion_addr, asls);
		cmn_err(CE_WARN,
		    "igfx: OpRegion head[0] %08x %08x %08x %08x",
		    igfx_vbt_rd32(region), igfx_vbt_rd32(region + 4),
		    igfx_vbt_rd32(region + 8),
		    igfx_vbt_rd32(region + 12));
		cmn_err(CE_WARN,
		    "igfx: OpRegion head[1] %08x %08x %08x %08x",
		    igfx_vbt_rd32(region + 16),
		    igfx_vbt_rd32(region + 20),
		    igfx_vbt_rd32(region + 24),
		    igfx_vbt_rd32(region + 28));
		igfx_vbt_unmap_phys(dip, &map);
		return (-1);
	}
	region += i;
	region_len -= i;
	cmn_err(CE_NOTE,
	    "igfx: OpRegion signature found phys=0x%x asls=0x%x "
	    "offset=0x%x size=0x%x version=0x%x",
	    opregion_addr, asls, i, igfx_vbt_rd32(region + 16),
	    igfx_vbt_rd32(region + 20));
	rc = igfx_vbt_find_parse(info, region, region_len, B_TRUE);
	igfx_vbt_unmap_phys(dip, &map);
	return (rc);
}

static const char *
igfx_vbt_port_name(uint8_t port)
{
	switch (port) {
	case 0: return ("HDMIA");
	case 1: return ("HDMIB");
	case 2: return ("HDMIC");
	case 3: return ("HDMID");
	case 4: return ("LVDS");
	case 5: return ("TV");
	case 6: return ("CRT");
	case 7: return ("DPB");
	case 8: return ("DPC");
	case 9: return ("DPD");
	case 10: return ("DPA");
	case 11: return ("DPE");
	case 12: return ("DPF");
	default: return ("unknown");
	}
}

void
igfx_vbt_log(const igfx_vbt_info_t *info)
{
	uint32_t i;

	if (info == NULL || !info->ivi_found) {
		cmn_err(CE_WARN, "igfx: vbt not found");
		return;
	}
	cmn_err(CE_NOTE,
	    "igfx: vbt source=%s rom=0x%x opregion=0x%x off=0x%x "
	    "vbt_size=0x%x version=%u bdb_off=0x%x bdb_found=%u "
	    "bdb=%u bdb_size=0x%x children=%u child_size=%u",
	    info->ivi_from_opregion ? "opregion" : "rom",
	    info->ivi_rom_addr, info->ivi_opregion_addr,
	    info->ivi_vbt_offset, info->ivi_vbt_size,
	    info->ivi_vbt_version, info->ivi_bdb_offset,
	    info->ivi_bdb_found, info->ivi_bdb_version,
	    info->ivi_bdb_size, info->ivi_child_count,
	    info->ivi_child_size);
	for (i = 0; i < info->ivi_child_count; i++) {
		const igfx_vbt_child_t *c = &info->ivi_children[i];

		cmn_err(CE_NOTE,
		    "igfx: vbt child %u handle=0x%x type=0x%x port=%s(%u) "
		    "wiring=%u ext=0x%x ddc=%u i2c=%u slave=0x%x id=%s",
		    i, c->ivc_handle, c->ivc_device_type,
		    igfx_vbt_port_name(c->ivc_dvo_port), c->ivc_dvo_port,
		    c->ivc_dvo_wiring, c->ivc_extended_type,
		    c->ivc_ddc_pin, c->ivc_i2c_pin, c->ivc_slave_addr,
		    c->ivc_device_id);
	}
}
