/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _IGFX_VBT_H
#define	_IGFX_VBT_H

#include <sys/types.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>

#define	IGFX_VBT_MAX_CHILDREN		16
#define	IGFX_VBT_DEVICE_ID_LEN		11

typedef struct igfx_vbt_child {
	uint16_t	ivc_handle;
	uint16_t	ivc_device_type;
	uint16_t	ivc_extended_type;
	uint8_t		ivc_dvo_port;
	uint8_t		ivc_dvo_wiring;
	uint8_t		ivc_ddc_pin;
	uint8_t		ivc_i2c_pin;
	uint8_t		ivc_slave_addr;
	uint8_t		ivc_capabilities;
	char		ivc_device_id[IGFX_VBT_DEVICE_ID_LEN];
} igfx_vbt_child_t;

typedef struct igfx_vbt_info {
	boolean_t	ivi_found;
	boolean_t	ivi_bdb_found;
	boolean_t	ivi_from_opregion;
	uint32_t	ivi_opregion_addr;
	uint32_t	ivi_rom_addr;
	uint32_t	ivi_rom_size;
	uint32_t	ivi_vbt_offset;
	uint32_t	ivi_vbt_size;
	uint16_t	ivi_vbt_version;
	uint16_t	ivi_bdb_version;
	uint32_t	ivi_bdb_offset;
	uint32_t	ivi_bdb_size;
	uint32_t	ivi_child_size;
	uint32_t	ivi_child_count;
	igfx_vbt_child_t ivi_children[IGFX_VBT_MAX_CHILDREN];
} igfx_vbt_info_t;

int igfx_vbt_probe(dev_info_t *, ddi_acc_handle_t, igfx_vbt_info_t *);
void igfx_vbt_log(const igfx_vbt_info_t *);
const char *igfx_vbt_port_name(uint8_t);

#endif /* _IGFX_VBT_H */
