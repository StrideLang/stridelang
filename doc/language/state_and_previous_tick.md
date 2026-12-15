# State Persistence and Previous-Tick Reads

Stride separates two related but distinct concepts in ticked and event-driven execution:

1. **Previous-tick reads (`X.previous`, `Arr.previous[I]`):** Explicitly reading the value an entity held entering the current tick (feedback / unit delay $z^{-1}$).
2. **State persistence (`persistent: on`):** Keeping an entity's storage across ticks in a module or domain state struct rather than allocating it as a stack temporary.

---

## 1. Stream Text Order and `.previous`

Within a container (`module`, domain, `reaction`, or `loop`), stream text order determines which value a read observes:

- **Read below write:** Sees the value written earlier in the **current** tick.
- **Read above write:** Sees the value the entity held entering this tick (from the **previous** tick, or `default:` on the first tick).

Because reading an entity above its writer is easy to do by accident when ordering streams, `stride compile --warn-order` emits a `PreviousTickRead` warning (`[-Worder]`) on bare reads that precede a write (including bare self-updates such as `Count + 1 >> Count;`).

Write **`.previous`** at the read site to express an intentional previous-tick read:

```stride
# Scalar accumulator / self-update
Count.previous + 1 >> Count;

# 1-sample delay / derivative
((Error - PrevError.previous) * Kd) * OutputPort.rate >> DTerm;
Error >> PrevError;

# Multi-tap shift register (order remains explicit and warning-free)
S1.previous >> S2;
S0 >> S1;
```

### 1.1 Array Elements (`Arr.previous[I]`)

For array entities, `.previous` attaches to the array entity before the index brackets:

```stride
# Read previous tick's array at current tick's index
DelayTable.previous[ReadIndex] >> Sample;

# Read previous tick's array at previous tick's index
Arr.previous[Idx.previous] >> Out;
NewVal >> Arr[Idx.previous];
Idx.previous + 1 >> Idx;
```

### 1.2 Rules for `.previous`

- **Supported entity types:** `signal`, `switch`, and `string` (via `_Stateful` in `Object.stride`). Using `.previous` on a `constant` or `trigger` is rejected by schema validation (`InvalidPort`).
- **Read-only:** `.previous` has `writeable: off`. Writing to `X.previous` (`5 >> X.previous;`) or setting `previous:` in a declaration is rejected (`ReadOnlyPort`).
- **Must precede writes in the same container:** `X.previous` must appear *before* any write to `X` in the same container. Placing `X.previous` after a stream (or earlier node in the same stream) that writes `X` is a compile-time error (`PreviousAfterWrite`). Because of this rule, `.previous` reads directly from the entity's persistent storage with **zero extra shadow memory**.
- **Always implies persistence:** Referencing `X.previous` automatically marks `X` persistent.

---

## 2. Explicit State Persistence (`persistent: on`)

`signal`, `switch`, and `string` declarations support an optional boolean `persistent` property (default `off` in modules; domain entities already live in the domain's state struct):

```stride
signal Held {
    type: OutputPort.type
    domain: OutputPort.domain
    default: 0.0
    persistent: on
}
```

### 2.1 Occasional / Conditional Writes

`X.previous` and `persistent: on` play different roles depending on whether an occasional write (for example, inside a `reaction`) runs **below** or **above** the read:

1. **Occasional write *below* the read — use `X.previous`:**
   ```stride
   X.previous >> Out;
   Trigger >> reaction { NewVal >> X; };
   ```
   Because persistent entities retain their value on ticks when nothing writes to them, "the value entering this tick" is automatically the value from whichever earlier tick last wrote `X` (or `default:` if never written). `X.previous` both silences `PreviousTickRead` and implies persistence.

2. **Occasional write *above* the read — use `persistent: on` (without `.previous`):**
   ```stride
   Gate >> reaction { In >> Held; };
   Held >> Out;   # sees In on ticks Gate is on, and the held value when Gate is off
   ```
   Here `Held >> Out;` wants **this tick's** updated value whenever `Gate` fires (writing `Held.previous` would delay it by one tick), while still retaining `Held` across ticks when `Gate` is `off`. Declaring `persistent: on` makes that storage lifetime explicit in the module's `entities:` list.

> [!NOTE]
> `persistent: on` specifies **storage lifetime**, not which tick a read observes. A bare read of a `persistent: on` entity placed *above* a write still sees the previous tick's value and still triggers `PreviousTickRead` under `--warn-order` unless written `X.previous`.

---

## 3. Container and Port Rules

| Scope / Entity Role | `X.previous` | `persistent: on` | Notes |
| :--- | :--- | :--- | :--- |
| **Domain entities** | Allowed | Allowed (already in domain state) | Includes periodic, event-triggered, and one-shot domains (persists in domain instance state across runs until reset/unload). |
| **Module internal entities** | Allowed | Allowed | Allocated in the module's instance state struct (`NodeRole::Persistent`). |
| **Module port entities** (`ports:`) | **Error** (`PreviousOnPortEntity`) | **Error** (`PersistentOnPortEntity`) | Port entities bind to caller arguments (`Input`/`Output`), never module state. Use an internal entity (e.g. `Count` -> `Output`) or pass `Arg.previous` at the call site. |
| **`reaction` / `loop` local entities** | **Error** (`PreviousInStatelessContainer`) | **Error** (`PersistentInStatelessContainer`) | Reactions and loops have no persistent state struct across ticks. (A `reaction` or `loop` *may* read `.previous` on an enclosing module or domain entity before it is written.) |
| **`loop` iteration locals** | Disallowed (use bare name) | Disallowed | Local accumulators/indices in a `loop` (`Idx + 1 >> Idx;`) advance across intra-tick iterations and do not trigger `PreviousTickRead`. |

### Port-Bound Accumulator Pattern

Because module port entities cannot carry persistent module state directly, modules whose output is an accumulated state declare an internal state entity and stream it to the output port:

```stride
module Counter {
    ports: [
        mainOutputPort OutputPort { entity: Output }
        propertyInputPort IncrementPort { name: "increment" entity: Increment }
        propertyInputPort ResetPort { name: "reset" entity: Reset }
    ]
    entities: [
        signal Increment { default: 1 domain: OutputPort.domain }
        trigger Reset { domain: OutputPort.domain }
        signal Count {
            default: 0
            type: OutputPort.type
            domain: OutputPort.domain
            reset: Reset
        }
        signal Output {
            default: 0
            domain: OutputPort.domain
        }
    ]
    streams: [
        Count.previous + Increment >> Count;
        Count >> Output;
    ]
}
```

---

## 4. Diagnostics Reference

| Diagnostic | Severity | Cause |
| :--- | :--- | :--- |
| `PreviousTickRead` (`-Worder`) | Warning (`--warn-order`) | Bare read of `X` before a stream (or the same stream) writes `X` without `.previous`. Offers a `move below line N` fix note when moving preserves all other dependencies, or suggests `X.previous`. |
| `PreviousAfterWrite` | Error | `X.previous` read after `X` was already written earlier in the same container. |
| `PreviousOnPortEntity` | Error | `.previous` used on an entity bound in a module's `ports:` list. |
| `PersistentOnPortEntity` | Error | `persistent: on` set on an entity bound in a module's `ports:` list. |
| `PreviousInStatelessContainer` | Error | `.previous` used on a local entity declared inside a `reaction` or `loop`. |
| `PersistentInStatelessContainer` | Error | `persistent: on` set on a local entity declared inside a `reaction` or `loop`. |
| `InvalidPort` | Error | `.previous` or `persistent:` used on a non-stateful type such as `constant` or `trigger`. |
| `ReadOnlyPort` | Error | `X.previous` used as a stream write target (`5 >> X.previous;`) or `previous:` set in a declaration. |
