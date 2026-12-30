/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

#include <sys/types.h>
#include <sys/errno.h>
#include <sys/stat.h>
#include <sys/open.h>
#include <sys/file.h>
#include <sys/cred.h>
#include <sys/modctl.h>
#include <sys/conf.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/systm.h>
#include <sys/cmn_err.h>
#include <sys/kmem.h>
#include <sys/list.h>
#include <sys/mkdev.h>
#include <sys/stddef.h>
#include <sys/gfx/gfx.h>
#include <sys/gfx/gfx_provider.h>
#include <sys/gfx/gfx_display_provider.h>
#include <sys/gfx/gfx_accel_provider.h>
#include <sys/gfx/gfx_memory_provider.h>
#include <sys/gfx/gfx_export.h>
#include <sys/vnode.h>
#include <sys/vfs_opreg.h>
#include <sys/fcntl.h>

/*
 * Node minor layout:
 *
 *   bits 0..6   role instance (displayN or renderN)
 *   bit  7      role (0 = display, 1 = accelerator)
 *   bits 8..    per-open clone identifier, encoded into *devp by open(9E)
 *
 * The clone identifier gives each open file description its own identity.
 * dup(2), fork(2) and descriptor passing retain the same file description
 * and therefore the same identity; independent opens receive distinct
 * identifiers.
 */
#define	GFX_MINOR_NODE_BITS	8
#define	GFX_MINOR_NODE_MASK	((1U << GFX_MINOR_NODE_BITS) - 1U)
#define	GFX_MINOR_ACCEL_BIT	(1U << (GFX_MINOR_NODE_BITS - 1U))
#define	GFX_MINOR_INSTANCE_MASK	(GFX_MINOR_ACCEL_BIT - 1U)
#define	GFX_MAX_INSTANCES	(GFX_MINOR_INSTANCE_MASK + 1U)
#define	GFX_CLONE_SHIFT		GFX_MINOR_NODE_BITS
#define	GFX_CLONE_ID_MAX	\
	((uint32_t)((1ULL << (NBITSMINOR - GFX_CLONE_SHIFT)) - 1ULL))
#define	GFX_INSTANCE_NONE	((uint32_t)-1)

#define	GFX_NODE_NAME_MAX	16

typedef struct gfx_provider_inst {
	list_node_t gpi_link;
	const void *gpi_desc;
	gfx_provider_role_t gpi_role;
	char gpi_name[GFX_PROVIDER_NAME_MAX];
	char gpi_node_name[GFX_NODE_NAME_MAX];
	uint32_t gpi_capabilities;
	uint32_t gpi_instance;
	minor_t gpi_minor;
	uint32_t gpi_open_count;
	uint32_t gpi_export_count;
	boolean_t gpi_published;
	boolean_t gpi_withdrawn;
} gfx_provider_inst_t;

typedef struct gfx_open {
	list_node_t go_link;
	gfx_provider_inst_t *go_provider;
	minor_t go_node_minor;
	uint32_t go_clone_id;
	int go_flags;
} gfx_open_t;

typedef struct gfx_export_obj {
	list_node_t geo_link;
	vnode_t *geo_vnode;
	gfx_provider_inst_t *geo_provider;
	uint32_t geo_type;
	uint32_t geo_rights;
	uint32_t geo_id;
	uint32_t geo_refcount;
	boolean_t geo_withdrawn;
} gfx_export_obj_t;

typedef struct gfx_memory_domain_entry {
	list_node_t gmde_link;
	const gfx_memory_domain_t *gmde_desc;
	char gmde_name[GFX_MEMORY_DOMAIN_NAME_MAX];
	uint32_t gmde_owner;
	uint32_t gmde_capabilities;
} gfx_memory_domain_entry_t;

static dev_info_t *gfx_dip;
static kmutex_t gfx_lock;
static list_t gfx_display_providers;
static list_t gfx_accel_providers;
static list_t gfx_memory_domains;
static list_t gfx_export_objects;
static list_t gfx_opens;
static uint32_t gfx_next_clone_id = 1;
static uint32_t gfx_next_export_id = 1;
static uint32_t gfx_open_count;
static vnodeops_t *gfx_export_vnodeops;

static int gfx_open(dev_t *, int, int, cred_t *);
static int gfx_close(dev_t, int, int, cred_t *);
static int gfx_ioctl(dev_t, int, intptr_t, int, cred_t *, int *);
static int gfx_attach(dev_info_t *, ddi_attach_cmd_t);
static int gfx_detach(dev_info_t *, ddi_detach_cmd_t);
static int gfx_getinfo(dev_info_t *, ddi_info_cmd_t, void *, void **);
static int gfx_provider_register_common(gfx_provider_role_t, const void *,
    uint32_t, uint32_t, uint32_t, uint32_t, const char *, uint32_t);
static int gfx_provider_unregister_common(gfx_provider_role_t, const void *);
static int gfx_export_vop_open(vnode_t **, int, cred_t *, caller_context_t *);
static int gfx_export_vop_close(vnode_t *, int, int, offset_t, cred_t *,
    caller_context_t *);
static int gfx_export_vop_inactive(vnode_t *, cred_t *, caller_context_t *);

static const fs_operation_def_t gfx_export_vnodeops_table[] = {
	{ VOPNAME_OPEN, (fs_generic_func_p)gfx_export_vop_open },
	{ VOPNAME_CLOSE, (fs_generic_func_p)gfx_export_vop_close },
	{ VOPNAME_INACTIVE, (fs_generic_func_p)gfx_export_vop_inactive },
	{ NULL, NULL }
};

static struct cb_ops gfx_cb_ops = {
	gfx_open, gfx_close, nodev, nodev, nodev, nodev, nodev, gfx_ioctl,
	nodev, nodev, nodev, nochpoll, ddi_prop_op, NULL, D_NEW | D_MP,
	CB_REV, nodev, nodev
};

static struct dev_ops gfx_ops = {
	DEVO_REV, 0, gfx_getinfo, nulldev, nulldev, gfx_attach, gfx_detach,
	nodev, &gfx_cb_ops, NULL, NULL, ddi_quiesce_not_needed
};

static struct modldrv modldrv = {
	&mod_driverops, "experimental gfx core", &gfx_ops
};

static struct modlinkage modlinkage = {
	MODREV_1, { &modldrv, NULL }
};

int
_init(void)
{
	int error;

	mutex_init(&gfx_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&gfx_display_providers, sizeof (gfx_provider_inst_t),
	    offsetof(gfx_provider_inst_t, gpi_link));
	list_create(&gfx_accel_providers, sizeof (gfx_provider_inst_t),
	    offsetof(gfx_provider_inst_t, gpi_link));
	list_create(&gfx_memory_domains, sizeof (gfx_memory_domain_entry_t),
	    offsetof(gfx_memory_domain_entry_t, gmde_link));
	list_create(&gfx_export_objects, sizeof (gfx_export_obj_t),
	    offsetof(gfx_export_obj_t, geo_link));
	list_create(&gfx_opens, sizeof (gfx_open_t),
	    offsetof(gfx_open_t, go_link));

	error = vn_make_ops("gfx_export", gfx_export_vnodeops_table,
	    &gfx_export_vnodeops);
	if (error != 0) {
		list_destroy(&gfx_opens);
		list_destroy(&gfx_export_objects);
		list_destroy(&gfx_memory_domains);
		list_destroy(&gfx_accel_providers);
		list_destroy(&gfx_display_providers);
		mutex_destroy(&gfx_lock);
		return (error);
	}

	error = mod_install(&modlinkage);
	if (error != 0) {
		vn_freevnodeops(gfx_export_vnodeops);
		list_destroy(&gfx_opens);
		list_destroy(&gfx_export_objects);
		list_destroy(&gfx_memory_domains);
		list_destroy(&gfx_accel_providers);
		list_destroy(&gfx_display_providers);
		mutex_destroy(&gfx_lock);
	}
	return (error);
}

int
_fini(void)
{
	int error;

	mutex_enter(&gfx_lock);
	if (!list_is_empty(&gfx_opens) ||
	    !list_is_empty(&gfx_export_objects) ||
	    !list_is_empty(&gfx_memory_domains) ||
	    !list_is_empty(&gfx_display_providers) ||
	    !list_is_empty(&gfx_accel_providers)) {
		mutex_exit(&gfx_lock);
		return (EBUSY);
	}
	mutex_exit(&gfx_lock);

	error = mod_remove(&modlinkage);
	if (error == 0) {
		vn_freevnodeops(gfx_export_vnodeops);
		list_destroy(&gfx_opens);
		list_destroy(&gfx_export_objects);
		list_destroy(&gfx_memory_domains);
		list_destroy(&gfx_accel_providers);
		list_destroy(&gfx_display_providers);
		mutex_destroy(&gfx_lock);
	}
	return (error);
}

int
_info(struct modinfo *modinfop)
{
	return (mod_info(&modlinkage, modinfop));
}

static list_t *
gfx_role_list(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return (&gfx_display_providers);
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return (&gfx_accel_providers);
	return (NULL);
}

static uint32_t
gfx_role_capability(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return (GFX_CAP_DISPLAY);
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return (GFX_CAP_RENDER);
	return (0);
}

static uint32_t
gfx_role_node_type(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return (GFX_NODE_DISPLAY);
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return (GFX_NODE_RENDER);
	return (GFX_NODE_NONE);
}

static uint32_t
gfx_role_memory_owner(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return (GFX_MEMORY_OWNER_DISPLAY);
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return (GFX_MEMORY_OWNER_ACCEL);
	return (GFX_MEMORY_OWNER_CORE);
}

static const char *
gfx_role_node_prefix(gfx_provider_role_t role)
{
	if (role == GFX_PROVIDER_ROLE_DISPLAY)
		return ("display");
	if (role == GFX_PROVIDER_ROLE_ACCEL)
		return ("render");
	return ("unknown");
}

static minor_t
gfx_role_minor(gfx_provider_role_t role, uint32_t instance)
{
	minor_t minor = (minor_t)(instance & GFX_MINOR_INSTANCE_MASK);

	if (role == GFX_PROVIDER_ROLE_ACCEL)
		minor |= (minor_t)GFX_MINOR_ACCEL_BIT;
	return (minor);
}

static gfx_provider_role_t
gfx_minor_role(minor_t node_minor)
{
	if ((node_minor & GFX_MINOR_ACCEL_BIT) != 0)
		return (GFX_PROVIDER_ROLE_ACCEL);
	return (GFX_PROVIDER_ROLE_DISPLAY);
}

static gfx_provider_inst_t *
gfx_find_provider_by_minor_locked(minor_t node_minor)
{
	gfx_provider_role_t role = gfx_minor_role(node_minor);
	list_t *list = gfx_role_list(role);
	gfx_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (p->gpi_minor == node_minor && !p->gpi_withdrawn)
			return (p);
	}
	return (NULL);
}

static gfx_provider_inst_t *
gfx_find_provider_by_desc_locked(gfx_provider_role_t role, const void *desc)
{
	list_t *list = gfx_role_list(role);
	gfx_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (p->gpi_desc == desc)
			return (p);
	}
	return (NULL);
}

static gfx_provider_inst_t *
gfx_find_provider_by_name_locked(gfx_provider_role_t role, const char *name)
{
	list_t *list = gfx_role_list(role);
	gfx_provider_inst_t *p;

	if (list == NULL)
		return (NULL);
	for (p = list_head(list); p != NULL; p = list_next(list, p)) {
		if (strcmp(p->gpi_name, name) == 0)
			return (p);
	}
	return (NULL);
}

static uint32_t
gfx_alloc_instance_locked(gfx_provider_role_t role)
{
	uint32_t instance;

	for (instance = 0; instance < GFX_MAX_INSTANCES; instance++) {
		if (gfx_find_provider_by_minor_locked(
		    gfx_role_minor(role, instance)) == NULL)
			return (instance);
	}
	return (GFX_INSTANCE_NONE);
}

static int
gfx_provider_validate(gfx_provider_role_t role, const void *desc,
    uint32_t size, uint32_t version, uint32_t expected_size,
    uint32_t expected_version, const char *name, uint32_t capabilities)
{
	uint32_t role_cap = gfx_role_capability(role);

	if (role_cap == 0 || desc == NULL || size != expected_size ||
	    version != expected_version || name == NULL || name[0] == '\0' ||
	    strnlen(name, GFX_PROVIDER_NAME_MAX) >= GFX_PROVIDER_NAME_MAX)
		return (EINVAL);
	if ((capabilities & role_cap) == 0 ||
	    (capabilities & ~role_cap) != 0)
		return (EINVAL);
	return (0);
}

static int
gfx_provider_register_common(gfx_provider_role_t role, const void *desc,
    uint32_t size, uint32_t version, uint32_t expected_size,
    uint32_t expected_version, const char *name, uint32_t capabilities)
{
	gfx_provider_inst_t *p;
	list_t *list;
	dev_info_t *dip;
	uint32_t instance;
	minor_t minor;
	char node_name[GFX_NODE_NAME_MAX];
	int error;

	error = gfx_provider_validate(role, desc, size, version,
	    expected_size, expected_version, name, capabilities);
	if (error != 0)
		return (error);

	p = kmem_zalloc(sizeof (*p), KM_SLEEP);
	if (p == NULL)
		return (ENOMEM);
	list_link_init(&p->gpi_link);

	mutex_enter(&gfx_lock);
	if (gfx_dip == NULL) {
		error = EBUSY;
		goto fail;
	}
	list = gfx_role_list(role);
	if (gfx_find_provider_by_desc_locked(role, desc) != NULL ||
	    gfx_find_provider_by_name_locked(role, name) != NULL) {
		error = EEXIST;
		goto fail;
	}
	instance = gfx_alloc_instance_locked(role);
	if (instance == GFX_INSTANCE_NONE) {
		error = ENOSPC;
		goto fail;
	}
	minor = gfx_role_minor(role, instance);
	(void) snprintf(node_name, sizeof (node_name), "%s%u",
	    gfx_role_node_prefix(role), instance);
	p->gpi_desc = desc;
	p->gpi_role = role;
	p->gpi_capabilities = capabilities;
	p->gpi_instance = instance;
	p->gpi_minor = minor;
	p->gpi_open_count = 0;
	p->gpi_export_count = 0;
	p->gpi_published = B_FALSE;
	p->gpi_withdrawn = B_FALSE;
	(void) strlcpy(p->gpi_name, name, sizeof (p->gpi_name));
	(void) strlcpy(p->gpi_node_name, node_name,
	    sizeof (p->gpi_node_name));
	list_insert_tail(list, p);
	dip = gfx_dip;
	mutex_exit(&gfx_lock);

	if (ddi_create_minor_node(dip, node_name, S_IFCHR, minor,
	    DDI_PSEUDO, 0) != DDI_SUCCESS) {
		mutex_enter(&gfx_lock);
		list_remove(list, p);
		mutex_exit(&gfx_lock);
		kmem_free(p, sizeof (*p));
		return (ENXIO);
	}

	mutex_enter(&gfx_lock);
	p->gpi_published = B_TRUE;
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(p, sizeof (*p));
	return (error);
}

static int
gfx_provider_unregister_common(gfx_provider_role_t role, const void *desc)
{
	gfx_provider_inst_t *p;
	list_t *list = gfx_role_list(role);
	dev_info_t *dip;
	int error = 0;

	if (list == NULL || desc == NULL)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	p = gfx_find_provider_by_desc_locked(role, desc);
	if (p == NULL) {
		error = EINVAL;
	} else if (!p->gpi_published || p->gpi_open_count != 0 ||
	    p->gpi_export_count != 0) {
		error = EBUSY;
	} else {
		p->gpi_withdrawn = B_TRUE;
		dip = gfx_dip;
		mutex_exit(&gfx_lock);
		ddi_remove_minor_node(dip, p->gpi_node_name);
		mutex_enter(&gfx_lock);
		list_remove(list, p);
		mutex_exit(&gfx_lock);
		kmem_free(p, sizeof (*p));
		return (0);
	}
	mutex_exit(&gfx_lock);
	return (error);
}

int
gfx_display_provider_register(const gfx_display_provider_t *provider)
{
	if (provider == NULL)
		return (EINVAL);
	return (gfx_provider_register_common(GFX_PROVIDER_ROLE_DISPLAY,
	    provider, provider->gdp_size, provider->gdp_version,
	    sizeof (gfx_display_provider_t), GFX_DISPLAY_PROVIDER_VERSION,
	    provider->gdp_name, provider->gdp_capabilities));
}

int
gfx_display_provider_unregister(const gfx_display_provider_t *provider)
{
	return (gfx_provider_unregister_common(GFX_PROVIDER_ROLE_DISPLAY,
	    provider));
}

int
gfx_accel_provider_register(const gfx_accel_provider_t *provider)
{
	if (provider == NULL)
		return (EINVAL);
	return (gfx_provider_register_common(GFX_PROVIDER_ROLE_ACCEL,
	    provider, provider->gac_size, provider->gac_version,
	    sizeof (gfx_accel_provider_t), GFX_ACCEL_PROVIDER_VERSION,
	    provider->gac_name, provider->gac_capabilities));
}

int
gfx_accel_provider_unregister(const gfx_accel_provider_t *provider)
{
	return (gfx_provider_unregister_common(GFX_PROVIDER_ROLE_ACCEL,
	    provider));
}

static int
gfx_memory_domain_validate(const gfx_memory_domain_t *domain)
{
	if (domain == NULL || domain->gmd_size != sizeof (*domain) ||
	    domain->gmd_version != GFX_MEMORY_DOMAIN_VERSION ||
	    domain->gmd_name == NULL || domain->gmd_name[0] == '\0' ||
	    strnlen(domain->gmd_name, GFX_MEMORY_DOMAIN_NAME_MAX) >=
	    GFX_MEMORY_DOMAIN_NAME_MAX)
		return (EINVAL);
	if (domain->gmd_owner != GFX_MEMORY_OWNER_CORE &&
	    domain->gmd_owner != GFX_MEMORY_OWNER_DISPLAY &&
	    domain->gmd_owner != GFX_MEMORY_OWNER_ACCEL)
		return (EINVAL);
	if (domain->gmd_capabilities == 0 ||
	    (domain->gmd_capabilities & ~GFX_MEMORY_CAP_ALL) != 0)
		return (EINVAL);
	return (0);
}

static gfx_memory_domain_entry_t *
gfx_find_memory_domain_locked(const gfx_memory_domain_t *domain)
{
	gfx_memory_domain_entry_t *mde;

	for (mde = list_head(&gfx_memory_domains); mde != NULL;
	    mde = list_next(&gfx_memory_domains, mde)) {
		if (mde->gmde_desc == domain)
			return (mde);
	}
	return (NULL);
}

static gfx_memory_domain_entry_t *
gfx_find_memory_domain_by_name_locked(const char *name)
{
	gfx_memory_domain_entry_t *mde;

	for (mde = list_head(&gfx_memory_domains); mde != NULL;
	    mde = list_next(&gfx_memory_domains, mde)) {
		if (strcmp(mde->gmde_name, name) == 0)
			return (mde);
	}
	return (NULL);
}

int
gfx_memory_domain_register(const gfx_memory_domain_t *domain)
{
	gfx_memory_domain_entry_t *mde;
	int error;

	error = gfx_memory_domain_validate(domain);
	if (error != 0)
		return (error);

	mde = kmem_zalloc(sizeof (*mde), KM_SLEEP);
	if (mde == NULL)
		return (ENOMEM);
	list_link_init(&mde->gmde_link);

	mutex_enter(&gfx_lock);
	if (gfx_dip == NULL) {
		error = EBUSY;
		goto fail;
	}
	if (gfx_find_memory_domain_locked(domain) != NULL ||
	    gfx_find_memory_domain_by_name_locked(domain->gmd_name) != NULL) {
		error = EEXIST;
		goto fail;
	}
	mde->gmde_desc = domain;
	mde->gmde_owner = domain->gmd_owner;
	mde->gmde_capabilities = domain->gmd_capabilities;
	(void) strlcpy(mde->gmde_name, domain->gmd_name,
	    sizeof (mde->gmde_name));
	list_insert_tail(&gfx_memory_domains, mde);
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(mde, sizeof (*mde));
	return (error);
}

int
gfx_memory_domain_unregister(const gfx_memory_domain_t *domain)
{
	gfx_memory_domain_entry_t *mde;
	int error = 0;

	if (domain == NULL)
		return (EINVAL);

	mutex_enter(&gfx_lock);
	mde = gfx_find_memory_domain_locked(domain);
	if (mde == NULL) {
		error = EINVAL;
	} else {
		list_remove(&gfx_memory_domains, mde);
		mutex_exit(&gfx_lock);
		kmem_free(mde, sizeof (*mde));
		return (0);
	}
	mutex_exit(&gfx_lock);
	return (error);
}

static uint32_t
gfx_memory_domain_count_locked(uint32_t owner)
{
	gfx_memory_domain_entry_t *mde;
	uint32_t count = 0;

	for (mde = list_head(&gfx_memory_domains); mde != NULL;
	    mde = list_next(&gfx_memory_domains, mde)) {
		if (mde->gmde_owner == owner)
			count++;
	}
	return (count);
}

static boolean_t
gfx_export_type_rights_valid(uint32_t type, uint32_t rights)
{
	switch (type) {
	case GFX_EXPORT_TYPE_BO:
		return (rights != 0 &&
		    (rights & ~GFX_EXPORT_BO_RIGHTS) == 0);
	case GFX_EXPORT_TYPE_FENCE:
		return (rights != 0 &&
		    (rights & ~GFX_EXPORT_FENCE_RIGHTS) == 0);
	case GFX_EXPORT_TYPE_LEASE:
		return (rights != 0 &&
		    (rights & ~GFX_EXPORT_LEASE_RIGHTS) == 0);
	}
	return (B_FALSE);
}

static void
gfx_export_release_locked(gfx_export_obj_t *obj)
{
	if (--obj->geo_refcount != 0)
		return;

	if (obj->geo_vnode != NULL)
		obj->geo_vnode->v_data = NULL;
	list_remove(&gfx_export_objects, obj);
	if (obj->geo_provider != NULL &&
	    obj->geo_provider->gpi_export_count > 0)
		obj->geo_provider->gpi_export_count--;
	kmem_free(obj, sizeof (*obj));
}

static int
gfx_export_vop_open(vnode_t **vpp, int flag, cred_t *credp,
    caller_context_t *ct)
{
	(void) vpp;
	(void) flag;
	(void) credp;
	(void) ct;
	return (0);
}

static int
gfx_export_vop_close(vnode_t *vp, int flag, int count, offset_t offset,
    cred_t *credp, caller_context_t *ct)
{
	gfx_export_obj_t *obj = vp->v_data;

	(void) flag;
	(void) count;
	(void) offset;
	(void) credp;
	(void) ct;
	if (obj == NULL)
		return (0);

	mutex_enter(&gfx_lock);
	gfx_export_release_locked(obj);
	mutex_exit(&gfx_lock);
	return (0);
}

static int
gfx_export_vop_inactive(vnode_t *vp, cred_t *credp, caller_context_t *ct)
{
	(void) credp;
	(void) ct;
	vn_free(vp);
	return (0);
}

static int
gfx_export_create_fd(gfx_provider_inst_t *provider, uint32_t type,
    uint32_t rights, gfx_ioc_export_t *out, file_t **fpp)
{
	gfx_export_obj_t *obj;
	vnode_t *vp;
	file_t *fp;
	int fd;
	int error;

	obj = kmem_zalloc(sizeof (*obj), KM_SLEEP);
	if (obj == NULL)
		return (ENOMEM);
	list_link_init(&obj->geo_link);
	obj->geo_type = type;
	obj->geo_rights = rights;
	obj->geo_provider = provider;
	obj->geo_refcount = 1;
	obj->geo_withdrawn = B_FALSE;

	vp = vn_alloc(KM_SLEEP);
	if (vp == NULL) {
		kmem_free(obj, sizeof (*obj));
		return (ENOMEM);
	}
	vn_reinit(vp);
	vn_setops(vp, gfx_export_vnodeops);
	vp->v_type = VCHR;
	vp->v_data = obj;
	obj->geo_vnode = vp;

	mutex_enter(&gfx_lock);
	if (gfx_dip == NULL || provider == NULL || provider->gpi_withdrawn) {
		mutex_exit(&gfx_lock);
		vn_free(vp);
		kmem_free(obj, sizeof (*obj));
		return (ENXIO);
	}
	obj->geo_id = gfx_next_export_id++;
	if (gfx_next_export_id == 0)
		gfx_next_export_id = 1;
	list_insert_tail(&gfx_export_objects, obj);
	provider->gpi_export_count++;
	mutex_exit(&gfx_lock);

	error = falloc(vp, FREAD | FWRITE, &fp, &fd);
	if (error != 0) {
		mutex_enter(&gfx_lock);
		list_remove(&gfx_export_objects, obj);
		if (provider->gpi_export_count > 0)
			provider->gpi_export_count--;
		mutex_exit(&gfx_lock);
		vn_free(vp);
		kmem_free(obj, sizeof (*obj));
		return (error);
	}
	setf(fd, fp);

	error = f_setfd_error(fd, FD_CLOEXEC);
	if (error != 0) {
		(void) closef(fp);
		return (error);
	}

	out->gie_fd = fd;
	out->gie_object_id = obj->geo_id;
	*fpp = fp;
	return (0);
}

static int
gfx_export_import_info(int fd, uint32_t req_type, uint32_t req_rights,
    gfx_ioc_import_t *out)
{
	gfx_export_obj_t *obj;
	file_t *fp;
	int error = 0;

	if ((fp = getf(fd)) == NULL)
		return (EBADF);
	if (fp->f_vnode == NULL ||
	    vn_getops(fp->f_vnode) != gfx_export_vnodeops) {
		releasef(fd);
		return (EBADF);
	}

	obj = fp->f_vnode->v_data;
	if (obj == NULL || obj->geo_withdrawn) {
		releasef(fd);
		return (ENXIO);
	}

	mutex_enter(&gfx_lock);
	if (req_type != 0 && req_type != obj->geo_type)
		error = EBADF;
	else if (req_rights != 0 &&
	    (obj->geo_rights & req_rights) != req_rights)
		error = EACCES;
	else if ((obj->geo_rights & GFX_EXPORT_RIGHT_IMPORT) == 0)
		error = EACCES;
	if (error == 0) {
		out->gii_type = obj->geo_type;
		out->gii_rights = obj->geo_rights;
		out->gii_object_id = obj->geo_id;
	}
	mutex_exit(&gfx_lock);

	releasef(fd);
	return (error);
}

static gfx_open_t *
gfx_open_find_locked(minor_t dev_minor)
{
	minor_t node_minor = dev_minor & GFX_MINOR_NODE_MASK;
	uint32_t clone_id = (uint32_t)dev_minor >> GFX_CLONE_SHIFT;
	gfx_open_t *op;

	if (clone_id == 0)
		return (NULL);
	for (op = list_head(&gfx_opens); op != NULL;
	    op = list_next(&gfx_opens, op)) {
		if (op->go_clone_id == clone_id &&
		    op->go_node_minor == node_minor)
			return (op);
	}
	return (NULL);
}

static boolean_t
gfx_clone_id_in_use_locked(uint32_t clone_id)
{
	gfx_open_t *op;

	for (op = list_head(&gfx_opens); op != NULL;
	    op = list_next(&gfx_opens, op)) {
		if (op->go_clone_id == clone_id)
			return (B_TRUE);
	}
	return (B_FALSE);
}

static uint32_t
gfx_alloc_clone_id_locked(void)
{
	uint32_t clone_id;
	uint32_t tries;

	if (gfx_open_count >= GFX_CLONE_ID_MAX)
		return (0);
	for (tries = 0; tries < GFX_CLONE_ID_MAX; tries++) {
		clone_id = gfx_next_clone_id++;
		if (clone_id == 0 || clone_id > GFX_CLONE_ID_MAX) {
			gfx_next_clone_id = 1;
			clone_id = gfx_next_clone_id++;
		}
		if (!gfx_clone_id_in_use_locked(clone_id))
			return (clone_id);
	}
	return (0);
}

static int
gfx_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);
	mutex_enter(&gfx_lock);
	if (gfx_dip != NULL) {
		mutex_exit(&gfx_lock);
		return (DDI_FAILURE);
	}
	gfx_dip = dip;
	mutex_exit(&gfx_lock);
	return (DDI_SUCCESS);
}

static int
gfx_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);
	mutex_enter(&gfx_lock);
	if (!list_is_empty(&gfx_opens) ||
	    !list_is_empty(&gfx_export_objects) ||
	    !list_is_empty(&gfx_memory_domains) ||
	    !list_is_empty(&gfx_display_providers) ||
	    !list_is_empty(&gfx_accel_providers)) {
		mutex_exit(&gfx_lock);
		return (DDI_FAILURE);
	}
	gfx_dip = NULL;
	mutex_exit(&gfx_lock);
	return (DDI_SUCCESS);
}

static int
gfx_getinfo(dev_info_t *dip, ddi_info_cmd_t cmd, void *arg, void **result)
{
	if (cmd == DDI_INFO_DEVT2DEVINFO) {
		*result = gfx_dip;
		return (DDI_SUCCESS);
	}
	if (cmd == DDI_INFO_DEVT2INSTANCE) {
		*result = (void *)0;
		return (DDI_SUCCESS);
	}
	return (DDI_FAILURE);
}

static int
gfx_open(dev_t *devp, int flag, int otyp, cred_t *credp)
{
	gfx_provider_inst_t *p;
	gfx_open_t *op;
	minor_t raw_minor;
	minor_t node_minor;
	uint32_t clone_id;
	int error = 0;

	if (otyp != OTYP_CHR || (flag & FEXCL) != 0)
		return (EINVAL);

	raw_minor = getminor(*devp);
	node_minor = raw_minor & GFX_MINOR_NODE_MASK;
	if ((raw_minor & ~(minor_t)GFX_MINOR_NODE_MASK) != 0)
		return (ENXIO);

	op = kmem_zalloc(sizeof (*op), KM_SLEEP);
	if (op == NULL)
		return (ENOMEM);
	list_link_init(&op->go_link);

	mutex_enter(&gfx_lock);
	p = gfx_find_provider_by_minor_locked(node_minor);
	if (p == NULL) {
		error = ENXIO;
		goto fail;
	}
	clone_id = gfx_alloc_clone_id_locked();
	if (clone_id == 0) {
		error = EMFILE;
		goto fail;
	}
	op->go_provider = p;
	op->go_node_minor = node_minor;
	op->go_clone_id = clone_id;
	op->go_flags = flag;
	list_insert_tail(&gfx_opens, op);
	p->gpi_open_count++;
	gfx_open_count++;
	*devp = makedevice(getmajor(*devp),
	    (minor_t)((clone_id << GFX_CLONE_SHIFT) | node_minor));
	mutex_exit(&gfx_lock);
	return (0);

fail:
	mutex_exit(&gfx_lock);
	kmem_free(op, sizeof (*op));
	return (error);
}

static int
gfx_close(dev_t dev, int flag, int otyp, cred_t *credp)
{
	gfx_open_t *op;

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op != NULL) {
		list_remove(&gfx_opens, op);
		if (op->go_provider != NULL &&
		    op->go_provider->gpi_open_count > 0)
			op->go_provider->gpi_open_count--;
		if (gfx_open_count > 0)
			gfx_open_count--;
	}
	mutex_exit(&gfx_lock);
	if (op != NULL)
		kmem_free(op, sizeof (*op));
	return (0);
}

static int
gfx_ioc_export_common(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_export_t ent;
	gfx_provider_inst_t *provider;
	file_t *fp = NULL;
	int error;

	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gie_size != sizeof (ent) ||
	    ent.gie_version != GFX_EXPORT_VERSION ||
	    !gfx_export_type_rights_valid(ent.gie_type, ent.gie_rights))
		return (EINVAL);

	mutex_enter(&gfx_lock);
	{
		gfx_open_t *op = gfx_open_find_locked(getminor(dev));
		if (op == NULL || op->go_provider == NULL) {
			error = ENXIO;
		} else {
			provider = op->go_provider;
			error = 0;
		}
	}
	mutex_exit(&gfx_lock);
	if (error != 0)
		return (error);

	error = gfx_export_create_fd(provider, ent.gie_type, ent.gie_rights,
	    &ent, &fp);
	if (error != 0)
		return (error);

	ent.gie_size = sizeof (ent);
	ent.gie_version = GFX_EXPORT_VERSION;
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0) {
		(void) closef(fp);
		return (EFAULT);
	}
	return (0);
}

static int
gfx_ioc_import_common(dev_t dev, intptr_t arg, int mode)
{
	gfx_ioc_import_t ent;
	int error;

	(void) dev;
	if (ddi_copyin((void *)arg, &ent, sizeof (ent), mode) != 0)
		return (EFAULT);
	if (ent.gii_size != sizeof (ent) ||
	    ent.gii_version != GFX_EXPORT_VERSION ||
	    (ent.gii_type != 0 &&
	    !gfx_export_type_rights_valid(ent.gii_type, ent.gii_rights)))
		return (EINVAL);

	error = gfx_export_import_info(ent.gii_fd, ent.gii_type,
	    ent.gii_rights, &ent);
	if (error != 0)
		return (error);

	ent.gii_size = sizeof (ent);
	ent.gii_version = GFX_EXPORT_VERSION;
	if (ddi_copyout(&ent, (void *)arg, sizeof (ent), mode) != 0)
		return (EFAULT);
	return (0);
}

static int
gfx_ioctl(dev_t dev, int cmd, intptr_t arg, int mode, cred_t *cr, int *rvalp)
{
	gfx_ioc_query_t query;
	gfx_open_t *op;
	gfx_provider_inst_t *p;

	if (cmd == GFX_IOC_EXPORT)
		return (gfx_ioc_export_common(dev, arg, mode));
	if (cmd == GFX_IOC_IMPORT)
		return (gfx_ioc_import_common(dev, arg, mode));
	if (cmd != GFX_IOC_QUERY && cmd != GFX_IOC_DISPLAY_QUERY &&
	    cmd != GFX_IOC_ACCEL_QUERY)
		return (ENOTTY);

	mutex_enter(&gfx_lock);
	op = gfx_open_find_locked(getminor(dev));
	if (op == NULL || op->go_provider == NULL) {
		mutex_exit(&gfx_lock);
		return (ENXIO);
	}
	p = op->go_provider;
	if (cmd == GFX_IOC_DISPLAY_QUERY &&
	    p->gpi_role != GFX_PROVIDER_ROLE_DISPLAY) {
		mutex_exit(&gfx_lock);
		return (ENOTTY);
	}
	if (cmd == GFX_IOC_ACCEL_QUERY &&
	    p->gpi_role != GFX_PROVIDER_ROLE_ACCEL) {
		mutex_exit(&gfx_lock);
		return (ENOTTY);
	}
	query.giq_size = sizeof (query);
	query.giq_version = GFX_UAPI_VERSION;
	query.giq_capabilities = p->gpi_capabilities;
	query.giq_node_type = gfx_role_node_type(p->gpi_role);
	query.giq_node_capabilities = p->gpi_capabilities;
	query.giq_instance = p->gpi_instance;
	query.giq_memory_domains = gfx_memory_domain_count_locked(
	    gfx_role_memory_owner(p->gpi_role));
	query.giq_reserved = 0;
	(void) strlcpy(query.giq_provider, p->gpi_name,
	    sizeof (query.giq_provider));
	mutex_exit(&gfx_lock);

	if (ddi_copyout(&query, (void *)arg, sizeof (query), mode) != 0)
		return (EFAULT);
	return (0);
}
