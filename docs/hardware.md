# ASUS Vivobook Pro 15 OLED N6506MJ and N6506MV

This document covers only the matching .313 BIOS builds with EC 18.239. Upstream observations below are from the MJ unless marked otherwise. No vendor firmware or ACPI tables are included.

## N6506MJ compatibility

Compared the upstream service at `b34529c` with this fork using the original MJ configuration, a private D-Bus session and simulated sysfs in dry-run mode. Inputs included an MJ board name, CPU at 45°C, SSD at 55°C, a sleeping GPU and desktop Power Saver. Both selected Gaming on AC at 45%, allowed a 0% manual request, switched to Silent when unplugged and slowed to 32% about six seconds later. Both started at 0% when launched on battery. This comparison exercised the services and their clients. It did not exercise an MJ embedded controller.

The protocol version check now requires the observed `0x12` reply and manual flags must read 0 or 1. The original MJ DMI match and optional battery workaround remain in place.

## N6506MV validation

The two model-specific .313 archives differ. The embedded 128 KiB PEGA_EC payload starting at file offset `0x52f` and the checksum-valid 529,409-byte DSDT were byte-identical.

| Artifact | SHA-256 |
|---|---|
| N6506MVAS313.zip | `7f8c3cb7797e1c6d2d7c30c4deb38df129fccbfe9e529a1dc310512bddff27e4` |
| N6506MJAS313.zip | `56589461855342eeaae57d403232539cf3211771c71ef541fa464aaf99701a11` |
| Shared EC payload | `d65117f8ec0dc7ae3525e8dcdcdbc6d83623758005e30200a7f5c5d2de6bf431` |
| Shared DSDT | `3f16e1f35a03c154cb3364e0ed56a320b7cfc00cfbf551115069b7aafe327dd9` |

This is evidence for the EC interface on those two releases only. The full firmware images are model-specific. The module checks exact DMI pairs, EC firmware, protocol version, fan count and the validity of manual flags before enabling control. The optional MJ-only battery workaround is rejected on MV.

On one N6506MV with AC connected, a two-minute full-duty run during ordinary work produced the following 15-second averages. Fan speeds use the upstream tachometer conversion.

| Window | CPU | SSD composite | CPU fan | GPU fan |
|---|---:|---:|---:|---:|
| Before boost | 62.1°C | 66.5°C | 2,586 RPM | 3,510 RPM |
| Last 15 seconds | 51.9°C | 55.2°C | 6,716 RPM | 8,639 RPM |

Disk traffic also fell. The 11.3°C difference is an observation under varying load. No controlled cooling-rate claim follows from it. Both manual flags were read back as one during control and zero after the independent heartbeat watchdog expired. A separate live GNOME boost and cancel test left the RTX runtime active-time counter unchanged.

On the MV, stock fan steps tracked the board’s `SENE` reading over a short observation with two step transitions. The firmware does not document how it combines sensors. A hot NVMe composite reading did not reliably bring up either fan. No specific Fedora kernel regression has been established. See [the Fedora notes](../fedora/README.md) for the separate effect of firmware profile changes on GPU power.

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

Each fan command requires a version query `0xBB [50]` with the measured reply `0x12`.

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

## Measured N6506MJ behaviour (on AC, CPU 47–57 °C)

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
it on either power source only while `/sys/bus/pci/devices/0000:01:00.0/power/runtime_status` is `active`.

## Sleep

Before suspend/hibernate the module returns both fans to EC auto (PM notifier, before user space is frozen); manual
mode cannot be enabled while suspending. Upstream tested s2idle on the MJ. The MV still needs physical sleep and resume testing.

## Things to avoid on this firmware

- ASUS WMI `DSTS` is not read-only here: for some IDs (0x00120057, 0x0012006A) it writes EC RAM. Do not probe WMI IDs.
- The vendor WMI diagnostics interface takes a physical buffer address; do not call it from Linux.
- Do not drive the ACPI `Fan` cooling devices.

## N6506MJ battery power clamp

After some cold starts on battery the EC sends all CPU power limits 8× too low (~400 MHz / ~8 W) because a PECI read
of the CPU power units timed out. Root cause, signature and workaround:
[n6506mj-ec-clamp](https://github.com/TimurMirzoev/n6506mj-ec-clamp). `vortex_ec` contains the same workaround
(`auto_unclamp`).
