# How Vortex decides fan speed

The `vortex_ec` module owns the EC ports. Its hwmon attributes provide the two tachometers and PWM outputs. A single service, `vortexd`, reads local sensors and writes both fans. `vortex`, GNOME and Plasma use the service’s system D-Bus interface. Only the service stores the last requested manual percentage.

## Profile selection

At startup the service reads the DMI board name. N6506MJ keeps the original AC/battery policy and fixed manual speeds. On MJ, `follow_power_profile = 1` under `[general]` enables desktop switching. Adding `[nvme]` independently enables the SSD curve, with built-in points if the section is empty. N6506MV enables both by default and always requires an SSD reading. If the board name is unavailable the service uses the MV defaults. The kernel still checks the exact board and firmware before granting control.

With `follow_power_profile = 1`, the service reads `ActiveProfile` from `org.freedesktop.UPower.PowerProfiles` asynchronously at start, resume and desktop ownership or property changes. A changed profile schedules an immediate tick. Vortex never sets the desktop profile.

| Desktop | Curve | Additional SSD demand |
|---|---|---:|
| power-saver | quiet | 0 points |
| balanced | balance | 5 points |
| performance | games | 10 points |

Without a valid desktop profile, `mode_ac` and `mode_battery` apply. They default to games on AC and quiet on battery. Manual mode with a monitored NVMe sensor adds a minimum to the active power curve. Boost requests full speed for 120 seconds. Selecting `auto` clears any override. The next profile or confirmed power source change clears it too. Sleep cancels a timed boost.

If the Mains sensor is missing or invalid, `PowerSourceKnown` is false. The daemon keeps the last confirmed policy and uses the AC polling interval to check for recovery. Before the first valid reading it uses the AC policy. An unreadable sensor cannot cancel a fan override. When readings resume, the daemon compares them to the last confirmed source. `OnAC` retains its boolean interface for older clients.

## Cooling demand

The supplied [N6506MV configuration](../fedora/n6506mv.conf) uses the following rising thresholds. Each entry pairs degrees Celsius with commanded fan percentage. Values between points are linearly interpolated. The first percentage applies below the first point.

| Sensor or curve | Points | Hysteresis |
|---|---|---|
| SSD minimum | 45→25%, 50→35%, 55→45%, 60→70%, 65→85%, 70→100% | 2°C |
| Silent | 45→25%, 55→32%, 65→44%, 75→62%, 82→80%, 88→100% | 3°C |
| Balanced | 40→30%, 55→42%, 65→54%, 75→72%, 82→90%, 86→100% | 3°C |
| Gaming | 40→40%, 55→55%, 68→72%, 78→90%, 85→100% | 3°C |

Use the hottest local PCIe NVMe **Composite** value. The drive can expose other sensors with different offsets and meanings. The SSD contribution is independent of the CPU curve. Apply the profile increment and cap it at 100%. The sensor is rediscovered on every tick. A missing expected controller is an error, including on MV at initial startup.

The CPU curve uses the hotter of the CPU package and the EC GPU thermometer when the GPU is already active. The latter also applies on battery. Both fans take the larger demand. Their RPMs differ at the same percentage.

The default tick is one second on AC and two on battery. Temperature rises apply immediately. A power-source transition can ramp the CPU/GPU component while below 70°C, without delaying the SSD minimum. Cooling demand decreases with hysteresis and a limit of four percentage points per two seconds. A fan may therefore run above the current minimum after a boost or when heat subsides.

The [generic defaults](../daemon/vortexd.conf) have later CPU thresholds, including a stop below 60°C in Silent if there is no other demand. A rejected configuration falls back to the built-in curves. Check the service journal after a reload.

## Faults

* The MV configuration requests 100% at CPU ≥90°C or active GPU ≥85°C. Built-in emergency limits are 95°C and 90°C. The supplied MV SSD curve reaches 100% at 70°C. The generic curve reaches 100% at 75°C. These are cooling choices, independent of the drive’s own throttling settings.
* With a usable CPU sensor, missing NVMe or active GPU temperature requests 100%. A speed below 400 RPM or lost feedback on either fan for five seconds at a previous request of at least 20% also requests full cooling.
* A transient CPU read failure holds the last speed, allowing a higher SSD minimum. No initial CPU reading or three consecutive failed reads cause a request for firmware control. The kernel also makes its own CPU and heartbeat checks.
* Failed writes attempt to release both fans. An error while releasing can leave their state unknown. Check [recovery](recovery.md). The service has a systemd watchdog, restarts on failure and runs with restricted devices, file writes, capabilities and system calls.

## D-Bus

Name and interface `org.vortex.Fan1`, path `/org/vortex/Fan1`. Root owns the name. Anyone may read properties. Methods require root or an active local user authorized by `org.vortex.fan.control`. Each client refreshes the live gauges while its window or menu is visible.

| Properties | D-Bus type |
|---|---|
| Mode, ModeName, ModeAC, ModeBattery, PowerProfile, Control | s |
| OnAC, PowerSourceKnown, Override, GpuActive | b |
| ManualPercent, BoostSeconds | u |
| CpuTemp, GpuTemp, NvmeTemp | d |
| Percent, NvmeFloor, CpuRpm, GpuRpm | i |

Unavailable readings use −1. `Control` can be `curve`, `nvme`, `manual`, `max`, `boost`, `emergency`, `hold`, `rpm-fail`, `gpu-fail`, `nvme-fail`, `write-fail`, `ec-auto` or `paused`. Property signals cover mode, source, profile, manual percentage, control and whole-degree CPU/GPU changes. Read `GetAll` for a single snapshot including RPMs, SSD minimum and time remaining.

`SetMode(s)` accepts `auto`, `boost`, `quiet`, `balance`, `games`, `max` or `manual`. `SetManualPercent(u)` accepts zero or 10–100. With a working SSD sensor these values cannot reduce automatic cooling. The GNOME slider starts at 25%. When SSD cooling is inactive, a manual setting of zero can stop fans until an emergency. The MV treats an absent drive as a fault.
