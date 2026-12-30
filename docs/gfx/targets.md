# Gfx Target Profiles

Status: BLOCKED for physical hardware. Hardware validation has not been
performed in this repository.

| Provider | Selection | Status |
| --- | --- | --- |
| `igfx` | Exact generation and PCI IDs not selected | BLOCKED |
| `nvturinggfx` | Exact GTX 16-series board and PCI IDs not selected | BLOCKED |
| `vboxgfx` | Controller and VirtualBox release not selected | BLOCKED |
| `maligfx` + `rkgfx` | Board, SoC, Mali, and output path not selected | BLOCKED |
| `vgfx` | In-tree synthetic combined driver registering display and accelerator roles, with configurable role mask | First-checkpoint skeleton implemented; runtime validation BLOCKED on illumos test environment |

No physical or virtual hardware result is claimed. Before hardware work, each
row must record exact identifiers, firmware provenance, boot configuration,
documentation sources, and reproducible illumos test commands.
