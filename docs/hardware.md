# Hardware notes: ASUS Vivobook Pro 15 OLED N6506MJ (BIOS N6506MJ.313, EC 18.239)

How the fans and the embedded controller (EC) of this laptop work, as far as Vortex needs it. Only behaviour and a few
addresses are described; no vendor code, firmware or ACPI tables are included. Addresses are valid only for this
model and firmware.

## What Linux offers out of the box

| Feature | Available | Where |
|---|---|---|
| Performance profiles | yes | `/sys/firmware/acpi/platform_profile` (`quiet balanced performance`) |
| Fan speed (`fan*_input`) | no | the `asus` hwmon device is empty: the firmware does not implement the ASUS WMI fan IDs (0x00110013/14) |
| Manual PWM, fan curves | no | ASUS WMI curve IDs (0x00110024/25) are absent |
| ACPI fans `PNP0C0B` | stubs | on/off power resources only, no speed. Do not touch `cooling_device*` of type `Fan` |
| Temperatures | yes | `coretemp`, `x86_pkg_temp`, ACPI/DPTF thermal zones |

So reading fan speed and setting it needs a driver that talks to the EC directly.

## Two EC interfaces

1. **ACPI EC** at I/O 0x62/0x66: used by the kernel's EC driver and ACPI. The ASUS fan commands below are **not**
   understood there (they time out).
2. **Second interface ("AEI")** at I/O **0x25C (data) / 0x25D (command/status)**. Status bit 1 = IBF (EC busy
   receiving), bit 0 = OBF (reply ready). The vendor's Windows driver uses it for the fan commands.
   - In ACPI the ports appear only as an operation region used by a vendor WMI diagnostics interface. No Linux driver
     binds to that WMI GUID, ACPI does not lock the ports, and they are not claimed by any `_CRS`. `vortex_ec` reserves
     them with `request_region` and serialises every transaction with its own mutex. (It does not call
     `acpi_check_region`, which would report the WMI operation region as a conflict.)
   - Transaction (same sequence as the vendor driver):
     1. while OBF = 1, read 0x25C (drop a stale reply);
     2. wait IBF = 0 (≤ 100 ms), write **0xFF** to 0x25D;
     3. wait IBF = 0, write the command to 0x25D;
     4. for each data byte: wait IBF = 0, write it to 0x25C;
     5. wait IBF = 0; if a reply is expected, wait OBF = 1 (≤ 5 ms) and read one byte from 0x25C;
     6. on a reply timeout, retry once.
   - EC RAM access on the same ports (no 0xFF prefix): `0x80 hi lo` → one byte (read); `0x81 hi lo value` (write).

## Fan commands ("HealthyTable")

Every command is preceded by a version query `0xBB [50]` (reply must be neither 0 nor 0xFF; here it is 0x12).

| Action | Command | Data | Reply |
|---|---|---|---|
| Fan count | `0xDD` | `02 30 00` | 1 byte (2) |
| Select fan N | `0xDD` | `82 32 N` | — |
| Read manual ("test") mode of the selected fan | `0xDD` | `02 31 00` | 1 byte (0 = EC auto) |
| Manual mode on / off | `0xDD` | `82 31 01` / `82 31 00` | — |
| PWM duty | `0xDD` | `82 35 D` (0..255) | — |

- Fan index: **1 = CPU fan, 0 = GPU fan**.
- Return to EC control: for each fan select → manual 0 → PWM 0, then check that `02 31` reads 0.
- The vendor tool re-sends the manual setting every 30 s; Vortex does the same.
- `0xDD 02 33/34 00` return a value proportional to the tach period, not RPM; Vortex does not use them.
- Never sent: `0xA7` (switches something unknown in the EC), arbitrary `0x81` writes.

## Fan speed without EC commands

EC RAM 0x03E8 (CPU fan) and 0x03EA (GPU fan), 16 bit, are mirrored into physical memory at **0xFE0D03E8 / 0xFE0D03EA**
(the ACPI EC memory window). The value is the **tach period**, not RPM: `RPM = 2155700 / period`, 0 = stopped.
The constant was fitted from 10 pairs against the vendor's RPM reading (spread 0.07 %). The window updates about once
per second.

## Measured behaviour (on AC, CPU 47–57 °C)

PWM = round(percent × 255 / 100). Steady-state RPM:

| % | PWM | CPU fan | GPU fan |
|---|---|---|---|
| 10 | 26 | ~690 | ~845 |
| 15 | 38 | ~1105 | ~1335 |
| 20 | 51 | ~1510 | ~1830 |
| 25 | 64 | ~1880 | ~2315 |
| 30 | 77 | ~2235 | ~2790 |
| 35 | 89 | ~2560 | ~3205 |
| 40 | 102 | ~2900 | ~3655 |
| 50 | 128 | ~3490 | ~4460 |
| 60 | 153 | ~4030 | ~5200 |
| 75 | 191 | ~4755 | ~6195 |
| 100 | 255 | ~5900 | ~7790 |

- PWM 0 in manual mode stops the fan (within ~2.5 s); the EC stays in manual mode.
- No start threshold down to 10 %: the EC itself gives a start "kick" (1–2 s at ~2000–4000 RPM) when a fan starts.
- No stall down to 10 %; below 10 % was not measured. Rotation is steady (≤ ~1 % spread) at every step.
- At the same percent the GPU fan spins ~20–30 % faster than the CPU fan.
- After returning to EC auto, the EC slows the fans down smoothly by itself.
- Stock EC behaviour: the CPU fan stays **off up to ~92 °C** under load, then starts at ~1800 RPM.

## GPU temperature without waking the dGPU

The ACPI/DPTF sensor `SE10` ("TGPU") reads EC field `TH0R` (EC RAM 0x03E0) through the normal ACPI EC driver. It
tracks the GPU temperature reported by the NVIDIA driver within 1 °C, and reading it never wakes the RTX. Vortex uses
it only on AC power and only while `/sys/bus/pci/devices/0000:01:00.0/power/runtime_status` is `active`.

## Sleep

Before suspend/hibernate the module returns both fans to EC auto (PM notifier, before user space is frozen); manual
mode cannot be enabled while suspending. Tested with s2idle on battery.

## Things to avoid on this firmware

- ASUS WMI `DSTS` is not read-only here: for some IDs (0x00120057, 0x0012006A) it writes EC RAM. Do not probe WMI IDs.
- The vendor WMI diagnostics interface takes a physical buffer address; do not call it from Linux.
- Do not drive the ACPI `Fan` cooling devices.

## Battery power clamp (separate EC bug)

After some cold starts on battery the EC sends all CPU power limits 8× too low (~400 MHz / ~8 W) because a PECI read
of the CPU power units timed out. Root cause, signature and workaround:
[n6506mj-ec-clamp](https://github.com/TimurMirzoev/n6506mj-ec-clamp). `vortex_ec` contains the same workaround
(`auto_unclamp`).
