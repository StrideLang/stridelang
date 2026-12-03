# Sequencer in Stride

The **`sequencer`** entity type provides deterministic, table-driven event playback for MIDI note/CC streams, LED/relay/GPIO patterns, power-rail bring-up, stepper/motion profiles, and timed state actions.

---

## 1. Basic Usage

A `sequencer` reads a 1D **`times`** table and zero or more **`parameters`** tables of the same length, executing **`onEvent`** stream expressions whenever each event becomes due:

```stride
constant EventTimes[4] { value: [0.0, 0.25, 0.0, 0.5] type: Real }
constant Notes[4]      { value: [60, 64, 67, 72]      type: Int }
constant Velocities[4] { value: [0.8, 0.7, 0.9, 0.0]  type: Real }

switch Play { domain: PlatformTimerDomain default: off }
switch Stop { domain: PlatformTimerDomain default: off }

sequencer MidiSeq {
    domain: PlatformTimerDomain
    times: EventTimes
    parameters: [Notes, Velocities]
    timeMode: Sequencer::Delta
    timeUnit: Sequencer::Seconds
    backend: Sequencer::Tick
    loopTime: 1.0
    autoStart: off
    start: Play
    stop: Stop
    onEvent: [
        [MidiSeq.params[0], MidiSeq.params[1]] >> SendMidiNote();
    ]
}
```

---

## 2. Configuration Properties

### 2.1 Data Sources
- **`times`** *(required)*: 1D table (`constant` array, `buffer` with `mode: Buffer::ModeTable`, `signal` array, or inline list literal) of `Real` or `Int` values.
- **`parameters`** *(optional, default `[]`)*: List of 1D tables/arrays. Every table in `parameters` must have the **exact same static size** as `times` (validated at compile time).
- **`length`** *(optional, default `none`)*: Active event count (`<= times.size`), enabling variable-length sequences inside fixed-capacity mutable `Buffer::ModeTable` tables.

### 2.2 Timing & Looping
- **`timeMode`** *(optional, default `Sequencer::Delta`)*:
  - `Sequencer::Delta`: Each `times[i]` is the wait duration before event `i`. Fractional tick remainders carry over across events for zero cumulative drift.
  - `Sequencer::Absolute`: Each `times[i]` is the timestamp from the start of the cycle.
- **`timeUnit`** *(optional, default `Sequencer::Seconds`)*:
  - `Sequencer::Seconds`: Times are in seconds. Requires a rated domain (`rate > 0`) or a `clock:` source (validated at compile time).
  - `Sequencer::Ticks`: Times are in domain ticks (or `step:` pulses in `Sequencer::Trigger`). Works in unrated/trigger-driven domains without a fixed `rate`. Using a floating-point `times` table in `Delta` + `Ticks` mode emits a compiler warning (`LossyConversion`) while preserving fractional ticks.
- **`loopTime`** *(optional, default `none`)*:
  - `none`: One-shot playback (stops when the final event finishes).
  - `Sequencer::LoopAuto` (or `<= 0`): Wraps immediately back to index `0` after the final event.
  - `> 0`: Fixed cycle duration with **phase-preserving wrap** (`elapsed - loopTime`), avoiding cumulative drift even when `loopTime` is not an integer multiple of `1 / domain.rate`.
- **`repeatCount`** *(optional, default `none`)*: Finite number of loop repetitions before stopping.
- **`rateScale`** *(optional, default `1.0`)*: Tempo/speed multiplier applied in `Seconds` mode.

### 2.3 Playback Controls & Burst Limiting
- **`autoStart`** *(optional, default `on`)*: Whether `running` starts `on`.
- **`start`**, **`stop`**, **`reset`** *(optional, default `none`)*: `switch` or `trigger` entities controlling playback.
- **`maxEventsPerTick`** *(optional, default `none`)*: Optional cap on how many events can fire in a single tick. Excess due events are deferred to the next tick and `burstOverflow` turns `on`.

### 2.4 Backends
- **`backend`** *(optional, default `Sequencer::Tick`)*:
  - `Sequencer::Tick`: Evaluates inside the sequencer's ticked domain.
  - `Sequencer::Timer`: Defaults `domain` to `PlatformTimerDomain` when omitted (or routes unrated domains to `PlatformTimerDomain`). When `clock:` is provided, drives `elapsed` directly from `(clock - t0) * rateScale` for irregular or hardware-clock wakeups.
  - `Sequencer::Trigger`: Advances only when the **`step:`** `switch`/`trigger` is active (e.g., external MIDI clock or encoder pulses).

### 2.5 Debug & Telemetry
- **`debug`** *(optional, default `off`)*: Enables timing error capture and `DebugPrint` diagnostics.
- **`telemetry`** *(optional, default `off`)*: Keeps status/timing outputs allocated and updated in release builds (e.g., for host inspection) even if not read by Stride streams.
- **`clock`** *(optional, default `none`)*: Generic timestamp source (`signal`, `memberAccess`, or zero-arg callable) for wall-clock error verification or clock-driven `Timer` mode.

---

## 3. Member Ports (Dead-Member Stripped)

Optional status and telemetry ports are **stripped unless referenced in a stream, `debug: on`, or `telemetry: on`**:

| Member | Type | Description |
| :--- | :--- | :--- |
| `Seq.params[k]` | Element type of table `k` | `k`-th parameter value for the current event (compile-time bounds-checked) |
| `Seq.params` | List | All parameter values `[p0, p1, ...]` for the current event |
| `Seq.index` | `Int` (`signal`) | Current event index |
| `Seq.running` | `switch` | `on` while playback is active |
| `Seq.done` | `switch` | Pulses `on` for one tick when the sequence finishes or wraps |
| `Seq.time` | `Real` / `Int` (`signal`) | Scheduled time of the current event |
| `Seq.nextDelay` | `Real` / `Int` (`signal`) | Remaining time/ticks until the next scheduled event |
| `Seq.burstCount` | `Int` (`signal`) | Number of events fired in the current tick |
| `Seq.burstOverflow` | `switch` | `on` for ticks where `maxEventsPerTick` deferred due events |
| `Seq.timingError` / `maxTimingError` | `Real` / `Int` (`signal`) | Quantization lateness (`elapsed - targetTime`) |
| `Seq.clockError` / `maxClockError` | `Real` (`signal`) | Wall-clock error `(clock - t0) - expectedTime` when `clock:` is set |

---

## 4. Analytical Timing Accuracy & Jitter

For `Sequencer::Tick` with period $T_{\text{tick}} = 1 / \text{domain.rate}$:
- **Quantization jitter**: Events fire on the first tick $\ge$ target time, bounding quantization lateness to $[0, T_{\text{tick}})$.
- **Zero cumulative drift**: `Delta` mode subtracts `times[index]` from `elapsed`, and `loopTime` subtracts `loopTime` on wrap, preserving fractional tick phase across events and cycles.

---

## 5. Future Work

- **True Hardware One-Shot Timer Backend (`Sequencer::Timer`)**: Direct hardware timer compare-register re-arming via `nextDelay` / `eventDomain` interrupts for sparse sequences without periodic tick polling.
- **Hardware Peripheral Backends (`Sequencer::Dma`, `Sequencer::Pio`)**: Zero-CPU pattern, waveform, stepper, and WS2812/PWM sequencing using MCU DMA controllers or RP2040/RP2350 PIO state machines.
- **RTOS Task Backend (`Sequencer::Rtos`)**: Native `sleepUntil` task scheduling for FreeRTOS and Zephyr frameworks.
- **Built-in Platform Clock Source**: A standard `SystemClock` / `Micros` module across frameworks so `clock:` wall-clock verification works without supplying a custom clock signal.
