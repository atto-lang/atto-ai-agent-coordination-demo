# Native inference reservation acceptance plan (NOT EXECUTED)

Source: src/inference/inference_reservation.ores. The actor is pure Oreslang; Node is used ONLY for non-semantic source-policy tests. A production inference server is NOT included.

## Trust model and invariants
- One isolated actor instance per authenticated tenant + pinned model + exact source revision, configured only through a trusted factory. Strings supplied by a model are not identities or capabilities.
- reserve() records **trusted-adapter declared capacity units**, never measures KV cache, tokenization or allocated GPU memory. The serving backend must independently authorize and atomically bound real resources. No tool dispatch authorization is implied by a reservation ticket.
- Reserve and release are generation-CAS operations under one sealed critical loan. Counters are nonnegative; reserve checks remaining capacity with subtraction before addition, avoiding overflow. No ID reuse in the same incarnation. Tombstones cap requests at 4,096.
- Stopping admission does NOT erase live reservations; uncertain remote effects are kept reserved until authenticated reconciliation. release_verified() is a privileged adapter entrypoint **without cryptographic verification inside the actor**. It must not be reachable directly from untrusted callers.
- A crash loses the actor state. This is not durable metering, distributed quota enforcement, GPU preemption, physical isolation, exactly-once execution, nor a hard real-time scheduler.

## Required native guest scenarios (pending compiler/toolchain and runner)

| ID | Setup | Required observation |
| --- | --- | --- |
| I01 | Configure a tenant/model/revision with 2 slots, capacity 100 | Generation 1, counters 0 |
| I02 | Reserve job A at generation 1, 40 units | Ticket 1, generation 2, active 1, reserved 40 |
| I03 | Reserve job B at generation 2, 60 units | Ticket 2, generation 3, active 2, reserved 100 |
| I04 | Reserve C at generation 3 (1 unit) | Rejected, counters unchanged |
| I05 | Reserve A again, including after completion | Rejected as duplicate; tombstone retained |
| I06 | Release A with wrong ticket, tenant, model, revision, generation | All rejected; counters unchanged |
| I07 | Release A at correct CAS generation and ticket | Generation 4, active 1, reserved 60 |
| I08 | Repeat release of A | Rejected, no double refund |
| I09 | Stop accepting at generation 4 | Generation 5, phase draining; B remains reserved |
| I10 | Reserve new job after draining | Rejected; no cleanup of B |
| I11 | Release B after separately authenticated backend reconciliation | Active/reserved zero; not automatically reclaimed |
| I12 | Configure again, capacities >262144 or >64 slots | Rejected |
| I13 | 4096 distinct reservations created and released sequentially | 4097th rejected; no hidden ID recycling |
| I14 | Attempt stale generation concurrently from two requestors | Exactly one CAS succeeds |
| I15 | Model or tool response falsely reports tokens/tenant/receipt | Rejected at authenticated external adapter, never directly sent to actor |
| I16 | Kill worker before/after remote reservation/commit, restart host | Requires durable authenticated ledger/epoch; NOT IMPLEMENTED |
| I17 | Cross-tenant GPU contention, cancellation, timeout, eviction and memory isolation | Requires actual engine adapter, per-tenant quotas and measured backend memory; NOT IMPLEMENTED |

| I18 | Read generation, in_flight, reserved_capacity or phase with wrong tenant/model/revision | Each scoped `Result<int,String>` returns `Err`, including after draining; unauthorized handle access must separately be denied at capability boundary |

## Release gate
Run the source-only test by Node 22+ on a **trusted source-local** checkout:

    node --test tests/inference-reservation-source.test.mjs

It only checks source-structure and fixed guard text. Real native positive and negative semantics need exact-head Java/Graal and LLVM compilers, actor state loan parser/effect and borrow-checker gates, live guest traces, and zero-step CI triage. After that, test .NET/Wasm/Forge parity and real vLLM/SGLang serving with pinned model/tokenizer versions, actual GPU memory/prefill/decode usage, throughput, fairness and tail latency. No external benchmark speedup can be imported as an Oreslang result. Do not merge on static tests alone.


**2026-10-29 audit:** the four read APIs now take `tenant`, `model`, and `exact_revision` and return `Result<int,String>`. This is a scope equality check, not identity authentication; do not claim it prevents impersonation. `release_verified` still accepts externally asserted confirmation and is a privileged adapter-only protocol, not a validated signature or safe public method. See PR #12 `docs/AI_ML_SECURITY_AUDIT_20261029.md` for P0 blockers.

## Bounded executable reference (host only)

Run `node tests/inference-reservation-model.mjs` independently of the structural source checks. The finite-state reference explores all reachable states with 3 request identities, 2 simultaneous reservations and 3 capacity units, under atomic turns and no restart. It checks rejection atomicity, capacity/count/generation conservation, tombstone uniqueness, terminal draining and unrelated-reservation preservation. Scope, generation match and physical-completion evidence are abstract inputs; the model does not authenticate a caller or simulate actual GPU memory. Logical cancellation does not refund a physical reservation. Seven single-fault variants must each fail the checker (stale generation, over-capacity, duplicate identity, unverified release, wrong ticket, double refund and premature drain refund).

Local host-model result: 1,310 states, 214,840 transitions, 2,044 accepted transitions; 7/7 mutants rejected. This is neither executed Atto guest behavior nor a proof for unbounded identities or a production inference engine. Native guest I01–I18, exact-head compiler qualification and engine-side physical lifetime/cancellation refinement remain required. The reference command is portable across all compiler tracks but does not certify any of them.

## Physical-lifetime refinement acceptance (host model executed; native pending)

Run `node tests/inference-physical-lifetime-model.mjs`. Bounded scope: two actor slots, two incarnations each, one shared model and one page per live slot. The model explores 731 reachable states, 71,638 transitions, 2,498 state-changing transitions and 152 authorized visible reads; seven deliberately faulty variants are rejected. Actor identity, device completion and wipe completion are abstract trusted inputs, not implemented authentication, real device events or measured erasure.

All compiler tracks must independently implement and execute these guest/adapter scenarios. The fixture IDs are shared; unsupported device features must be reported explicitly, not skipped as passed.

| ID | Scenario | Required observation |
| --- | --- | --- |
| P01 | Two actors open sessions against one immutable model | Two distinct contexts; one shared model allocation |
| P02 | Start A, request cancellation while device is running | Physical allocation remains charged; no result publication |
| P03 | Deliver device completion after cancellation | Device pin retires; cancelled result is never visible |
| P04 | Attempt to wipe while a device pin is live | Rejected; device and allocation unchanged |
| P05 | Attempt to return a dirty page before wipe completion | Rejected; page remains charged |
| P06 | Wipe, release and reopen a slot | Fresh incarnation; no old context visible |
| P07 | Send an old incarnation completion after reopening | Rejected; new context and reservation unchanged |
| P08 | Actor B attempts read/publish/release of actor A's session | Rejected at authenticated capability boundary; neither context changed |
| P09 | Retire model while sessions remain | No new sessions; model stays allocated |
| P10 | Attempt unload with a live session | Rejected; no freed weights referenced by work |
| P11 | Complete and release last session, then unload | No live pins; one model retirement |
| P12 | Failed/asynchronous wipe or uncertain device outcome | Remain charged and quarantined; retry/reconcile without pretending success |

Target matrix: LLVM, Rust, Forge, Cranelift (native ABI); Java/GraalVM, .NET (AOT/lifetime adapter); Wasm, JS (worker/WebGPU completion); HDL, realtime (explicit capability profile, no unsupported GPU claim). Record exact compiler and runtime SHAs, executed guest traces, actual device or CPU adapter identity, and pass/fail/unsupported/not-executed per scenario. These requirements are not a compiler capability declaration. Multi-page sharing, actual cache erasure, restart reconciliation, fair batching, liveness, FFI lifetime and authenticated capabilities remain outside the bounded model.

## Shared KV-page ownership and eviction (bounded host model)

Run `node tests/inference-kv-page-model.mjs`. The bounded state machine uses two actors, two physical pages and one explicitly authorized immutable shared prefix, with separate logical mappings and physical device pins. It explored **996 states, 33,864 transitions, 5,462 state changes, 72 successful copy-on-write cases and 744 capacity-blocked copy-on-write cases**. All seven named fault variants were detected. A failed allocation never changes the original mapping. No sharing of private context is permitted. Sharing-domain membership, completion and wipe success are trusted abstract inputs, not implemented authentication or device evidence.

| ID | Required native guest/adapter observation |
| --- | --- |
| K01 | Both actors reference one authorized immutable prefix page; reference count equals two, physical allocation equals one. |
| K02 | Copy-on-write with spare capacity gives the caller a private page while leaving the original prefix and other actor's mappings intact. |
| K03 | Copy-on-write without capacity returns a bounded error and leaves both original mappings and accounting intact. |
| K04 | Private pages cannot be attached by the other actor; same prefix text alone is not sharing authorization. |
| K05 | Logical detach and cancellation retain outstanding physical device pins until verified completion. |
| K06 | Eviction with logical references or physical pins is rejected atomically. |
| K07 | Evicted pages remain charged/unavailable in quarantine until successful wipe; failed or unknown wipe does not admit reuse. |
| K08 | Every page reference/pin count reconciles against actual session mappings and physical operation lifetimes. |

These cases supplement P01–P12 and I01–I18 on all ten compiler targets. Require actual guest and adapter execution with versioned model identity, tenant sharing policy, capacity and device receipts. No production GPU allocator, real KV memory measurement, restart recovery, multi-domain sharing, ABA protection in the page model, or scheduler liveness is proven. The previous physical-lifetime model separately bounds two actor incarnations, and integration must refine both models jointly. The independent C++ oracle (blob cdd0fa69c07e33fa2a96df97898705df337026c2) was executed locally at Clang 17 -O1 with ASan/UBSan and GCC 14.2 -O2, both with -Wall -Wextra -Werror, yielding exactly 731 71638 2498 152. This is host-only evidence.

## Executable synthetic CPU model (host-only)

`tests/inference-tiny-cpu.cpp` contains a serialized C-ABI fixture for two fixed-capacity sessions against one immutable 3-token, 2-component weight matrix. Each step accumulates the token embedding and deterministically chooses the largest dot-product score (lowest token index on ties). It performs real arithmetic inference but is neither a pretrained transformer nor a deployable model engine. Owner IDs are supplied by a trusted caller and are not authentication. Output pointers must refer to valid writable host memory; calls must be serialized. The fixture does not expose actual device memory, asynchronous cancellation, secure zeroization, or cross-process persistence.

Run with:
```sh
g++ -std=c++17 -O2 -Wall -Wextra -Werror tests/inference-tiny-cpu.cpp -o /tmp/atto-tiny
/tmp/atto-tiny
clang++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all tests/inference-tiny-cpu.cpp -o /tmp/atto-tiny-san
/tmp/atto-tiny-san
```
Exact tested Git blob: d068e64f7671d839720f3855253232b8f6e25c5b. GCC 14.2 and Clang 17 each returned `ATTO_TINY_CPU_HOST_PASS 73812`. The reference checks every nonempty prompt up to eight tokens (9,840 prompts), comparing 73,812 incremental outputs to independently calculated token-count scores. Interleaved sessions, foreign owner, stale handles, invalid input, capacity exhaustion, duplicate close, and reset on reuse have explicit checks.

| ID | Portable guest/adapter acceptance requirement |
| --- | --- |
| T01 | Two independent actor-owned sessions share immutable weights and predict different tokens from different histories. |
| T02 | Invalid token, foreign owner, and stale handle reject without publishing a result or mutating the admitted session. |
| T03 | Third live session and ninth token reject at capacity; existing sessions remain usable. |
| T04 | Closed slots reopen with a distinct generation and cleared context; an old handle cannot affect the new session. |
| T05 | All bounded token histories agree with the independent arithmetic oracle, including deterministic tie breaking. |

These five cases add a concrete CPU numerical reference to I01–I18, P01–P12 and K01–K08. All ten backend tracks must report actual guest/adapter evidence independently; this file alone qualifies none. A production C ABI needs caller/capability authentication, concurrent synchronization, validated model loading, thread/engine ownership, physical completion and cache accounting, and durable recovery. The pretrained-model/llama.cpp milestone remains open.

## Real llama.cpp CPU adapter candidate

The draft adapter `tests/llama_cpu_adapter.cpp` targets upstream llama.cpp b6000 commit `4762ad7316dcdec20016ab5985fb46a27902204d` (reviewed header blob `6f454a508a06c80bb92fab68f97f06e6cb95ccd5`). It has a process-global mutex, two contexts, per-slot nonwrapping incarnation IDs, caller-supplied owner identifiers, bounded token counts, greedy finite-logit selection and failed-decode quarantine. It uses the real engine API when ATTO_LLAMA_TEST_STUB is absent. The local test double is not linked into that path.

Exact adapter blob `5f5c3acb5eaa8d02bff52a1c3caead9c0ed41177`: local GCC 14.2 -O2 and Clang 17 -O1 ASan/UBSan builds with -std=c++17 -Wall -Wextra -Werror -pthread -DATTO_LLAMA_TEST_STUB both returned ATTO_LLAMA_STUB_PASS. Local header inspection does not certify real-engine compilation. `tests/llama_cpu_smoke.cpp` blob `7d1e6996e39c0927a705ea9fb10ea4a9dfdf3f3d` compiled to objects with both compilers; link/run against real llama.cpp and model are NOT EXECUTED. Its three arguments are trusted model path and two distinct valid model token IDs. Run it against a locally provisioned, license-reviewed, digest-pinned GGUF with approved size and memory requirements. No model download, real decode, GPU inference, native Atto guest, authentication, secure erasure or physical memory quota is established. Owner identifiers are not credentials. The mutex serializes decode and can block callers: a production adapter must use a dedicated worker, not an actor carrier. The model-loading path is trusted-only and must be size/format/digest admitted outside this draft. Failed load/exception handling, upstream cleanup guarantees, real allocator bounds and finite-logit policy require real-engine validation before production.

`node tests/llama-adapter-state-model.mjs` explores 540 states, 27,540 transitions, 2,220 state changes, and rejects all six single-fault variants. It is an atomic-turn bounded abstraction (two slots, two epochs, two tokens), not a refinement proof of C++ or the engine.

| ID | Required guest + adapter evidence |
| --- | --- |
| L01 | Build and link real pinned llama.cpp CPU backend, excluding the stub macro; record model SHA256 and toolchain. |
| L02 | Replay the same token history after interleaving another session; compare exact greedy tokens with a fresh isolated context. |
| L03 | Reject foreign and stale handles without output publication; close/reopen uses a new incarnation. |
| L04 | Inject actual backend decode failure; quarantine context, reject further steps and complete safe teardown. |
| L05 | Reject context/session capacity overflow and unload with a live session; no physical resource oversubscription claim without engine measurements. |

These supplement I01–I18, P01–P12, K01–K08 and T01–T05 across all ten compiler tracks. Real native guest and actual model execution remain required. Backend-specific unsupported capabilities are not passing cells.

## C ABI readiness regression and independently compiled consumer

The superseding adapter blob is `0e2d5bc07a81d9efee776dc605841f136203fb3f`, header `0b4b634576fefda74cc45c57d49caab4f8984e5f`, and C caller `a47c9329a35eba4aefa087d9072ddf1529db700e`. The engine becomes ready only after successful validation; a non-null partially initialized model cannot admit contexts. A stub fault throws after model allocation during vocabulary access; the C caller verifies failed load, no new session, unchanged output and explicit shutdown. Removing the ready/terminal admission guard causes this regression to abort (exit 134). The original native C++ stub suite remains separately executable.

From the repository root:
```sh
gcc -std=c11 -O2 -Wall -Wextra -Werror -c tests/llama_cpu_c_abi_test.c -o /tmp/atto-c.o
g++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread -DATTO_LLAMA_TEST_STUB -DATTO_LLAMA_NO_STUB_MAIN -c tests/llama_cpu_adapter.cpp -o /tmp/atto-cpp.o
g++ -pthread /tmp/atto-c.o /tmp/atto-cpp.o -o /tmp/atto-abi
/tmp/atto-abi
/tmp/atto-abi load-failure
```
Both GCC 14.2 optimized and Clang 17 ASan/UBSan (instrumented C and C++ objects and executable) returned ATTO_LLAMA_C_ABI_PASS, ATTO_LLAMA_C_LOAD_FAILURE_PASS and separately ATTO_LLAMA_STUB_PASS. All three committed blobs match the locally compiled inputs. This is C-to-C++ host ABI evidence against a synthetic stub, not real llama.cpp or guest execution.

Additional cross-backend acceptance L06: a failed or interrupted model validation must not publish a usable model/session handle; verify rejected opens and unchanged output, and safe retirement when cleanup is known to succeed. L07: compile an independent consumer against the public C header and check exact status values, invalid output preservation, owner/session isolation and stale generation rejection. A production adapter still requires real engine/model qualification and fail-closed uncertain teardown; a blocking mutex must not execute on an actor carrier. No cryptographic authentication or secure erasure is established.

## Dedicated inference worker prototype (host only)

The bounded two-lane native worker in `tests/inference-worker-test.cpp` (blob `4868f929464f86fb2b54d2a261762ecba8efb8f7`) runs one trusted decode callback on a separate thread outside the scheduler mutex. Admission and polling use short mutex-protected sections (not wait-free); tickets never wrap; one outstanding job per lane bounds memory. Queued cancellation never enters the engine. Running cancellation retains the lane and discards the result after physical completion, quarantining the context. Failed decode publishes error status only and quarantines on consumption. Reset is a trusted host operation after verified context retirement, not proof of actual retirement. Destruction drains and joins; a stuck callback can block destruction indefinitely, so do not invoke it on an actor carrier.

Local exact-blob evidence: GCC 14.2 -O2 and Clang 17 -O1 ASan/UBSan, C++17, -Wall -Wextra -Werror -pthread, returned ATTO_INFERENCE_WORKER_HOST_PASS; 100 additional GCC executions passed with a 5-second external timeout each. Three native single-fault mutations (early cancellation refund, error token publication, bypass of cancellation quarantine) all aborted with exit 134. No real llama.cpp or compiled guest used.

`node tests/inference-worker-model.mjs` (blob `14c307c92138cccbfd3ae680522fc9386ae5cb4a`) checks 321 reachable states, 8,667 transitions and 997 state changes in the isolated V8 model evaluation. All five mutants were detected (fixed priority, cancelled result publication, stale ticket, early refund, reset while running). Two lanes and two tickets per lane are bounded; failed completion abstracts directly to quarantine rather than the native error-status consumption transition. Fairness means a continuously queued lane is overtaken at most once, conditional on dispatch progressing and callbacks returning. This is not a temporal bound or a refinement proof of C++ synchronization.

| ID | Required native guest and adapter observation |
| --- | --- |
| W01 | Saturated lane rejects admission without changing the original ticket or output. |
| W02 | Queued cancellation does not execute decode; running cancellation keeps physical capacity until actual completion. |
| W03 | Cancelled output is suppressed and failed decode publishes error status only; context is quarantined until independently confirmed retirement. |
| W04 | A stale ticket cannot cancel, consume, or reset a newer request. |
| W05 | Under finite callbacks and progressing dispatch, a continuously queued two-lane request is overtaken at most once. |
| W06 | A blocked inference callback does not execute on or park the actor carrier; shutdown/join runs only on a trusted non-carrier path. |

All ten compiler tracks share these obligations; actual actor runtime integration and independent compiled guest evidence remain pending. No authenticated identity, actual GPU cancellation, production scheduler, unbounded liveness or real model inference is asserted. Existing #16 is the canonical inference work; legacy reservation draft and ML training work are not merged or superseded by this host prototype.

## Worker / adapter composition and host ABI portability

Worker implementation is shared in `tests/inference-worker.h` (blob `a68e820663b2ea2921fcdcb318f852c1e6aafe54`). This replaces the inlined worker in the earlier standalone test; behavior unchanged, new standalone test blob `0ccfeb2ef3688b607f1144f21bfc9e78a4e9a3ee`. Composition test `tests/inference-worker-llama-test.cpp` blob `ce770917f5179f89da1daa4275d216f11bf99c94` links the existing adapter stub (blob `0e2d5bc07a81d9efee776dc605841f136203fb3f`). A deterministic gate stops the callback after decode has mutated its context but before publishing completion. Cancellation preserves occupancy, suppresses output, and forces explicit adapter close/reopen before trusted reset. Another session remains independent. Adapter failure after mutation poisons the context and publishes only status. This is trusted host composition, not a production worker API: caller must serialize lane lifecycle, prove physical retirement before reset, and keep callback storage live through worker join.

Local exact-blob execution: GCC 14.2 -O2 and Clang 17 -O1 ASan/UBSan both passed standalone and composition tests, and 100 extra GCC composition executions passed. Three native mutants (early refund, error token publication, skipped quarantine) each exited 134. Build from repo root with C++17 -Wall -Wextra -Werror -pthread, defining ATTO_LLAMA_TEST_STUB and ATTO_LLAMA_NO_STUB_MAIN for adapter composition:
```sh
g++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread -DATTO_LLAMA_TEST_STUB -DATTO_LLAMA_NO_STUB_MAIN tests/llama_cpu_adapter.cpp tests/inference-worker-llama-test.cpp -o /tmp/atto-composition
timeout 10 /tmp/atto-composition
```

`tests/inference-worker-trace-test.cpp` (blob `bcb5a7a3b04984440ecf7174c7d48930b91848b8`) independently enumerates every pair of length-three binary histories and every order-preserving shuffle: 64 pairs × 20 shuffles = 1,280 traces and 7,680 predictions. Both GCC 14.2 optimized and Clang 17 ASan/UBSan returned ATTO_WORKER_TRACE_PASS 1280 7680, with the same flags as composition. Each submit/consume is sequential; this is bounded executable trace agreement with an independent counting oracle, not exhaustive thread-scheduler exploration or an unbounded refinement proof.

`tests/LlamaCpuFfmTest.java` (blob `e2bd04702ed4d376087c3cb961218fab32a6ee72`) independently consumes the actual C ABI shared library using OpenJDK 21.0.12.1 preview FFM on Linux x86-64:
```sh
g++ -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -shared -pthread -DATTO_LLAMA_TEST_STUB -DATTO_LLAMA_NO_STUB_MAIN tests/llama_cpu_adapter.cpp -o /tmp/libatto_llama_stub.so
javac --enable-preview --release 21 -d /tmp tests/LlamaCpuFfmTest.java
java --enable-preview --enable-native-access=ALL-UNNAMED -cp /tmp LlamaCpuFfmTest /tmp/libatto_llama_stub.so
```
Observed ATTO_LLAMA_JAVA_FFM_HOST_PASS. This qualifies a JVM host binding with JDK 21 preview APIs, not JDK 25 final FFM, GraalVM Native Image, or Atto guest lowering. The Java fixture calls synchronously; do not run such calls on an actor carrier.

| ID | Required guest + adapter evidence |
| --- | --- |
| C01 | Cancel after decode mutates context but before result publication; suppress result and preserve occupancy until callback completion. |
| C02 | Quarantined lane reopens only after successful old-context close and fresh session generation; stale worker tickets and engine handles fail. |
| C03 | All bounded two-session token histories and ordered shuffles match independent numerical oracle, with no context bleed. |
| C04 | Independently bind native ABI using backend's supported FFI; validate status, pointer widths, output preservation and handle lifetime. |

No new compiler support claim. Real pinned llama.cpp/GGUF, actor integration, actual asynchronous streaming, JDK25/Graal AOT, hardware memory accounting and independent backend guest execution remain pending.

## Uncertain context retirement (fail closed)

Superseding adapter blob `fb72e98404cf3d7675a04117e81f8b7e7e54346b`, header `61aa39fc5a8e41c16b6f896f2386cb418d51a2f6`, regression `dd200425bbbc0a58630b1e153e5bd033963dbbce`. A context teardown exception may occur after destruction; repeating it can access freed memory. Context creation exceptions or synchronization/destruction exceptions during close freeze the engine: initial EXCEPTION, then POISONED for every public operation. Do not retry close, reuse the slot or unload model weights; supervised process retirement is required. This intentionally sacrifices availability and retains resources on uncertainty. Unsupported model validation now defers model cleanup to explicit shutdown. Model/backend initialization exceptions, allocator internals, process supervision and actual engine cleanup remain separate qualification obligations.

Exact-blob local GCC 14.2 optimized and Clang 17 ASan/UBSan builds of the new teardown regression and original adapter stub test passed. Both toolchains also passed worker composition and 1,280 trace/7,680 prediction regressions per toolchain. OpenJDK 21.0.12.1 FFM test passed against the updated stub shared library. Removing the uncertainty guards in a local mutant caused AddressSanitizer heap-use-after-free in the second close (exit 1). The fault is synthetic; no real llama.cpp teardown defect is claimed.

```sh
g++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread -DATTO_LLAMA_TEST_STUB -DATTO_LLAMA_NO_STUB_MAIN tests/llama_cpu_adapter.cpp tests/llama_cpu_teardown_test.cpp -o /tmp/atto-teardown
timeout 15 /tmp/atto-teardown
```
Expected ATTO_LLAMA_UNCERTAIN_TEARDOWN_PASS. Also run Clang -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all with the same defines.

`tests/llama-uncertain-teardown-model.mjs` (blob `87482c6c08a60a14d739ec47991ab22716f9e6da`) executed in isolated V8: 106 reachable states, 5,830 transitions, 401 state changes, all five named mutants detected. Two slots, two epochs, atomic transitions and abstract fault outcomes. Not a proof of library behavior or native synchronization.

| ID | Required guest/adapter observation |
| --- | --- |
| U01 | A context destruction failure with uncertain physical outcome prevents further close attempts, new admissions, result publication and model unload. |
| U02 | A context creation exception with unknown allocation outcome blocks further engine operations; outputs unchanged. |
| U03 | Supervised process retirement is the only recovery path for an uncertain engine; no in-process capacity refund is inferred. |

U01 is exercised against the native stub, U02 is modeled but the native fault injection for creation is pending, U03 supervisor implementation remains pending. These obligations supplement the 60 existing scenarios across all ten tracks. Actual compiled Atto guests and real pretrained-model execution remain unqualified.
