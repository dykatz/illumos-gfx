# Gfx Tests

The test directory is reserved for the Gate B contract suite. Tests require an
illumos execution environment and are not run on this host.

The first checkpoint requires coverage for:

- duplicate provider registration per role, including invalid size/version/name
  and capability validation;
- independent display and accelerator registration, display-only, render-only,
  combined-driver two-role and separate-provider configurations;
- independent opens per role, `dup`/`fork`/descriptor-passing identity sharing
  and independent-open isolation;
- wrong-node `GFX_IOC_DISPLAY_QUERY`/`GFX_IOC_ACCEL_QUERY` rejection with
  `ENOTTY`, unknown ioctl rejection, and missing/withdrawn node `ENXIO`;
- provider withdrawal failing with `EBUSY` while an open handle exists, then
  succeeding after close, and combined-driver partial detach preserving the
  other role;
- memory-domain registration validation, duplicate rejection, ownership counts
  in `GFX_IOC_QUERY`, and unregister cleanup;
- query results for `displayN` and `renderN`: provider name, role/node type,
  role instance, role capabilities and role-owned memory-domain count.

The query contract is implemented at UAPI revision 3. A display query reports
`GFX_NODE_DISPLAY` and `GFX_CAP_DISPLAY`; a render query reports
`GFX_NODE_RENDER` and `GFX_CAP_RENDER`. Both report the provider's role
capability set and name, the role instance and the number of memory domains
owned by that role. A missing or withdrawn node must reject open and query with
`ENXIO`.

The open-file identity mechanism is implemented using clone identifiers encoded
in `dev_t`. Runtime test execution remains BLOCKED until these cases are run on
an illumos test environment with the modules loadable.
