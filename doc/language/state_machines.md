# Declarative State Machines in Stride

Stride provides first-class support for declarative **State Machines**, combining hierarchical statecharts (UML / SCXML semantics) with stream-driven signal processing pipelines.

---

## 1. Core Architecture & Philosophy

- **Declarative Representation**: State machines declare structural states, transitions, guards, and lifecycle hooks rather than hardcoded imperative logic. The compiler lowers them into compact enum/switch dispatchers for bare-metal MCUs or optimized jump tables for high-performance JIT runtimes.
- **Stream-Driven Actions**: Lifecycle hooks (`onEntry`, `onProcess`, `onExit`) and transition hooks (`onTransition`) execute lists of Stride stream expressions (`streams: [...]`). Continuous computation belongs in `onProcess`, eliminating polling loops.

```stride
state SystemController {
    states: [Standby, Operating, Fault]
    initialState: Standby
}
```

---

## 2. State Lifecycle Hooks

Every state can define these lifecycle stream hooks:

| Hook | Execution Behavior | Hierarchical Order |
| :--- | :--- | :--- |
| **`updateGuard`** | Executed at the start of each tick while the state is active, before any guard is checked, and again when a transition enters the state. It computes the values guards read. | Top-Down (parent before child) |
| **`onEntry`** | Executed once immediately when the state becomes active. | Top-Down (parent before child) |
| **`onProcess`**| Executed on each domain tick in which the state is active and no transition fires. | The active state only. A parent's `onProcess` does not run while one of its children is active; a parallel state runs its direct children's. |
| **`onExit`** | Executed once when the state is left due to a transition. | Bottom-Up (child before parent) |

```stride
state Operating {
    onEntry: [
        EnablePowerRail();
        ResetSampleCounter();
    ]
    onProcess: [
        SensorIn >> Filter() >> ControlOutput;
    ]
    onExit: [
        DisablePowerRail();
    ]
}
```

---

## 3. Transitions & Guards

Transitions dictate how execution moves between states. They are evaluated sequentially in definition order.

### 3.1 Transition Properties
- **`targetState`** (or `newState`): Destination state name. If omitted or set to `none`, the transition is an *internal transition* (executing actions without exiting or re-entering the state).
- **`guard`**: A switch, signal condition, or expression (e.g. `[ ErrorCode != 0 ]`). Evaluated to determine whether the transition fires.
- **`triggerOnGuard`**: Switch (`on` / `off`, default `off`). When enabled, the transition triggers automatically whenever its guard evaluates to true.
- **`onTransition`**: Action streams executed during transition traversal (after exiting old states and before entering target states).

```stride
transition {
    guard: [ Temperature > 85.0 ]
    targetState: OverheatFault
    onTransition: [ LogFault(code: 0x42); ]
}
```

---

## 4. Discrete Tick Semantics & Transition Timing

In Stride domains, processing occurs across discrete clock ticks (or audio/DSP sample boundaries). Within each domain tick, state machines follow a deterministic phase order. The test `JITStateMachineTest.PhaseOrderOfATick` (stridejit) pins it.

0. **The domain's streams run first.** The streams declared directly in the domain run, in their order (text order, see `../compiler/stream-order-plan.md`), before the state machine. A value a state writes in its hooks is seen by the domain's streams on the next tick.

1. **Initial Entry (Domain Startup):**
   - The initial state hierarchy's `onEntry` streams execute top-down.
   - The tick then continues as a normal tick (steps 2 and 3 below), so the initial state's `onProcess` runs in this first tick.

2. **Every tick, before any transition:**
   - The active state hierarchy's `updateGuard` streams execute top-down.
   - Transitions are checked: the active state's own first, then its parent's, up to the root. The first one whose guard holds fires.
   - A transition with `triggerOnGuard: on` fires by itself when its guard holds. Any other transition fires only when the host requests it (`requestTransition`) and its guard holds.

3. **Transition Tick (When a Transition Fires):**
     1. Exiting state `onExit` streams execute bottom-up.
     2. History state variables are saved for composite states with `resumeLastState: on`.
     3. Transition action streams (`onTransition`) execute.
     4. Target state is marked active (resolving initial leaf or restored history sub-states).
     5. The target hierarchy's `updateGuard` streams execute top-down.
     6. Target state `onEntry` streams execute top-down in the **same tick**.
     7. The tick completes. No `onProcess` runs in this tick.

4. **Steady-State Processing Tick (No Transition):**
   - `onProcess` streams of the active state execute: the active leaf's, or a parallel state's direct children's. Its ancestors' `onProcess` streams do not run.

> [!NOTE]
> **Execution Separation:**
> `onEntry` executes in the **same tick** that a transition fires to establish immediate post-transition invariants. Continuous signal processing in `onProcess` begins on the **subsequent tick**, preventing double-sample calculations within a single time slice.

### 4.1 What each phase sees

These follow from the order above:

- **A guard sees what the domain's streams and `updateGuard` wrote this tick.** What `onProcess` writes, a guard sees on the next tick, because guards run first. Compute a value a guard needs in `updateGuard`.
- **A parent's `updateGuard` runs before its children's.** A child's `updateGuard` sees what its parent's wrote this tick. A parent's `updateGuard` that reads what a child's writes sees the previous tick's value.
- **What `onTransition` and `onEntry` write, a guard sees on the next tick at the earliest.** No guard is checked after a transition fires in the same tick. A `triggerOnGuard` transition out of the new state fires a tick after the state is entered at the earliest.
- **When two transitions of one state can fire by themselves in the same tick, the first one listed wins.** A host request names one transition, so it is not affected.

### 4.2 Reactions, triggers and triggered domains

The order of a domain's tick, as stridejit compiles it into the domain's process function (`MultiDomainTest.ReactiveOrderOfATick`, with `ParentTickedReactiveTriggerSubdomains` and `PreAndPostSubdomainsOrdering`, pins it):

1. The domain's `tickFunction`, if it has one.
2. Its `preSubdomains`, in the order listed.
3. Its streams, in their order. A reaction started by a switch or trigger (`Go >> Record();`) runs at its stream's place, when the switch is on: it sees what the streams above it wrote this tick, and the streams below it see what it writes. A subdomain called in a stream runs at that stream's place too.
4. Its state machines (section 4 above).
5. Its `postSubdomains`, in the order listed.
6. The other subdomains it ticks (`parentDomain:` with a `trigger:` or a rate), in the order they are declared. A triggered one runs when its trigger is on. They see this tick's values from the parent's streams and state machines.
7. Every trigger of the domain is turned off.

So a trigger is on from the stream that turns it on until the end of its domain's tick:

- A stream that writes `on` into a trigger turns it on for the rest of the tick; writing `off` leaves it as it is. (It also resets the entities whose `reset:` names it.)
- A reaction or stream below the one that turns the trigger on sees it on. One above never does, because the trigger is off again by the next tick. With a switch instead of a trigger, the one above sees it on the next tick.
- A subdomain triggered by it runs in the same tick, after the parent's streams and state machines. One listed in `preSubdomains` runs before the streams, so it only sees a trigger the host turned on before the tick.
- Several subdomains started in the same tick run in the order above, each seeing what the ones before it wrote.

### 4.3 Warnings

`stride compile --warn-order` reports, besides the stream order warnings of `../compiler/stream-order-plan.md`:

- a stream that reads a trigger a stream below it turns on (it never sees it on);
- `onProcess` writing what a guard reads, when no `updateGuard` of the active states computes it;
- a parent's `updateGuard` reading what a child's `updateGuard` writes;
- `onTransition` or `onEntry` writing what the guard of a `triggerOnGuard` transition of the new state reads, when no `updateGuard` computes it;
- a note for two transitions out of one state with the same guard when the first is `triggerOnGuard`: the second never fires while the guard holds. Moves the host chooses between, such as accept and decline, are requested one at a time, so they are not reported.

---

## 5. Hierarchical, Parallel, and History Formalizations

### 5.1 Hierarchical States & Preemption
Sub-states inherit transitions declared on all parent ancestor states. Sub-state transitions take precedence over parent transitions:

```stride
state Active {
    states: [Idle, Processing, Error]
    initialState: Idle

    # Preemption: pressing E-Stop exits any child state directly to Shutdown
    transitions: [
        transition {
            guard: EmergencyStop
            targetState: Shutdown
        }
    ]
}
```

### 5.2 Orthogonal Regions (`isParallel: on`)
When a parent state specifies `isParallel: on`, all states in its `states:` list become active simultaneously:
- Each parallel region executes its `onProcess` streams concurrently each tick.
- Exiting a parallel parent state executes `onExit` hooks across all parallel sub-states before exiting the parent.

### 5.3 History States (`resumeLastState: on`)
Instructs a composite state to record its active child sub-state when exited. Upon re-entry, the hierarchy restores the saved child state rather than resetting to `initialState`:

```stride
state OperatingMode {
    states: [Manual, AutoTrack, Calibration]
    initialState: Manual
    resumeLastState: on  # Remembers whether we were in Calibration or AutoTrack
}
```

### 5.4 Completion States (`isFinal: on` & `onDone`)
- Marking a leaf state with `isFinal: on` indicates successful completion of that composite state.
- Ancestor states can declare `onDone: NextState` transitions that automatically fire when all active child regions reach final states.

---

## 6. Comprehensive Example: Multi-Mode Controller

```stride
signal PowerPressed { default: 0 type: Int }
signal BatteryEmpty { default: 0 type: Int }
signal AudioReady   { default: 0 type: Int }

state DeviceController {
    states: [PowerOff, Booting, Running]
    initialState: PowerOff
}

state PowerOff {
    onEntry: [ EnterLowPowerSleep(); ]
    transitions: [
        transition {
            guard: PowerPressed
            targetState: Booting
        }
    ]
}

state Booting {
    onEntry: [ InitializeHardware(); ]
    transitions: [
        transition {
            guard: AudioReady
            targetState: Running
        }
    ]
}

state Running {
    states: [Playback, Paused]
    initialState: Playback

    # Global power cut preempts sub-states
    transitions: [
        transition {
            guard: BatteryEmpty
            targetState: PowerOff
        }
    ]
}

state Playback {
    onProcess: [ AudioSource >> AudioSink; ]
    transitions: [
        transition {
            guard: PowerPressed
            targetState: Paused
        }
    ]
}

state Paused {
    onEntry: [ MuteAudio(); ]
    transitions: [
        transition {
            guard: PowerPressed
            targetState: Playback
        }
    ]
}
```
