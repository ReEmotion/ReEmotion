# Remaining IOP integration

The active [IOP design](../iop-offline.md) owns IRX installation, native-first
execution, interpretation and queued SIF RPC. The offline-only proposal is
superseded. Packages do not embed PS2 IR; Runtime does not generate host code.

Remaining work includes broader kernel imports, full priority/FIFO policies,
broader IOMAN/IOMANX operations, additional physical devices and interrupt
delivery, SCE relocation extensions, further module lifecycle variants, wider media formats,
pad/card/audio persistence and SDL/GS integration. More accurate timing and
future JIT are separate decisions.

The original SDL Hello now passes restricted SDK startup with an explicit host
root/executable argument and can present through the restricted [GS backend](../gs-vulkan.md). This does
not remove the broader device, interrupt, storage or module-lifecycle work above.

Keep EE, IOP and SIF on one host owner thread. Acceptance captures work and
cannot execute CPUs or recursively deliver DMA. Unknown RPC IDs require actual
registration. Missing modules/devices never fabricate completion. Host files
use the configured existing directory without implicitly creating storage.
