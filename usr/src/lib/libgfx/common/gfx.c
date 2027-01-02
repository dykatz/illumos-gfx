/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#include <sys/types.h>
#include <sys/gdi/gdi.h>
#include <sys/gdi/gdi_export.h>
#include <sys/gdi/gdi_bo.h>
#include <sys/gdi/gdi_sync.h>
#include <sys/gdi/gdi_accel.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <string.h>
#include "libgfx.h"

static int
gfx_query_common(int fd, unsigned long request, gfx_device_info_t *info,
    uint32_t expected_node_type)
{
	gdi_ioc_query_t query;

	if (info == NULL) {
		errno = EINVAL;
		return (-1);
	}
	if (ioctl(fd, request, &query) != 0)
		return (-1);
	if (expected_node_type != GDI_NODE_NONE &&
	    query.giq_node_type != expected_node_type) {
		errno = ENOTTY;
		return (-1);
	}
	info->gdi_version = query.giq_version;
	info->gdi_capabilities = query.giq_capabilities;
	info->gdi_node_type = query.giq_node_type;
	info->gdi_node_capabilities = query.giq_node_capabilities;
	info->gdi_instance = query.giq_instance;
	info->gdi_memory_domains = query.giq_memory_domains;
	(void) strlcpy(info->gdi_provider, query.giq_provider,
	    sizeof (info->gdi_provider));
	return (0);
}

int
gfx_device_query(int fd, gfx_device_info_t *info)
{
	return (gfx_query_common(fd, GDI_IOC_QUERY, info, GDI_NODE_NONE));
}

int
gfx_display_query(int fd, gfx_device_info_t *info)
{
	return (gfx_query_common(fd, GDI_IOC_DISPLAY_QUERY, info,
	    GDI_NODE_DISPLAY));
}

int
gfx_accel_query(int fd, gfx_device_info_t *info)
{
	return (gfx_query_common(fd, GDI_IOC_ACCEL_QUERY, info,
	    GDI_NODE_RENDER));
}

int
gfx_provider_status(int fd, gdi_ioc_provider_status_t *status)
{
	gdi_ioc_provider_status_t ent;

	if (status == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gps_size = sizeof (ent);
	ent.gps_version = GDI_PROVIDER_STATUS_VERSION;
	if (ioctl(fd, GDI_IOC_PROVIDER_STATUS, &ent) != 0)
		return (-1);
	*status = ent;
	return (0);
}

static int
gfx_role_power(int fd, uint32_t flags, unsigned long request)
{
	gdi_ioc_role_power_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.grp_size = sizeof (ent);
	ent.grp_version = GDI_ROLE_POWER_VERSION;
	ent.grp_flags = flags;
	if (ioctl(fd, request, &ent) != 0)
		return (-1);
	return (0);
}

int
gfx_role_suspend(int fd, uint32_t flags)
{
	return (gfx_role_power(fd, flags, GDI_IOC_ROLE_SUSPEND));
}

int
gfx_role_resume(int fd, uint32_t flags)
{
	return (gfx_role_power(fd, flags, GDI_IOC_ROLE_RESUME));
}

int
gfx_export_object(int fd, uint32_t type, uint32_t rights,
    uint32_t *object_id, int *out_fd)
{
	gdi_ioc_export_t ent;

	if (object_id == NULL || out_fd == NULL || type == GDI_EXPORT_TYPE_BO) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gie_size = sizeof (ent);
	ent.gie_version = GDI_EXPORT_VERSION;
	ent.gie_type = type;
	ent.gie_rights = rights;
	if (ioctl(fd, GDI_IOC_EXPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gie_object_id;
	*out_fd = ent.gie_fd;
	return (0);
}

int
gfx_import_object(int fd, uint32_t type, uint32_t rights, int in_fd,
    uint32_t *object_id, uint32_t *out_rights)
{
	gdi_ioc_import_t ent;

	if (object_id == NULL || out_rights == NULL ||
	    type == GDI_EXPORT_TYPE_BO) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gii_size = sizeof (ent);
	ent.gii_version = GDI_EXPORT_VERSION;
	ent.gii_type = type;
	ent.gii_rights = rights;
	ent.gii_fd = in_fd;
	if (ioctl(fd, GDI_IOC_IMPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gii_object_id;
	*out_rights = ent.gii_rights;
	return (0);
}

int
gfx_bo_create(int fd, uint64_t bytes, const char *domain, uint32_t rights,
    gdi_ioc_bo_create_t *out)
{
	gdi_ioc_bo_create_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gbc_size = sizeof (ent);
	ent.gbc_version = GDI_BO_VERSION;
	ent.gbc_bytes = bytes;
	ent.gbc_rights = rights;
	if (domain != NULL)
		(void) strlcpy(ent.gbc_domain, domain, sizeof (ent.gbc_domain));
	if (ioctl(fd, GDI_IOC_BO_CREATE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_bo_query(int fd, uint32_t handle, gdi_ioc_bo_query_t *out)
{
	gdi_ioc_bo_query_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gbq_size = sizeof (ent);
	ent.gbq_version = GDI_BO_VERSION;
	ent.gbq_handle = handle;
	if (ioctl(fd, GDI_IOC_BO_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_bo_destroy(int fd, uint32_t handle)
{
	gdi_ioc_bo_destroy_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gbd_size = sizeof (ent);
	ent.gbd_version = GDI_BO_VERSION;
	ent.gbd_handle = handle;
	return (ioctl(fd, GDI_IOC_BO_DESTROY, &ent));
}

int
gfx_bo_attach_flags(int fd, uint32_t handle, const char *domain,
    uint32_t flags, uint32_t *attachment_id, uint32_t *object_id)
{
	gdi_ioc_bo_attach_t ent;

	if (attachment_id == NULL || object_id == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gba_size = sizeof (ent);
	ent.gba_version = GDI_BO_VERSION;
	ent.gba_handle = handle;
	ent.gba_flags = flags;
	if (domain != NULL)
		(void) strlcpy(ent.gba_domain, domain, sizeof (ent.gba_domain));
	if (ioctl(fd, GDI_IOC_BO_ATTACH, &ent) != 0)
		return (-1);
	*attachment_id = ent.gba_attachment_id;
	*object_id = ent.gba_object_id;
	return (0);
}

int
gfx_bo_attach(int fd, uint32_t handle, const char *domain,
    uint32_t *attachment_id, uint32_t *object_id)
{
	return (gfx_bo_attach_flags(fd, handle, domain, 0, attachment_id,
	    object_id));
}

int
gfx_bo_detach(int fd, uint32_t attachment_id)
{
	gdi_ioc_bo_detach_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gbx_size = sizeof (ent);
	ent.gbx_version = GDI_BO_VERSION;
	ent.gbx_attachment_id = attachment_id;
	return (ioctl(fd, GDI_IOC_BO_DETACH, &ent));
}

int
gfx_bo_accounting(int fd, const char *domain,
    gdi_ioc_bo_accounting_t *out)
{
	gdi_ioc_bo_accounting_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gbz_size = sizeof (ent);
	ent.gbz_version = GDI_BO_VERSION;
	if (domain != NULL)
		(void) strlcpy(ent.gbz_domain, domain,
		    sizeof (ent.gbz_domain));
	if (ioctl(fd, GDI_IOC_BO_ACCOUNTING, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_zone_accounting(int fd, gdi_ioc_zone_accounting_t *out)
{
	gdi_ioc_zone_accounting_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gza_size = sizeof (ent);
	ent.gza_version = GDI_ZONE_ACCOUNTING_VERSION;
	ent.gza_flags = GDI_ZONE_ACCOUNTING_FLAG_NONE;
	if (ioctl(fd, GDI_IOC_ZONE_ACCOUNTING, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_bo_export(int fd, uint32_t handle, uint32_t rights,
    uint32_t *object_id, int *out_fd)
{
	gdi_ioc_export_t ent;

	if (object_id == NULL || out_fd == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gie_size = sizeof (ent);
	ent.gie_version = GDI_EXPORT_VERSION;
	ent.gie_type = GDI_EXPORT_TYPE_BO;
	ent.gie_rights = rights;
	ent.gie_handle = handle;
	if (ioctl(fd, GDI_IOC_EXPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gie_object_id;
	*out_fd = ent.gie_fd;
	return (0);
}

int
gfx_bo_import(int fd, uint32_t rights, int in_fd, uint32_t *object_id,
    uint32_t *out_rights, uint32_t *out_handle)
{
	gdi_ioc_import_t ent;

	if (object_id == NULL || out_rights == NULL || out_handle == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gii_size = sizeof (ent);
	ent.gii_version = GDI_EXPORT_VERSION;
	ent.gii_type = GDI_EXPORT_TYPE_BO;
	ent.gii_rights = rights;
	ent.gii_fd = in_fd;
	if (ioctl(fd, GDI_IOC_IMPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gii_object_id;
	*out_rights = ent.gii_rights;
	*out_handle = ent.gii_handle;
	return (0);
}

int
gfx_sync_create(int fd, uint32_t kind, uint32_t flags, uint32_t rights,
    uint64_t delay_ns, gdi_ioc_sync_create_t *out)
{
	gdi_ioc_sync_create_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gsc_size = sizeof (ent);
	ent.gsc_version = GDI_SYNC_VERSION;
	ent.gsc_kind = kind;
	ent.gsc_flags = flags;
	ent.gsc_rights = rights;
	ent.gsc_signal_delay_ns = delay_ns;
	if (ioctl(fd, GDI_IOC_SYNC_CREATE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_sync_signal(int fd, uint32_t handle, uint64_t point)
{
	gdi_ioc_sync_signal_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gss_size = sizeof (ent);
	ent.gss_version = GDI_SYNC_VERSION;
	ent.gss_handle = handle;
	ent.gss_point = point;
	return (ioctl(fd, GDI_IOC_SYNC_SIGNAL, &ent));
}

int
gfx_sync_reset(int fd, uint32_t handle)
{
	gdi_ioc_sync_signal_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gss_size = sizeof (ent);
	ent.gss_version = GDI_SYNC_VERSION;
	ent.gss_handle = handle;
	return (ioctl(fd, GDI_IOC_SYNC_RESET, &ent));
}

int
gfx_sync_error(int fd, uint32_t handle)
{
	gdi_ioc_sync_signal_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gss_size = sizeof (ent);
	ent.gss_version = GDI_SYNC_VERSION;
	ent.gss_handle = handle;
	return (ioctl(fd, GDI_IOC_SYNC_ERROR, &ent));
}

int
gfx_sync_query(int fd, uint32_t handle, gdi_ioc_sync_query_t *out)
{
	gdi_ioc_sync_query_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gsq_size = sizeof (ent);
	ent.gsq_version = GDI_SYNC_VERSION;
	ent.gsq_handle = handle;
	if (ioctl(fd, GDI_IOC_SYNC_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_sync_wait(int fd, uint32_t flags, const gdi_ioc_sync_wait_ent_t *entries,
    uint32_t count, uint64_t timeout_ns, uint32_t *out_index)
{
	gdi_ioc_sync_wait_t ent;

	if (count == 0 || count > GDI_SYNC_WAIT_MAX ||
	    (flags != GDI_SYNC_WAIT_ANY && flags != GDI_SYNC_WAIT_ALL)) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gsw_size = sizeof (ent);
	ent.gsw_version = GDI_SYNC_VERSION;
	ent.gsw_flags = flags;
	ent.gsw_count = count;
	ent.gsw_timeout_ns = timeout_ns;
	(void) memcpy(ent.gsw_entries, entries,
	    count * sizeof (gdi_ioc_sync_wait_ent_t));
	if (ioctl(fd, GDI_IOC_SYNC_WAIT, &ent) != 0)
		return (-1);
	if (out_index != NULL)
		*out_index = ent.gsw_index;
	return (0);
}

int
gfx_sync_wait_one(int fd, uint32_t handle, uint64_t point, uint64_t timeout_ns)
{
	gdi_ioc_sync_wait_ent_t entry;

	(void) memset(&entry, 0, sizeof (entry));
	entry.gswe_handle = handle;
	entry.gswe_point = point;
	return (gfx_sync_wait(fd, GDI_SYNC_WAIT_ANY, &entry, 1, timeout_ns,
	    NULL));
}

int
gfx_sync_destroy(int fd, uint32_t handle)
{
	gdi_ioc_sync_destroy_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gsd_size = sizeof (ent);
	ent.gsd_version = GDI_SYNC_VERSION;
	ent.gsd_handle = handle;
	return (ioctl(fd, GDI_IOC_SYNC_DESTROY, &ent));
}

int
gfx_sync_export(int fd, uint32_t handle, uint32_t rights,
    uint32_t *object_id, int *out_fd)
{
	gdi_ioc_export_t ent;

	if (object_id == NULL || out_fd == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gie_size = sizeof (ent);
	ent.gie_version = GDI_EXPORT_VERSION;
	ent.gie_type = GDI_EXPORT_TYPE_FENCE;
	ent.gie_rights = rights;
	ent.gie_handle = handle;
	if (ioctl(fd, GDI_IOC_EXPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gie_object_id;
	*out_fd = ent.gie_fd;
	return (0);
}

int
gfx_sync_import(int fd, uint32_t rights, int in_fd, uint32_t *object_id,
    uint32_t *out_rights, uint32_t *out_handle)
{
	gdi_ioc_import_t ent;

	if (object_id == NULL || out_rights == NULL || out_handle == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gii_size = sizeof (ent);
	ent.gii_version = GDI_EXPORT_VERSION;
	ent.gii_type = GDI_EXPORT_TYPE_FENCE;
	ent.gii_rights = rights;
	ent.gii_fd = in_fd;
	if (ioctl(fd, GDI_IOC_IMPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gii_object_id;
	*out_rights = ent.gii_rights;
	*out_handle = ent.gii_handle;
	return (0);
}

int
gfx_vm_create(int fd, uint64_t va_size, gdi_ioc_vm_create_t *out)
{
	gdi_ioc_vm_create_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gvc_size = sizeof (ent);
	ent.gvc_version = GDI_VM_VERSION;
	ent.gvc_va_size = va_size;
	if (ioctl(fd, GDI_IOC_VM_CREATE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_vm_bind(int fd, uint32_t vm_handle, uint32_t bo_handle, uint64_t va,
    uint64_t length, uint32_t prot, uint32_t flags, uint32_t *mapping_id)
{
	gdi_ioc_vm_bind_t ent;

	if (mapping_id == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gvb_size = sizeof (ent);
	ent.gvb_version = GDI_VM_VERSION;
	ent.gvb_vm_handle = vm_handle;
	ent.gvb_bo_handle = bo_handle;
	ent.gvb_prot = prot;
	ent.gvb_flags = flags;
	ent.gvb_va = va;
	ent.gvb_length = length;
	if (ioctl(fd, GDI_IOC_VM_BIND, &ent) != 0)
		return (-1);
	*mapping_id = ent.gvb_mapping_id;
	return (0);
}

int
gfx_vm_unbind(int fd, uint32_t vm_handle, uint64_t va, uint64_t length)
{
	gdi_ioc_vm_unbind_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gvu_size = sizeof (ent);
	ent.gvu_version = GDI_VM_VERSION;
	ent.gvu_vm_handle = vm_handle;
	ent.gvu_va = va;
	ent.gvu_length = length;
	return (ioctl(fd, GDI_IOC_VM_UNBIND, &ent));
}

int
gfx_vm_query(int fd, uint32_t handle, gdi_ioc_vm_query_t *out)
{
	gdi_ioc_vm_query_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gvq_size = sizeof (ent);
	ent.gvq_version = GDI_VM_VERSION;
	ent.gvq_handle = handle;
	if (ioctl(fd, GDI_IOC_VM_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_vm_destroy(int fd, uint32_t handle)
{
	gdi_ioc_vm_destroy_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gvd_size = sizeof (ent);
	ent.gvd_version = GDI_VM_VERSION;
	ent.gvd_handle = handle;
	return (ioctl(fd, GDI_IOC_VM_DESTROY, &ent));
}

int
gfx_job_submit(int fd, gdi_ioc_job_submit_t *ent)
{
	if (ent == NULL) {
		errno = EINVAL;
		return (-1);
	}
	ent->gjs_size = sizeof (*ent);
	ent->gjs_version = GDI_JOB_VERSION;
	return (ioctl(fd, GDI_IOC_JOB_SUBMIT, ent));
}

int
gfx_job_submit_command(int fd, const gfx_command_desc_t *cmd,
    gdi_ioc_job_submit_t *ent)
{
	if (cmd == NULL || ent == NULL) {
		errno = EINVAL;
		return (-1);
	}
	ent->gjs_flags |= GDI_JOB_FLAG_COMMAND;
	ent->gjs_cmd_bo_handle = cmd->gcd_bo_handle;
	ent->gjs_cmd_flags = cmd->gcd_flags;
	ent->gjs_cmd_va = cmd->gcd_va;
	ent->gjs_cmd_length = cmd->gcd_length;
	ent->gjs_cmd_reserved = 0;
	return (gfx_job_submit(fd, ent));
}

int
gfx_job_query(int fd, uint32_t handle, gdi_ioc_job_query_t *out)
{
	gdi_ioc_job_query_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gjq_size = sizeof (ent);
	ent.gjq_version = GDI_JOB_VERSION;
	ent.gjq_handle = handle;
	if (ioctl(fd, GDI_IOC_JOB_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_job_destroy(int fd, uint32_t handle)
{
	gdi_ioc_job_destroy_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gjd_size = sizeof (ent);
	ent.gjd_version = GDI_JOB_VERSION;
	ent.gjd_handle = handle;
	return (ioctl(fd, GDI_IOC_JOB_DESTROY, &ent));
}

int
gfx_job_cancel(int fd, uint32_t handle)
{
	gdi_ioc_job_cancel_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gjc_size = sizeof (ent);
	ent.gjc_version = GDI_JOB_VERSION;
	ent.gjc_handle = handle;
	return (ioctl(fd, GDI_IOC_JOB_CANCEL, &ent));
}

int
gfx_accel_reset(int fd, uint32_t flags)
{
	gdi_ioc_accel_reset_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gar_size = sizeof (ent);
	ent.gar_version = GDI_RESET_VERSION;
	ent.gar_flags = flags;
	return (ioctl(fd, GDI_IOC_ACCEL_RESET, &ent));
}

int
gfx_engine_query(int fd, gdi_ioc_engine_query_t *out)
{
	gdi_ioc_engine_query_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.geq_size = sizeof (ent);
	ent.geq_version = GDI_QUEUE_VERSION;
	if (ioctl(fd, GDI_IOC_ENGINE_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_queue_create(int fd, uint32_t engine, uint32_t priority, uint32_t depth,
    gdi_ioc_queue_create_t *out)
{
	gdi_ioc_queue_create_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gqc_size = sizeof (ent);
	ent.gqc_version = GDI_QUEUE_VERSION;
	ent.gqc_engine = engine;
	ent.gqc_priority = priority;
	ent.gqc_depth = depth;
	if (ioctl(fd, GDI_IOC_QUEUE_CREATE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_queue_query(int fd, uint32_t handle, gdi_ioc_queue_query_t *out)
{
	gdi_ioc_queue_query_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gqq_size = sizeof (ent);
	ent.gqq_version = GDI_QUEUE_VERSION;
	ent.gqq_handle = handle;
	if (ioctl(fd, GDI_IOC_QUEUE_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_queue_destroy(int fd, uint32_t handle)
{
	gdi_ioc_queue_destroy_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gqd_size = sizeof (ent);
	ent.gqd_version = GDI_QUEUE_VERSION;
	ent.gqd_handle = handle;
	return (ioctl(fd, GDI_IOC_QUEUE_DESTROY, &ent));
}

int
gfx_display_topology(int fd, gdi_ioc_display_topology_t *out)
{
	gdi_ioc_display_topology_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdt_size = sizeof (ent);
	ent.gdt_version = GDI_DISPLAY_VERSION;
	if (ioctl(fd, GDI_IOC_DISPLAY_TOPOLOGY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_modes(int fd, uint32_t connector_id,
    gdi_ioc_display_modes_t *out)
{
	gdi_ioc_display_modes_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdm_size = sizeof (ent);
	ent.gdm_version = GDI_DISPLAY_MODES_VERSION;
	ent.gdm_connector_id = connector_id;
	if (ioctl(fd, GDI_IOC_DISPLAY_MODES, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_commit(int fd, gdi_ioc_display_commit_t *ent)
{
	if (ent == NULL) {
		errno = EINVAL;
		return (-1);
	}
	ent->gdc_size = sizeof (*ent);
	ent->gdc_version = GDI_DISPLAY_COMMIT_VERSION;
	return (ioctl(fd, GDI_IOC_DISPLAY_COMMIT, ent));
}

int
gfx_display_commit_query(int fd, uint32_t handle,
    gdi_ioc_display_commit_query_t *out)
{
	gdi_ioc_display_commit_query_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdcq_size = sizeof (ent);
	ent.gdcq_version = GDI_DISPLAY_COMMIT_VERSION;
	ent.gdcq_handle = handle;
	if (ioctl(fd, GDI_IOC_DISPLAY_COMMIT_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_audio(int fd, uint32_t connector_id,
    gdi_ioc_display_audio_t *out)
{
	gdi_ioc_display_audio_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gda_size = sizeof (ent);
	ent.gda_version = GDI_DISPLAY_AUDIO_VERSION;
	ent.gda_connector_id = connector_id;
	if (ioctl(fd, GDI_IOC_DISPLAY_AUDIO, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_stats(int fd, gdi_ioc_display_stats_t *out)
{
	gdi_ioc_display_stats_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdst_size = sizeof (ent);
	ent.gdst_version = GDI_DISPLAY_STATS_VERSION;
	if (ioctl(fd, GDI_IOC_DISPLAY_STATS, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_owner_acquire(int fd, uint32_t flags,
    gdi_ioc_display_owner_t *out)
{
	gdi_ioc_display_owner_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdo_size = sizeof (ent);
	ent.gdo_version = GDI_DISPLAY_OWNER_VERSION;
	ent.gdo_flags = flags;
	if (ioctl(fd, GDI_IOC_DISPLAY_OWNER_ACQUIRE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_owner_release(int fd, gdi_ioc_display_owner_t *out)
{
	gdi_ioc_display_owner_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdo_size = sizeof (ent);
	ent.gdo_version = GDI_DISPLAY_OWNER_VERSION;
	if (ioctl(fd, GDI_IOC_DISPLAY_OWNER_RELEASE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_owner_query(int fd, gdi_ioc_display_owner_t *out)
{
	gdi_ioc_display_owner_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdo_size = sizeof (ent);
	ent.gdo_version = GDI_DISPLAY_OWNER_VERSION;
	if (ioctl(fd, GDI_IOC_DISPLAY_OWNER_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_commit_destroy(int fd, uint32_t handle)
{
	gdi_ioc_display_commit_destroy_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gcd_size = sizeof (ent);
	ent.gcd_version = GDI_DISPLAY_COMMIT_VERSION;
	ent.gcd_handle = handle;
	return (ioctl(fd, GDI_IOC_DISPLAY_COMMIT_DESTROY, &ent));
}

int
gfx_display_set_power(int fd, uint32_t on)
{
	gdi_ioc_display_power_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gdw_size = sizeof (ent);
	ent.gdw_version = GDI_DISPLAY_VERSION;
	ent.gdw_on = on;
	return (ioctl(fd, GDI_IOC_DISPLAY_SET_POWER, &ent));
}

int
gfx_display_reset(int fd, uint32_t flags)
{
	gdi_ioc_display_reset_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gdr_size = sizeof (ent);
	ent.gdr_version = GDI_DISPLAY_RESET_VERSION;
	ent.gdr_flags = flags;
	return (ioctl(fd, GDI_IOC_DISPLAY_RESET, &ent));
}

int
gfx_display_disable(int fd)
{
	gdi_ioc_display_disable_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gdd_size = sizeof (ent);
	ent.gdd_version = GDI_DISPLAY_VERSION;
	return (ioctl(fd, GDI_IOC_DISPLAY_DISABLE, &ent));
}

int
gfx_display_event_read(int fd, gdi_ioc_display_event_read_t *out)
{
	gdi_ioc_display_event_read_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.ger_size = sizeof (ent);
	ent.ger_version = GDI_DISPLAY_EVENT_VERSION;
	ent.ger_count = GDI_DISPLAY_EVENT_READ_MAX;
	if (ioctl(fd, GDI_IOC_DISPLAY_EVENT_READ, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_owner_acquire_lease(int fd, uint32_t flags, uint32_t lease_handle,
    gdi_ioc_display_owner_t *out)
{
	gdi_ioc_display_owner_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdo_size = sizeof (ent);
	ent.gdo_version = GDI_DISPLAY_OWNER_VERSION;
	ent.gdo_flags = flags;
	ent.gdo_lease_handle = lease_handle;
	if (ioctl(fd, GDI_IOC_DISPLAY_OWNER_ACQUIRE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_lease_create(int fd, uint32_t flags,
    gdi_ioc_display_lease_t *out)
{
	gdi_ioc_display_lease_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdl_size = sizeof (ent);
	ent.gdl_version = GDI_DISPLAY_LEASE_VERSION;
	ent.gdl_flags = flags;
	if (ioctl(fd, GDI_IOC_DISPLAY_LEASE_CREATE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_lease_query(int fd, uint32_t handle,
    gdi_ioc_display_lease_t *out)
{
	gdi_ioc_display_lease_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdl_size = sizeof (ent);
	ent.gdl_version = GDI_DISPLAY_LEASE_VERSION;
	ent.gdl_handle = handle;
	if (ioctl(fd, GDI_IOC_DISPLAY_LEASE_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_lease_revoke(int fd, uint32_t handle,
    gdi_ioc_display_lease_t *out)
{
	gdi_ioc_display_lease_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdl_size = sizeof (ent);
	ent.gdl_version = GDI_DISPLAY_LEASE_VERSION;
	ent.gdl_handle = handle;
	if (ioctl(fd, GDI_IOC_DISPLAY_LEASE_REVOKE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_display_lease_destroy(int fd, uint32_t handle)
{
	gdi_ioc_display_lease_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gdl_size = sizeof (ent);
	ent.gdl_version = GDI_DISPLAY_LEASE_VERSION;
	ent.gdl_handle = handle;
	return (ioctl(fd, GDI_IOC_DISPLAY_LEASE_DESTROY, &ent));
}

int
gfx_display_lease_export(int fd, uint32_t handle, uint32_t rights,
    uint32_t *object_id, int *out_fd)
{
	gdi_ioc_export_t ent;

	if (object_id == NULL || out_fd == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gie_size = sizeof (ent);
	ent.gie_version = GDI_EXPORT_VERSION;
	ent.gie_type = GDI_EXPORT_TYPE_LEASE;
	ent.gie_rights = rights;
	ent.gie_handle = handle;
	if (ioctl(fd, GDI_IOC_EXPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gie_object_id;
	*out_fd = ent.gie_fd;
	return (0);
}

int
gfx_display_lease_import(int fd, uint32_t rights, int in_fd,
    uint32_t *object_id, uint32_t *out_rights, uint32_t *out_handle)
{
	gdi_ioc_import_t ent;

	if (object_id == NULL || out_rights == NULL || out_handle == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gii_size = sizeof (ent);
	ent.gii_version = GDI_EXPORT_VERSION;
	ent.gii_type = GDI_EXPORT_TYPE_LEASE;
	ent.gii_rights = rights;
	ent.gii_fd = in_fd;
	if (ioctl(fd, GDI_IOC_IMPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gii_object_id;
	*out_rights = ent.gii_rights;
	*out_handle = ent.gii_handle;
	return (0);
}

int
gfx_accel_delegation_create(int fd, uint32_t caps,
    gdi_ioc_delegation_t *out)
{
	gdi_ioc_delegation_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdlg_size = sizeof (ent);
	ent.gdlg_version = GDI_DELEGATION_VERSION;
	ent.gdlg_caps = caps;
	if (ioctl(fd, GDI_IOC_ACCEL_DELEGATE_CREATE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_accel_delegation_query(int fd, uint32_t handle,
    gdi_ioc_delegation_t *out)
{
	gdi_ioc_delegation_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdlg_size = sizeof (ent);
	ent.gdlg_version = GDI_DELEGATION_VERSION;
	ent.gdlg_handle = handle;
	if (ioctl(fd, GDI_IOC_ACCEL_DELEGATE_QUERY, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_accel_delegation_revoke(int fd, uint32_t handle,
    gdi_ioc_delegation_t *out)
{
	gdi_ioc_delegation_t ent;

	if (out == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gdlg_size = sizeof (ent);
	ent.gdlg_version = GDI_DELEGATION_VERSION;
	ent.gdlg_handle = handle;
	if (ioctl(fd, GDI_IOC_ACCEL_DELEGATE_REVOKE, &ent) != 0)
		return (-1);
	*out = ent;
	return (0);
}

int
gfx_accel_delegation_destroy(int fd, uint32_t handle)
{
	gdi_ioc_delegation_t ent;

	(void) memset(&ent, 0, sizeof (ent));
	ent.gdlg_size = sizeof (ent);
	ent.gdlg_version = GDI_DELEGATION_VERSION;
	ent.gdlg_handle = handle;
	return (ioctl(fd, GDI_IOC_ACCEL_DELEGATE_DESTROY, &ent));
}

int
gfx_accel_delegation_export(int fd, uint32_t handle, uint32_t rights,
    uint32_t *object_id, int *out_fd)
{
	gdi_ioc_export_t ent;

	if (object_id == NULL || out_fd == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gie_size = sizeof (ent);
	ent.gie_version = GDI_EXPORT_VERSION;
	ent.gie_type = GDI_EXPORT_TYPE_DELEGATION;
	ent.gie_rights = rights;
	ent.gie_handle = handle;
	if (ioctl(fd, GDI_IOC_EXPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gie_object_id;
	*out_fd = ent.gie_fd;
	return (0);
}

int
gfx_accel_delegation_import(int fd, uint32_t rights, int in_fd,
    uint32_t *object_id, uint32_t *out_rights, uint32_t *out_handle)
{
	gdi_ioc_import_t ent;

	if (object_id == NULL || out_rights == NULL || out_handle == NULL) {
		errno = EINVAL;
		return (-1);
	}
	(void) memset(&ent, 0, sizeof (ent));
	ent.gii_size = sizeof (ent);
	ent.gii_version = GDI_EXPORT_VERSION;
	ent.gii_type = GDI_EXPORT_TYPE_DELEGATION;
	ent.gii_rights = rights;
	ent.gii_fd = in_fd;
	if (ioctl(fd, GDI_IOC_IMPORT, &ent) != 0)
		return (-1);
	*object_id = ent.gii_object_id;
	*out_rights = ent.gii_rights;
	*out_handle = ent.gii_handle;
	return (0);
}
