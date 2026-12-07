# RP2350 U->U instruction trace (stage 2)

Date: 2026-12-07. Branch: exp/rp2350-uu-insn-trace-20261207. Product ELF: ce41059 (source tree `ipc-cut1-integrated-20261207`, HEAD ce41059).
Inputs: `rp2350-uu-insn-trace-20261207/raw/` (committed traces, byte-checked against a fresh run). Scripts and tables: `rp2350-uu-insn-trace-20261207/`.

## 1. Counts (steady state, round 1; round 0 is warm-up and equal)

| shape  | kind | API | insns | MPU-register store insns | DSB/DMB/ISB | SVC entries |
|--------|------|-----|-------|--------------------------|-------------|-------------|
| depth1 | pp   | 4   | 479   | 0                        | 0           | 2           |
| depth1 | pp   | 33  | 452   | 0                        | 0           | 2           |
| nested | pp   | 4   | 513   | 0                        | 0           | 2           |
| nested | pp   | 33  | 484   | 0                        | 0           | 2           |
| nested | up   | 4   | 632   | 5                        | 2           | 2           |
| nested | up   | 33  | 602   | 5                        | 2           | 2           |
| nested | uu   | 4   | 838   | 12                       | 2           | 2           |
| nested | uu   | 33  | 810   | 12                       | 2           | 2           |

Nested uu − pp: API4 838 − 513 = **325**, API33 810 − 484 = **326**.
depth1 pp reproduces 479 / 452 (tool check).

## 2. Outermost function per condition (per-function.tsv, instruction counts)

| function (outermost in the call chain) | pp4 | pp33 | up4 | up33 | uu4 | uu33 |
|---|---|---|---|---|---|---|
| armv8m_svc_detail::call_method | 263 | 0 | 267 | 0 | 310 | 0 |
| armv8m_svc_detail::call_descriptor | 0 | 234 | 0 | 237 | 0 | 282 |
| armv8m_svc_detail::exit_method | 199 | 199 | 252 | 252 | 255 | 255 |
| armv8m::ensure_object_window | 0 | 0 | 36 | 36 | 170 | 170 |
| armv8m_refresh_resume_grant | 0 | 0 | 26 | 26 | 52 | 52 |

The full table (including the svc handler, return stub, call entry and the two selftest workers) is in `per-function.tsv`.

Decomposition of the uu − pp difference (from per-function.tsv; the sums equal the totals in §1):

- API4: 325 = ensure_object_window 170 + armv8m_refresh_resume_grant 52 + call_method +47 + exit_method +56.
- API33: 326 = ensure_object_window 170 + armv8m_refresh_resume_grant 52 + call_descriptor +48 + exit_method +56.

## 3. Logical places of the uu − pp difference (labels-uu-pp.tsv)

Assertion: the label deltas sum to 325 (API4) and 326 (API33) exactly (aggregate_uu.py:259-260). Window split: inside the MPU window the uu delta is +518 (API4) / +525 (API33); outside it is −193 / −199 (aggregate_uu.py output). The window is coarse: it runs from the first to the last MPU-register store in the trace. It is not the same interval as the call_native or other intervals, so this split is not used for any decision.

Top 10 by |delta| (file order of labels-uu-pp.tsv). Source lines are ce41059.

| # | label | file:line (ce41059) | Δ API4 | Δ API33 | one-line description (checked against source) |
|---|---|---|---|---|---|
| 1 | L1 ensure_object_window: fast-path/version test | arch/armv8m/armv8m.hpp:968-984 | +66 | +66 | Reads the object's seq, compares with the programmed object and version, and returns early if they match; otherwise snapshots and reprograms. |
| 2 | L2 snapshot_object_window: seqlock copy | arch/armv8m/armv8m.hpp:778-789 | +46 | +46 | Reads seq, copies owner and the data/MMIO rbar/rlar, re-reads seq and checks it is even and unchanged. |
| 3 | L3 region_program: MPU writes and shadow update | arch/armv8m/armv8m.hpp:925-941 | +44 | +44 | Compares with the per-core shadow, writes RNR/RBAR/RLAR when different, updates the shadow and sets the dirty flag. |
| 4 | L4 canonical_region + region_matches | arch/armv8m/armv8m.hpp:714-719 | +38 | +38 | Canonicalises (rlar==0 → {0,0}) and compares rbar/rlar with the shadow. Evaluated twice per write in uu (see C2). |
| 5 | L9 resume: grant/stack window and in-place ceiling check | internal_headers/shizuku/armv8m_resume.hpp:9-49 | +36 | +36 | Resume path for unprivileged context: identity_object, grant refresh, stack window with shrink and ceiling check, caller protection switch. |
| 6 | L10 return_region: seqlock read of 3 fields | internal_headers/shizuku/templates/kernel_object.hpp:484-502 | +36 | +36 | Reads created, region_base and region_limit under a seq check (up to 3 attempts), else returns the closed window. |
| 7 | L12 row_load: atomic load | internal_headers/shizuku/templates/kernel_object.hpp:218 | +31 | +31 | Atomic `__atomic_load` helper used by the seqlock reads above. |
| 8 | L11 return_region_is_closed | internal_headers/shizuku/templates/kernel_object.hpp:475-482 | −15 | −15 | Seq-checked test that the return region limit is 0. Negative here: uu executes fewer of these than pp. |
| 9 | L6 switch_caller_protection call | arch/armv8m/armv8m.hpp:994-996 | +12 | +12 | Calls ensure_object_window for the caller object when the caller is unprivileged. |
| 10 | L13 identity_object | internal_headers/shizuku/templates/thread.hpp:288-292 | +10 | +10 | Returns the object of the top call record (in-place) or base_object. |

The remaining labels (L5 mpu_sync dsb, L7 shrink_stack_limit and record_return_sp, L8 set_region_window, L14 return/pop path, and "other") are in labels-uu-pp.tsv. Note: L7 `shrink_stack_limit` is at armv8m.hpp:546-547 and `record_return_sp` at 480.

## 4. Reduction candidates (not implemented)

Counts are executed-instruction counts from the traces (candidates-evidence.txt). Estimates are upper bounds from those counts. The disassembly was **not** re-checked in this pass.

**Status.** C1–C4 are demoted to unverified: their disassembly was not checked. C1 adds a compare-and-branch, so the net saving may be zero. The C3 and C4 figures are upper limits taken from counts; they are not reduction estimates. C0 is the first candidate.

| id | location (ce41059) | current count (uu4 / uu33) | conditions | estimate (insns saved per run) | risks | 2-core |
|---|---|---|---|---|---|---|
| C0 | native_call.hpp:459 (switch to the callee window) and native_call.hpp:303 (switch back on return). Instead of these switches, rely on the switch_caller_protection that armv8m_prepare_resume (armv8m_resume.hpp:47) always runs before the exception return | 4 ensure_object_window entries per uu nested round trip: 67, 18, 67, 18 instructions (2 switches, 2 same-object hits). Pairing with the call sites is by order (inferred, not checked) | uu nested; armv8m only, because native_call.hpp is shared with other arches | ≈ 36 per round trip (18 per direction: a 67-instruction switch replaces an 18-instruction hit at the later call), plus uncounted caller instructions. See the open point below | Unverified conditions: (a) both paths always reach armv8m_prepare_resume before the exception return; (b) identity_object() there is the unprivileged target context; (c) no code between native_call.hpp:459 and armv8m_resume.hpp:47 depends on the new window; (d) the region is still valid at the return. None checked. | Per-core shadow; not evaluated. |
| C1 | armv8m.hpp:931 (RBAR write in region_program), RBAR equal to the value last written in the same window | 1 instance each (insn 792 / 764); span is 4 insns, 2 at line 931 | uu only (none in up or pp) | ≤ 2 | Skipping the RBAR store needs proof that the region was not changed since by any other path. The RNR/RLAR order must be kept. | Shadows are per core, so the check is per core. Nothing crosses cores. |
| C2 | armv8m.hpp:714-719 evaluated again at 936 (canonical_region after region_matches) | 10 at first evaluation, 4 at second (uu4); 10/4 (uu33) | uu only | ≤ 4 | Pure computation; the compiler may already fold it, so the saving needs a re-check. | No cross-core effect. |
| C3 | identity_object (thread.hpp:290) from armv8m_resume.hpp:34 and native_call.hpp:515 | 10 + 4 calls (uu4); 10 + 4 (uu33) | uu and up | ≤ 10 (the L13 delta) | Caching across svc calls needs invalidation at every call/return push and pop. | Thread-local data; no cross-core effect. |
| C4 | ensure_object_window entries (armv8m.hpp:968) | 4 entries (uu4 / uu33); 2 in up | uu and up | ≤ ~66 for L1 in total; the per-entry share is unknown (average ≈ 16 for 4 entries, a guess) | The seq load (acquire) must stay, so the fast path cannot be skipped blindly. Only the snapshot can be skipped when the programmed id and seq match. | `s_object_window_seq` is shared across cores, so the acquire load stays. |

**C0 saving and remaining unverified items.** Removing the earlier call (native_call.hpp:459 or :303, a 67-instruction switch) makes the later call at armv8m_resume.hpp:47 go from an 18-instruction hit to a 67-instruction switch. Per direction: 67 + 18 = 85 → 67, so 18 is saved. Per round trip: 2 × 18 = 36. The 18 saved is the same whichever of the two calls is removed. Still unverified: (1) the pairing of call sites with trace entries (order-based inference, not checked against line numbers); (2) the caller's argument-preparation instruction count, which is not counted; (3) the conditions listed in the C0 row.

Caller attribution for C4 is unreliable (see candidates_evidence.py K4 docstring), so the entry counts come from nm-based counts instead.

## 5. Limitations (stated, not fixed)

- **Direct writes.** The harness wrote memory directly (not through product code). The nested uu log lists: boot stack ledger (0x20081800, 8 B), set_object_bounds 5th arg (0x20058018, 4 B), p_pool zero-fill (0x20041780, 256 B), p_pool[0..1] before cmd 1 (8 B), p_pool[0..3] (16 B). These are counted in the traces; they are not product cost.
- **cmd 1 not used.** Child creation was done with a harness svc from inside P, not with product command 1.
- **Root-U unresolved.** After CALL_METHOD(P, cmd=1), the root read as unprivileged (CONTROL=3, PSP=0). Not explained.
- **Object IDs.** The traces use IDs 54 and 55 (harness). The product cost_u_* objects may use different IDs, so the object IDs in the traces are not the product's.
- **No MPU enforcement.** Unicorn does not enforce the MPU. The MPU store lists are the stores the code issues, not the faults it would raise.
- **U caller at depth 1 only.** The unprivileged caller is at depth 1; deeper unprivileged chains are not traced.
- **MPU window definition is coarse.** Inside the window means [first, last] index of an MPU-register store. The inside/outside split is a boundary estimate, not a per-instruction state.
- **Trace covers one core.** No 2-core run was made; the 2-core notes above are reasoning from the code, not measurements.
- **Register/CONTROL view.** The unicorn RAZ/WI behaviour for PSP/MSP in unprivileged Thread mode is handled by reading them in handler view (IPSR=11). This is a workaround, verified by the asserts in §6.

## 6. Asserts (file:line and what they check)

trace_uu.py (every assertion passed in the final runs):
- trace_uu.py:43 — shape and kind are one of depth1/nested and pp/up/uu.
- trace_uu.py:64 — each selftest symbol matches exactly once in the ELF.
- trace_uu.py:149 — handler-view xPSR exception number is 11 (IPSR).
- trace_uu.py:150, 183 — MSP equals the value taken before the trace (handler view; readable for U callers).
- trace_uu.py:179 — caller CONTROL has bit 1 (SPSEL) set.
- trace_uu.py:396–398, 428–437 — child/leaf creation returns (0, child) and descriptor (0, 0).
- trace_uu.py:447, 468, 491 — CONTROL.nPRIV at resume equals the expected privilege of the caller.
- trace_uu.py:463 — svc number is the API, PSP is 32-aligned.
- trace_uu.py:482 — result is (0, 42).
- trace_uu.py:483, 489 — event sequence is svc, return, svc, return.
- trace_uu.py:492–494 — event API, the RETURN number 2, the 0xA55A marker, and the return address.
- trace_uu.py:497–499 — two SVC entries; the privilege of each svc frame matches the caller/callee.
- trace_uu.py:500 — leaf runs with the callee's privilege.
- trace_uu.py:501 — SVC_Handler executes exactly twice.
- trace_uu.py:504, 506 — MMIO accesses limited to the MPU block; PCs in the SRAM range.
- trace_uu.py:537 — depth1 length is 479 (API4) or 452 (API33).

aggregate_uu.py:
- 110 — counts_log equals the expected count per run.
- 131, 133 — row count and byte check against the ELF.
- 155 — every traced PC maps to an addr2line frame.
- 166 — each MPU store is `str`/`stm`.
- 170–171 — MPU store counts: uu 12, up 5, pp 0, depth1 pp 0.
- 216, 224 — per-function and per-location sums equal the trace counts.
- 257–258 — total deltas 325 and 326.
- 259–260 — label delta sums 325 and 326.
- 261 — window split sums to the total.

candidates_evidence.py: no asserts; it prints counts only.

## 7. Commands and results (this pass)

All with the venv python, at the stated paths.

- `trace_uu.py ce41059.elf <scratch>/final-nested-pp nested pp` — finished with no output (no error). Exit status not captured.
- `trace_uu.py ... final-nested-up nested up` — finished with no output.
- `trace_uu.py ... final-nested-uu nested uu` — finished with no output. Log: `COUNT nested uu api 4 round 1 insns 838`, `... api 33 round 1 insns 810`, `DONE nested uu`.
- `trace_uu.py ... final-depth1-pp depth1 pp` — finished with no output. Log: `COUNT depth1 pp api 4 round 1 insns 479`, `... api 33 round 1 insns 452`, `DONE depth1 pp`.
- `cmp` of all 12 final raw/stores files against `raw/` — all identical.
- `aggregate_uu.py ce41059.elf` — exit 0. Output: `api4 : uu=838 pp=513 delta=325`; `api33: uu=810 pp=484 delta=326`; `OK: bytes match ELF; counts {...}`.
- `candidates_evidence.py ce41059.elf` — exit 0. Output in candidates-evidence.txt.

Exit codes: the Bash tool reports success only as "no error"; explicit `$?` values for the trace runs were not captured in this pass. The aggregator and candidate script ran as single commands and returned output without error.

## 8. Facts and guesses

- Facts: the counts (§1), the uu − pp decomposition (§2), the top-10 labels and their deltas (§3), the candidate counts (§4), the assert lines (§6), and the byte equality of the traces with raw/.
- Guesses: the savings estimates in §4 (upper bounds from trace counts, not disassembly), the C0 call-site pairing (order-based, §4) and its net saving of 36 per round trip (18 per direction), the per-entry share for C4, and any 2-core effect (not measured).
