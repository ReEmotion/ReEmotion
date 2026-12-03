# EE live-vector private helper Pass

## Scope

`run_ee_vector_call_pass` runs after ordinary O2/O3 optimization in both final
LLVM text preparation and the production ThinLTO `PostOptModuleHook`. It gives
selected private guard copies `preserve_allcc`, allowing the backend to retain
loop vectors through their calls. Public Runtime entry points stay C, private
region transfers stay `preserve_nonecc`/`musttail`, and normal LLVM inline policy
remains. None/SSA modes and other guest domains do not opt in.

This implements the direction investigated in the
cold-call register experiments. It does not
adopt SA localization, global IPRA, blanket helper convention changes or new
payload selection. The existing payload-reentry issue remains separate.

## Selection and bounded copying

The Pass supports x86-64 and AArch64. It looks only at generated EE owners and
cyclic SCCs containing fixed-vector PHIs up to 128 bits with a non-PHI use inside
the same SCC. Exit-only vector values do not select a loop. This is a conservative
shape heuristic, not an exact machine-register liveness or profitability model.

Any unknown nonintrinsic call in an owner's cyclic SCCs rejects that owner.
Selected calls must directly target defined, nonvariadic seed
helpers with matching C or LLVM-internal `fastcc` conventions, with ordinary
call instructions rather than invoke/musttail:

- quota `reemotion_stub_consume_boundary_v1`;
- source `reemotion_stub_code_check_v1`;
- page-proof `reemotion_stub_code_pages_v1_*` and `code_pages_clean_v1`.

Ordinary per-module O3 may have already changed a private helper to `fastcc`;
ThinLTO can retain C for the same body. Both are eligible, without requiring
a pipeline-specific ABI assumption. The original definitions and other callers
keep their conventions. Each selected helper is cloned internally, once per backend module, with `.vector_guard` suffix.
The clone body preserves C seed semantics, checks and metadata. No numeric or
quota policy is recreated in the Pass, and no new alias/readonly claim is made.
Copies have no comdat/export dependency or Runtime import.

The bounded proof chain through `reemotion_map_address`, `reemotion_view_address`
and `reemotion_stub_fetch_v1` also gets private preserving copies when defined
and eligible. This matters: the earlier prototype left an ordinary C mapping
call inside the preserving guard, forcing that guard to save many vector
registers when manual code comparison ran. Preserving only the outer call was
insufficient. Unknown calls inside helpers retain their original ABI; in
particular Runtime clock callbacks are not rewritten.

Planning completes before changing an owner. Any missing/oversized transitive
body or unsupported call form rejects the owner atomically. Each helper is at
most 1024 IR instructions, each owner's closure at most eight functions, and
new copies total at most 4096 IR instructions per backend module. Existing
copies are reused. These bounds limit duplication, not executable bytes; LLVM
still chooses host registers, saves and instruction selection. Reapplying the
Pass does not nest copies. LLVM verification follows the transform.

## Semantics

No guest instruction, source comparison, dirty/epoch observation, checked quota
addition, exclusive boundary, provider validation, observer publication or
precise failure prefix is removed. The optimization relocates register-save
responsibility across private calls; it does not defer guest effects. Missing
ThinLTO helper bodies cause conservative fallback, not declaration cloning.

Source validation remains meaningful in both page-proof and manual byte-compare
states. Tests cover actual dirty-source rejection and real clock callback
success/failure. Large speedups with maximum credit describe generated kernels;
they cannot be applied to static retail instruction shares.

## Product acceptance

The unique Debug `--jobs 8` NativeInfrastructure route passes **188 cases /
79,024 assertions**. Final focused vector/quota checks pass three cases /
401 assertions, including module-budget exhaustion across multiple owners and
reapplication without fresh budget. Direct cases cover exit-only vectors,
unknown calls, missing bodies, unsupported targets, individual/closure/module
size bounds, private C/fastcc chains and unchanged ordinary callers.

Actual compiler output additionally passes 324 native/interpreter comparisons:
six kernels, with/without observers, three initial patterns, three clock-provider
outcomes and plain/manual/clean-proof states. Each checks all 832 Context bytes,
status, accepted cost, boundary, clock and observer results. Dirty-source changes
in the provider callback supply 252 native comparisons including baseline calls;
six independent literal full-Context prefix oracles require PC `0x184c`, cost
4779 and exactly the initial register effects. This is project/interpreter and
literal evidence, not independent physical PS2 validation.

Four actual target-correct AArch64 lowerings supply eight Cortex-A55/NEON
backend objects. No board execution or A55 speedup is claimed. The generated
packed object is byte-identical between final Debug and Release compilers.

Three rotating/reversing rounds of seven calls per variant pinned to CPU 2
compare quota-baseline production, its identical duplicate and the actual new
compiler's packages. The local x86-64 target uses AVX2. Native-entry thread CPU
excludes loading/allocation/checks; no deliberate concurrent compiler workload
runs during measurement. Values are pooled medians in ms:

| Packed condition | Baseline | New Pass | Change |
| --- | ---: | ---: | ---: |
| Maximum credit, 16,781,312 iterations | 45.646 | 16.683 | -63.45% |
| Real harness clock-provider callbacks, same long input | 43.831 | 16.826 | -61.61% |
| Constructed clean page proof, 65,536 iterations | 0.328 | 0.295 | -10.05% |
| Manual code-byte comparison, 65,536 iterations | 2.676 | 2.686 | +0.39% |

All three rounds agree on the larger wins. Manual comparison has a small remaining
cost, not the earlier ~35% regression; an initial transitive-chain prototype
independently measures about +0.98%. Sub-percent changes are not treated as a
speedup. The duplicate production controls remain close; raw per-round samples
are retained. These are not whole Runtime clock/pacing or retail measurements.

Unselected scalar, mixed and QFSRV objects are byte-identical to the baseline;
maximum-credit times remain about 13.6/21.0/55.6ms. Their short proof-mode timing
variation is not a code improvement. Packed executable section bytes increase
10,583→12,136 (+1,553 bytes), including the four bounded private copies. This is
object text, not RSS or whole-file size. The hot recurrence uses XMM-register
`vpaddd`/`vpxor` instead of its previous repeated vector stack loads/stores.

Release AOT compiler SHA256:
`e31221c1b1bb6ce1c5c437628a3cdd2077b43b602747f6b0c853968c576c2779`.
The original retail package remains
`fae4b7132216a8257f394bfd3acddd04f797a300143e4031c611cf0bcba81dde`.
Earlier failed test attempts are retained: one wrongly demanded positive
selection in the text route despite absent vector PHIs; another accidentally
expanded the old quota test's scenario loop while adding new test scenarios.
Both test expectations/ranges are corrected; no quota policy or forced vector
promotion is changed to satisfy them. Final evidence above uses corrected tests.

## Evidence

The ignored `build/analysis/ee-vector-call-adoption` directory retains the actual
compiler objects, final ThinLTO IR, disassembly recipes, `product.py`, `checks.py`,
`a55.py`, `accept.py`, raw logs and hashes. The earlier exploratory rewriter and
initial measurements are retained separately from product acceptance.

The single-module text route for the tested packed input retains Context
accesses instead of vector PHIs and therefore correctly selects no copies. The
same input's actual ThinLTO output contains vector PHIs and four private copies.
Tests distinguish this conservative text fallback from ThinLTO selection at
both O2/O3 on x86/AArch64; they do not force the two optimized graphs to match.

No retail game is recompiled or restarted in this increment. Existing packages
need re-AOT to receive this codegen. No Runtime/thread/queue/clock change is made;
TSAN is not repeated for this compiler-only increment. A55 object compilation
is separate from RK3566 execution and performance evidence.
