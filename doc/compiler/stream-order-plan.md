# Stream order: plan

Status: plan, 2026-12-02. Steps 1–3 and 5–7 are done, and step 4's
warnings within a container exist behind `--warn-order` (2026-12-11, see
Progress). Step 4's remaining items are not.

This plan has two goals:

- Streams run in an order that matches what their text says.
- Where they can't, the compiler warns and points at both lines.

## How order was decided before steps 2 and 3

This section comes from reading the code; step 1's tests confirmed it.

`stridegen/src/passes/connectionanddependencyanalyzer.cpp` orders streams
and stridejit follows it. `CodeResolver` runs the pass, and its result
reaches stridejit as each domain's `streamStages` property.
`analyzeContainerStreamDependencies` does the ordering for each container
(a module, a reaction, a domain, or the root):

- **What each stream reads and writes.** The first node of a stream and
  the values of function properties count as reads. Every later node
  counts as a write.
- **Edges only point forward.** For two streams `i < j` in text order,
  there is an edge `i → j` in three cases:
  - `i` writes something `j` reads, and the entity isn't persistent;
  - both write the same entity;
  - either one is a subdomain call.
- **Ranks.** A stream's rank is the longest path that reaches it. Streams
  are sorted by rank, and text order breaks ties.
- **The cycle fallback can't run.** It is meant for cycles, but since
  every edge points forward, the graph never has one.

As a result:

- **A writer can be moved above an earlier reader.** No edge covers the
  case where `i` reads `X` and the later `j` writes `X`. So if `i` has the
  higher rank, `j` runs first, and `i` sees this tick's `X`. The text says
  it reads the previous tick's.

  ```stride
  A >> B;          # S0: rank 0
  [B, X] >> C;     # S1: reads X, rank 1 (depends on S0)
  Y >> X;          # S2: writes X, rank 0, so it runs before S1
  ```

- **Calls with only side effects aren't ordered.** A platform call that
  writes no entity (`[BusId, Address, Reg, Val] >> __I2cWriteReg8();`) has
  no writes. Two device calls are ordered only by rank and text, so a
  stream that depends on something can end up after one that doesn't.
- **Persistent entities skip the read-after-write edge.** Whether that is
  meant to give previous-tick reads needs to be confirmed.

State machines have their own phase order (`../language/state_machines.md`
section 4):

1. Guards are evaluated.
2. `onExit` runs, bottom-up.
3. `onTransition` runs.
4. `onEntry` runs, top-down, in the same tick.

`onProcess` starts on the next tick. `updateGuard` runs before the guards
are evaluated. The code is the source of truth for three things the
document doesn't settle:

- the order of a parent's and its child's `updateGuard`;
- when reactions run;
- how event domains are ordered.

## Decision: text order means something

There are two models a dataflow language can choose between:

- **Text order means something** (what Stride does today). A read above
  the write in the text gets the previous tick's value. A read below it
  gets this tick's.
- **Text order doesn't matter.** The writer always runs first, a
  previous-tick read has to be written explicitly, and a cycle is an
  error.

**Recommendation: keep the first model.** Existing code depends on it, and
it is what the text shows. Under it:

- Moving a writer above an earlier reader is a **bug** to fix (step 2), not
  something to warn about.
- Once that is fixed, the scheduler could still reorder streams that share
  no entity and no resource. **Settled: it doesn't.** Streams run exactly in
  the order they are written. Reordering gained nothing, and was only as safe
  as the compiler's knowledge of every effect: writes inside reactions and
  loops, and calls several modules deep, were missed, so prints and random
  draws could change places.
- What is left to warn about:
  - side effects (step 3);
  - reactive phase order (step 5);
  - stages for different rates and domains (step 6);
  - patterns that are legal but easy to misread (step 4).

## Steps

### 1. Show the order and pin current behavior

- **Add an order dump.** `stride compile --show-order` (and the same in
  the JIT environment) prints, for each container, the streams in run
  order with their source lines, reads, writes and rank. libgamedoc and
  Whitebox can later show the same thing.
- **Add a test for each case above**, in stridegen's tests and in a
  stridejit test that checks values:
  - the example above;
  - two side-effect calls in a dependency chain;
  - a persistent entity;
  - a parent's and its child's `updateGuard`.
- **Record what happens now**, including the cases expected to fail.

### 2. Make the scheduler follow the text

- **Add the missing edge.** For `i < j`, add `i → j` when `i` reads
  something `j` writes. That keeps a read above a write on the previous
  tick's value.
- **Remove the dead cycle fallback**, or replace it with an assertion.
- **Expected effect:** ranks rise in some modules, and stages for
  different rates may split differently. Compare stage assignment across
  the corpus before and after. Any change in values that the step-1 tests
  don't explain needs to be understood before merging.

### 3. Order calls that share a resource

- **Effectful platform modules declare their resource.** A
  `platformModule` with side effects declares what it acts on: its
  `device:`/bus parameter, or a named resource (see `Resource.stride`).
- **Calls on one resource keep text order.** The analyzer treats each
  call as a write of that resource, so later calls on the same resource
  depend on earlier ones.
- **Undeclared effects keep text order too.** If a platform call doesn't
  say what it touches, its effectful calls stay in text order among
  themselves. Then a missing declaration can only make the schedule
  stricter.
- **This unblocks device setup as streams.** A sequence of setup calls
  in the one-shot init domain (`RootDomain`) then runs in the order written.

### 4. Warnings for streams that are legal but surprising

These are new diagnostics from a pass that runs after the analyzer,
reported as warnings with both source locations:

- **Previous-tick read.** A stream reads `X` and a later stream in the
  same container writes it. The fix is to move the reader below, or to
  make the delay explicit. That needs a spelling for it, such as
  `X.previous` or a delay module; decide which.
- **Several writers.** Two or more streams write the same entity in one
  container. The last one in text order wins; name the lines.
- **Different containers.** A stream in a module reads an entity that
  another container in the same domain writes, and which one runs first
  isn't set by the text.

Before turning the warnings on, run them across the corpus (about 590
files) and sort the results. Ship them behind a flag (`--warn-order`)
until the library is clean, then make them the default.

### 5. Reactive order

- **Document the actual order** in `state_machines.md`, from what
  stridejit does:
  - parent and child `updateGuard`;
  - reactions started by a switch or trigger, relative to the streams that
    set it;
  - event domains that fire in the same tick;
  - `triggerOnGuard`.
- **Warnings:**
  - `onTransition` or `onEntry` writes something a guard reads: the guard
    sees it on the next tick.
  - `onProcess` writes something a guard reads: guards run first, so they
    see the previous tick.
  - A child's `updateGuard` reads something its parent's `updateGuard`
    writes, and the parent doesn't run first.
  - A reaction reads something a stream that runs after it in the same
    tick writes.
- **Info level:** two transitions out of one state whose guards can be on
  at the same time. The first in definition order wins, and the text
  doesn't make that obvious. Report this only when the guards don't rule
  each other out by construction.
- **Check games first.** The boardgame games use `updateGuard` heavily
  (tic-tac-toe's `CheckEnd` in `Turns` feeds `NoWinner` to `Turn_X`).
  Check them first and add `Tutorials.*`-style scenarios for any case that
  turns up.

### 6. Different rates and domains

- **What goes wrong.** Streams are put in stages by rate and grouped by
  domain. A stream at a slower rate can run in a different place than its
  text position suggests.
- **What to do.** Warn when a stream reads an entity written at another
  rate in the same container, and say on which tick it sees the value. The
  rules come from `multirate_compilation.md`.

### 7. Tools

- **A fix for previous-tick reads.** Offer "move this stream below line N"
  where the move keeps every other edge. Don't offer a "match the
  schedule" fix in general: under the text-order model, moving text can
  change values.
- **Show it in the editors.** Whitebox and the MCP `explain` tool show the
  order and the warnings beside the rows they affect.

## Done when

- Streams run in the order they are written.
- Steps 4–6 have tests, and the strideroot library and the boardgame games
  build without order warnings.
- `state_machines.md` states the full reactive order.

## Open questions

- **How is a deliberate previous-tick read written?** (`X.previous`, a
  delay module, ...)
- **Settled: deliberate previous-tick reads use `X.previous` (and `Arr.previous[I]`).**
  `previous` (read-only) and `persistent` (`on`/`off`, default `off`) live on `_Stateful` (`signal`, `switch`, `string`). `X.previous` always implies persistence, silences `PreviousTickRead` at that read site (whereas bare `X` before a write—including `Count + 1 >> Count;`—warns), must appear before any write to `X` in the same container, and is disallowed on module port entities and `reaction`/`loop` locals (`persistent: on` follows the same port and container restrictions and explicitly persists state for occasional/partial writes without `.previous`).
- **How are warnings silenced** when the code can't be made explicit?
- **Settled: persistent entities get no exception.** "Persistent" means
  the entity keeps its value between ticks (it is read before it is
  written, or written only in part). That says where it is stored, not
  which tick a read sees, so a read below the write sees this tick's value
  like any other.

## Progress

- **Step 1, tests** (stridegen `tests/resolver.cpp`, `StreamOrder*`): the
  run order of a domain's streams for a writer below an earlier reader,
  independent streams, a persistent entity read below its writer,
  effectful calls with undeclared effects, calls on one resource and on
  different ones, and pure calls. Before the fix, four failed as the
  section above predicts: `Y >> X` ran before the stream above it that
  reads `X`, a persistent `X[A]` was read before its write, and calls
  with effects ran out of text order. stridejit's
  `ReadAboveWriteSeesPreviousTick` checks the values: `B + X >> C` above
  `5.0 >> X` gives 1 on the first tick and 6 on the second.
  stridejit's `UpdateGuardParentBeforeChild` and
  `UpdateGuardOnTransitionEntry` cover a parent's and its child's
  `updateGuard`.
- **Step 1, dump** (2026-12-10). `stride compile --show-order` prints, for
  each module and domain with streams in the program's file, the streams
  in run order with their lines, reads and writes, and marks a stream that
  runs at another place than it is written (`[written 3rd]`). The code is
  `strd::StreamOrder::report` in stridegen, so the JIT environment
  (`StrideEnvironment::trees()`), libgamedoc and Whitebox can show the
  same.
- **Step 2.** `analyzeContainerStreamDependencies` adds the
  write-after-read edge and no longer skips persistent entities. The cycle
  fallback is an assertion: every edge points forward.
- **Step 3.** A call's effects are the resources its `platformModule`
  declares (`resources:`), or "undeclared" for one that is not `pure`,
  returns nothing and declares none. A module call has the effects of the
  calls inside it. Two streams with an effect in common keep their text
  order. A call that returns values and declares no resources is treated
  as a computation, so it can still move.
- **Step 4, within a container** (2026-12-10). `stride compile
  --warn-order` reports two warnings (`strd::StreamOrder::warnings`,
  tests `Resolver.StreamOrderWarnings`):
  - *Previous-tick read:* a stream reads `X`, no stream above writes it,
    and a stream below does. Not reported when that writer reads `X` too
    (`Count + 1 >> Count`): reading before the update is the usual idiom.
  - *Several writers:* a stream overwrites a value that no stream read
    since the earlier write. Writes to different elements (`A[0]`,
    `A[1]`) don't collide, and the copies a broadcast (`X[0:3]`) expands
    into are not compared.

  Across the corpus (311 files: stridejit's fixtures and the strideroot
  library; 257 compile) the first rules gave 213 warnings; the rules above
  give 49. The 4 several-writer warnings are in fixtures that write twice
  on purpose. Of the 45 previous-tick reads, the library's (39, in
  Halfband, Goertzel, PeakDetector, ControlPrelude, Pid, Cic, Section,
  Kalman, ...) are all deliberate one-sample delays (`X1`, `Prev`, `S1`,
  a first-sample flag). So the warnings can't become the default until a
  deliberate previous-tick read has a spelling (open question below).
  Not done: the warning across containers.
- **Step 5, the order** (2026-12-10). `state_machines.md` sections 2 and 4
  state the order stridejit runs, pinned by
  `JITStateMachineTest.PhaseOrderOfATick`: the domain's streams first,
  then `updateGuard` top-down, transitions (the active state's before its
  ancestors'), and either `onExit`/`onTransition`/`updateGuard`/`onEntry`
  or `onProcess`. Only the active state's `onProcess` runs: a parent's
  does not while a child is active, which the doc used to call
  "Top-Down".
- **Step 5, reactions and triggered domains** (2026-12-10).
  `state_machines.md` 4.2 gives a domain tick's order as stridejit
  compiles it, pinned by `MultiDomainTest.ReactiveOrderOfATick`: a
  reaction runs at its stream's place; subdomains a domain ticks run after
  its streams and state machines, in declaration order, and see this
  tick's values; the domain's triggers are turned off last, so a trigger
  is on from the stream that sets it to the end of the tick. Pinning it
  found a bug: a stream writing into a trigger (`[Step, 3] >> Equal() >>
  Fire;`) only reset the entities whose `reset:` names it and never turned
  the trigger on. It now does.
- **Step 5, warnings** (2026-12-10). `--warn-order` also reports, with
  tests `Resolver.StreamOrderReactionWarnings` and
  `Resolver.StreamOrderStateMachineWarnings`:
  - a stream reading a trigger that a stream below turns on (it never
    sees it on), instead of the previous-tick warning;
  - what a called reaction or module reads and writes, so a reaction that
    reads what a later stream writes gets the previous-tick warning;
  - `onProcess` writing what a guard reads, unless an `updateGuard` of the
    active states computes it;
  - a parent's `updateGuard` reading what a child's writes. The reverse
    can't happen: the parent's always runs first;
  - `onTransition` or `onEntry` writing what the guard of a
    `triggerOnGuard` transition of the new state reads, unless an
    `updateGuard` computes it;
  - a note for two transitions with the same guard where the first is
    `triggerOnGuard`. Guards that overlap without being the same are not
    looked at: telling them apart needs knowing what the guards compute.

  The state hooks have no reads and writes from the analyzer, so these are
  worked out from the text, with a module's own streams for a call. The
  analyzer lists the index of a written element (`X >> Flags[I]`) with
  the writes; the warnings now read it as a read, which removed 35 false
  previous-tick warnings in Hearthlands.

  Results: the corpus is unchanged (49, none of the new kinds). The
  boardgame games (the 9 in `libgame/games`, the 8 in its folders and the
  4 tutorial steps, through `stride compile -I libgame/games`; all 21
  compile) give no state machine or
  trigger warnings. What is left are previous-tick reads of step 4: 25 in
  hex's flood fill and 1 in Hearthlands (`RaidersHex`, read before it is
  moved), all deliberate.
- **Step 6** (2026-12-11). A rate doesn't move a stream: the stages of
  different rates keep the text order, and a slower stream holds its
  value between its runs. stridejit's `JITMultiRateTest.ReadsAcrossRates`
  (fixture `stream_order_rates.stride`) pins what a 100 Hz stream sees of
  a 25 Hz and a 400 Hz writer, above and below it, and what a 25 Hz stream
  sees of a 100 Hz one; `multirate_compilation.md` section 7 has the
  table. `--warn-order` now gives `OtherRateRead` at each stream that
  reads an entity a stream at another rate writes, naming the writer and
  both rates, and which value it sees: "the value line 27 wrote when it
  last ran, 1 to 4 ticks old at 100 Hz", or "only the last of every 4
  values line 28 writes, from before this tick" (test
  `Resolver.StreamOrderOtherRateRead`). The writer it names is the nearest
  one above the reader, or else the last one below. Left out: a one-shot
  domain (rates mean nothing there), and a stream whose written nodes have
  several rates (`Fast + 1 >> Fast >> Slow`), which no one rate describes.
  Different domains are not looked at: a domain's streams only see
  another domain's entities through the order the domains tick in, which
  `state_machines.md` section 4.2 describes.

  Results: none in the corpus or the 21 games. An unrated entity written
  from a rated one takes its rate, and the code there only mixes rates
  that way, so no stream reads across rates; the warning needs both
  entities to carry their own rate.
- **Step 7, the move fix** (2026-12-11). A previous-tick read now offers
  "move this stream below line N" only when the move changes no other
  value. Moving stream `i` below the writer `j` passes each stream `k`
  between them; the move is refused when some `k`
  - writes a name `i` reads, other than the names warned at `i` (those it
    is meant to fix);
  - reads or writes a name `i` writes;
  - depends on `i` with no entity in common (a shared resource,
    undeclared effects, or a subdomain call).

  The warning then names those lines instead ("moving this stream below
  line 12 would also change what it shares with line 11"), and
  `LangError::moveBelowLine` is -1. Otherwise `moveBelowLine` is the
  writer's line, and `--warn-order` prints the fix as a note:
  `file:line: note: fix: move this stream below line N`. Tests:
  `Resolver.StreamOrderMoveFix`, and `moveBelowLine` in
  `Resolver.StreamOrderWarnings`. Of the corpus's 41 previous-tick reads,
  25 get the fix; of the games' 51 (hex is listed twice, as
  `hex.stride` and `hex/hex.stride`), 2.
- **Step 7, the editors** (2026-12-11), for follow-up in the boardgame and
  Whitebox repos. `StreamOrder::containers(tree)` gives the order as
  data: each module and domain (`StreamOrderContainer`: kind, name, file,
  line) with its streams in run order (`StreamOrderEntry`: text, file,
  line, column, place in the text, rate, reads, writes); `report()` is
  now written from it (test: `Resolver.StreamOrderReport`).
  `StreamOrder::warnings(tree)` gives the warnings, each with its file,
  line, column, severity, `getMessage()` and `moveBelowLine`. Both take
  the resolved tree, so:
  - the MCP `explain` tool and the boardgame CLI can call them on each
    tree of `GameReader::env()->trees()` after reading a game (`--warn-order`
    shows the games compile this way with `-I libgame/games`);
  - Whitebox builds the engine too, and can do the same, or ask boardgame;
  - libgamedoc can't: it has only the parser, not the resolver. Its rows
    would take the results from the engine, matched by file and line.

  Still missing: stable ids for streams other than file and line.
- **Step 7, a stream's last line** (2026-12-11). `StreamOrderEntry` has
  `endLine`/`endColumn` and each warning `endLineNumber`/`endColumnNumber`,
  where the stream's `;` is; `moveBelowLine` is the writer's last line, so
  the stream goes below all of it. The parser always recorded the end, but
  two things lost it: `DomainResolver::sliceStreamByDomain` rebuilt each
  stream from its nodes, and a stream of two nodes took the line of its
  last node (so a stream on several lines reported its last line as its
  first), without column or end; each piece now keeps the written stream's
  location. And the parse cache didn't store a node's end (strideutils
  serializer format 4 does). Tests: `Basic.StreamsOnSeveralLines`
  (strideparser), `Resolver.StreamOrderStreamsOnSeveralLines` (stridegen),
  `ASTSerializerTests.RoundTripNodeEnds` (strideutils).
- **Step 7, in the editors** (2026-12-11). boardgame: `streamOrderOf(env)`
  in libgame (`gamestreamorder.hpp`) gathers both for a compiled game's own
  file; the server's `order` command answers them as JSON
  (boardgame `doc/server.md`, Stream order); the MCP `check_game` answer
  has `orderWarnings`, and `explain` with `order: true` adds the run order
  and the warnings as text (test: `Reader.StreamOrderOfAGame`). Whitebox
  asks for `order` after each save, with the setup preview, and shows a
  badge on each block of the logic view's flow whose rows have a warning
  (its tooltip gives the message and the fix), says in a block's tooltip
  when its row runs away from where it is written, and underlines the rows
  in the code view. The web platform's protocol package has the answer's
  types (`EngineOrderResponse`).

- **Step 4, `.previous`, `persistent: on`, and `strideroot` migration** (2026-12-14).
  Added `_Stateful` (`previous` read-only, `persistent: on/off`) to `_Signal`,
  `_Switch`, and `_String`. `AstNormalizer::lowerPreviousAccesses` lowers
  `X.previous` and `Arr.previous[I]` to `EntityNode`/`ArrayNode` tagged with
  compiler property `"previous"`, implying persistence and silencing
  `PreviousTickRead` (bare reads before writes, including `Count + 1 >> Count;`,
  now warn). `CodeValidator::findPersistenceAndPreviousErrors` rejects
  `.previous` and `persistent: on` on module port entities and `reaction`/`loop`
  locals, and rejects `X.previous` after a write to `X` in the same container.
  Also fixed three false-positive sources uncovered during library migration:
  `propertyInputPort` call arguments were previously recorded as writes in
  `analyzeContainerStreamDependencies`, intra-tick `loop` locals were treated as
  cross-tick reads, and mid-stream tees (`A >> X >> B`) were treated as reads
  before writes. Migrated all 17 stateful `strideroot/library/1.0` files
  (`Counter` and `Sensors::Conditioning::Debounce` now use internal state
  entities rather than reading their output port entity); `strideroot/library/1.0`
  now compiles with 0 `--warn-order` warnings and passes all 137 `stridetest`
  tests.
