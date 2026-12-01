# Stride Virtual Environments

Stride Virtual Environments let you isolate installed components (`.stride` libraries and hardware/BSP packages), signing keys, and compiler caches per project without polluting global user or `$STRIDEROOT` directories.

---

## 1. Creating an Environment

Create a `.stride_env` directory in the current project (or pass a custom path):

```sh
stride env create
# Or at a custom path:
stride env create ./my_env
```

This creates:

```text
.stride_env/
├── Env.stride          # Environment configuration (`isolated: on`)
├── components/         # Versioned components installed into this environment
├── trusted_keys/       # Environment-scoped trusted signing keys
└── .strdcache/         # Environment-scoped AST/JIT cache
```

By default, `Env.stride` sets `isolated: on`, which prevents the compiler from falling back to global user (`~/.stride/components`) or `$STRIDEROOT/components` packages. To allow global fallback while keeping local overrides, pass `--no-isolate`:

```sh
stride env create --no-isolate
```

---

## 2. Activating & Deactivating Environments

### Automatic Project Discovery
If `.stride_env/` exists in your current directory or any parent directory, `stride` detects and uses it automatically—even without explicit activation.

### Explicit Shell Activation (`STRIDE_ENV`)
To activate an environment anywhere via the `STRIDE_ENV` environment variable, `stride env activate` emits shell-specific commands that set `STRIDE_ENV` and prepend `(<env_name>) ` to your shell prompt (saved and restored on `stride env deactivate`; pass `--no-prompt` to skip prompt changes):

#### PowerShell (Windows / Cross-Platform)
```powershell
Invoke-Expression (& stride env activate)
# Or target a specific directory:
Invoke-Expression (& stride env activate C:\path\to\my_env)

# Deactivate:
Invoke-Expression (& stride env deactivate)
```

#### Bash / Zsh (Linux / macOS)
```sh
eval "$(stride env activate)"
# Or target a specific directory:
eval "$(stride env activate /path/to/my_env)"

# Deactivate:
eval "$(stride env deactivate)"
```

#### Fish
```fish
stride env activate --shell fish | source
stride env deactivate --shell fish | source
```

#### Windows Command Prompt (`cmd.exe`)
```bat
for /f "delims=" %i in ('stride env activate --shell cmd') do %i
for /f "delims=" %i in ('stride env deactivate --shell cmd') do %i
```

### Per-Invocation Override (`--env`)
You can also pass `--env <dir>` directly to `stride` / `stridec` without modifying your shell environment:

```sh
stride compile main.stride --env ./my_env -o main.o
```

---

## 3. Managing Components Inside an Environment

Check the currently active environment and its installed components:

```sh
stride env status
```

Install or uninstall components directly into an environment:

```sh
stride component install ./acme_dsp --env ./.stride_env
stride component uninstall acme_dsp@1.2.0 --env ./.stride_env
```

If `STRIDE_ENV` is active, `stride component list` automatically reflects the active environment's components.
