# Design

## Components

| Part | Language | Role |
|---|---|---|
| `vortex_ec` | C, kernel module | Talks to the EC: fan RPM (hwmon `fanN_input`), manual PWM (`pwmN`, `pwmN_enable`), heartbeat (`keepalive`), failsafes; optional battery-clamp workaround |
| `vortexd` | C11 + libsystemd | Policy: modes and curves, temperatures, smoothing, emergency; D-Bus service `org.vortex.Fan1` |
| `vortex` | C11 + libsystemd | Command line client |
| `org.vortex.fan` | QML (Plasma 6) | Panel icon + glass card: RPM, temperatures, mode switch, manual slider, graph |
| `org.vortex.temps` | QML (Plasma 6) | Panel text "CPU 46 °C  GPU 40 °C" from `vortexd` (no polling, no `nvidia-smi`) |

Only the kernel module touches hardware. The service writes only the module's sysfs files and its own state; the
widgets only talk D-Bus.

## Modes

Five modes: **Silent** (`quiet`) · **Balanced** (`balance`) · **Gaming** (`games`) · **Max** (`max`) · **Manual** (`manual`).
There is no "Auto" mode in the UI; handing the fans back to the EC is an internal safety mechanism.

Built-in curves (temperature °C → percent, linear between points; editable in `/etc/vortex/vortexd.conf`):

| Mode | Points | Extra |
|---|---|---|
| Silent | 60:15 70:25 80:40 88:70 90:100 | off below 60 °C, hysteresis 5 °C, after a start run ≥ 45 s, minimum 15 % |
| Balanced | 45:25 60:35 72:55 82:80 90:100 | hysteresis 5 °C |
| Gaming | 40:40 55:55 68:72 78:90 85:100 | hysteresis 5 °C |
| Max | 100 % | |
| Manual | 0 or 10..100 % | |

- Both fans get the same percent, from max(CPU, GPU). The GPU temperature counts only on AC and only while the dGPU is
  already active; on battery only the CPU counts, and the dGPU is never woken.
- Speed goes up immediately and down by at most 4 % per 2 s. After a power change it also rises smoothly (8 % per 2 s).
- Emergency, in every mode: CPU ≥ 95 °C or GPU ≥ 90 °C (AC, dGPU active) → 100 % at once.
- 3 failed temperature reads in a row → fans back to the EC.
- Mode by power source: AC → Gaming, battery → Silent (`mode_ac`, `mode_battery`). A mode chosen by hand lasts until the
  next power change; only the manual percent is remembered (`/var/lib/vortex/state`).
- Tick: 1 s on AC, 2 s on battery.

Why Silent exists: the stock EC keeps the CPU fan off until ~92 °C and then starts it abruptly. Silent starts it earlier
and softer, and avoids frequent start/stop cycles (hysteresis, minimum run time) because the EC's start "kick" is audible.

## D-Bus API (system bus)

Name `org.vortex.Fan1`, object `/org/vortex/Fan1`, interface `org.vortex.Fan1`.

- Properties (readable by anyone): `Mode` s, `ModeName` s, `ModeAC` s, `ModeBattery` s, `ManualPercent` u, `OnAC` b,
  `Control` s (`curve` / `manual` / `max` / `emergency` / `hold` / `ec-auto` / `paused`), `Percent` i (-1 = EC auto),
  `CpuTemp` d, `GpuTemp` d (-1 = not used: on battery or dGPU asleep), `GpuActive` b, `CpuRpm` i, `GpuRpm` i.
- `PropertiesChanged` for `Mode`, `ManualPercent`, `OnAC`, `Control`, and for `CpuTemp`/`GpuTemp` when the whole degree
  changes. The card reads the rest with `GetAll` while it is open (1 s on AC, 2 s on battery).
- Methods `SetMode(s)`, `SetManualPercent(u)`: root, or a user of the active local session (polkit action
  `org.vortex.fan.control`: `allow_active=yes`, `allow_inactive=no`, `allow_any=no`, no password prompt).
- Only root may own the name; `Properties.Set` is denied.

## Service sandbox

`ProtectSystem=strict`, `ProtectHome`, `PrivateTmp`, `PrivateDevices`, `PrivateNetwork`, `NoNewPrivileges`,
`ProtectKernelTunables` with `ReadWritePaths=/sys/devices/platform/vortex_ec` only, empty capability set, seccomp
`@system-service` without `@privileged @resources`, `AF_UNIX` only, `MemoryMax=32M`, `TasksMax=4`, `Type=notify` with
`WatchdogSec=10`, `Restart=on-failure`.

## Look

Dark glass (black ~60 %, blur), 1 px border white ~20 %, radius 20, SF Pro Text / SF Pro Display, white text, neutral
grey accent `#C8C8C8`. Colour only for warnings: orange = hot, red = emergency. No animations while idle; no Electron.
