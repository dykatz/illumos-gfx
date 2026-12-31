/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#ifndef _SYS_GDI_GDI_PROVIDER_H
#define	_SYS_GDI_GDI_PROVIDER_H

#include <sys/gdi/gdi.h>

#define	GDI_PROVIDER_VERSION	1

typedef enum gdi_provider_role {
	GDI_PROVIDER_ROLE_NONE = 0,
	GDI_PROVIDER_ROLE_DISPLAY = 1,
	GDI_PROVIDER_ROLE_ACCEL = 2
} gdi_provider_role_t;

#endif /* _SYS_GDI_GDI_PROVIDER_H */
