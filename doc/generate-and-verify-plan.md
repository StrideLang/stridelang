# Stride for generated, verifiable programs: plan

Status: step 1 in progress, 2026-12-03, on `validate-everywhere`
branches (see "Progress" at the end). The syntax v2 work is dropped and
reverted, so this plan is about the current syntax.

## The goal

Stride's pitch becomes:

> A program that compiles has static timing, bounded memory and typed
> connections everywhere. Its behaviour can be stated in the language and
> checked by tests, monitors and a model checker. It is small and regular
> enough for a model to write, and the compiler tells the model exactly
> what to fix.

Two claims, kept apart:

1. **Well-formed and safe.** The compiler proves it, with no tests: types,
   rates, domains, bounded memory, bounded time per tick, and the boundary
   to C.
2. **Does what was intended.** The language can state the intent
   (invariants, scenarios, properties), and tools check it. People review a
   graph and a list of properties, not generated code.

Stride should not claim formal verification until step 6 exists.

## Where Stride stands

What already supports the goal:

- **Static by design.** No heap, every entity's size known at compile
  time (`language/memory_management.md`), rates and domains resolved
  statically, state machines declared rather than encoded.
- **A self-describing schema.** `Schema.stride` and `CoreTypes.stride`
  describe every kind and property in Stride itself.
- **Typed errors.** `LangError` has a type, the tokens and the location.
- **Tests in the language.** `functionTest` and `stridetest`
  (`compiler/unit_testing.md`), and in boardgame the scenarios and the MCP
  tools `check_game`, `why_not`, `run_scenarios` and `analyse_balance`.
- **One code generator, several ways to run it.** The JIT, `stride build`
  and `stridec` share stridejit's LLVM generator; stridegen's C++
  generator is down to helpers (`StrideCppGen`). Differential testing has
  to compare runs of that one generator (see step 1).
- **A program layout.** `env.getProgramLayout().toJson()` already writes
  `<board>.layout.json` for `stride build`.

What undercuts it today:

- **The JIT doesn't validate.** `stride compile`, `build` and `flash` run
  the `CodeValidator`; libgame, Whitebox and the stridejit tests don't. The
  JIT compiles past real mistakes, for example by silently dropping a
  `reset:` whose trigger doesn't exist.
- **The validator checks only the main file**, not imported files.
- **The C boundary is unchecked.** A `platformModule` whose declared output
  type doesn't match the LLVM type it returns corrupts memory silently
  (the `i32`/`i1` case in boardgame's `CLAUDE.md`).
- **Loops are unbounded.** A `loop` repeats until `terminateWhen`
  (`language/callables.md` 6.1) with no iteration limit, so the time per
  tick isn't bounded.
- **Rate sentinels overlap.** `-1`, `0` and `none` mean different things
  that the compiler doesn't tell apart. Domain checks only ask whether
  the rate is above zero; what makes a domain one-shot is being
  `RootDomain`; `IgnoredRateInOneShotDomain` also fires for `rate: 0`
  loop domains; and inside stridegen `-1` also means "unknown".
- **Errors are text only.** There is no machine-readable diagnostics
  output, no stable error codes, and no suggested fixes.
- **No language server** in these repos. The VS Code extension ships as a
  bundled `.vsix`, and its source isn't here.

## What to remove

Each item makes Stride harder to generate, harder to check, or adds a
second way of writing the same thing.

| Remove | Why | Instead |
|---|---|---|
| **Silent fallbacks in the JIT and code generators** (dropping an unknown `reset:`, ignoring `default:` on a trigger, unknown properties) | A program builds and doesn't do what it says. | Errors, once the JIT validates (step 1). |
| **The numeric rate sentinels `-1` and `0`** | Three spellings of "no periodic rate"; `-1` also means "unknown" inside stridegen. | `rate: none` plus an explicit `execution:` kind (`once`, `loop`, `event`), and a warning that names the right kind of domain. |
| **Unbounded `loop`** | The time per tick can't be bounded. | Every loop states `maxIterations:` (or iterates a sized array); reaching the bound is a defined outcome, not a hang. |
| **`@` with three meanings** | Variant tag, peripheral address and stream domain prefix share one symbol. | Keep `@` for variant tags and the stream domain prefix. A peripheral's base address becomes an `address:` property, written once in the hardware files. |
| **The fast data parsers** (`StrideDocument`, `StrideReader`) | A second parser that can disagree with the compiler's. | Either retire them, or test them against the compiler's parser on the corpus. |
| **IR types written in external call templates** (`call i32 @f(i32 %%intokens:0%%)`, 30 of 199 templates) | They decide nothing: the call's type comes from the platformModule's `inputs:`/`outputs:`. They can only drift. | Step 1 makes a disagreement an error; then `stride fmt` rewrites them to the short form (`@f %%intokens:0%%`), and the typed form is retired. |
| **Hard-coded names in the compiler**: member names in `codeanalysis.cpp` (`size`, `rate`, `frame`, `status`), and the `Sleep` module, which the generator recognises by name | Behaviour that isn't in the schema, so neither a model nor the validator can see it. | Read from the schema, as `resolveMemberAccess` already does for member types. |

## What is missing

### 1. Validate everywhere (first)

- **The JIT validates.** `StrideEnvironment::setValidate(true)` becomes the
  default for every caller, libgame and Whitebox included. Before turning
  it on, rerun the corpus (stridejit fixtures, examples, boardgame games)
  and fix the fixtures with real mistakes.
- **The validator walks imported files**, not only the main file. Errors
  in the library are bugs in the library and fail its tests.
- **The C boundary is checked.**
  - At JIT link time, compare each `platformModule`'s declared signature
    with the LLVM function type of the symbol it binds; a mismatch is an
    error.
  - For AOT, generate the C prototype from the declaration into the
    runtime header, so the C compiler checks the implementation.
  - boardgame's `__game_*` functions get the same check.
- **Differential testing.** There is no second generator to compare
  with, so compare what can differ: every `functionTest` at `-O0` and
  `-O2` (optimizer-dependent bugs, such as the Release-only stack
  corruption seen in the JIT), and on the host against a target simulator
  (simavr for AVR) for the target lowering. A reference interpreter of the
  core form would be the independent second implementation, later.

Done when: the JIT and AOT paths reject the same programs, the library
validates clean, and a deliberately wrong `platformModule` signature fails
to compile.

### 2. One written form

- **`stride fmt`.** Token-based, with an AST comparison of input and
  output as its safety net. It settles layout (indentation, spacing, one
  statement per line) and rewrites the forms listed in "What to remove"
  that have a replacement.
- **Run it** over the library, examples, boardgame games and tutorials.
- **CI runs `stride fmt --check`** on every repo, so examples found anywhere
  look the same.

### 3. Built for a model to write

- **Structured diagnostics.** `--diagnostics=json` on `stride`, `stridec`,
  `stridetest` and the JIT's error list. Each error has a stable code
  (`E0123`, derived from the `LangError` type), the written range, the
  expected and found values, and a suggested fix when there is one
  ("did you mean `Gain`?", "add `maxIterations:`"). Each code has a page in
  the docs.
- **Grammar and schema export.**
  - `stride grammar --gbnf` writes a grammar for constrained decoding
    (llama.cpp, Outlines), generated from the parser's grammar, not
    maintained by hand.
  - `stride schema --json` writes every kind, its properties, their types,
    allowed values and slots, from `Schema.stride`.
- **A one-file reference for model context.** A short document of the
  written form, every kind, and one example each, generated from the schema
  and the docs and kept under a size budget.
- **A Stride MCP server**, like boardgame's: check a file, explain an error
  code, list a kind's properties, run tests, show a domain's graph, show
  the guarantees report (step 4).
- **An evaluation set.** Tasks written in plain language, each with
  `functionTest`s that decide success: "a debounced button that toggles an
  LED", "a one-pole low-pass at 1 kHz". Run models against it before and
  after each syntax or diagnostics change. Syntax decisions are measured,
  not argued.

### 4. State the guarantees

- **A guarantees report.** `stride check --report` (and the MCP tool)
  lists, per domain:
  - memory: state size, stack bound, buffers (from the program layout);
  - time: the worst-case operation count per tick, from bounded loops and
    the call graph; cycle estimates per target later;
  - every C boundary crossed, by `platformModule`;
  - every domain crossing and how it is buffered.
- **Ranged types.** `signal Duty: Real in 0.0..1.0`, `Int in 0..255`. The
  validator checks literals and connections; interval analysis (step 5)
  checks computed values.
- **Units.** The open "unit literals" question becomes units of measure:
  `1 kHz` has a dimension, and connecting a frequency to a time is an
  error. Rates already have units implicitly.
- **Numeric hazards.** Integer overflow on small targets (AVR's 16-bit
  `Int`), division by zero, NaN from `Real` operations, reported where
  interval analysis can't rule them out.

### 5. Specifications in the language

- **Invariants.** `invariant NeverBothOn { holds: not (A and B) }` on a
  domain: a property that must hold at every tick.
- **Temporal properties** for state machines: every state is reachable, no
  state traps the machine unintentionally, a request is answered within N
  ticks.
- **Three ways to check them**, from cheapest:
  1. **In tests.** `functionTest` checks every invariant at every tick it
     runs.
  2. **On the target.** Invariants compile to runtime monitors in a
     monitor domain that reports violations over the serial port, with a
     build option to strip them.
  3. **Exhaustively.** Step 6.
- **Scenarios for games.** boardgame's `.scenarios.json` move toward
  Stride declarations (`scenario` next to `functionTest`), so a game and
  its checks are one language. Decide after step 5.1 exists.

### 6. Model checking

- **Start with the finite part.** State machines, switches, triggers and
  bounded integers are finite. libgamedoc's state graph already explores a
  game's states; generalize that exploration into a library-level checker
  for small programs.
- **Then export.** Translate Stride's core form to Lustre and check with
  Kind 2 (k-induction), or encode a domain's tick as an SMT transition
  relation and run bounded model checking with Z3. Domains are clocks, and
  signals are streams, so the mapping to Lustre is close.
- **Report in Stride's terms.** A counterexample becomes a `functionTest`
  that reproduces it, written in Stride.

Done when: an invariant on a state machine in an example program is proved
or refuted, and a refutation is a test that fails.

### 7. Review without reading code

- **Graph output.** `stride graph` writes a domain's dataflow graph (DOT or
  JSON), with state machines as diagrams. Whitebox already does this for
  games; this is the general version.
- **Explanations.** `stride explain <entity>`: what writes it, at what
  rate, from which domain, with which guarantees. libgamedoc's "why not"
  and turn story are the model.

## Gaps other languages cover today, and how Stride moves in

A Stride project today needs another language for these. For each, Stride
either moves in or keeps out and checks the boundary.

| Area | Today | Plan |
|---|---|---|
| **Device drivers and register access** | C in the platform runtimes, reached through `platformModule`. | **Keep the logic out, move the description in.** Stride has no procedural code, so sequential driver logic stays in C behind the checked boundary (step 1). Register layouts are already Stride data (`peripheralIp`); generate the C register accessors and the platformModule declarations from them, so both sides of the boundary come from one description. Setup sequences that are only register writes run as streams in the one-shot init domain once the stream-order plan keeps them in text order. What stays in C is listed by the guarantees report. |
| **Hardware descriptions** | Already Stride (`hardwareBoard`, `device`, `core`), checked by `checkHardware`. | **Stay in.** Add ranged and enumerated properties (pin capabilities, address ranges) so a board file is checked as tightly as CUE or Pkl would check a config. |
| **Model checking and proofs** | Lustre/SCADE with Kind 2, or Dafny and Lean, none of which read Stride. | **Move in by export** (step 6). Stride states properties; external checkers prove them. Stride doesn't add proof syntax (`requires`/`ensures`, loop invariants). |
| **Runtime monitoring** | Hand-written checks in C, or NASA's Copilot for stream monitors. | **Move in** (step 5): invariants compile to monitors, Copilot-style, with constant memory. |
| **Numeric analysis** | Faust does interval analysis on signals; C relies on sanitizers at runtime. | **Move in** (step 4): ranged types, units and interval analysis. |
| **Test specifications for games** | JSON scenarios in boardgame. | **Move in** after invariants (step 5). |
| **Game descriptions** | Ludii (ludemes), GDL, RBG. Ludii's corpus has over 1000 games, and LLM-generated Ludii games have been checked by self-play. | **Compete.** boardgame's analysis and MCP tools already give the generate-and-check loop. Port a handful of Ludii's simpler games as an evaluation set to compare rule length and generation success. |
| **Host applications, UI, ML** | C, C++ or Python through the generated header (`--emit-header`). | **Keep out, check the boundary.** The generated header is the contract. Add a header-vs-object check to `stridec` and bindings generated from the same declarations (Python first). |
| **Build and packaging** | CMake and Bazel integrations; `use System on Board` in Stride. | **Stay as is.** |

## Order

1. **Validate everywhere** (step 1). Without it no other claim holds.
2. **Remove** the items in "What to remove", alongside **`stride fmt`**
   (step 2), since the formatter performs most of the removals.
3. **Diagnostics, exports and the evaluation set** (step 3). The
   evaluation set comes early so later syntax changes can be measured.
4. **The guarantees report, bounded loops, ranged types and units**
   (step 4).
5. **Invariants, monitors and game scenarios** (step 5).
6. **Model checking** (step 6) and **review tools** (step 7).

## Open questions

- Should units be part of `Real`'s type (`Real<Hz>`) or a separate
  property (`unit: Hz`)?
- Do invariants belong to domains, to modules, or both?
- Kind 2 through Lustre, or a direct SMT encoding? Lustre gets a mature
  checker; SMT avoids a second language in the toolchain.

## Progress

### Step 1, on `validate-everywhere` branches (merged piece by piece)

Worktrees `<repo>.worktrees/validate-everywhere` of strideparser,
strideutils, stridegen, stridejit, strideroot and stridelang, built
together in `build/validate` (superproject `build/validate-super`).

Done in stridejit:

- **The JIT validates by default.** `StrideEnvironment`'s `m_validate`
  starts on; only stride's `--no-validate` turns it off.
- **Library errors are reported to the library's tests.** Errors in files
  under STRIDEROOT used to be dropped for every program; now they are
  reported when the program being compiled is itself in STRIDEROOT, so
  `stridetest` on the library's tests validates the library code they use.
- **Host functions are checked.** `registerHostFunction(name, fn)` records
  a C function with the C++ type it was compiled with
  (`hostfunction.hpp`), and binds it. `compileInMemory` compares every
  external declaration in the module with it before linking and fails on a
  mismatch, naming the platformModule, its file and line, and both
  signatures. The JIT's own 34 runtime functions are registered the same
  way. Functions found only in the process are listed by
  `uncheckedHostFunctions()`.
- **No hard-coded `ResetDomain`.** The generator treated a module entity
  in a domain named `ResetDomain` (declared nowhere) as making the module
  domain-only. It now applies that to any entity whose `domain:` names a
  declared domain outright, and the test declares its `ResetDomain`.
- **Template types are checked.** IR types written in a `processing:`
  call template must agree with the declared inputs and outputs.

- **The check found a real boundary bug.** The JIT's GPIO functions took
  `uint8_t` where the program passes a `Switch` (`i1`, upper bits
  undefined); the C side masked the bit by hand. A `Switch` now crosses as
  a C `bool`: the JIT marks `i1` parameters and results `zeroext`, as C
  compilers do, and the GPIO runtime takes `bool`.
- **What validation found, fixed.** In stridejit fixtures: ten
  `reset: Reset` naming a trigger that was commented out (the JIT dropped
  the reset; the mistake is kept in `loop_undeclared_reset.stride` for the
  tests), `default:` on a trigger, `propertyBlock`, a shadowing iterator.
  In the library: `Window/Functions.stride` named a signal `Size` (a data
  type), three loops in `CallableTest.stride` reset by an undeclared
  `Reset`, two size constants without `type: Int`. The PIO encoder read a
  `streams:` property states don't have; it reads `onProcess:`, and the CPU
  code generator leaves the state machines of a hardware domain to it.
- **Validator false positives, fixed.** A signal read only as a call's
  property got no rate (it takes the call's, or its own domain's). A
  module's array sized by the module's own constant wasn't found. A
  `functionTest`'s streams couldn't see its target's entities: the schema
  now marks a typeProperty `providesScope: on` (`target`, `function`) and
  the validator scopes the streams by it. Constraints can now compute
  (`n * (n - 1)`); one whose values can't be known while compiling (a port
  rate inside a module's own definition) is a warning, not an error with no
  text.

Tests (Release build `build/validate-release`): stridejit 351/352 (the
cache benchmark can't pass while the compiler has uncommitted changes),
stridegen 145/145, strideutils 114/115 (the lint test that needs the repos
side by side), strideparser 68/68, library tests under `stridetest`
127/136 (before the decision on defaults below).

- **Defaults are literals or constants** (decided 2026-12-03). `signal`'s
  `default:`/`value:` and `switch`'s `default:` accept a literal or a
  constant; a constant must have its value before defaults are set (given
  in its declaration, or filled by a top-level or `onLoad:` stream), else
  `DefaultNotReady`. The JIT's case for a default naming the module's main
  input is gone. `Select` now takes its condition as its main input
  (`Cond >> Select(whenOn: A whenOff: B)`), which fixed two callers that
  already wrote it that way and were silently wrong; `Timer`, the sequencer
  pass and the tests use it. `Kalman` starts its state from
  `initialX`/`initialP` with explicit streams on the first sample.

Tests after these changes: stridejit 351/352, stridegen 148/148, library
tests 136/136. No example changed result.

- **The boundary is checked on targets too.** The JIT records each plain
  platform function's C prototype from its platformModule's declared types
  (`StrideEnvironment::platformPrototypes`); `stride build` appends the
  ones the program calls to `stride_board.h`, which every runtime and
  driver file is compiled with (`-include`). A C definition that differs,
  or two platformModules that disagree, is a "conflicting types" error. The
  types are the compiler's own names (`__UINT32_TYPE__`, `_Bool`): a system
  header included first would set the C library's feature macros before
  the runtime's own (it broke `strtod_l` on STM32). Functions with a
  String, status or list argument are left out. It found a second real
  bug: the AVR runtime's `__stride_avr_pin_write` took `uint8_t` for a
  `Switch` and masked the bit; it takes `bool`. PortableBlink (8 boards),
  SequencerDemo (7) and PortableI2c (2) build.

- **Merged** (2026-12-03) into each repo's main, the superproject bumped.
  boardgame bumped its submodules, registers its 33 `__game_*` functions,
  and its GameReader runs the full `CodeValidator` (it prepares the tree
  itself, so the JIT's check was skipped): the games, game library and
  fixtures validate clean.
- **A callable's streams run in the order written.** Since the multidomain
  module change (stridejit `38fdfec`), a callable's code was grouped by
  domain and joined domain by domain, for every callable, not only the
  multidomain modules that are split. A loop whose streams read a property
  bound to a domain signal had them moved after the others, so libgame's
  `CountOfPropertyInSupply` counted with the previous iteration's switch
  and left (`terminateWhen`) before the last item; four libgame tests
  failed. Fixed in stridejit `e53553a`.
- **Gaps in the stream dependency analysis** (stridegen
  `ConnectionAndDependencyAnalyzer`, used to order a domain's streams into
  rate stages), found while looking for the above and not yet changed: a
  write to a persistent signal followed by a read in a later stream is not
  a dependency; write-after-read is not tracked; calls with side effects
  are ordered only through shared names. Belongs to the stream-order plan.
- **First differential run, and what it found.** `stridetest -O0`
  against `-O2` over every test file: 25 of 26 agreed.
  `TestPackageTest.stride` hung at `-O0` with a Release host. The cause:
  the library's `Error` module named port entities (`Trigger`,
  `Message`) it never declared; the normalizer declared them silently as
  `Real` signals, so `AssertInRange`'s `message:` string (16 bytes) was
  stored into an 8-byte temporary, overwriting the host's stack at `-O0`
  (at `-O2` the dead store is removed). Fixed three ways:
  - the JIT fails the compile when a value can't be converted to the
    callee's parameter type, instead of storing past the temporary;
  - the validator reports a port whose entity the callable doesn't
    declare (the normalizer still declares it, marked, so the error
    points at what was written). It found the same mistake in
    `Oscillator` and `TableOscillator` (`phase:` and `reset:`), whose
    `phase:` had no effect; both now declare and use them;
  - a call that leaves out a property with no default fails to compile
    (it used to pass the others shifted onto the wrong parameters); an
    omitted trigger property is `off`, since nothing drives it.

- **Library mistakes found by validating library files one by one.**
  Fixed: `Probe` declared `value Label` (`value` is not a kind); `IO/Console`
  and `IO/Osc` had signals with string defaults (now `string`s); `Sleep`'s
  domain port names a `string TargetDomain` (the Desktop framework's
  convention); `BandLimitedSaw` wrapped its phase with `onTermination:` on
  a reaction, which reactions don't have and the JIT doesn't implement even
  for loops, so the phase never wrapped (it now subtracts 1).
- **No more swallowed argument errors.** When the code generator can't
  collect a call's arguments ("exprs is empty...", "Can't process
  argument") the compile fails; it used to log and go on, leaving the call
  out.
- **Library code doesn't name domains.** With the library's own tests, a
  declaration in a `library/` file (outside `tests/`) whose `domain:` names
  a declared domain is `NamedDomainInLibrary`; port-relative domains
  (`OutputPort.domain`) are how library code gets one.
- **`BandLimitedSaw` works.** Its `SafeFrequency` read a list input from
  another domain, which multidomain splitting lost, so the saw output 0.
  It now runs in the frequency port's domain; `BandLimitedSawTest` checks
  the samples and the wrap.
- **Modules no framework can run are marked.** `IO/Console`, `IO/Midi`,
  `IO/Osc`, `IO/Serial` and `Domain`'s `Exit` call platform modules that
  no framework provides. Each file and module `meta` says so, and using one
  fails to compile: "no declaration for `__OscOut()`", followed by "used
  by" lines that end at the user's own call. (`Osc::In` declared a block of
  the nonexistent type `_oscInType`, which compiled to nothing; it now
  calls `__OscIn` like the others.)

- **Serial text and raw bytes can't be mixed.** A resource's `excludes`
  names resources a program can't also use (`ConflictingResourceUse`).
  AVR, STM32 and Pico split sending on the serial port into text and
  bytes resources, and text excludes bytes.
- **`ExamplesBuild` passes.** SequencerDemo picks its board with a `Board`
  feature, like the other examples; its Desktop variant builds as a
  desktop object.

- **`onTermination:` for loops.** The trigger it names fires once the loop
  ends (`LoopOnTerminationFiresTrigger`).
- **Cross-domain list inputs in multidomain modules.** A module stream
  whose source has no domain of its own (a list such as
  `[Frequency, 0.5]`) now runs in the domain of the first node after it
  that has one, so the list is read where its consumer runs
  (`ModuleListSourceFromAnotherDomain`). `BandLimitedSaw` keeps its
  explicit domain.
- **Every library file validates.** `EveryLibraryFileValidates` (stridejit)
  resolves and validates each file in `library/1.0` (not `tests/`) as a
  program of its own, so all its declarations are checked. On its own a
  file can lack only two kinds of names, which the test lists and allows as
  undeclared: modules of its package (`BiQuad`, `Section`, `Oscillator`,
  which a program gets with `import Dsp`) and platform modules that only
  some frameworks provide (`__I2cWriteByte`, ...) or none yet (the
  console, MIDI, OSC and serial modules, `__DebugPrint`, `__ExitDomain`).
  Any other error fails it. 84 of the 99 files validate with no error.
- **`BenchmarkASTCacheVsParse` looks up the cache under the environment's
  tag.** Since the tag says whether the tree was validated, the test's
  fixed `prepared_JIT` found nothing.
- **`-O0` in CI.** The superproject's CI runs the library tests a second
  time at `-O0` without the cache.
- **Prototypes for String, status and list functions.** The generated
  header declares `struct StrideString` and `struct StrideFormatArg`
  (`STRIDE_C_STRING`, `STRIDE_C_FORMAT_ARG`). The AVR string runtime is
  compiled with the board header, and Pico's board header now has the
  prototypes and is included for its string runtime. It found a real bug:
  on AVR, Int is 16 bits, but the string runtime took and returned
  `int32_t` (avr-gcc returns a 32-bit value in r22–r25, a 16-bit one in
  r24–r25, so `Length` and `Find` read the wrong half). The runtime's
  `stride_int_t` follows `STRIDE_RT_INT_IS_INT16`, which `stride build`
  sets from the hardware's `types.int`.
- **No hard-coded names.**
  - `Sleep`: the module says which domain it suspends
    (`suspendsDomain: DomainPort`), and the domain says how it sleeps
    (`sleepModule`). The AVR fallback (`__AvrSleepMs`) is gone.
  - PIO: operations come from the platformModule's
    `processing: "llvm::pio <op>"`. The instruction memory size, the
    state machine number and the scratch registers are resource
    properties (`instructionMemory`, `pioStateMachine`,
    `pioScratchRegister`).
  - Member names the compiler fills in (a port's `rate`, `domain`,
    `size`) are marked `compileTime` in the schema, and their types come
    from it.
- **Stream order follows the text** (`compiler/stream-order-plan.md`,
  steps 1–3). A writer can't move above an earlier reader, persistent
  entities get no exception, and calls on one resource, or with effects
  they don't declare, keep their text order.

Still to do:

- Differential testing against a target simulator (simavr for AVR).
- The stream-order plan's `--show-order` dump and steps 4–7.
