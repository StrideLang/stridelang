# Calling a Stride program from C

`stridec` writes an object file and a header:

```bash
stridec -c sensor_dsp.stride -o sensor_dsp.o --emit-header=sensor_dsp.h
```

For each domain the header declares:

| Function | What it does |
| :--- | :--- |
| `int32_t <Domain>_init(void)` | Starts the domain from its defaults. Call it first. Calling it again starts over. |
| `int32_t <Domain>_process(inputs..., outputs...)` | Runs one step. Takes a pointer to each of the domain's `inputs`, then each of its `outputs`, in the order they are declared. |
| `int32_t <Domain>_reset(void)` | Resets the domain's signals and runs its `onReset` streams. |
| `int32_t <Domain>_load(void)` | Runs the `onLoad` streams, once per program. `_init` calls it, so it is only needed to load earlier. |

```c
#include <stdio.h>
#include "sensor_dsp.h"

int main(void) {
    double raw = 10.0, threshold = 5.0, filtered;
    bool alert;

    SensorDSP_init();
    int32_t status = SensorDSP_process(&raw, &threshold, &filtered, &alert);
    if (status != 0) {
        printf("%s\n", stride_host_status_message(status));
    }
    return 0;
}
```

The domain's state is inside the object. There is one instance of each domain,
to be used from one thread at a time. Nothing is allocated.

An array input or output is a pointer to its first element; the comment above
the function gives its length.

A `String` output (`StrideStringView`) points to text the program owns. Copy it
if you need it after the next call.

A program that uses strings, random numbers, sleeping or GPIO also needs the
Stride runtime library (`StrideRuntime`). `stride_target_sources()` in CMake
links it; otherwise the linker reports missing `__stride_rt_...` symbols.

## Status

| Value | Meaning |
| :--- | :--- |
| `0` | No error |
| `STRIDE_HOST_NOT_INITIALIZED` | `_init` was not called. Nothing ran. |
| `STRIDE_HOST_NULL_ARGUMENT` | An argument is NULL. Nothing ran. |
| any other | The domain's status word (`<Domain>.status`). It stays set until the Stride program clears it or the domain is started again. |

`stride_host_status_message(status)` gives the text.

## When it does not build

- **The linker cannot find `..._stride_header_must_match_object_...`**: the
  header and the object come from different versions of the program (a renamed,
  added or retyped input or output). Generate both again.
- **`stride_error_double_is_not_8_bytes_here`**, or the message that goes with
  it: the program was compiled with another size of that type than the C
  compiler uses. avr-gcc has a 4-byte `double` unless told otherwise.

Board firmware (`stride build`) does not use this interface: its runtime calls
the domains' own functions with their state.
