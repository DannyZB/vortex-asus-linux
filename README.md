# Vortex — fan control for the ASUS Vivobook Pro 15 OLED (N6506MJ) on Linux

Vortex gives Linux what this laptop is missing: fan speed readings, quiet and gaming fan curves, manual fan speed, and
CPU/GPU temperatures in the KDE Plasma panel without waking the NVIDIA GPU. It is the Linux successor of my Windows
tool, which was built on top of [AsusFanControl](https://github.com/Karmel0x/AsusFanControl) by Karmel0x. No code from
either Windows project is included here.

<p>
<img src="widget/preview/card-balance.png" width="360" alt="Vortex card in Balanced mode">
<img src="widget/preview/card-manual-battery.png" width="360" alt="Vortex card in Manual mode on battery">
</p>

> **Writes to the embedded controller.** Vortex switches the EC's fans into manual mode and back. It is made for, and
> tested on, **one** laptop: N6506MJ with BIOS **N6506MJ.313** and EC firmware **18.239**. The kernel module refuses to
> load on anything else. No warranty — read [Safety](#safety) and [docs/recovery.md](docs/recovery.md) first.

## Supported hardware

| | |
|---|---|
| Model | ASUS Vivobook Pro 15 OLED N6506MJ (Core Ultra 7 155H, RTX 3050 Laptop) |
| BIOS | N6506MJ.313 |
| EC firmware | 18.239 (`cat /sys/class/dmi/id/ec_firmware_release`) |
| Desktop | KDE Plasma 6 (for the widgets; the service and command line work without it) |

Other models or firmware versions: not supported. The EC commands and addresses are firmware-specific. If you have a
different BIOS version on this model and want to help, open an issue with `cat /sys/class/dmi/id/{board_name,bios_version,ec_firmware_release}`.

## What is in here

| Part | What it does |
|---|---|
| `kernel/vortex_ec` | Kernel module: fan RPM (hwmon), manual PWM, failsafes; optional battery-clamp fix (`auto_unclamp`) |
| `daemon/vortexd`, `vortex` | Service with modes and curves, D-Bus API; command line client |
| `widget/org.vortex.fan` | Plasma panel icon + card: RPM, temperatures, mode switch, manual slider, graph |
| `widget/org.vortex.temps` | Plasma panel text with CPU/GPU temperature from the service |
| `systemd/` | Optional: full reset if the battery-clamp fix fails |
| `docs/` | [hardware.md](docs/hardware.md), [design.md](docs/design.md), [recovery.md](docs/recovery.md) |

Modes: **Silent** · **Balanced** · **Gaming** · **Max** · **Manual**. By default Gaming on AC and Silent on battery.
Curves and thresholds: [docs/design.md](docs/design.md), editable in `/etc/vortex/vortexd.conf`.

## Safety

**The fans always go back to the EC's own control** when something is wrong. The kernel module does this by itself
(it does not rely on the service) when:
- the service sends no heartbeat for **10 s** (crash, hang, stop);
- the **CPU reaches 98 °C**, or the CPU temperature cannot be read;
- an EC write or its verification fails;
- the module is unloaded, before suspend/hibernate, and on reboot/power-off.

The service runs the fans at **100 % at CPU ≥ 95 °C** (or GPU ≥ 90 °C on AC with the dGPU active), returns them to the
EC after 3 failed temperature reads, and hands them back on stop. systemd restarts it on failure (watchdog 10 s).

**What the module can write to the EC** (everything else is refused in code):

| Interface | Command | Purpose |
|---|---|---|
| EC port 0x25C/0x25D | `0xDD [82 32 0..1]` | select fan |
| | `0xDD [82 31 0/1]` | manual mode off/on |
| | `0xDD [82 35 0..255]` | PWM duty |
| | `0x81` EC RAM 0x0423 := 00/01, 0x91A2 := (value read) \| 0x80 | only with `auto_unclamp=1`, only on the exact clamp signature |

Reads: `0xBB [50]`, `0xDD [02 30/31 00]`, EC RAM via `0x80`, and the EC memory window for RPM. Until manual mode is
enabled, the only write is the fan select used to read each fan's mode (on load and when `ec_manual` is read). Details:
[docs/hardware.md](docs/hardware.md).

## Battery clamp fix and the n6506mj-ec-clamp module

This laptop has a separate EC firmware bug: after some cold starts on battery the CPU is stuck at ~400 MHz / ~8 W
([analysis and standalone fix](https://github.com/TimurMirzoev/n6506mj-ec-clamp)). `vortex_ec` contains the same
workaround, off by default: module parameter `auto_unclamp=1`.

Both modules use the same EC ports (0x25C-0x25D), so do not install both:
- `n6506_unclamp` refuses to load while `vortex_ec` holds the ports.
- If `n6506_unclamp` was loaded first, `vortex_ec` still loads but only reads fan RPM: no fan control and no
  `auto_unclamp` (`unclamp_status` = `unavailable`; the optional stage-2 reboot does nothing in that state).

What to choose:
- **Using Vortex?** Do not install `n6506_unclamp`. Enable `auto_unclamp=1` in `vortex_ec` instead (see Install).
- **Only want the clamp fix, no fan control?** Install [n6506mj-ec-clamp](https://github.com/TimurMirzoev/n6506mj-ec-clamp)
  and not Vortex.

## Install

Requirements: kernel headers, `dkms`, `make`, a C compiler, libsystemd (`systemd-libs`), `kpackagetool6` for the widgets.

```sh
# 1. kernel module (DKMS rebuilds it on kernel updates)
sudo cp -r kernel /usr/src/vortex_ec-0.3.1
sudo dkms install vortex_ec/0.3.1
echo vortex_ec | sudo tee /etc/modules-load.d/vortex_ec.conf
sudo modprobe vortex_ec
sudo cat /sys/devices/platform/vortex_ec/ec_manual        # expect: cpu=0 gpu=0

# 2. service and command line
cd daemon
make && make test
sudo make install
sudo systemctl daemon-reload
sudo systemctl enable --now vortexd
vortex status
cd ..

# 3. Plasma widgets (as your user), then add them to a panel
kpackagetool6 -t Plasma/Applet -i widget/org.vortex.fan
kpackagetool6 -t Plasma/Applet -i widget/org.vortex.temps
```

Optional, battery-clamp fix (see above):

```sh
echo 'options vortex_ec auto_unclamp=1' | sudo tee /etc/modprobe.d/vortex-unclamp.conf
# optional stage 2: full reset (reboot=pci) if the fix fails, at most once per 30 min
sudo install -D -m 0755 systemd/clamp-b1.sh /usr/local/lib/vortex/clamp-b1.sh
sudo install -m 0644 systemd/vortex-clamp-b1.service /etc/systemd/system/
sudo systemctl enable vortex-clamp-b1.service
# after the next boot:
cat /sys/devices/platform/vortex_ec/unclamp_status         # not-needed | ok | failed | unavailable
```

Usage: `vortex status`, `vortex mode quiet|balance|games|max|manual`, `vortex manual <0 or 10..100>`,
logs: `journalctl -u vortexd`, `journalctl -k | grep vortex_ec`.

Tip: KDE's system monitor keeps `nvidia-smi` running for its GPU sensor, which keeps the RTX awake. The
`org.vortex.temps` widget gets temperatures from `vortexd` instead and never wakes the dGPU.

## Uninstall

```sh
kpackagetool6 -t Plasma/Applet -r org.vortex.fan
kpackagetool6 -t Plasma/Applet -r org.vortex.temps
sudo systemctl disable --now vortexd              # hands the fans back to the EC
(cd daemon && sudo make uninstall)
sudo systemctl disable vortex-clamp-b1.service 2>/dev/null
sudo rm -f /etc/systemd/system/vortex-clamp-b1.service /usr/local/lib/vortex/clamp-b1.sh
sudo rm -f /etc/modprobe.d/vortex-unclamp.conf /etc/modules-load.d/vortex_ec.conf
sudo systemctl daemon-reload
sudo modprobe -r vortex_ec                        # also returns the fans to the EC
sudo dkms remove vortex_ec/0.3.1 --all
sudo rm -rf /usr/src/vortex_ec-0.3.1
```

`/etc/vortex` (config) and `/var/lib/vortex` (state) can be removed afterwards.

## How this was made

The EC protocol was worked out from the vendor's Windows library and driver (their behaviour was analysed; nothing
from them is included) and measured on the laptop; see [docs/hardware.md](docs/hardware.md). The work was done with the help of an AI assistant (Claude, by Anthropic). All
tests ran on my own laptop, and every first write to the EC was approved by me individually.

Not affiliated with or endorsed by ASUS.

## License

GPL-2.0-only (see [LICENSE](LICENSE)).
