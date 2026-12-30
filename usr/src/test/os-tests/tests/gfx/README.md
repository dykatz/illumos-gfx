# Gfx Tests

The test directory is reserved for the Gate B contract suite. Tests require an
illumos execution environment and are not run on this host.

The Gate A exported-FD prototype lives in `gate_a_fd.c`.  The repository-level
`run-tests.sh` script builds the tree, builds this test with `make`, installs the
built `gfx` and `vgfx` modules into `/kernel/drv` and loads/attaches them with
`devfsadm`, sets the runtime linker paths to the proto-area libraries and runs
the test:

    ./run-tests.sh [/dev/gfx/display0 /dev/gfx/render0]

Loading the modules requires root or `pfexec` authority.  If `/dev/gfx` nodes
already exist, the script skips the module-loading step.

The test is not yet installed by the package.  It can also be built manually
against the in-tree headers and libgfx as follows:

    gcc -Wall -Wextra -Werror -std=gnu99 \
        -I proto/root_i386/usr/include -I /usr/include \
        -L proto/root_i386/usr/lib -L proto/root_i386/lib \
        -o gate_a_fd gate_a_fd.c -lgfx -lc

With the `gfx` and `vgfx` modules loaded it can then be run as:

    ./gate_a_fd /dev/gfx/display0 /dev/gfx/render0

The Gate A proof covers:

- BO, fence and lease export from a display or render node;
- atomic `FD_CLOEXEC` on the returned descriptor;
- canonical object identity across `dup`;
- canonical object identity across `fork`; and
- import of the same descriptor from the other node.

It does not cover storage, mapping, submission, lease revocation or provider
withdrawal. Those are Gate C and Gate D work.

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
