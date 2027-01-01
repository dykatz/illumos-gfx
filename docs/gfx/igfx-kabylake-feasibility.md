# Intel `igfx` Kaby Lake (HD Graphics 630, `8086:5912`) feasibility and bring-up plan

Status: **preliminary Gate F restricted bring-up**. Target identity was
validated by read-only host inspection (`docs/gfx/targets.md`). The `igfx`
driver maps DDI BARs, exercises Gen9 forcewake/MMIO status reads and, with
`bringup_selftest=1`, executes a restricted internal blitter command that
writes a known pattern through GGTT to system memory and reads it back from
the CPU. With `bringup_provider=1` it also registers a restricted accelerator
provider role, one blitter engine descriptor and an accelerator-owned
system-memory domain with core; registration and teardown were runtime-tested
on the host. A restricted `gao_submit_job` path maps a core BO into a
saved/restored GGTT window, runs the blitter store batch on a taskq and
completes the core job fence; this restricted core-BO data path was
runtime-validated with `gate_f_igfx_job` (including CPU pattern -> GPU store ->
core fence wait -> CPU readback and fail-closed negative cases). The earlier
first-submission timeout was fixed by programming both Gen8/9 ELSP ports
(empty port 1 followed by the port 0 context descriptor) and flushing scratch
DMA with `DDI_DMA_SYNC_FORDEV` before ringing the doorbell. Interrupt setup
(MSI with fixed fallback), a Gen9 GT/BCS interrupt handler and interrupt-driven
job wait were runtime-validated (`using MSI interrupt`, jobs completed through
the BCS user interrupt). The fixed GGTT test/job windows were replaced by a
locked bitmap allocator derived from the BAR0 PTE region; selftest and
1/2/9-page BO jobs passed with dynamically allocated GGTT bases and repeated
reuse. Restricted per-job 3-level PPGTT execution and a blitter reset
fallback were runtime-validated for a 2-page mapping crossing a 2 MiB
boundary, with missing VM mappings rejected. Persistent per-VM 3-level PPGTT
page tables, provider VM create/destroy/bind/replace/unbind callbacks,
translation invalidation, VA reuse and active-job mutation rejection were
then runtime-validated with `gate_f_igfx_job`; VM mutations fail closed with
`EBUSY` while provider jobs are active, and a pending job whose mapping is
unbound fails with `EIO`. Restricted accelerator reset, wedged-role rejection
and engine-fault recovery were added and runtime-validated: provider reset
cancels jobs, resets the blitter, and reports failure without terminalizing
core jobs; failed reset marks the role wedged and rejects new work until a
successful reset. Read-only VBT discovery now maps the ACPI OpRegion
physical page (honoring the ASLS offset), parses VBT/BDB headers and logs
the child-device topology without programming display registers. Accelerator
isolation/gating hardening is implemented pending hardware validation:
provider descriptor version 5 gates unprivileged submission on
`GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT` or `drv_priv(9F)`, `igfx`
advertises the fixed kernel-built blitter path, reset is serialized with the
job worker, and `gate_f_igfx_isolation` covers multi-VM same-VA isolation,
BO aliasing, controlled engine-fault recovery, pending handle destruction and
unprivileged child submission. An approved `./run-tests.sh --igfx` run
passed (`rc=0`): `gate-f-igfx-isolation: ok vms=4 jobs=15 alias fault pending
unpriv`; controlled fault injection logged engine faults (`esr=0x1 eir=0x1`,
two attempts) and later jobs succeeded. All existing synthetic and `igfx`
tests passed across full, repeated-full and display-only cycles with 43
display restores, zero restore failures/mismatches, zero pipe-off timeouts
and zero audio readback/selftest failures. Validation exposed a stale/default
`DSPSTRIDE_A=0x200` while the firmware plane was disabled; display setup now
derives the minimum aligned stride from `PIPESRC` and logs `display plane
disabled; using minimum stride=0x1e00` (2025 pages). Display lifecycle
hardening and observability are implemented pending hardware validation:
`GDI_IOC_DISPLAY_STATS`/`gdi_display_stats()` expose per-provider counters,
`gate_e_display` checks stats and event overflow/owner/power/commit behavior,
and `gate_f_igfx_display_stress` covers repeated modeset/disable/power/reset
cycles, lease handoff and revocation with active scanout, owner close with
active scanout, event overflow/recovery and restricted-scope fail-closed
checks. An approved `./run-tests.sh --igfx` run passed (`rc=0`) with
`gate-f-igfx-display-stress: ok cycles=4 commits=13 resets=5
events_dropped=86`; the run completed 55 display restores (33 full + 5
repeated + 17 display-only) with zero restore failures/mismatches, zero
pipe-off timeouts and zero audio readback/selftest failures. Full general
GPUVM isolation/security and full fault-containment matrices remain to be
validated.
Restricted real HDMI modesetting is implemented and hardware-validated;
visual console/panel recovery remains a manual open item.
Restricted display-provider registration is implemented and
hardware-validated: with `bringup_display=1`, VBT child entries are turned
into connector/head/plane descriptors (up to the UAPI limit of four
connectors), and commit callbacks fail closed with `ENOTSUP` until real
scanout programming exists. Read-only GMBUS EDID connector probing marks a
connector `CONNECTED` only when a valid EDID block is read; hardware runs
probed the four exposed connectors and found no EDID, leaving them `UNKNOWN`.
Distinct NAK/timeout/unavailable/invalid reason reporting then showed uniform
timeouts, so the GMBUS register window was corrected to PCH offsets
(`0xc5100`..`0xc5120`). A further hardware run found a valid EDID on HDMIB
(the other exposed connectors reported timeout/NAK), but the first accelerator
job then failed because the BCS user interrupt was not observed. Masking
GMBUS interrupts alone was insufficient; masking and clearing display/PCH
interrupt status/mask registers (`DEIMR/DEIIR/DEIER` and
`SDEIMR/SDEIIR/SDEIER`) around restricted GT interrupt setup and clearing the
GMBUS PCH status bit fixed the regression. A final hardware run passed with
HDMIB EDID present and all accelerator jobs completing. A read-only
DDI/HDMI path probe was then added and hardware-validated: it maps the
selected connector to its DDI port and logs `DDI_BUF_CTL`, `DP_TP_CTL` and
transcoder DDI control state (HDMIB selected on DDI B with buffer enabled and
transcoder A configured). The restricted HDMIB/DDI B/transcoder A scanout
commit path was then implemented: display setup captures the firmware
pipe A timing and verifies the active path; commit maps the core BO through
GGTT, programs the DDI/transcoder/pipe/primary-plane state on a display taskq,
completes through the core display API, and restores the saved firmware
surface PTEs on disable, reset or shutdown. Because firmware-handoff GGTT PTEs
are too fragmented for a fresh 1920x1080 contiguous allocation (the allocator
reported `max_free_run=85` pages for a 2025-page request), the restricted path
reuses the firmware-programmed display surface's existing contiguous GGTT PTE
range (currently based at GGTT 0 with a captured 64-byte-unit stride of
`0x78`, i.e. 7680 bytes, and a 2025-page range) and saves its original PTEs
for restore. The plane programming uses the Gen9.5 universal-plane format
encoding and 64-byte stride units observed from the firmware register state. This path does not
reprogram the shared display PLL/clock frequency, retrain the HDMI link or
verify console recovery. It was hardware-validated with
`gate_f_igfx_scanout` (`ok mode=1920x1080`): commits 83, 84 and 85 completed
with `stride=0x1e00`, GGTT base 0, 2025 pages, `dspcntr=0x84000000`,
`ddi_buf=0x80000000` and `trans=0x90030000`; commit completion, replacement
release, disable release, reset release and owner scanout state passed. The
host was left unbound with `igfx` unloaded and SLiM disabled.

## Scope and target

Selected device: Dell OptiPlex 5050 with Intel Core i5-7500T (Kaby Lake) and
integrated Intel HD Graphics 630, PCI `8086:5912`, subsystem `1028:07a2`,
revision `04`, Gen9.5, UMA (shared system memory). This is the only Intel PCI
ID in the initial `igfx` allowlist; other Kaby Lake or later Intel IDs require
separate validation milestones.

The existing `../gfx-drm` `i915` driver cannot be used as a starting point: it
supports only up to generation 7 (Haswell/ValleyView) and has no `0x5912`
entry. Per the framework rules, Linux DRM is a semantic reference only; the
provider will be native illumos DDI/DKI code behind the existing gfx provider
contracts.

Gate F requires separate evidence for the display-controller and accelerator
roles. The accelerator role is the first hardware milestone because it does not
depend on physical connector/VBT enumeration. Read-only VBT/OpRegion discovery
has now enumerated the platform child table on hardware; display bring-up
remains a separate milestone pending connected-output confirmation, display
provider/register programming and console recovery.

## Feasibility findings

- **Device access:** the PCI function exposes a 16 MiB BAR0 MMIO register
  window, a 256 MiB BAR2 GMADR aperture, a 64-byte BAR4 IOBAR and one interrupt.
  Native attach can allocate these through DDI (`pci_config_setup`,
  `ddi_regs_map_setup`, interrupt allocation) and must not hard-code the
  firmware-assigned addresses.
- **Console coexistence:** `vgatext` currently owns the display device via the
  `pciclass,030000` alias and provides the console framebuffer. An `igfx`
  driver that binds `pci8086,5912` will contend for the device. Bring-up must
  establish a recovery path (and later display console restore) before any
  test that detaches or reprograms the display engine. Accelerator-only
  experiments must not touch display registers while the console is owned by
  `vgatext`.
- **Firmware:** no firmware blob is required for the initial restricted
  bring-up assumption (basic display register access and a restricted Gen9.5
  execlists/ring experiment without GuC submission or HuC media). This
  assumption must be validated on hardware; GuC/HuC firmware, if enabled later,
  must be pinned by version and redistribution terms before use. VBT is
  platform firmware data and must be parsed at runtime for display topology.
- **Memory model:** UMA system memory is the only memory class; no discrete
  VRAM or CPU aperture/upload-download path is required for this target. The
  provider still needs explicit core memory domains with correct alignment,
  IOMMU/coherency and CPU-mappability capabilities, and display scanout must
  not assume a GPU virtual address is a scanout address.
- **GPU execution:** Gen9.5 provides render and blitter engines, GGTT/PPGTT
  page tables, forcewake and engine/GT reset. A restricted bring-up can use a
  core-allocated system-memory BO mapped through GGTT and submit a known batch
  buffer to produce a deterministic write/readback (`I01`). Unprivileged render
  submission must wait for PPGTT address isolation, command validation,
  buffer clearing and fault-containment evidence (`C08`).
- **Display:** the display engine has multiple pipes/planes and DDI/DP/HDMI
  output paths. VBT/OpRegion discovery now parses the VBT/BDB child-device
  table (including DPA/HDMIB/DPC/DPD/DPE entries), but the connected output and
  DDI/DP/HDMI link state are not yet confirmed. The display milestone must
  identify the active output, program a linear scanout plane with explicit
  release-fence completion and record console recovery (`I02`, `C10`). No
  display capability will be advertised before that path exists.

## Proposed provider architecture

- One combined driver module `igfx` binds the allowlisted PCI device and owns
  one private device context (BARs, interrupt, forcewake/power sequencing,
  shared reset coordination). It registers separate display and accelerator
  provider roles against that context once each role has real operations; it
  does not publish fake or placeholder roles.
- The core still treats the two role instances independently: accelerator
  reset/wedge does not invalidate display scanout objects, and display
  disable/reset/withdrawal does not invalidate live accelerator BOs/jobs.
  Shared hardware reset/power coupling is coordinated inside the private
  context and reported through role-specific callbacks.
- All cross-role memory/synchronization goes through core BOs, exports,
  fences and memory domains. No LDI peer calls and no provider-private
  cross-role pointers.
- A first compile-only probe stage will validate PCI allowlist, DDI resource
  mapping and detach without publishing gfx nodes. Role publication follows
  only when the corresponding real operation table is implemented.

## Staged milestones

1. **Target profile and feasibility (this document):** select exact PCI ID,
   record host/firmware/provenance, identify blockers. No runtime claim.
2. **Probe/attach skeleton, restricted execution and provider registration
   (implemented; provider registration runtime-validated):**
   `igfx` build integration, PCI ID allowlist `8086:5912`, PCI config
   identity validation, DDI BAR sizing/mapping, rollback-safe detach, Gen9
   forcewake/status reads and a restricted internal blitter self-test are
   implemented in `usr/src/uts/common/io/igfx/igfx.c` with build/package
   integration. By default the driver registers no role and publishes no
   node. With `bringup_provider=1`, it registers one restricted accelerator
   provider, one software-scheduled blitter engine descriptor and one
   accelerator-owned system-memory domain with core; the core submit callback
   fails `ENOTSUP` until BO/VM/job execution is wired. Requests no interrupts
   and makes no unprivileged submission claim. With `bringup_selftest=1`,
   attach allocates system-memory DMA buffers, maps them through GGTT, builds
   a two-page blitter LRC context and ring/batch, submits one context
   descriptor via ELSP, executes `MI_STORE_DWORD_IMM` and verifies CPU
   readback of `0x5a5a1234`. The internal self-test module cycle was loaded/
   attached/detached/unloaded over SSH with the GPU left unbound; temporary
   aliases, module copies and configuration were removed afterward. It is
   packaged without a driver alias so it cannot auto-bind on boot;
   loading/binding and property-gated role publication remain explicit.
3. **Restricted accelerator execution (`I01`):** implement forcewake, GGTT
   mapping of a core system-memory BO, engine ring/command submission,
   interrupt/fence completion and CPU readback of a deterministic GPU result.
   Keep submission restricted to the test/privileged path; no unprivileged
   render node claims yet. Progress: core provider `gao_submit_job`, restricted
   igfx core-BO mapping/taskq execution with interrupt-driven completion and
   core fence completion, and `gate_f_igfx_job` hardware validation are
   complete for the restricted data path; dynamic GGTT allocation was
   runtime-validated, provider-specific default memory-domain selection was
   runtime-validated, persistent per-VM PPGTT execution was runtime-validated,
   and restricted provider reset/failure handling was runtime-validated. Full
   isolation/fault containment remains. The first-submission timeout was
   root-caused to single-port ELSP submission and fixed by writing both
   execlist ports.
4. **GPUVM and isolation (`C06`, `C07`, `C08`):** add PPGTT-backed GPUVM
   bind/replace/unbind, translation invalidation, command validation, buffer
   clearing, fault containment and reset/timeout handling. Only then advertise
   unprivileged accelerator submission. Progress: restricted per-job and
   persistent per-VM 3-level PPGTT execution, blitter reset fallback, and
   provider reset/wedged-role handling are runtime-validated; isolation
   gating, controlled fault injection and a multi-VM/alias/unprivileged
   test are implemented pending hardware validation, while the full
   isolation/fault-containment matrix remains pending.
5. **Display bring-up (`I02`, `C10`):** enumerate VBT/connectors, select one
   real output, implement atomic plane validation/commit/disable/reset,
   scanout release fences and console recovery. Display-only operation must
   work with no accelerator role registered. Progress: VBT/connector/EDID and
   read-only DDI path probing are hardware-validated; restricted HDMIB/DDI
   B/transcoder A scanout commit programming using captured firmware timing
   and the firmware surface GGTT range was hardware-validated
   (`gate_f_igfx_scanout: ok mode=1920x1080`). Real DPLL/DDI/pipe modesetting
   is hardware-validated; hotplug polling/notifications are implemented pending
   hardware validation; HDMI audio is unsupported in the restricted path and
   visual verification/console recovery remain manual checks.
6. **Combined-role conformance:** run the common suite plus `I01`/`I02` and
   record per-role PASS/FAIL/BLOCKED/UNSUPPORTED evidence with commit, target,
   firmware state, commands and logs.

## Restricted accelerator-provider registration result (2026-12-31)

With `bringup_provider=1` and `bringup_selftest=0` in
`/kernel/drv/igfx.conf`, temporary binding attached `igfx`, logged the expected
device identity and registered one restricted accelerator provider, blitter
engine descriptor (`igfx-bcs0`) and accelerator-owned system-memory domain.
Because synthetic `vgfx`/`vgfxa` already occupied `render0`/`render1`, the
igfx role published as `/devices/pseudo/gfx@0:render2`:

```
igfx: probe 8086:5912 subsystem 1028:7a2 rev 4 BAR0=0x1000000 BAR2=0x10000000 BAR4=0x40
igfx: gmch=0x1c1 ggtt=0x100000000 thread=0x400b0000 core=0x800000 pwrgt=0x3 stolen_res=0xdff00047 ggc=0x1c1
igfx: accelerator provider registered; core job execution is not implemented yet
```

`gate_f_igfx_provider /devices/pseudo/gfx@0:render2` exited 0, verifying the
render-node identity, `igfx-bcs0` engine descriptor, accelerator-owned BO
accounting, queue lifecycle, and that a no-BO core job submission fails
closed with job state `ERROR`. Detaching/offlining
`/pci@0,0/display@2` and unloading `igfx` removed the render node cleanly; the
temporary alias, module copy, configuration and path mapping were then
removed and the device left unbound. The test binary is hardware-only and is
not part of the synthetic `run-tests.sh` suite. No unprivileged submission or
hardware execution through core jobs is claimed.

## Restricted core-BO job execution result (2026-12-31)

With the updated core provider ops and `bringup_provider=1`, temporary binding
published `/devices/pseudo/gfx@0:render2` (vgfx roles occupied render0/1) and
`gate_f_igfx_job /devices/pseudo/gfx@0:render2` exited 0 on repeated runs.
The test mapped a core system-memory BO, submitted two jobs carrying different
CPU patterns, waited on the core completion fence and verified CPU readback of
the GPU-written values; missing-BO and oversized-BO jobs failed closed. Typical
kernel log after the fix shows job workers completing directly and negative
cases failing closed:

```
igfx: job 59 worker rc=0
igfx: job 60 worker rc=0
igfx: job submit invalid BO kvaddr=0 size=0x0
igfx: job submit invalid BO kvaddr=fffffe0c0b56a000 size=0xa000
```

The earlier first-submission timeout was traced to writing only one ELSP
descriptor pair. On Gen8/9 the submit port expects both execlist ports to be
written: an empty port 1 pair (`0, 0`) followed by the port 0 context
descriptor (`ccid`, `lrca | flags`). With only one pair, the first submission
could be consumed as the empty/other port and the batch did not run until the
engine-stop retry; the ring appeared consumed to its tail with destination
unchanged. The fix writes both ports and calls `DDI_DMA_SYNC_FORDEV` on the
scratch DMA buffer before the doorbell. The earlier core BO binding fixes
remain required: a multi-cookie DMA attribute (`sgllen =
IGFX_GGTT_JOB_MAX_PAGES`) because `ddi_umem_alloc` storage is not guaranteed
physically contiguous, and the 64-bit `dmac_laddress` field rather than the
32-bit `dmac_address` alias for GGTT PTEs. Offlining and unloading removed
`render2` cleanly; temporary alias, module copy, config and path mapping were
removed afterward. This is restricted data-path evidence only: interrupt-driven completion was
runtime-validated with MSI, and no GPUVM isolation, VM-bearing job support,
unprivileged submission or display evidence is claimed.

## Interrupt-driven job completion result (2026-12-31)

With `bringup_provider=1`, attach allocated and enabled an MSI interrupt
(falling back to fixed only if MSI is unavailable), configured the Gen9
GT/BCS user-interrupt path and logged:

```
igfx: using MSI interrupt
igfx: accelerator provider registered; restricted core BO job execution enabled
```

`gate_f_igfx_provider` and repeated `gate_f_igfx_job` runs exited 0 with no
attempt timeout; job workers waited on the provider condvar and completed via
the BCS user interrupt rather than polling the destination. Two DDI details
were required: use `ddi_intr_block_enable` when `DDI_INTR_FLAG_BLOCK` is
reported (individual `ddi_intr_enable` returned `DDI_EINVAL`), and use
`cv_reltimedwait` for relative condvar timeouts (`cv_timedwait` takes an
absolute tick deadline). Detach/unload disabled/removed the interrupt and
removed `render2` cleanly. This remains restricted accelerator evidence; no
GPUVM isolation or display evidence is claimed.

## Provider-specific default memory-domain result (2026-12-31)

`gdi_memory_domain_t` was extended to version 4 with an optional
`gmd_provider` owning-provider name. Core default-domain selection now prefers
a domain matching the open provider's name and role, then a generic role-owned
domain, then a core-owned fallback. `vgfx`, `vgfxd`, `vgfxa` and `igfx`
register their role domains with their provider names.

Runtime validation on the host with the updated `gdi`, `gfx`, `vgfx`,
`vgfxd` and `vgfxa` modules passed the full synthetic suite (`run-tests.sh`),
including new combined/split default-domain assertions in `gate_c_bo` and
`gate_e_split`. With `bringup_selftest=1; bringup_provider=1`, the restricted
`igfx` hardware path passed the selftest, `gate_f_igfx_provider` and repeated
`gate_f_igfx_job` runs; the tests used default-domain BO creation and
`gate_f_igfx_provider` asserted the selected domain was `igfx0-mem`. Host
cleanup unloaded `igfx` and removed its temporary alias/module/configuration;
the updated synthetic modules remain loaded. This does not yet constitute
GPUVM isolation or display evidence.

## Restricted reset and failure handling result (2026-12-31)

Accelerator ops version 4 adds optional `gao_reset(priv, flags)`. Core invokes
it with the core lock held for role-scoped accelerator reset; a nonzero return
leaves core jobs and storage active so failed reset is never reported as
quiescence. Providers without `gao_reset` keep the existing controlled reset
behavior. For a provider with `gao_reset`, `GDI_RESET_FLAG_TEST_FAIL` is
delegated to the provider so the failure path is exercised through the real
callback.

`igfx` implements `gao_reset`: it cancels active provider jobs, acquires
refcounted forcewake, resets the blitter engine via `GEN6_GDRST`, clears
error/interrupt state, and marks the accelerator wedged if reset fails. While
wedged, new job submissions fail closed with `EIO`. Successful reset clears
the wedged state and increments the reset counter. Job completion polling now
checks `RING_ESR` error bits before and after execution, logs
ESR/EIR/ACTHD/IPEIR/IPEHR diagnostics, resets/retries on fault, and marks the
role wedged if recovery reset fails. Cancel-check plus ELSP doorbell
submission is serialized against reset.

Validation also found and fixed PPGTT ring programming issues (`8e95760`):
PDP0 LRI writes must put UDW before LDW, and the legacy context PDP slots must
stay zero while PDP0 is programmed through the ring with TLB invalidation.
Populating the context PDP slots produced an ESR instruction-error status even
though the batch executed.

The automated `./run-tests.sh --igfx` path passed the full synthetic suite and
the Gate F tests. `gate_f_igfx_job` verified:

- Reset without `GDI_DELEGATION_CAP_RESET` fails `EACCES`.
- A pending job remains pending after simulated failed reset (`EIO`).
- New job submission fails closed while the role is wedged.
- Successful reset terminalizes the pending job with `ERROR`/`EIO`, clears the
  wedged state, and a post-reset job completes with correct CPU readback.

Hardware logs showed:

```
igfx: accelerator wedged: test reset failure
igfx: job submit rejected: accelerator wedged
igfx: accelerator reset ok count=1 faults=0
igfx: job 180 ggtt scratch=0x209e000 bo=0x2010000 pages=2
igfx: job 180 worker rc=0
```

All persistent-VM and GGTT jobs completed on the first attempt with no engine
fault or timeout logs. The ESR fault path itself was not fault-injected in
this validation (`faults=0`); failed-reset, wedged-role rejection, storage
retention and reset recovery were exercised. This remains restricted
reset/failure evidence, not full fault-containment matrix, GPUVM isolation or
unprivileged submission evidence. Host cleanup left `igfx` unloaded/unbound.

## Persistent per-VM PPGTT result (2026-12-31)

Accelerator ops version 3 adds optional all-or-none provider VM callbacks
(`gao_vm_create`, `gao_vm_destroy`, `gao_vm_bind`, `gao_vm_unbind`) and job
descriptor version 3 adds `gajd_vm_mapping_id`. Core invokes provider VM
callbacks with the core lock held, runs provider bind/replace before removing
overlapping core mappings, runs provider unbind before removing core mappings,
snapshots the mapping id into jobs, and destroys provider VMs during provider
withdrawal before provider teardown. Providers without VM callbacks retain the
previous behavior.

`igfx` now allocates and keeps per-VM 3-level PPGTT PD/PT page tables across
jobs instead of rebuilding PPGTT per submission. Each mapping holds its BO DMA
binding for the mapping lifetime; bind/replace updates PTEs transactionally;
unbind clears entries and marks translation invalidation; PPGTT execution
emits `MI_FLUSH_DW` with `MI_INVALIDATE_TLB` before the batch. VM mutations
return `EBUSY` while provider jobs are active, and jobs with a stale/missing
mapping fail closed with `ENOENT`.

The automated `./run-tests.sh --igfx` path passed the full synthetic suite and
the Gate F tests. Hardware logs showed one persistent PD reused across jobs:

```
igfx: vm 11 created va=0x400000 pd=0x136962000
igfx: vm 11 bind 680 bo=48 va=0x1ff000 len=0x2000 prot=0x3 flags=0x0
igfx: vm 11 bind 681 bo=49 va=0x300000 len=0x1000 prot=0x3 flags=0x0
igfx: job 170 ppgtt scratch=0x209e000 pd=0x136962000 va=0x1ff000 pages=2
igfx: job 170 worker rc=0
igfx: job 171 ppgtt scratch=0x209e000 pd=0x136962000 va=0x300000 pages=1
igfx: job 171 worker rc=0
igfx: vm 11 bind 682 bo=49 va=0x1ff000 len=0x1000 prot=0x3 flags=0x1
igfx: vm 11 unbind va=0x300000 len=0x1000 removed=1
igfx: job 172 ppgtt scratch=0x209e000 pd=0x136962000 va=0x1ff000 pages=1
igfx: job 172 worker rc=0
igfx: vm 11 unbind va=0x1ff000 len=0x1000 removed=1
igfx: vm 11 bind 683 bo=48 va=0x1ff000 len=0x2000 prot=0x3 flags=0x0
igfx: job 173 ppgtt scratch=0x209e000 pd=0x136962000 va=0x1ff000 pages=2
igfx: job 173 worker rc=0
igfx: vm 11 bind 684 bo=50 va=0x100000 len=0x1000 prot=0x1 flags=0x0
igfx: vm 11 unbind va=0x100000 len=0x1000 removed=1
igfx: vm 11 unbind va=0x1ff000 len=0x2000 removed=1
igfx: vm 11 destroyed
```

`gate_f_igfx_job` covers multiple persistent mappings across different 2 MiB
regions, a 2-page mapping crossing a 2 MiB boundary, overlapping replace,
unbind and VA reuse, read-only mapping rejection for a write job, and unmap
while a dependent job is pending. The pending job failed with `EIO` after the
mapping was removed. The script's cleanup removed the `igfx` module, alias,
configuration, `path_to_inst` entry and Gate F test binaries, leaving the
device unbound; updated synthetic modules remained loaded.

A follow-up hardening pass (`22ff72b`) runtime-validated:

- Aliased BO mappings at two VAs; unbinding one VA leaves the other usable
  (jobs `181` and `182` used VA `0x1ff000` and then `0x100000` on the same
  persistent PD).
- Oversized provider mapping (10 pages) fails `EINVAL` and leaves core mapping
  accounting unchanged.
- Independent VM lifecycle: VM `13` created, bound, executed job `183`, and
  was destroyed while VM `12` remained active.
- VM handle destruction while a dependent job is pending: VM `12` was destroyed
  while job `184` waited on a dependency; the job retained the mapping,
  completed after signaling, and provider VM teardown occurred only after final
  release (`vm 12 destroyed` after job `184`).

This is restricted persistent per-VM PPGTT execution evidence, not full
GPUVM isolation/security, fault-containment matrix or unprivileged submission
evidence. It is not yet a full core accelerator-role `I01` result.

## Restricted per-job PPGTT result (2026-12-31)

The accelerator job descriptor was extended to v2 with the core VM mapping
(`gajd_vm_va`, `gajd_vm_length`, `gajd_vm_prot`). Core validates that a job
supplying both a VM and BO has a live VM mapping, snapshots that mapping into
the job, and rejects missing mappings with `ENOENT`. Jobs without a VM retain
the GGTT path.

For VM jobs `igfx` builds a restricted 3-level Gen9 PPGTT for the job BO
mapping (one PD page and up to two PT pages), programs the PDP registers via
ring `MI_LOAD_REGISTER_IMM` plus LRC context state, executes the blitter store
through the GPU virtual address, and tears down the page tables after stopping
the engine. A `GEN6_GDRST` blitter-reset fallback recovers a timed-out engine;
this was exercised during bring-up after an earlier PPGTT failure, after which
selftest and repeated PPGTT jobs passed. Timeout diagnostics also log
IPEIR/IPEHR.

Runtime validation with the updated `gdi`/`igfx` modules passed the full
synthetic suite and the restricted `igfx` tests. `gate_f_igfx_provider` passed
and repeated `gate_f_igfx_job` runs passed, including:

```
igfx: job 180 ppgtt scratch=0x209e000 pd=0x1c2387000 va=0x1ff000 pages=2
igfx: job 180 worker rc=0
igfx: job 188 ppgtt scratch=0x209e000 pd=0x1bcf87000 va=0x1ff000 pages=2
igfx: job 188 worker rc=0
```

The job test binds a 2-page BO at `0x1ff000` across a 2 MiB boundary, verifies
CPU readback of the GPU-written pattern, and verifies that a VM job with an
unbound BO fails closed with `ENOENT`. This was restricted per-job PPGTT
execution evidence at that milestone; persistent per-VM PPGTT was validated
subsequently. Neither result is full GPUVM isolation/fault-containment matrix
or unprivileged submission evidence. Host cleanup unloaded `igfx` and removed
its temporary alias/module/configuration/path entry.

## Dynamic GGTT allocator result (2026-12-31)

The fixed GGTT test/job windows were replaced by a locked bitmap allocator
derived from the BAR0 PTE region (1,048,576 pages / 4 GiB on this part). On
first use the allocator scans PTEs and reserves slots whose present bit is set
plus 16 MiB low/high guard ranges. Unused PTE slots are not guaranteed to read
as zero after firmware handoff, so non-present slots are saved, overwritten and
restored rather than treated as permanently reserved.

With `bringup_selftest=1; bringup_provider=1`, attach logged:

```
igfx: ggtt allocator pages=1048576 reserved=524527
igfx: blitter selftest ok dest=0x5a5a1234 head=0x28 tail=0x28
igfx: using MSI interrupt
igfx: accelerator provider registered; restricted core BO job execution enabled
```

`gate_f_igfx_provider` and repeated `gate_f_igfx_job` runs exited 0. Job logs
showed dynamic scratch and BO bases, including 1-page, 2-page and 9-page BO
mappings, with repeated runs reusing the freed ranges and the 10-page BO still
rejected before mapping:

```
igfx: job 118 ggtt scratch=0x2028000 bo=0x2010000 pages=2
igfx: job 122 ggtt scratch=0x2028000 bo=0x2068000 pages=9
igfx: job submit invalid BO kvaddr=fffffe0cab951000 size=0xa000
```

The tests originally selected the igfx-owned `igfx0-mem` domain explicitly
because core default accelerator-domain selection chose the first
accelerator-owned domain when multiple accelerator providers were registered.
That provider/core integration gap was subsequently fixed with
provider-specific default memory-domain selection (memory-domain descriptor
v4); the Gate F tests now use default-domain BO creation and assert that the
selected domain is `igfx0-mem`. This remains restricted accelerator evidence;
no GPUVM isolation or display evidence is claimed.

## Restricted blitter self-test result (2026-12-31)

With `bringup_selftest=1` in `/kernel/drv/igfx.conf`, the driver mapped a
nine-page contiguous DMA buffer into GGTT at a saved/restored probe slot,
initialized the blitter HWS/LRC context/ring/batch, wrote the batch pattern
`0x5a5a1234` through `MI_STORE_DWORD_IMM` using GGTT and polled CPU readback.
Observed kernel log on successful attach:

```
igfx: probe 8086:5912 subsystem 1028:7a2 rev 4 BAR0=0x1000000 BAR2=0x10000000 BAR4=0x40
igfx: gmch=0x1c1 ggtt=0x100000000 thread=0x400b0000 core=0x800000 pwrgt=0x3 stolen_res=0xdff00047 ggc=0x1c1
igfx: blitter selftest ok dest=0x5a5a1234 head=0x28 tail=0x28
```

The earlier first-submission timeout observed in repeated unbound/offline
cycles was fixed by writing both execlist ELSP ports (empty port 1 then port 0
descriptor) and flushing scratch DMA with `DDI_DMA_SYNC_FORDEV` before the
doorbell. Post-fix selftest attaches complete on the first submission with
`dest=0x5a5a1234 head=0x28 tail=0x28` and no timeout/retry warning. The
self-test stopped the blitter, restored the saved GGTT PTEs, invalidated GGTT,
released forcewake and freed DMA buffers on success.

## Runtime probe result (2026-12-31)

After a controlled reconfiguration boot left `/pci@0,0/display@2` unbound
(`vgatext` aliases/path mapping removed, SLiM disabled), the probe was loaded
and bound over SSH with a temporary `pci8086,5912` alias. The observed kernel
log was:

```
igfx: [ID 753617 kern.notice] NOTICE: igfx: probe 8086:5912 subsystem 1028:7a2 rev 4 BAR0=0x1000000 BAR2=0x10000000 BAR4=0x40
```

The probe attached and detached cleanly across three repeated cycles using
temporary libdevice `devctl_device_offline`/`devctl_device_online` helpers and
`modload`/`modunload`; `devfsadm -i igfx` reattached each time. The temporary
alias, module copy, `name_to_major` entry and `path_to_inst` mapping were
removed afterward, leaving the device unbound and `igfx` unloaded. No GPU
command, interrupt, MMIO register access or display programming was performed.
This is probe identity/BAR-mapping evidence only, not `I01` or `I02` evidence.

## Read-only VBT/OpRegion result (2026-12-31)

The target has no assigned PCI expansion ROM BAR (`rom=0x0`), so the probe
falls back to the ACPI OpRegion address in PCI config ASLS
(`asls=0xdb809018`). The physical mapping path needed two bring-up fixes:
mapping at the raw ASLS offset (the signature is at offset `0x18` within the
mapped page) and marking the synthetic PCI regspec relocatable so the PCI
nexus does not replace the OpRegion physical address with the device's
reg-property BAR address. The BDB signature comparison uses the 15-byte
`BIOS_DATA_BLOCK` prefix because the 16-byte field is space-padded.

The observed log from a clean `./run-tests.sh --igfx` cycle was:

```
igfx: OpRegion signature found phys=0xdb809000 asls=0xdb809018 offset=0x18 size=0x8 version=0x2000000
igfx: vbt source=opregion rom=0x0 opregion=0xdb809018 off=0x400 vbt_size=0x10d8 version=100 bdb_off=0x30 bdb_found=1 bdb=209 bdb_size=0x10a7 children=8 child_size=38
igfx: vbt child 0 handle=0x8 type=0x1806 port=DPA(10) wiring=0 ddc=3 i2c=0 slave=0x0 id=..........
igfx: vbt child 1 handle=0x4 type=0x60d2 port=HDMIB(1) wiring=1 ddc=5 i2c=0 slave=0x0 id=..........
igfx: vbt child 2 handle=0x40 type=0x60d6 port=DPC(8) wiring=2 ddc=4 i2c=0 slave=0x0 id=..........
igfx: vbt child 3 handle=0x20 type=0x60d6 port=DPD(9) wiring=3 ddc=6 i2c=0 slave=0x0 id=..........
igfx: vbt child 4 handle=0x10 type=0x68c6 port=DPE(11) wiring=3 ddc=0 i2c=0 slave=0x0 id=.... .....
```

The table reports eight entries of size 38, of which five have non-zero
handles/types and three are empty padding entries. This is read-only VBT
topology evidence only: no display provider was registered, no display
register was programmed and no connector was modeset, so it is not `I02` or
`C10` evidence.

An earlier probe revision passed a NULL mapped base to `memcmp()` and
panicked during attach; the mapping helper now checks both `ddi_map()` status
and the returned base. To prevent a crashed validation run from auto-binding
during the next boot, `igfx_attach()` refuses property-enabled bring-up
during the first 60 seconds of boot and `run-tests.sh --igfx` removes the
temporary PCI alias immediately after attach; cleanup also removes the
canonical `/pci@0,0/display@2` `path_to_inst` entry.

## Restricted display-provider implementation and result (2026-12-31)

With `bringup_display=1`, the driver now builds a restricted display
topology from the parsed VBT child table and registers a display provider
role (`GDI_CAP_DISPLAY`) with `gdi`. Each non-empty VBT child with a
known port is mapped to a connector type (HDMIA-D -> HDMI; DPB-F/DPA-DPE ->
DisplayPort; LVDS/eDP -> DisplayPort; CRT -> VGA) and gets a matching head
and plane descriptor. The UAPI currently allows four connectors/heads/planes,
so the target's five non-empty VBT child entries are truncated to four and a
warning is logged; connector status remains `UNKNOWN` because DDC/DPCD
connected-output detection is not implemented yet.

The restricted display callbacks validate plane state structurally, report
commit requests as `ENOTSUP` (fail closed, no scanout programming), and
acknowledge disable/power/reset without touching display hardware. A
read-only GMBUS EDID probe now runs during topology setup using each VBT
child's DDC pin; a valid EDID checksum marks that connector `CONNECTED`,
otherwise its status remains `UNKNOWN` (the probe does not claim
disconnected or perform link training). Display provider registration is
independent of the accelerator role. A new hardware-only
`gate_f_igfx_display` test and display-node detection in
`run-tests.sh --igfx` were added. On an approved hardware validation run,
`./run-tests.sh --igfx` exited `0` and reported:

```
igfx: display topology truncated: 1 VBT connector(s) skipped
igfx: restricted display provider registered; connectors=4
igfx render node: /devices/pseudo/gfx@0:render2
igfx display node: /devices/pseudo/gfx@0:display2
gate-f-igfx-display: ok connectors=4
```

The test verified display-node identity, wrong-node rejection, the
VBT-derived connector/head/plane topology, ownership acquisition/release,
power off/on, disable and reset; the existing synthetic suite and igfx
accelerator tests also passed and the host was cleaned back to unbound.
A subsequent approved run exercised the read-only GMBUS EDID probe:
`./run-tests.sh --igfx` exited `0`, `gate_f_igfx_display` still reported
`ok connectors=4`, and the kernel log showed GMBUS accessible but no EDID on
any probed connector:

```
igfx: connector igfx-DPA port=DPA ddc=3 edid=absent rc=-1
igfx: connector igfx-HDMIB port=HDMIB ddc=5 edid=absent rc=-1
igfx: connector igfx-DPC port=DPC ddc=4 edid=absent rc=-1
igfx: connector igfx-DPD port=DPD ddc=6 edid=absent rc=-1
igfx: display topology truncated: 1 VBT connector(s) skipped
igfx: restricted display provider registered; connectors=4
gate-f-igfx-display: ok connectors=4
```

That probe revision collapsed NAK and timeout into `rc=-1` and left those
connectors `UNKNOWN`; no connected output was confirmed. A follow-up change
reported distinct GMBUS reasons (`no-ddc`, `unavailable`, `nak`, `timeout`,
`invalid`). An approved run then showed every exposed connector timing out:

```
igfx: connector igfx-DPA port=DPA ddc=3 edid=absent reason=timeout
igfx: connector igfx-HDMIB port=HDMIB ddc=5 edid=absent reason=timeout
igfx: connector igfx-DPC port=DPC ddc=4 edid=absent reason=timeout
igfx: connector igfx-DPD port=DPD ddc=6 edid=absent reason=timeout
```

The uniform timeouts pointed to the register window: on PCH-split display
platforms GMBUS lives at the PCH offset (`0xc5100`), not the CPU offset
(`0x5100`) used by the probe. The GMBUS register offsets were corrected to
the PCH window (`0xc5100`..`0xc5120`). An approved run then produced:

```
igfx: connector igfx-DPA port=DPA ddc=3 edid=absent reason=timeout
igfx: connector igfx-HDMIB port=HDMIB ddc=5 edid=present
igfx: connector igfx-DPC port=DPC ddc=4 edid=absent reason=nak
igfx: connector igfx-DPD port=DPD ddc=6 edid=absent reason=timeout
igfx: restricted display provider registered; connectors=4
gate-f-igfx-display: ok connectors=4
```

The display provider test passed and HDMIB was detected as connected via a
valid EDID. However the first accelerator job then failed with
`job fence wait: I/O error`: the engine wrote the expected destination value,
but the BCS user interrupt was not observed. The GMBUS probe had enabled
GMBUS interrupt masks while sharing the GPU interrupt path; it was changed to
keep GMBUS interrupts masked and to clear GMBUS controller state before and
after each transaction. A further approved run still failed the first
accelerator job with the BCS user interrupt not observed, while HDMIB EDID
was again present and the display test passed. The remaining pending source
was display/PCH interrupt status (including `SDE_GMBUS_CPT`) delivered on the
shared MSI path; the restricted interrupt setup now masks and clears
`DEIMR/DEIIR/DEIER` and `SDEIMR/SDEIIR/SDEIER` and clears the GMBUS PCH
status bit after EDID transactions. A final approved run then exited `0`:
HDMIB again reported `edid=present`, `gate_f_igfx_display` reported
`ok connectors=4`, and accelerator jobs `166`/`167`/`169`/`176`/`180` all
completed with `worker rc=0`. A read-only DDI/HDMI path probe was then added:
for each VBT connector it logs the mapped DDI port's `DDI_BUF_CTL` and
`DP_TP_CTL` values, and for the first EDID-connected connector (expected
HDMIB / DDI B) it logs the transcoder DDI function control state and selects
that connector for the future display path. An approved run then reported:

```
igfx: connector igfx-DPA ddi=A buf=0x81 tp=0x0
igfx: connector igfx-HDMIB ddi=B buf=0x80000000 tp=0x0
igfx: selected display connector igfx-HDMIB ddi=B trans_a=0x90030000 trans_b=0x30000
igfx: connector igfx-DPC ddi=C buf=0x0 tp=0x0
igfx: connector igfx-DPD ddi=D buf=0x0 tp=0x0
```

HDMIB's DDI buffer is enabled (`0x80000000`) with DP transport control zero
(HDMI path), and transcoder A's DDI function control is populated
(`0x90030000`); DPC/DPD DDI buffers are disabled and DPA has idle/detect
state (`0x81`). All synthetic, display-provider and accelerator jobs passed
in that run. The read-only probe performs no register writes.

The next restricted display step is now implemented but not yet
hardware-validated. Display setup captures the firmware pipe A timing
(`HTOTAL`/`HBLANK`/`HSYNC`/`VTOTAL`/`VBLANK`/`VSYNC`/`PIPESRC`/`PIPECONF`)
and requires the selected connector to be HDMIB on DDI B with transcoder A
routed to port B, the DDI buffer enabled and a valid non-NONE port clock
selection. A display-owned system-memory domain is registered for display
role BOs. Commits validate that the plane/head is the selected connector and
that the requested mode and stride match the captured active pipe mode, bind
the BO pages, save and replace the firmware display surface's existing
contiguous GGTT PTE range, and on a display taskq program `TRANS_CLK_SEL_A`,
`TRANS_DDI_FUNC_CTL_A` (HDMI/8bpc/port B), `DDI_BUF_CTL_B`, pipe timing,
`PIPECONF`, and primary plane `DSPSTRIDE`/`DSPSIZE`/`DSPOFFSET`/`DSPADDR`/
`DSPSURF`/`DSPCNTR`. On replacement the same fixed surface range is
rewritten after saving the current PTEs for rollback; on failure the saved
PTEs are restored, and on disable/reset/shutdown the plane is disabled and
the original firmware PTEs are restored. `gate_f_igfx_scanout` exercises validate-only mode
discovery, negative layout rejection, commit/replacement/disable/reset fences
and owner scanout state. The implementation deliberately reuses the
firmware-programmed pipe timing and shared clock/PLL frequency; PLL
reprogramming, HDMI link retraining, audio/infoframes, full modeset scaling
and console recovery remain unimplemented. An approved run then passed (`rc=0`) with
`gate-f-igfx-scanout: ok mode=1920x1080`: three real scanout commits completed
on the HDMIB/DDI B/transcoder A path and the replacement/disable/reset release
fences and owner scanout state matched. The run did not visually inspect the
HDMI output (host is SSH-only) and did not reprogram PLL/clock or retrain the
link; this is restricted scanout programming and core lifecycle evidence, not
full `I02`/`C10` acceptance.

After renaming the shared module/headers/identifiers to `gdi` and making the
synthetic `vgfx`/`vgfxd`/`vgfxa` providers test-only, an approved
`./run-tests.sh --igfx` revalidation passed (`rc=0`): the synthetic suite,
`gate-f-igfx-display: ok connectors=4` and
`gate-f-igfx-scanout: ok mode=1920x1080` all passed, with accelerator jobs
166/169/180 completing and scanout commits 83/84/85 on HDMIB/DDI B/transcoder
A. The test-only providers were built from the build tree, staged temporarily
and removed by cleanup; no `vgfx*` or `igfx` host artifacts remained. An
initial revalidation attempt exposed that after removing `vgfx*` from the
installed driver set, the test harness had to attach the `gfx` shim
(`devfsadm -i gfx`) before loading providers; moving that step before provider
loading fixed the harness.

The restricted scanout recovery path now captures and restores all display
registers changed by commit (including `DSPCNTR`, stride/size/position/offset/
address/surface, pipe timing/`PIPECONF`, gamma, transcoder/DDI and DDI buffer
state) and verifies GGTT PTE and register readback. A failed restore keeps
scanout active and returns `EIO` rather than releasing storage that hardware
may still reference. `gate_f_igfx_recovery` exercises disable, reset and
power-off recovery; the `--igfx` harness additionally leaves scanout active
while detaching and unloading `igfx`, then requires a successful kernel
`display restore ok` log with no restore failure. Visual console/panel
observation remains a manual check and cannot be proven by an SSH-only run;
the automated recovery test covers register/PTE restoration and lifecycle
state, not visual output. The manual observation method is an operator check
at the local display or serial/console: confirm the firmware/`vgatext`
console is visible and responsive after the recovery run; an SSH-only run
must record that observation as not performed rather than infer it from
register readback.

An approved `./run-tests.sh --igfx` run passed (`rc=0`) with the synthetic
suite, `gate-f-igfx-display: ok connectors=4`,
`gate-f-igfx-scanout: ok mode=1920x1080`,
`gate-f-igfx-recovery: ok disable reset power` and
`gate-f-igfx-recovery: ok withdrawal`. Scanout commits 83 through 90 used
mode 1920x1080, stride `0x1e00`, `dspcntr=0x84000000`, `surflive=0x20`,
`ddi_buf=0x80000000` and `trans=0x90030000`. The kernel logged seven
successful restores (`count=1` through `count=7`) with restored
`dspcntr=0x0`, `surf=0x0` and all 2025 firmware PTEs read back matching, with
no restore mismatch or failure. The live-withdrawal mode detached and unloaded
`igfx` while scanout was active, observed the core release fence and logged
restore `count=7`; cleanup left no `vgfx*` or `igfx` host artifacts. An initial
run passed all tests but the harness's dmesg line-slicing check missed the new
restore message because the kernel log ring wrapped; the harness now compares
restore-ok and restore-failure occurrence counts and the rerun passed. Visual
console/panel observation was not performed on the SSH-only host and remains a
manual check; the automated result is register/PTE restoration and lifecycle
evidence, not visual console acceptance.

P0.2 mode discovery is implemented and hardware-validated: EDID base-block
detailed timings are parsed into explicit `gdi_display_mode_desc_t` timing
records, stored per connector, and exposed through the new
`GDI_IOC_DISPLAY_MODES` query and `gdo_get_modes` display-provider callback
(provider ops version 2). The parser accepts progressive
digital-separate-sync detailed timings up to 4096x2160 and rejects
malformed/out-of-range descriptors; it does not infer standard or
extension-block modes. An approved `./run-tests.sh --igfx` run passed
(`rc=0`) with `gate-f-igfx-modes: ok connectors=4 modes=2
preferred=1920x1080@60`; the synthetic negative checks for wrong-node,
malformed-header and invalid-connector mode queries also passed. HDMIB EDID
reported two detailed timings: mode 0 `1920x1080@60 clock=148500kHz
htotal=2200 vtotal=1125 flags=0xe` (preferred, positive H/V sync) and mode 1
`1366x768@60 clock=85500kHz htotal=1792 vtotal=798 flags=0x6` (positive H/V
sync). P0.2b real modesetting is implemented and hardware-validated:
`gdps_mode_id` selects an explicit EDID mode; the provider calculates and
programs KBL DPLL1/WRPLL parameters with lock polling, DDI B buffer
translation/CHICKEN_TRANS/clock sequencing, EDID-derived pipe/transcoder/plane
timing and AVI/GCP infoframes. Commit workers snapshot the prior register
state and restore it plus saved PTEs on programming failure. An approved
`./run-tests.sh --igfx` run passed (`rc=0`) for both the full and
display-only cycles with `gate-f-igfx-modeset: ok modes=2
first=1920x1080 second=1366x768`. Both cycles switched preferred ->
alternate -> preferred: 148.5 MHz used DPLL1 CFGCR1/2
`0x80400173/0x3a5`, 85.5 MHz used `0x80400164/0x5a5`; both used
`DPLL_CTRL1=0x845`, `DPLL_CTRL2=0xa00018`, `ddi_buf=0x89000000`,
`dspcntr=0x84000000` and `trans=0x90030000`. Each cycle logged 17 successful
firmware restores (2025 PTEs matching, no restore mismatch/failure),
including live withdrawal. An initial run completed all tests but its
restore delta failed because the kernel ring wrapped between snapshots; the
harness now compares the latest restore counters. A second approved run also
passed (`rc=0`) with the same preferred/alternate transitions and 17
successful restores per cycle. Hotplug polling and core connector-status
notifications are implemented and hardware-validated for the non-disruptive
path: an approved `./run-tests.sh --igfx` run passed (`rc=0`) with
`gate-f-igfx-hotplug: ok connectors=4 connected=1 modes=2` in both the full
and display-only cycles, and all existing modeset/scanout/recovery tests still
passed with 17 restores per cycle. `bringup_hotplug=1` polls the selected
connector's EDID, emits `GDI_DISPLAY_EVENT_CONNECTOR_CHANGED` with
topology-generation updates, and quiesces/release-fences an active scanout on
disconnect; core disconnect also terminalizes pending/active commits for the
connector. `gate_f_igfx_hotplug --wait` (wrapped by
`run-tests.sh --igfx-hotplug-wait`) holds an active scanout and verifies
disconnect events/release/scanout loss/mode clearing/validation rejection,
then reconnect event, restored modes and fresh scanout commit. Physical
unplug/reconnect hardware validation passed
(`gate-f-igfx-hotplug: ok disconnect reconnect scanout modes=2`): disconnect
logged `reason=nak` with 2025 PTEs restored, reconnect restored `modes=2`,
and a fresh 1920x1080 scanout commit/restore passed. Combined display +
accelerator lifecycle validation is implemented in `gate_f_igfx_combined`:
cross-role BO consumption, concurrent scanout/jobs, both cross-role fence
chains, independent role resets, display owner close with pending render work,
accounting cleanup, repeated full attach/lifecycle cycles and live combined
withdrawal. An approved `./run-tests.sh --igfx` run passed (`rc=0`):
`gate-f-igfx-combined: ok scanout jobs fences reset close` passed in the full
and repeated full cycles, `gate-f-igfx-combined: ok withdrawal` passed during
live combined unload, 43 display restores succeeded with zero
failures/mismatches, and two accelerator resets succeeded (`faults=0`). The
first attempt exposed a test provider-name expectation bug fixed in
`7a7a2fd`. Manual visual observation with an operator at the physical display
(Samsung T24C550) confirmed preferred 1920x1080 solid-color scanout and
console restoration after disable, reset and live unload, but exposed an
alternate 1366x768 visual artifact (green/black stripes while the monitor OSD
reported 1366x768@60). Pipe disable/enable sequencing and Linux-matching AVI
InfoFrame checksum/VIC/aspect/scan fields plus full 32-byte DIP payload
programming were implemented; revalidation on the T24C550 still showed the 1366x768 stripe artifact; a
cross-check against Linux or another source/sink is needed to distinguish sink
behavior from an igfx difference. A full `./run-tests.sh --igfx` regression
run after these changes passed (`rc=0`) across full, repeated-full and
display-only cycles, with 43 successful display restores, zero restore
failures/mismatches, zero pipe-off timeouts and two successful accelerator
resets. HDMI audio is explicitly outside this restricted display-only path
because no HDA audio stack is integrated. Display-side audio groundwork is
implemented without `audiohd`: `gdi` ops v4 adds `gdo_get_audio` and
`GDI_IOC_DISPLAY_AUDIO` with core ELD validation; `igfx_edid` parses CEA audio
data/speaker/HDMI-VSDB blocks and builds a CEA-861D ELD; `igfx` reads the first
CEA extension via GMBUS, stores per-connector audio/ELD state, exposes it
through the query and clears it on disconnect; `gate_f_igfx_edid` and
`gate_e_display` cover the synthetic contract.  An approved
`./run-tests.sh --igfx` run passed (`rc=0`) with
`gate-f-igfx-edid: ok sads=2 eld=36` and
`gate-f-igfx-audio: ok connectors=4 audio=1 sads=1 eld=32` in both full and
display-only cycles; the HDMIB kernel log reported
`audio=present sads=1 eld=32`, with 43 successful display restores, zero
failures/mismatches, zero pipe-off timeouts and two accelerator resets.  GDI
audio consumer registration/binding and display-provider enable/disable
callbacks are implemented in core (`gdi_audio.h`, display ops v5) with a
synthetic `vgfx` attach-time self-test.  An approved `./run-tests.sh --igfx`
run passed (`rc=0`) with the synthetic consumer self-test executing during
`vgfx`/`vgfxd` module load, all existing tests passing, and
`gate-f-igfx-audio: ok connectors=4 audio=1 sads=1 eld=32` in full and
display-only cycles (43 restores, zero failures/mismatches, zero pipe-off
timeouts, two accelerator resets).  `igfx` GPU display-audio register
programming and `igfx` audio enable/disable callbacks are implemented behind
`bringup_audio=1` with
`HSW_AUD_PIN_ELD_CP_VLD`/`HSW_AUD_CFG_A`/`HSW_AUD_M_CTS_ENABLE_A`
programming, display snapshot/restore/rollback coverage and a one-shot
`bringup_audio_selftest=1` 48 kHz stereo probe after the first successful
scanout commit; `run-tests.sh --igfx` enables the properties and checks
selftest logs.  An approved `./run-tests.sh --igfx` run passed (`rc=0`):
selftest logged `igfx: audio selftest ok count=1` in full, repeated-full and
display-only cycles; HDMIB firmware audio state was
`cfg=0x70fa60 mcts=0x0 pin=0x0`, enable programmed
`aud_cfg=0x79fa60 mcts=0x0 pin=0x4` for 48 kHz stereo and disable restored
`pin=0x0`; 43 display restores succeeded with zero failures/mismatches, zero
audio readback/selftest failures, zero pipe-off timeouts and two accelerator
resets.  Actual `audiohd` consumer integration and HDMI playback remain
unimplemented.

P0.3 display lifecycle hardening is implemented and hardware-validated:
`run-tests.sh --igfx` runs a second display-only attach (`bringup_display=1`
only, no accelerator/self-test properties) and fails if a render node is
published, then exercises display, mode, scanout and recovery tests on that
display-only node. An approved run passed (`rc=0`): the full cycle and the
display-only cycle each completed all tests, the display-only attach published
only the display node and its dmesg showed no blitter self-test, MSI setup or
accelerator-provider registration, and host cleanup left no `vgfx*`/`igfx`
artifacts. `gate_f_igfx_recovery` also ran repeated enable/disable cycles,
checked replacement failure rollback using controlled
`GDI_DISPLAY_COMMIT_FLAG_TEST_FAIL` injection (commits 91 and 109; a
rollback-path test hook, not hardware fault evidence), and verified display BO
accounting returned to the pre-BO baseline after releasing all commit/fence/BO
objects. Both cycles logged 16 successful display restores with matching
2025-page PTE readback and no restore mismatch/failure.

## Blockers and risks

- **Hardware runtime approval:** loading any kernel module and running hardware
  tests requires explicit approval; `vgatext` console contention makes the
  first load/recovery procedure especially important. The current `igfx`
  probe skeleton is compile-only, has no runtime evidence and has no automatic
  driver alias.
- **Recovery model:** a kernel driver must not self-unload on a timer; module
  unload is a userland `modunload` operation and a wedged/panicked kernel or
  lost console cannot run an in-kernel timer. Recovery must be external: do
  not auto-bind the probe, load/bind only from a session with serial or
  network console access and a known-good boot environment, and be prepared
  to detach/unload from that session or reboot into the previous environment.
  With the GPU left unbound and SSH available, the probe now has a verified
  detach/unload cycle using `devctl` offline plus `modunload`; this does not
  replace boot/console recovery for future MMIO/GPU programming stages.
  A userland watchdog around an approved hardware experiment can schedule
  detach/unload while the OS is responsive, but it is not a substitute for
  boot/console recovery.
- **Probe module scope:** the restricted driver maps BAR0/BAR2/BAR4, validates
  the exact vendor/device ID plus BAR sizes, exercises forcewake/status and a
  property-gated restricted blitter path, and publishes a restricted
  accelerator role only when explicitly configured; restricted persistent
  per-VM PPGTT execution and provider reset/wedged-role handling are
  validated, while full GPUVM isolation/security, command validation, full
  fault containment and display programming remain for later stages.
  Accelerator isolation/gating hardening is implemented pending hardware
  validation: provider descriptor version 5 adds an explicit
  `GDI_ACCEL_PROVIDER_FLAG_UNPRIVILEGED_SUBMIT` opt-in checked against
  `drv_priv(9F)` by core; `igfx` advertises it for the fixed kernel-built
  blitter path, validates job/BO/VM descriptor invariants, supports a
  controlled `GDI_JOB_FLAG_TEST_FAULT` engine-fault injection, serializes reset
  against the job worker, and marks the role wedged on unsafe engine-stop
  failure. `gate_f_igfx_isolation` covers multi-VM same-VA isolation, BO
  aliasing, fault recovery, pending handle destruction and unprivileged
  submission.
- **Display output path:** VBT/BDB child topology is recorded from the
  OpRegion and the restricted display provider exposes it on hardware. After
  correcting GMBUS to PCH offsets, a valid EDID was detected on HDMIB (DPA
  timeout, DPC NAK, DPD timeout), confirming a connected HDMI path candidate.
  That run also exposed an accelerator BCS-interrupt regression from GMBUS
  interrupt masking; masking/clearing display/PCH interrupt status/mask
  registers around restricted GT interrupt setup fixed it and was
  hardware-validated with all accelerator jobs completing. HDMIB is the
  connected HDMI candidate; the read-only DDI/HDMI path probe was
  hardware-validated (HDMIB on DDI B with buffer enabled and transcoder A
  configured; DPC/DPD disabled). Restricted HDMIB/DDI B/transcoder A scanout
  commit programming was hardware-validated (`gate_f_igfx_scanout: ok
  mode=1920x1080`; commit/replacement/disable/reset release and owner scanout
  state passed; no visual output check). Real display modesetting is
  hardware-validated; hotplug polling/notifications are implemented pending
  hardware validation; HDMI audio is unsupported in the restricted path and
  visual verification/console recovery remain manual checks.
- **Other Gate F targets:** NVIDIA Turing, VirtualBox and ARM hardware are
  unavailable/not selected; they remain BLOCKED and cannot be substituted by
  synthetic results.
- **Firmware and register documentation:** GuC/HuC dependencies, if needed,
  require pinned provenance; Gen9.5 register definitions must be cross-checked
  against public PRM and validated on hardware rather than copied from Linux
  DRM.
- **Reset and isolation:** a restricted GPU experiment must not allow arbitrary
  user commands or stale DMA; failed reset must retain/quarantine storage and
  report a wedged role rather than reclaiming memory.

## Planned validation commands and result recording

Read-only target inspection is listed in `docs/gfx/targets.md`. With
`bringup_provider=1`, the dedicated provider-registration contract is
`gate_f_igfx_provider <render-node>` and `gate_f_igfx_job <render-node>`;
they are not part of the default synthetic suite because they require the
attached hardware. The job test is the restricted I01 data-path
contract (CPU pattern in a core BO, GPU blitter store, core fence wait, CPU
readback) and its runtime result was recorded above. Each hardware result must
record: commit, target profile, provider role scope, firmware state, test
command, seed (if any), expected output, observed result, logs, and
PASS/FAIL/BLOCKED/UNSUPPORTED status. Synthetic `vgfx` results do not count as
Gate F evidence.


## Expanded display breadth implementation checkpoint

Implemented but not yet hardware-validated: per-head/per-plane display backend
state, three planes per head, multi-head pipe/transcoder/DPLL assignment,
Gen9.5 universal-plane and cursor programming, scaler/rotation/alpha/z-order,
extended RGB/YCbCr formats, generalized HDMI AVI/GCP/HDR DIP generation,
expanded EDID/CEA/DisplayID capability parsing, VRR capability gating and
DP/eDP/MST/DSC programming helpers. `gate_f_igfx_display_features` was added
for runtime validation of the new topology and multi-plane path. An approved `./run-tests.sh --igfx` runtime run passed (`rc=0`) with
`gate-f-igfx-display-features: ok planes=15 commit=1920x1080`,
`gate-f-igfx-display-full: ok connectors=5 modes=9 commit=1920x1080`, 58
display restores with zero failures/mismatches, zero pipe-off timeouts, three
audio selftests and clean host teardown. Visual/sink-dependent HDR/VRR/DP/MST/
DSC validation remains pending or capability-gated.


## Accelerator `I01` hardening implementation checkpoint

Implemented job cancellation and timeout UAPI/core/provider handling,
stuck-job cancel/timeout support, failed-reset wedging and reset recovery,
active-job VM mapping protection, PPGTT allocation rollback with controlled
fault-injection hook, multi-process GPUVM isolation tests, and active-scanout
fault-containment/reset-stress tests. Static validation passed and an approved
`./run-tests.sh --igfx` runtime run passed (`rc=0`) with
`gate-f-igfx-cancel: ok cancel timeout wedged reset`,
`gate-f-igfx-gpuvm: ok multiclient alias readonly busy fault limit`,
`gate-f-igfx-fault-scanout: ok fault timeout wedged reset scanout`,
`gate-f-igfx-reset-stress: ok cycles=10 faults=10 timeouts=10`, 59 display
restores with zero failures/mismatches, three audio selftests and clean host
teardown.
