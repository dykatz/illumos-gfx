/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 */

/* Copyright 2026 Dylan Katz */

/*
 * Minimal Intel Gen9.5 (Kaby Lake) register definitions used by the
 * restricted bring-up path.  Register offsets and bit meanings are derived
 * from the public Intel Gen9.5 PRM and cross-checked against the Linux i915
 * source as a semantic reference; no Linux implementation code is copied.
 */

#ifndef _IGFX_REG_H
#define	_IGFX_REG_H

/*
 * PCI configuration space.
 */
#define	IGFX_PCI_GMCH_CTRL		0x50
#define	IGFX_GMCH_GGMS_SHIFT		6
#define	IGFX_GMCH_GGMS_MASK		0x3

/*
 * Gen9 forcewake domains.  Forcewake set/ack registers use the standard
 * masked-write format: bits 31:16 select the mask and bits 15:0 hold the
 * value.  Bit 0 is the kernel request/acknowledge bit.
 */
#define	IGFX_FW_SET_GT			0x0a188
#define	IGFX_FW_ACK_GT			0x130044
#define	IGFX_FW_SET_RENDER		0x0a278
#define	IGFX_FW_ACK_RENDER		0x0d84
#define	IGFX_FW_SET_MEDIA		0x0a270
#define	IGFX_FW_ACK_MEDIA		0x0d88
#define	IGFX_FW_KERNEL			(1U << 0)
#define	IGFX_FW_KERNEL_FALLBACK		(1U << 15)
#define	IGFX_FW_MASKED_SET(bit)		(((bit) << 16) | (bit))
#define	IGFX_FW_MASKED_CLEAR(bit)	(((bit) << 16))

/*
 * GT status and display/GTT configuration registers.
 */
#define	IGFX_GT_THREAD_STATUS		0x13805c
#define	IGFX_GT_THREAD_STATUS_CORE_MASK	0x7
#define	IGFX_GT_CORE_STATUS		0x138060
#define	IGFX_PWRGT_DOMAIN_STATUS	0x0a2a0
#define	IGFX_PWRGT_MEDIA_STATUS_MASK	(1U << 0)
#define	IGFX_PWRGT_RENDER_STATUS_MASK	(1U << 1)
#define	IGFX_STOLEN_RESERVED		0x1082c0
#define	IGFX_STOLEN_RESERVED_ENABLE	(1U << 0)
#define	IGFX_STOLEN_RESERVED_ADDR_MASK	(0xfffU << 20)
#define	IGFX_STOLEN_RESERVED_SIZE_MASK	(3U << 7)
#define	IGFX_GGC			0x108040

/*
 * Gen6+ GT reset register.  Used only as a recovery fallback when the
 * blitter engine fails to stop after a timeout.
 */
#define	IGFX_GEN6_GDRST			0x941c
#define	IGFX_GEN6_GRDOM_FULL		(1U << 0)
#define	IGFX_GEN6_GRDOM_RENDER		(1U << 1)
#define	IGFX_GEN6_GRDOM_MEDIA		(1U << 2)
#define	IGFX_GEN6_GRDOM_BLT		(1U << 3)
#define	IGFX_GEN6_GRDOM_VECS		(1U << 4)
#define	IGFX_GEN9_GRDOM_GUC		(1U << 5)

/*
 * Register access timeout for forcewake acknowledgement.
 */
#define	IGFX_FW_POLL_USECS		10
#define	IGFX_FW_POLL_MAX		5000

/*
 * Gen9 fixed engines: blitter (BCS), render (RCS), video decode (VCS) and
 * video enhancement (VECS) MMIO and execlists registers.  All engines use
 * the same per-engine register layout; only the MMIO base, GT interrupt
 * bank bit and reset bit differ.
 */
#define	IGFX_BLT_MMIO_BASE		0x22000
#define	IGFX_RENDER_MMIO_BASE		0x02000
#define	IGFX_VIDEO_DECODE_MMIO_BASE	0x12000
#define	IGFX_VIDEO_ENHANCE_MMIO_BASE	0x1a000
#define	IGFX_ENGINE_BCS			0U
#define	IGFX_ENGINE_RCS			1U
#define	IGFX_ENGINE_VCS			2U
#define	IGFX_ENGINE_VECS		3U
#define	IGFX_ENGINE_COUNT		4U
#define	IGFX_ENGINE_NONE		0xffffffffU
#define	IGFX_RING_CONTEXT_CONTROL(base)	((base) + 0x244)
#define	IGFX_RING_RPCS(base)		((base) + 0xc8)
#define	IGFX_RING_TAIL(base)		((base) + 0x30)
#define	IGFX_RING_HEAD(base)		((base) + 0x34)
#define	IGFX_RING_START(base)		((base) + 0x38)
#define	IGFX_RING_CTL(base)		((base) + 0x3c)
#define	IGFX_RING_HWS_PGA(base)		((base) + 0x80)
#define	IGFX_RING_MI_MODE(base)		((base) + 0x9c)
#define	IGFX_RING_IMR(base)		((base) + 0xa8)
#define	IGFX_RING_EIR(base)		((base) + 0xb0)
#define	IGFX_RING_EMR(base)		((base) + 0xb4)
#define	IGFX_RING_ESR(base)		((base) + 0xb8)
#define	IGFX_RING_ELSP(base)		((base) + 0x230)
#define	IGFX_RING_PDP_LDW(base, n)	((base) + 0x270 + ((n) * 8))
#define	IGFX_RING_PDP_UDW(base, n)	((base) + 0x270 + ((n) * 8) + 4)
#define	IGFX_RING_MODE_GEN7(base)	((base) + 0x29c)
#define	IGFX_RING_CONTEXT_STATUS_PTR(base)	((base) + 0x3a0)
#define	IGFX_RING_ACTHD(base)		((base) + 0x74)
#define	IGFX_RING_INSTDONE(base)	((base) + 0x6c)
#define	IGFX_RING_IPEIR(base)		((base) + 0x64)
#define	IGFX_RING_IPEHR(base)		((base) + 0x68)
#define	IGFX_RING_ESR_ERROR_MASK	0x0000ffffU

/*
 * Gen8+ GT interrupt controller registers.  Bank 0 carries RCS/BCS user
 * interrupts, bank 1 carries VCS0/VCS1 and bank 3 carries VECS.
 */
#define	IGFX_GEN8_MASTER_IRQ		0x44200
#define	IGFX_GEN8_MASTER_IRQ_CONTROL	(1U << 31)
#define	IGFX_GEN8_GT_IMR(bank)		(0x44304U + ((bank) * 0x10U))
#define	IGFX_GEN8_GT_IIR(bank)		(0x44308U + ((bank) * 0x10U))
#define	IGFX_GEN8_GT_IER(bank)		(0x4430cU + ((bank) * 0x10U))
#define	IGFX_GEN8_GT_IMR0		IGFX_GEN8_GT_IMR(0)
#define	IGFX_GEN8_GT_IIR0		IGFX_GEN8_GT_IIR(0)
#define	IGFX_GEN8_GT_IER0		IGFX_GEN8_GT_IER(0)
#define	IGFX_GT_IRQ_BANK_COUNT		4U
#define	IGFX_GT_BCS_USER_IRQ		(1U << 16)
#define	IGFX_GT_RCS_USER_IRQ		(1U << 0)
#define	IGFX_GT_VCS_USER_IRQ		(1U << 0)
#define	IGFX_GT_VECS_USER_IRQ		(1U << 0)
#define	IGFX_GT_USER_IRQ_MASK		\
	(IGFX_GT_BCS_USER_IRQ | IGFX_GT_RCS_USER_IRQ)

#define	IGFX_RING_VALID			(1U << 0)
#define	IGFX_RING_STOP			(1U << 8)
#define	IGFX_RING_MODE_IDLE		(1U << 9)
#define	IGFX_RUN_LIST_ENABLE		(1U << 15)
#define	IGFX_CTX_INHIBIT_SYN_SWITCH	(1U << 3)
#define	IGFX_CTX_RESTORE_INHIBIT	(1U << 0)
#define	IGFX_CTX_SAVE_INHIBIT		(1U << 2)
#define	IGFX_CTX_RS_CTX_ENABLE		(1U << 1)
#define	IGFX_MASKED_FIELD(mask, val)	(((mask) << 16) | (val))
#define	IGFX_MASKED_ENABLE(bit)		IGFX_MASKED_FIELD((bit), (bit))
#define	IGFX_MASKED_DISABLE(bit)	IGFX_MASKED_FIELD((bit), 0)

/*
 * Gen8+ GGTT layout: GTTMMADR is 16 MiB; PTEs start at 8 MiB and are 8 bytes
 * each.  GFX_FLSH_CNTL_GEN6 is in the display MMIO range.
 */
#define	IGFX_GGTT_PTE_OFFSET		0x00800000
#define	IGFX_GGTT_FLUSH			0x00101008
#define	IGFX_GGTT_FLUSH_EN		(1U << 0)
#define	IGFX_GGTT_PAGE_PRESENT		1ULL
#define	IGFX_GGTT_GUARD_PAGES		4096U
#define	IGFX_GGTT_JOB_MAX_PAGES		9U
#define	IGFX_GGTT_MAX_MAP_PAGES		4096U
#define	IGFX_DISPLAY_MAX_PAGES		IGFX_GGTT_MAX_MAP_PAGES
#define	IGFX_SELFTEST_PAGES		IGFX_GGTT_JOB_MAX_PAGES
#define	IGFX_SELFTEST_SIZE		(IGFX_SELFTEST_PAGES * 4096)
#define	IGFX_SELFTEST_HWS_OFF		0x0000
#define	IGFX_SELFTEST_CTX_OFF		0x1000
#define	IGFX_SELFTEST_RING_OFF		0x3000
#define	IGFX_SELFTEST_BATCH_OFF		0x7000
#define	IGFX_SELFTEST_DEST_OFF		0x8000
#define	IGFX_SELFTEST_RING_SIZE		0x4000
#define	IGFX_SELFTEST_PATTERN		0x5a5a1234U

/*
 * Gen9 non-render (BCS/VCS/VECS) logical context and scratch layout.  Each
 * XCS context image is two pages (per-process HWS page followed by the
 * register-state page).
 */
#define	IGFX_XCS_CONTEXT_PAGES		2U
#define	IGFX_XCS_HWS_OFF		0x00000U
#define	IGFX_XCS_CTX_OFF		0x01000U
#define	IGFX_XCS_RING_OFF		0x03000U
#define	IGFX_XCS_RING_SIZE		0x4000U
#define	IGFX_XCS_BATCH_OFF		0x07000U
#define	IGFX_XCS_DEST_OFF		0x08000U
#define	IGFX_XCS_SCRATCH_PAGES		9U

/*
 * Gen9 render engine (RCS) logical context and scratch layout.  The render
 * context image is 22 pages on Gen9 (per-process HWS page followed by the
 * register-state page and hardware save/restore space).  The BCS context is
 * 2 pages; the extra RCS pages keep context save/restore within the mapped
 * GGTT range.
 */
#define	IGFX_RCS_CONTEXT_PAGES		22U
#define	IGFX_RCS_HWS_OFF		0x00000U
#define	IGFX_RCS_CTX_OFF		0x01000U
#define	IGFX_RCS_RING_OFF		0x17000U
#define	IGFX_RCS_RING_SIZE		0x4000U
#define	IGFX_RCS_BATCH_OFF		0x1b000U
#define	IGFX_RCS_DEST_OFF		0x1c000U
#define	IGFX_RCS_SCRATCH_PAGES		29U
/*
 * Engine scratch must hold the fixed context/ring/destination pages plus a
 * maximum-size command buffer and its kernel completion tail.
 */
#define	IGFX_ENGINE_SCRATCH_MAX_PAGES	(IGFX_RCS_SCRATCH_PAGES + 17U)

/*
 * Kaby Lake GT2 render power/clock state (RPCS) request for full enablement:
 * 3 slices, 6 subslices, 4 EUs per subslice.
 */
#define	IGFX_RCS_RPCS_SLICES		3U
#define	IGFX_RCS_RPCS_SUBSLICES		6U
#define	IGFX_RCS_RPCS_EUS_PER_SS	4U
#define	IGFX_GEN8_RPCS_ENABLE		(1U << 31)
#define	IGFX_GEN8_RPCS_S_CNT_ENABLE	(1U << 18)
#define	IGFX_GEN8_RPCS_S_CNT_SHIFT	15U
#define	IGFX_GEN8_RPCS_SS_CNT_ENABLE	(1U << 11)
#define	IGFX_GEN8_RPCS_SS_CNT_SHIFT	8U
#define	IGFX_GEN8_RPCS_EU_MAX_SHIFT	4U
#define	IGFX_GEN8_RPCS_EU_MIN_SHIFT	0U

/*
 * Gen8+ 3-level PPGTT (VA < 1 GiB uses PDP0).  LRC context state dword
 * offsets for PDP0 upper/lower base address.
 */
#define	IGFX_PPGTT_MAX_VA		(1ULL << 30)
#define	IGFX_PPGTT_PDE_COUNT		512U
#define	IGFX_VM_MAX_MAP_PAGES		IGFX_GGTT_JOB_MAX_PAGES
#define	IGFX_PPGTT_PAGE_PRESENT		1ULL
#define	IGFX_PPGTT_PAGE_RW		2ULL
#define	IGFX_LRC_PPHWSP_SCRATCH_ADDR	0x0d0U

/*
 * Gen8+ MI command encodings used by the restricted blitter self-test.
 */
#define	IGFX_MI_INSTR(op, flags) \
	(((uint32_t)(op) << 23) | (uint32_t)(flags))
#define	IGFX_MI_NOOP			IGFX_MI_INSTR(0x00, 0)
#define	IGFX_MI_USER_INTERRUPT		IGFX_MI_INSTR(0x02, 0)
#define	IGFX_MI_ARB_ON_OFF		IGFX_MI_INSTR(0x08, 0)
#define	IGFX_MI_ARB_ENABLE		(1U << 0)
#define	IGFX_MI_ARB_DISABLE		(0U << 0)
#define	IGFX_MI_ARB_CHECK		IGFX_MI_INSTR(0x05, 0)
#define	IGFX_MI_BATCH_BUFFER_END	IGFX_MI_INSTR(0x0a, 0)
#define	IGFX_MI_BATCH_BUFFER_START_GEN8	IGFX_MI_INSTR(0x31, 1)
#define	IGFX_MI_STORE_DWORD_IMM_GEN4	IGFX_MI_INSTR(0x20, 2)
#define	IGFX_MI_USE_GGTT		(1U << 22)
#define	IGFX_MI_LOAD_REGISTER_IMM(n)	\
	(IGFX_MI_INSTR(0x22, 2 * (n) - 1) | (1U << 12))
#define	IGFX_MI_FLUSH_DW		IGFX_MI_INSTR(0x26, 2)
#define	IGFX_MI_FLUSH_DW_STORE_INDEX	(1U << 21)
#define	IGFX_MI_INVALIDATE_TLB		(1U << 18)
#define	IGFX_MI_FLUSH_DW_OP_STOREDW	(1U << 14)

/*
 * Display GMBUS registers used for read-only EDID connector probing.
 * On PCH-split display platforms (including Kaby Lake) GMBUS lives in the
 * PCH display register window at 0xc5100, not the CPU display window at
 * 0x5100.  GMBUS port select values match the VBT child ddc_pin values.
 */
#define	IGFX_GMBUS0			0xc5100
#define	IGFX_GMBUS_RATE_100KHZ		(0U << 8)
#define	IGFX_GMBUS1			0xc5104
#define	IGFX_GMBUS_SW_CLR_INT		(1U << 31)
#define	IGFX_GMBUS_SW_RDY		(1U << 30)
#define	IGFX_GMBUS_CYCLE_WAIT		(1U << 25)
#define	IGFX_GMBUS_CYCLE_INDEX		(2U << 25)
#define	IGFX_GMBUS_CYCLE_STOP		(4U << 25)
#define	IGFX_GMBUS_BYTE_COUNT_SHIFT	16
#define	IGFX_GMBUS_SLAVE_INDEX_SHIFT	8
#define	IGFX_GMBUS_SLAVE_ADDR_SHIFT	1
#define	IGFX_GMBUS_SLAVE_READ		(1U << 0)
#define	IGFX_GMBUS2			0xc5108
#define	IGFX_GMBUS_HW_WAIT_PHASE	(1U << 14)
#define	IGFX_GMBUS_STALL_TIMEOUT	(1U << 13)
#define	IGFX_GMBUS_HW_RDY		(1U << 11)
#define	IGFX_GMBUS_SATOER		(1U << 10)
#define	IGFX_GMBUS_ACTIVE		(1U << 9)
#define	IGFX_GMBUS3			0xc510c
#define	IGFX_GMBUS4			0xc5110
#define	IGFX_GMBUS_IDLE_EN		(1U << 2)
#define	IGFX_GMBUS_HW_WAIT_EN		(1U << 1)
#define	IGFX_GMBUS_HW_RDY_EN		(1U << 0)
#define	IGFX_GMBUS5			0xc5120

/*
 * Display/PCH interrupt status and mask registers.  The igfx restricted
 * bring-up only enables the GT BCS user interrupt; display/PCH interrupts
 * (including GMBUS completion) must be masked and cleared so unclaimed
 * display events cannot interfere with GT interrupt delivery.
 */
#define	IGFX_DEIMR			0x44004
#define	IGFX_DEIIR			0x44008
#define	IGFX_DEIER			0x4400c
#define	IGFX_SDEIMR			0xc4004
#define	IGFX_SDEIIR			0xc4008
#define	IGFX_SDEIER			0xc400c
#define	IGFX_SDE_GMBUS_CPT		(1U << 17)
#define	IGFX_SDE_GMBUS			(1U << 24)

/*
 * DDI/HDMI path registers used for read-only connected-output path probing.
 * DDI ports A..F use a 0x100 stride starting at 0x64000; the transcoder DDI
 * function control registers are at 0x60400/0x61400 for transcoders A/B.
 */
#define	IGFX_DDI_BUF_CTL(port)		(0x64000U + ((uint32_t)(port) * 0x100U))
#define	IGFX_DDI_BUF_CTL_ENABLE		(1U << 31)
#define	IGFX_DDI_BUF_TRANS_SELECT(n)	((uint32_t)(n) << 24)
#define	IGFX_DDI_BUF_EMP_MASK		(0xfU << 24)
#define	IGFX_DDI_BUF_IS_IDLE		(1U << 7)
#define	IGFX_DDI_BUF_TRANS_LO(port, i)			\
	(0x64e00U + ((uint32_t)(port) * 0x60U) + ((uint32_t)(i) * 8U))
#define	IGFX_DDI_BUF_TRANS_HI(port, i)			\
	(IGFX_DDI_BUF_TRANS_LO((port), (i)) + 4U)
#define	IGFX_DISPIO_CR_TX_BMU_CR0	0x6c00cU
#define	IGFX_BALANCE_LEG_SHIFT(port)	(8U + 3U * (port))
#define	IGFX_BALANCE_LEG_MASK(port)	(7U << IGFX_BALANCE_LEG_SHIFT(port))
#define	IGFX_BALANCE_LEG_DISABLE(port)	(1U << (23U + (port)))
#define	IGFX_DP_TP_CTL(port)		(0x64040U + ((uint32_t)(port) * 0x100U))
#define	IGFX_DP_TP_CTL_ENABLE		(1U << 31)
#define	IGFX_TRANS_DDI_FUNC_CTL_A	0x60400U
#define	IGFX_TRANS_DDI_FUNC_CTL_B	0x61400U
#define	IGFX_TRANS_DDI_FUNC_ENABLE	(1U << 31)
#define	IGFX_TRANS_DDI_PORT_MASK	(7U << 28)
#define	IGFX_TRANS_DDI_SELECT_PORT(port)	((uint32_t)(port) << 28)
#define	IGFX_TRANS_DDI_MODE_SELECT_MASK	(7U << 24)
#define	IGFX_TRANS_DDI_MODE_SELECT_HDMI	(0U << 24)
#define	IGFX_TRANS_DDI_MODE_SELECT_DVI	(1U << 24)
#define	IGFX_TRANS_DDI_BPC_8		(0U << 20)
#define	IGFX_TRANS_DDI_PVSYNC		(1U << 17)
#define	IGFX_TRANS_DDI_PHSYNC		(1U << 16)
#define	IGFX_PORT_CLK_SEL_B		0x46104U
#define	IGFX_PORT_CLK_SEL_MASK		(7U << 29)
#define	IGFX_PORT_CLK_SEL_NONE		(7U << 29)
#define	IGFX_TRANS_CLK_SEL_A		0x46140U
#define	IGFX_TRANS_CLK_SEL_PORT(port)	(((uint32_t)(port) + 1U) << 29)
#define	IGFX_TRANS_CLK_SEL_DISABLED	(0U << 29)
#define	IGFX_LCPLL_CTL			0x130040U

/*
 * SKL/KBL shared-DPLL registers.  The restricted HDMI modeset path uses
 * DPLL1 (LCPLL2) for DDI B and leaves the CDCLK PLL (DPLL0) untouched.
 */
#define	IGFX_DPLL1_CFGCR2		0x6c044U
#define	IGFX_DPLL2_CFGCR1		0x6c048U
#define	IGFX_DPLL2_CFGCR2		0x6c04cU
#define	IGFX_DPLL3_CFGCR1		0x6c050U
#define	IGFX_DPLL3_CFGCR2		0x6c054U
#define	IGFX_DPLL1_CFGCR1		0x6c040U
#define	IGFX_DPLL_CTRL1			0x6c058U
#define	IGFX_DPLL_CTRL2			0x6c05cU
#define	IGFX_DPLL_STATUS		0x6c060U
#define	IGFX_LCPLL2_CTL			0x46014U
#define	IGFX_DPLL_PLL_ENABLE		(1U << 31)
#define	IGFX_DPLL_CTRL1_FIELD(id, bit)	(1U << ((id) * 6U + (bit)))
#define	IGFX_DPLL_CTRL1_HDMI_MODE(id)	IGFX_DPLL_CTRL1_FIELD((id), 5)
#define	IGFX_DPLL_CTRL1_OVERRIDE(id)	IGFX_DPLL_CTRL1_FIELD((id), 0)
#define	IGFX_DPLL_CTRL1_LINK_RATE_MASK(id)	(7U << ((id) * 6U + 1U))
#define	IGFX_DPLL_CTRL2_DDI_CLK_OFF(port)	(1U << ((port) + 15U))
#define	IGFX_DPLL_CTRL2_DDI_CLK_SEL_MASK(port)	(3U << ((port) * 3U + 1U))
#define	IGFX_DPLL_CTRL2_DDI_CLK_SEL(clk, port)			\
	((uint32_t)(clk) << ((port) * 3U + 1U))
#define	IGFX_DPLL_CTRL2_DDI_SEL_OVERRIDE(port)	(1U << ((port) * 3U))
#define	IGFX_DPLL_STATUS_LOCK(id)	(1U << ((id) * 8U))
#define	IGFX_DPLL_CFGCR1_FREQ_ENABLE	(1U << 31)
#define	IGFX_DPLL_CFGCR1_DCO_FRACTION_SHIFT	9U
#define	IGFX_DPLL_CFGCR1_DCO_FRACTION_MASK	(0x7fffU << 9U)
#define	IGFX_DPLL_CFGCR1_DCO_INTEGER_MASK	0x1ffU
#define	IGFX_DPLL_CFGCR2_QDIV_RATIO_SHIFT	8U
#define	IGFX_DPLL_CFGCR2_QDIV_RATIO_MASK	(0xffU << 8U)
#define	IGFX_DPLL_CFGCR2_QDIV_MODE	(1U << 7)
#define	IGFX_DPLL_CFGCR2_KDIV_MASK	(3U << 5)
#define	IGFX_DPLL_CFGCR2_KDIV_5		(0U << 5)
#define	IGFX_DPLL_CFGCR2_KDIV_2		(1U << 5)
#define	IGFX_DPLL_CFGCR2_KDIV_3		(2U << 5)
#define	IGFX_DPLL_CFGCR2_KDIV_1		(3U << 5)
#define	IGFX_DPLL_CFGCR2_PDIV_MASK	(7U << 2)
#define	IGFX_DPLL_CFGCR2_PDIV_1		(0U << 2)
#define	IGFX_DPLL_CFGCR2_PDIV_2		(1U << 2)
#define	IGFX_DPLL_CFGCR2_PDIV_3		(2U << 2)
#define	IGFX_DPLL_CFGCR2_PDIV_7		(4U << 2)
#define	IGFX_DPLL_CFGCR2_CENTRAL_FREQ_MASK	3U

/*
 * Transcoder A timing/CHICKEN and HDMI DIP registers used by the restricted
 * HDMIB/DDI B/transcoder A modeset path.
 */
#define	IGFX_CHICKEN_TRANS_A		0x420c0U
#define	IGFX_CHICKEN_TRANS_A_ENABLE	(1U << 19)
#define	IGFX_CHICKEN_TRANS_A_VALUE	(1U << 18)
#define	IGFX_HSW_VIDEO_DIP_CTL_A	0x60200U
#define	IGFX_HSW_VIDEO_DIP_AVI_DATA_A	0x60220U
#define	IGFX_HSW_VIDEO_DIP_GCP_A	0x60210U
#define	IGFX_VIDEO_DIP_ENABLE_AVI	(1U << 12)
#define	IGFX_VIDEO_DIP_ENABLE_GCP	(1U << 16)
#define	IGFX_VIDEO_DIP_AVI_FIELDS	(3U << 16)

/*
 * Display pipe A and primary plane A registers used by the restricted
 * HDMIB/DDI B/transcoder A modeset path.  Commits program explicit EDID
 * timing, DPLL1/DDI clock state and a complete pipe/transcoder/plane state;
 * the firmware snapshot is retained for recovery.
 */
#define	IGFX_PIPE_A_HTOTAL		0x60000U
#define	IGFX_PIPE_A_HBLANK		0x60004U
#define	IGFX_PIPE_A_HSYNC		0x60008U
#define	IGFX_PIPE_A_VTOTAL		0x6000cU
#define	IGFX_PIPE_A_VBLANK		0x60010U
#define	IGFX_PIPE_A_VSYNC		0x60014U
#define	IGFX_PIPE_A_PIPESRC		0x6001cU
#define	IGFX_PIPE_A_PIPECONF		0x70008U
#define	IGFX_PIPECONF_ENABLE		(1U << 31)
#define	IGFX_PIPECONF_STATE_ENABLE	(1U << 30)
#define	IGFX_PIPECONF_PROGRESSIVE	(0U << 21)
#define	IGFX_PIPECONF_8BPC		(0U << 5)
#define	IGFX_GAMMA_MODE_A		0x4a480U
#define	IGFX_DSPCNTR_A			0x70180U
#define	IGFX_DSPADDR_A			0x70184U
#define	IGFX_DSPSTRIDE_A		0x70188U
#define	IGFX_DSPPOS_A			0x7018cU
#define	IGFX_DSPSIZE_A			0x70190U
#define	IGFX_DSPSURF_A			0x7019cU
#define	IGFX_DSPOFFSET_A		0x701a4U
#define	IGFX_DSPSURFLIVE_A		0x701acU
#define	IGFX_DSPCNTR_ENABLE		(1U << 31)
#define	IGFX_DSPCNTR_FORMAT_MASK	(0xfU << 24)
#define	IGFX_DSPCNTR_FORMAT_XRGB8888	(4U << 24)
#define	IGFX_DSPCNTR_FORMAT_XBGR8888	(5U << 24)
#define	IGFX_DSPCNTR_FORMAT_XRGB2101010	(2U << 24)
#define	IGFX_DSPSTRIDE_SHIFT		6U

/* Generalized transcoder/port register helpers. */
#define	IGFX_TRANS_DDI_FUNC_CTL(trans)	\
	(0x60400U + ((uint32_t)(trans) * 0x1000U))
#define	IGFX_CHICKEN_TRANS(trans)	\
	(0x420c0U + ((uint32_t)(trans) * 4U))
#define	IGFX_HSW_VIDEO_DIP_CTL(trans)	\
	(0x60200U + ((uint32_t)(trans) * 0x1000U))
#define	IGFX_HSW_VIDEO_DIP_GCP(trans)	\
	(0x60210U + ((uint32_t)(trans) * 0x1000U))
#define	IGFX_HSW_VIDEO_DIP_AVI_DATA(trans)	\
	(0x60220U + ((uint32_t)(trans) * 0x1000U))
#define	IGFX_PORT_CLK_SEL(port)		\
	(0x46100U + ((uint32_t)(port) * 4U))
#define	IGFX_TRANS_CLK_SEL(trans)	\
	(0x46140U + ((uint32_t)(trans) * 4U))
#define	IGFX_DPLL_CFGCR1(id)		\
	((id) == 1 ? 0x6c040U : ((id) == 2 ? 0x6c048U : 0x6c050U))
#define	IGFX_DPLL_CFGCR2(id)		\
	((id) == 1 ? 0x6c044U : ((id) == 2 ? 0x6c04cU : 0x6c054U))

/*
 * Display audio registers for the restricted HDMIB/DDI B/transcoder A path.
 * Register layout and programming semantics are cross-checked against the
 * Linux i915 Gen9.5 HSW audio path; transcoder A uses the A register bank.
 */
#define	IGFX_HSW_AUD_CFG_A		0x65000U
#define	IGFX_AUD_CFG_N_VALUE_INDEX	(1U << 29)
#define	IGFX_AUD_CFG_N_PROG_ENABLE	(1U << 28)
#define	IGFX_AUD_CFG_UPPER_N_MASK	(0xffU << 20)
#define	IGFX_AUD_CFG_LOWER_N_MASK	(0xfffU << 4)
#define	IGFX_AUD_CFG_N_MASK		\
	(IGFX_AUD_CFG_UPPER_N_MASK | IGFX_AUD_CFG_LOWER_N_MASK)
#define	IGFX_AUD_CFG_N(n)		\
	((((uint32_t)(n) >> 12) << 20) | \
	(((uint32_t)(n) & 0xfffU) << 4))
#define	IGFX_AUD_CFG_PIXEL_CLOCK_MASK	(0xfU << 16)
#define	IGFX_AUD_CFG_PIXEL_CLOCK(code)	((uint32_t)(code) << 16)
#define	IGFX_AUD_CFG_DISABLE_NCTS	(1U << 3)
#define	IGFX_HSW_AUD_M_CTS_ENABLE_A	0x65028U
#define	IGFX_AUD_M_CTS_M_VALUE_INDEX	(1U << 21)
#define	IGFX_AUD_M_CTS_M_PROG_ENABLE	(1U << 20)
#define	IGFX_AUD_M_CTS_M_MASK		0xfffffU
#define	IGFX_HSW_AUD_PIN_ELD_CP_VLD	0x650c0U
#define	IGFX_AUDIO_INACTIVE(trans)	(1U << (3U + (trans) * 4U))
#define	IGFX_AUDIO_OUTPUT_ENABLE(trans)	(1U << (2U + (trans) * 4U))
#define	IGFX_AUDIO_CP_READY(trans)	(1U << (1U + (trans) * 4U))
#define	IGFX_AUDIO_ELD_VALID(trans)	(1U << ((trans) * 4U))
#define	IGFX_AUD_FREQ_CNTRL		0x65900U
#define	IGFX_AUDIO_TRANS_A		0U

/*
 * Gen9.5 universal plane, cursor, scaler, color, HDMI/HDR and link
 * definitions.  These follow the public Gen9.5 PRM layout and the Linux i915
 * register naming only as a semantic cross-check; all programming is native
 * illumos DDI/DKI.
 */
#define	IGFX_PLANE_CTL(pipe, plane)	\
	(0x70180U + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_STRIDE(pipe, plane)	\
	(0x70188U + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_POS(pipe, plane)	\
	(0x7018cU + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_SIZE(pipe, plane)	\
	(0x70190U + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_SURF(pipe, plane)	\
	(0x7019cU + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_OFFSET(pipe, plane)	\
	(0x701a4U + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_KEYVAL(pipe, plane)	\
	(0x70194U + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_KEYMSK(pipe, plane)	\
	(0x70198U + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_KEYMAX(pipe, plane)	\
	(0x701a0U + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))
#define	IGFX_PLANE_SURFLIVE(pipe, plane)	\
	(0x701acU + ((uint32_t)(pipe) * 0x1000U) + ((uint32_t)(plane) * 0x100U))

#define	IGFX_PLANE_CTL_ENABLE		(1U << 31)
#define	IGFX_PLANE_CTL_PIPE_GAMMA_ENABLE	(1U << 30)
#define	IGFX_PLANE_CTL_PIPE_CSC_ENABLE	(1U << 23)
#define	IGFX_PLANE_CTL_FORMAT_MASK	(0xfU << 24)
#define	IGFX_PLANE_CTL_FORMAT_YUV422	(0U << 24)
#define	IGFX_PLANE_CTL_FORMAT_XRGB2101010	(2U << 24)
#define	IGFX_PLANE_CTL_FORMAT_XRGB8888	(4U << 24)
#define	IGFX_PLANE_CTL_FORMAT_XRGB16161616F	(6U << 24)
#define	IGFX_PLANE_CTL_FORMAT_XYUV	(8U << 24)
#define	IGFX_PLANE_CTL_ORDER_RGBX	(1U << 20)
#define	IGFX_PLANE_CTL_YUV_TO_RGB_CSC_FORMAT_BT709	(1U << 18)
#define	IGFX_PLANE_CTL_YUV_RANGE_CORRECTION_DISABLE	(1U << 28)
#define	IGFX_PLANE_CTL_TILED_MASK	(7U << 10)
#define	IGFX_PLANE_CTL_TILED_LINEAR	(0U << 10)
#define	IGFX_PLANE_CTL_TILED_X		(1U << 10)
#define	IGFX_PLANE_CTL_TILED_Y		(4U << 10)
#define	IGFX_PLANE_CTL_TILED_YF		(5U << 10)
#define	IGFX_PLANE_CTL_ALPHA_MASK	(3U << 4)
#define	IGFX_PLANE_CTL_ALPHA_DISABLE	(0U << 4)
#define	IGFX_PLANE_CTL_ALPHA_SW_PREMULTIPLY	(2U << 4)
#define	IGFX_PLANE_CTL_ALPHA_HW_PREMULTIPLY	(3U << 4)
#define	IGFX_PLANE_CTL_ROTATE_MASK	3U
#define	IGFX_PLANE_CTL_ROTATE_0		0U
#define	IGFX_PLANE_CTL_ROTATE_90	1U
#define	IGFX_PLANE_CTL_ROTATE_180	2U
#define	IGFX_PLANE_CTL_ROTATE_270	3U
#define	IGFX_PLANE_CTL_FLIP_HORIZONTAL	(1U << 8)
#define	IGFX_PLANE_STRIDE_SHIFT		6U
#define	IGFX_PLANE_STRIDE_MASK		0xfffU
#define	IGFX_PLANE_POS_Y_SHIFT		16U
#define	IGFX_PLANE_POS_X_MASK		0xffffU
#define	IGFX_PLANE_SIZE_Y_SHIFT		16U
#define	IGFX_PLANE_SIZE_X_MASK		0xffffU
#define	IGFX_PLANE_OFFSET_Y_SHIFT	16U
#define	IGFX_PLANE_OFFSET_X_MASK	0xffffU
#define	IGFX_PLANE_KEYMSK_ALPHA_ENABLE	(1U << 31)
#define	IGFX_PLANE_KEYMAX_ALPHA_SHIFT	24U
#define	IGFX_PLANE_KEYMAX_ALPHA_MASK	(0xffU << 24)

#define	IGFX_CUR_CNTR(pipe)		\
	(0x70080U + ((uint32_t)(pipe) * 0x1000U))
#define	IGFX_CUR_BASE(pipe)		\
	(0x70084U + ((uint32_t)(pipe) * 0x1000U))
#define	IGFX_CUR_POS(pipe)		\
	(0x70088U + ((uint32_t)(pipe) * 0x1000U))
#define	IGFX_CUR_SURFLIVE(pipe)		\
	(0x700acU + ((uint32_t)(pipe) * 0x1000U))

#define	IGFX_CURSOR_ENABLE		(1U << 31)
#define	IGFX_CURSOR_FORMAT_MASK		(7U << 24)
#define	IGFX_CURSOR_FORMAT_2C		(0U << 24)
#define	IGFX_CURSOR_FORMAT_ARGB	(4U << 24)
#define	IGFX_CURSOR_FORMAT_XRGB	(5U << 24)
#define	IGFX_CURSOR_STRIDE_MASK		(3U << 28)
#define	IGFX_CURSOR_STRIDE_256		(0U << 28)
#define	IGFX_CURSOR_STRIDE_512		(1U << 28)
#define	IGFX_CURSOR_STRIDE_1024		(2U << 28)
#define	IGFX_CURSOR_STRIDE_2048		(3U << 28)
#define	IGFX_CURSOR_MODE_MASK		0x27U
#define	IGFX_CURSOR_MODE_64_ARGB	(0x20U | 0x07U)
#define	IGFX_CURSOR_MODE_128_ARGB	(0x20U | 0x02U)
#define	IGFX_CURSOR_MODE_256_ARGB	(0x20U | 0x03U)
#define	IGFX_CURSOR_ROTATE_180		(1U << 15)
#define	IGFX_CURSOR_POS_Y_SHIFT		16U
#define	IGFX_CURSOR_POS_Y_MASK		0x7fffU
#define	IGFX_CURSOR_POS_X_MASK		0x7fffU
#define	IGFX_CURSOR_POS_Y_SIGN		(1U << 31)
#define	IGFX_CURSOR_POS_X_SIGN		(1U << 15)

/*
 * Gen9 pipe scalers.  Scaler 1 is normally bound to the primary plane and
 * scaler 2 to the sprite/overlay plane.
 */
#define	IGFX_PS_CTRL(pipe, id)		\
	(0x68180U + ((uint32_t)(pipe) * 0x800U) + ((uint32_t)(id) * 0x100U))
#define	IGFX_PS_WIN_POS(pipe, id)	\
	(0x68170U + ((uint32_t)(pipe) * 0x800U) + ((uint32_t)(id) * 0x100U))
#define	IGFX_PS_WIN_SZ(pipe, id)	\
	(0x68174U + ((uint32_t)(pipe) * 0x800U) + ((uint32_t)(id) * 0x100U))
#define	IGFX_PS_VSCALE(pipe, id)	\
	(0x68184U + ((uint32_t)(pipe) * 0x800U) + ((uint32_t)(id) * 0x100U))
#define	IGFX_PS_HSCALE(pipe, id)	\
	(0x68190U + ((uint32_t)(pipe) * 0x800U) + ((uint32_t)(id) * 0x100U))
#define	IGFX_PS_VPHASE(pipe, id)	\
	(0x68188U + ((uint32_t)(pipe) * 0x800U) + ((uint32_t)(id) * 0x100U))
#define	IGFX_PS_HPHASE(pipe, id)	\
	(0x68194U + ((uint32_t)(pipe) * 0x800U) + ((uint32_t)(id) * 0x100U))
#define	IGFX_PS_CTRL_ENABLE		(1U << 31)
#define	IGFX_PS_CTRL_MODE_MASK		(3U << 28)
#define	IGFX_PS_CTRL_MODE_DYN		(0U << 28)
#define	IGFX_PS_CTRL_MODE_HQ		(1U << 28)
#define	IGFX_PS_CTRL_FILTER_MASK	(3U << 23)
#define	IGFX_PS_CTRL_FILTER_MEDIUM	(0U << 23)
#define	IGFX_PS_CTRL_FILTER_PROGRAMMED	(1U << 23)
#define	IGFX_PS_CTRL_FILTER_BILINEAR	(3U << 23)
#define	IGFX_PS_CTRL_PIPE_GAMMA_DISABLE	(1U << 13)
#define	IGFX_PS_WIN_POS_X_SHIFT		16U
#define	IGFX_PS_WIN_POS_Y_MASK		0xffffU
#define	IGFX_PS_WIN_SZ_X_SHIFT		16U
#define	IGFX_PS_WIN_SZ_Y_MASK		0xffffU
#define	IGFX_PS_SCALE_FRAC_BITS		16U
#define	IGFX_PS_SCALE_FRAC_MASK		0xffffU
#define	IGFX_PS_PHASE_SHIFT		16U
#define	IGFX_PS_PHASE_MASK		0x7fffU

/*
 * HDMI DIP / HDR static metadata and AVI InfoFrame helpers.
 */
#define	IGFX_HSW_VIDEO_DIP_VS_DATA(trans)	\
	(0x60260U + ((uint32_t)(trans) * 0x1000U))
#define	IGFX_HSW_VIDEO_DIP_GMP_DATA(trans)	\
	(0x602e0U + ((uint32_t)(trans) * 0x1000U))
#define	IGFX_HSW_VIDEO_DIP_VSC_DATA(trans)	\
	(0x60320U + ((uint32_t)(trans) * 0x1000U))
#define	IGFX_VIDEO_DIP_ENABLE_VS		(1U << 11)
#define	IGFX_VIDEO_DIP_ENABLE_GMP		(1U << 19)
#define	IGFX_VIDEO_DIP_ENABLE_VSC		(1U << 21)

#define	IGFX_TRANS_DDI_BPC_10		(1U << 20)
#define	IGFX_TRANS_DDI_BPC_12		(3U << 20)
#define	IGFX_TRANS_DDI_MODE_SELECT_DP_SST	(2U << 24)
#define	IGFX_TRANS_DDI_MODE_SELECT_DP_MST	(3U << 24)
#define	IGFX_TRANS_DDI_HDMI_SCRAMBLING	(1U << 0)
#define	IGFX_TRANS_DDI_HDMI_SCRAMBLER_CTS_ENABLE	(1U << 7)
#define	IGFX_TRANS_DDI_HDMI_SCRAMBLER_RESET_FREQ	(1U << 6)
#define	IGFX_TRANS_DDI_HIGH_TMDS_CHAR_RATE	(1U << 4)
#define	IGFX_TRANS_DDI_PORT_WIDTH_MASK		(7U << 1)
#define	IGFX_TRANS_DDI_PORT_WIDTH(width)	(((uint32_t)(width) - 1U) << 1)
#define	IGFX_TRANS_DDI_DP_VC_PAYLOAD_ALLOC	(1U << 8)
#define	IGFX_TRANS_DDI_MST_TRANSPORT_SELECT_MASK	(3U << 10)
#define	IGFX_TRANS_DDI_MST_TRANSPORT_SELECT(x)	(((uint32_t)(x) & 3U) << 10)

#define	IGFX_DP_TP_CTL_MODE_MST		(1U << 1)
#define	IGFX_DP_TP_CTL_MODE_SST		(0U << 1)
#define	IGFX_DP_TP_CTL_LINK_TRAIN_MASK	(3U << 28)
#define	IGFX_DP_TP_CTL_LINK_TRAIN_NORMAL	(0U << 28)
#define	IGFX_DP_TP_CTL_LINK_TRAIN_PATTERN_1	(1U << 28)
#define	IGFX_DP_TP_CTL_LINK_TRAIN_PATTERN_2	(2U << 28)
#define	IGFX_DP_TP_CTL_LINK_TRAIN_IDLE	(3U << 28)

/* DPCD/AUX window and link-training state used by the DP/eDP path. */
#define	IGFX_DP_AUX_CH_CTL(port)	(0x64010U + ((uint32_t)(port) * 0x100U))
#define	IGFX_DP_AUX_CH_DATA(port, i)	\
	(0x64014U + ((uint32_t)(port) * 0x100U) + ((uint32_t)(i) * 4U))
#define	IGFX_DP_AUX_CH_CTL_SEND_BUSY	(1U << 31)
#define	IGFX_DP_AUX_CH_CTL_DONE		(1U << 30)
#define	IGFX_DP_AUX_CH_CTL_INTERRUPT_STATUS	(1U << 29)
#define	IGFX_DP_AUX_CH_CTL_REPLY_BYTES_SHIFT	20U
#define	IGFX_DP_AUX_CH_CTL_REPLY_BYTES_MASK	(0x1fU << 20U)
#define	IGFX_DP_AUX_CH_CTL_MSG_LEN_SHIFT	12U
#define	IGFX_DP_AUX_CH_CTL_MSG_LEN_MASK	(0x1fU << 12U)
#define	IGFX_DP_AUX_CH_CTL_AUX_IO	(1U << 11)
#define	IGFX_DP_AUX_CH_CTL_CMD_SHIFT	8U
#define	IGFX_DP_AUX_CH_CTL_CMD_MASK	(0x7U << 8U)
#define	IGFX_DP_AUX_CH_CTL_ADDR_ONLY	(1U << 7)
#define	IGFX_DP_AUX_CH_CTL_ADDR_SHIFT	0U
#define	IGFX_DP_AUX_CH_CTL_ADDR_MASK	0xfffffU
#define	IGFX_DP_AUX_CH_CTL_CMD_I2C	0U
#define	IGFX_DP_AUX_CH_CTL_CMD_NATIVE	4U
#define	IGFX_DP_AUX_CH_CTL_CMD_NATIVE_WRITE	5U
#define	IGFX_DPCD_LINK_BW_SET		0x00100U
#define	IGFX_DPCD_LANE_COUNT_SET	0x00101U
#define	IGFX_DPCD_TRAINING_PATTERN_SET	0x00102U
#define	IGFX_DPCD_TRAINING_LANE0_SET	0x00103U
#define	IGFX_DPCD_LANE0_1_STATUS	0x00202U
#define	IGFX_DPCD_LANE2_3_STATUS	0x00203U
#define	IGFX_DPCD_LANE_ALIGN_STATUS	0x00204U
#define	IGFX_DPCD_SINK_COUNT		0x00200U
#define	IGFX_DPCD_DPCD_REV		0x00000U
#define	IGFX_DPCD_MAX_LINK_RATE		0x00001U
#define	IGFX_DPCD_MAX_LANE_COUNT	0x00002U
#define	IGFX_DPCD_MSTM_CAP		0x00021U
#define	IGFX_DPCD_MSTM_CTRL		0x00111U
#define	IGFX_DPCD_PAYLOAD_ALLOCATE_SET	0x001c0U
#define	IGFX_DPCD_DSC_SUPPORT		0x00060U
#define	IGFX_DPCD_DSC_ENABLE		0x00160U
#define	IGFX_DPCD_DSC_PPS(x)		(0x00161U + ((x) * 4U))

/* VRR / SCDC registers. */
#define	IGFX_TRANS_VRR_CTL(trans)	\
	(0x60500U + ((uint32_t)(trans) * 0x1000U))
#define	IGFX_TRANS_VRR_CTL_ENABLE	(1U << 0)
#define	IGFX_TRANS_VRR_CTL_VBLANK	(1U << 1)
#define	IGFX_SCDC_CTL			0x00000U
#define	IGFX_SCDC_TMDS_CONFIG		0x00020U
#define	IGFX_SCDC_SCRAMBLING_ENABLE	(1U << 0)
#define	IGFX_SCDC_TMDS_BIT_CLOCK_RATIO_BY_40	(1U << 1)
#define	IGFX_SCDC_CTL_ENABLE		(1U << 0)


/*
 * Gen9 GuC/HuC firmware loading, WOPCM and MMIO H2G/G2H registers.
 * Register offsets and bit meanings are from the public Gen9 PRM and
 * cross-checked against Linux i915 as a semantic reference.
 */
#define	IGFX_GUC_STATUS			0xc000U
#define	IGFX_GUC_STATUS_RESET		(1U << 0)
#define	IGFX_GUC_STATUS_BOOTROM_SHIFT	1U
#define	IGFX_GUC_STATUS_BOOTROM_MASK	(0x7fU << 1)
#define	IGFX_GUC_STATUS_UKERNEL_SHIFT	8U
#define	IGFX_GUC_STATUS_UKERNEL_MASK	(0xffU << 8)
#define	IGFX_GUC_STATUS_MIA_SHIFT	16U
#define	IGFX_GUC_STATUS_MIA_MASK	(0x7U << 16)
#define	IGFX_GUC_STATUS_AUTH_SHIFT	30U
#define	IGFX_GUC_STATUS_AUTH_MASK	(0x3U << 30)
#define	IGFX_GUC_STATUS_READY		0xf0U
#define	IGFX_GUC_HEADER_INFO		0xc014U
#define	IGFX_GUC_SOFT_SCRATCH(n)	(0xc180U + ((uint32_t)(n) * 4U))
#define	IGFX_GUC_SOFT_SCRATCH_COUNT	16U
#define	IGFX_GUC_UOS_RSA_SCRATCH(i)	(0xc200U + ((uint32_t)(i) * 4U))
#define	IGFX_GUC_UOS_RSA_SCRATCH_COUNT	64U
#define	IGFX_GUC_DMA_ADDR_0_LOW		0xc300U
#define	IGFX_GUC_DMA_ADDR_0_HIGH	0xc304U
#define	IGFX_GUC_DMA_ADDR_1_LOW		0xc308U
#define	IGFX_GUC_DMA_ADDR_1_HIGH	0xc30cU
#define	IGFX_GUC_DMA_ADDRESS_SPACE_WOPCM	(7U << 16)
#define	IGFX_GUC_DMA_ADDRESS_SPACE_GTT		(8U << 16)
#define	IGFX_GUC_DMA_COPY_SIZE		0xc310U
#define	IGFX_GUC_DMA_CTRL		0xc314U
#define	IGFX_GUC_DMA_HUC_UKERNEL	(1U << 9)
#define	IGFX_GUC_DMA_UOS_MOVE		(1U << 4)
#define	IGFX_GUC_DMA_START		(1U << 0)
#define	IGFX_GUC_DMA_GUC_WOPCM_OFFSET	0xc340U
#define	IGFX_GUC_WOPCM_OFFSET_VALID	(1U << 0)
#define	IGFX_GUC_HUC_LOADING_AGENT_GUC	(1U << 1)
#define	IGFX_GUC_WOPCM_OFFSET_SHIFT	14U
#define	IGFX_GUC_WOPCM_OFFSET_MASK	(0x3ffffU << 14)
#define	IGFX_GUC_WOPCM_SIZE		0xc050U
#define	IGFX_GUC_WOPCM_SIZE_LOCKED	(1U << 0)
#define	IGFX_GUC_WOPCM_SIZE_SHIFT	12U
#define	IGFX_GUC_WOPCM_SIZE_MASK	(0xfffffU << 12)
#define	IGFX_GUC_SHIM_CONTROL		0xc064U
#define	IGFX_GUC_DISABLE_SRAM_INIT_TO_ZEROES	(1U << 0)
#define	IGFX_GUC_ENABLE_READ_CACHE_LOGIC	(1U << 1)
#define	IGFX_GUC_ENABLE_MIA_CACHING	(1U << 2)
#define	IGFX_GUC_ENABLE_READ_CACHE_FOR_SRAM_DATA	(1U << 9)
#define	IGFX_GUC_ENABLE_READ_CACHE_FOR_WOPCM_DATA	(1U << 10)
#define	IGFX_GUC_ENABLE_MIA_CLOCK_GATING	(1U << 15)
#define	IGFX_GUC_SEND_INTERRUPT		0xc4c8U
#define	IGFX_GUC_SEND_TRIGGER		(1U << 0)
#define	IGFX_GUC_ARAT_C6DIS		0xa178U
#define	IGFX_GEN7_MISCCPCTL		0x9424U
#define	IGFX_GEN8_DOP_CLOCK_GATE_GUC_ENABLE	(1U << 4)
#define	IGFX_GEN9_GT_PM_CONFIG		0x13816cU
#define	IGFX_GT_DOORBELL_ENABLE		(1U << 0)
#define	IGFX_HUC_STATUS2		0xd3b0U
#define	IGFX_HUC_FW_VERIFIED		(1U << 7)

/* HXG MMIO message header and HuC authentication action. */
#define	IGFX_GUC_HXG_ORIGIN		(1U << 31)
#define	IGFX_GUC_HXG_TYPE_MASK		(7U << 28)
#define	IGFX_GUC_HXG_TYPE_REQUEST	(0U << 28)
#define	IGFX_GUC_HXG_TYPE_BUSY		(3U << 28)
#define	IGFX_GUC_HXG_TYPE_RETRY		(5U << 28)
#define	IGFX_GUC_HXG_TYPE_FAILURE	(6U << 28)
#define	IGFX_GUC_HXG_TYPE_SUCCESS	(7U << 28)
#define	IGFX_GUC_HXG_DATA0_MASK		0x0fffffffU
#define	IGFX_GUC_ACTION_AUTHENTICATE_HUC	0x4000U
#define	IGFX_GUC_ACTION_HOST2GUC_CONTROL_CTB	0x4509U
#define	IGFX_GUC_CTB_CONTROL_DISABLE	0U
#define	IGFX_GUC_CTB_CONTROL_ENABLE	1U

/*
 * Display power wells, DC states, CDCLK and DMC firmware registers.
 */
#define	IGFX_HSW_PWR_WELL_CTL1		0x45400U
#define	IGFX_HSW_PWR_WELL_CTL2		0x45404U
#define	IGFX_HSW_PWR_WELL_CTL3		0x45408U
#define	IGFX_HSW_PWR_WELL_CTL4		0x4540cU
#define	IGFX_HSW_PWR_WELL_REQ(idx)	(0x2U << ((idx) * 2U))
#define	IGFX_HSW_PWR_WELL_STATE(idx)	(0x1U << ((idx) * 2U))
#define	IGFX_SKL_PW_IDX_MISC_IO		0U
#define	IGFX_SKL_PW_IDX_DDI_A_E		1U
#define	IGFX_SKL_PW_IDX_DDI_B		2U
#define	IGFX_SKL_PW_IDX_DDI_C		3U
#define	IGFX_SKL_PW_IDX_DDI_D		4U
#define	IGFX_SKL_PW_IDX_PW_1		14U
#define	IGFX_SKL_PW_IDX_PW_2		15U
#define	IGFX_SKL_FUSE_STATUS		0x42000U
#define	IGFX_SKL_FUSE_PG_DIST_STATUS(pg)	(1U << (27U - (pg)))
#define	IGFX_DC_STATE_EN		0x45504U
#define	IGFX_DC_STATE_EN_UPTO_DC5	(1U << 0)
#define	IGFX_DC_STATE_EN_UPTO_DC6	(2U << 0)
#define	IGFX_DC_STATE_EN_MASK		0x3U
#define	IGFX_DC_STATE_EN_DC9		(1U << 3)
#define	IGFX_DC_STATE_DEBUG		0x45520U
#define	IGFX_DC_STATE_DEBUG_MASK_CORES		(1U << 0)
#define	IGFX_DC_STATE_DEBUG_MASK_MEMORY_UP	(1U << 1)
#define	IGFX_CDCLK_CTL			0x46000U
#define	IGFX_GEN8_CHICKEN_DCPR_1	0x46430U
#define	IGFX_HSW_NDE_RSTWRN_OPT	0x46408U
#define	IGFX_RESET_PCH_HANDSHAKE_ENABLE	(1U << 4)
#define	IGFX_SKL_SELECT_ALTERNATE_DC_EXIT	(1U << 30)
#define	IGFX_DMC_SSP_BASE		0x8f074U
#define	IGFX_DMC_HTP_SKL		0x8f004U
#define	IGFX_DMC_LAST_WRITE		0x8f034U
#define	IGFX_DMC_PROGRAM(addr, i)	((addr) + (i) * 4U)

/*
 * Gen9 GT RC6, power gating and RPS registers.
 */
#define	IGFX_GEN6_RC_CONTROL		0xa090U
#define	IGFX_GEN6_RC_STATE		0xa094U
#define	IGFX_GEN6_RC6_WAKE_RATE_LIMIT	0xa09cU
#define	IGFX_GEN6_RC_EVALUATION_INTERVAL	0xa0a8U
#define	IGFX_GEN6_RC_IDLE_HYSTERSIS	0xa0acU
#define	IGFX_GEN6_RC_SLEEP		0xa0b0U
#define	IGFX_GEN6_RC6_THRESHOLD		0xa0b8U
#define	IGFX_GEN9_MEDIA_PG_IDLE_HYSTERESIS	0xa0c4U
#define	IGFX_GEN9_RENDER_PG_IDLE_HYSTERESIS	0xa0c8U
#define	IGFX_GEN6_RC_CTL_RC6_ENABLE	(1U << 18)
#define	IGFX_GEN6_RC_CTL_EI_MODE(x)	((x) << 27)
#define	IGFX_GEN6_RC_CTL_HW_ENABLE	(1U << 31)
#define	IGFX_GEN9_PG_ENABLE		0xa210U
#define	IGFX_GEN9_RENDER_PG_ENABLE	(1U << 0)
#define	IGFX_GEN9_MEDIA_PG_ENABLE	(1U << 1)
#define	IGFX_RING_MAX_IDLE(base)	((base) + 0x54U)
#define	IGFX_GEN6_GT_GFX_RC6		0x138108U
#define	IGFX_GEN6_RP_CONTROL		0xa024U
#define	IGFX_GEN6_RPNSWREQ		0xa008U
#define	IGFX_GEN6_RC_VIDEO_FREQ		0xa00cU
#define	IGFX_GEN6_RP_IDLE_HYSTERSIS	0xa070U
#define	IGFX_GEN6_PMINTRMSK		0xa168U

#endif /* _IGFX_REG_H */
