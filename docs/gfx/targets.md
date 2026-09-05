# Gfx Target Profiles

Status: BLOCKED. Hardware validation has not been performed in this repository.

| Provider | Selection | Status |
| --- | --- | --- |
| `igfx` | Exact generation and PCI IDs not selected | BLOCKED |
| `nvturinggfx` | Exact GTX 16-series board and PCI IDs not selected | BLOCKED |
| `vboxgfx` | Controller and VirtualBox release not selected | BLOCKED |
| `maligfx` + `rkgfx` | Board, SoC, Mali, and output path not selected | BLOCKED |
| `vgfx` | In-tree synthetic render/display provider | Planned test provider |

No physical or virtual hardware result is claimed. Before hardware work, each
row must record exact identifiers, firmware provenance, boot configuration,
documentation sources, and reproducible illumos test commands.
