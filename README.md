# Vortex for ASUS Vivobook Pro 15 OLED on Linux

This fork adds **N6506MV.313**, NVMe-aware cooling, GNOME Power Mode support, and a two-minute fan boost to [Timur Mirzoev’s Vortex](https://github.com/TimurMirzoev/vortex-asus-linux). On the MV, both fans respond to the SSD even when the CPU is cool and the NVIDIA GPU is asleep.

> **Hardware-specific driver.** Vortex writes to the embedded controller (EC). It accepts only the exact combinations below and checks the fan protocol before control. Read [recovery](docs/recovery.md) before installing. Back up important data. Stop heavy work if temperatures keep climbing or a fan stops.

| Board | BIOS | EC | Evidence |
|---|---|---|---|
| N6506MV | N6506MV.313 | 18.239 | Both fans, full speed, watchdog and GNOME tested on Fedora 44 |
| N6506MJ | N6506MJ.313 | 18.239 | Upstream hardware. Legacy behavior compared in simulation only. |

Check your board first. Other firmware needs separate validation. Never cross-flash a different model or bypass the hardware checks.

```sh
cat /sys/class/dmi/id/{sys_vendor,board_name,bios_version,ec_firmware_release}
```

## Upgrading an N6506MJ

The MJ keeps its existing configuration, Gaming on AC and Silent on battery by default, and the original fixed-speed override including 0%. An SSD alone does not change those defaults. To opt in, uncomment `follow_power_profile = 1` under `[general]` for desktop switching or the `[nvme]` section for SSD cooling in [vortexd.conf](daemon/vortexd.conf). Each works independently. Reload with `sudo systemctl reload vortexd`.

Both boards check the fan protocol and manual flags, watch for missing fan feedback, and monitor an already active GPU on battery. These protections can override manual requests. Keep the MJ battery workaround on MJ only. The [hardware notes](docs/hardware.md) describe what was tested.

## Everyday controls

| Action | Command |
|---|---|
| Show cooling demand, temperatures and both measured speeds | `vortex status` |
| Resume automatic control | `vortex mode auto` |
| Run both fans at maximum for two minutes | `vortex mode boost` |
| Request a 70% minimum on the MV | `vortex manual 70` |
| Open Fan Control on GNOME | `gtk-launch io.github.dannyzb.Vortex` |
| Return to firmware cooling and stop the service | `sudo systemctl stop vortexd` |
| Resume Vortex cooling | `sudo systemctl start vortexd` |

With desktop control enabled, the **Power Mode** submenu selects Power Saver, Balanced or Performance. The main GNOME 50 tile toggles between Balanced and the last other selection. Use its arrow for an exact choice. The service listens to the desktop and never writes a power profile.

| GNOME | Vortex | SSD minimum at 55°C | 60°C | 65°C | 70°C |
|---|---|---:|---:|---:|---:|
| Power Saver | Silent | 45% | 70% | 85% | 100% |
| Balanced | Balanced | 50% | 75% | 90% | 100% |
| Performance | Gaming | 55% | 80% | 95% | 100% |

These are rising-temperature values from the supplied curve. CPU, active GPU or recent heat can keep the fans faster. The percentage is a **command**. Check both RPM readings to confirm movement. The GPU-side fan cools the chassis even when the NVIDIA chip sleeps.

`auto` follows the desktop when enabled and available, falling back to AC and battery defaults. Choose `quiet`, `balance`, `games`, `max` or `manual` to override. Power source or desktop profile changes and service restarts clear overrides. Boost also ends on sleep. Only the manual percentage is saved. Without SSD cooling, manual mode retains the upstream 0 or 10–100% fixed-speed behavior.

## Install on Fedora

Use one fan controller. Remove conflicting ownership of the EC ports before enabling Vortex. The separate MJ battery workaround is disabled by default and rejected on MV. Do not install the optional clamp or reboot helpers on MV.

For a fresh install from this branch, check that the running kernel’s development files are available. Fedora’s [kernel-devel-matched](https://packages.fedoraproject.org/pkgs/kernel/kernel-devel-matched/) pairs future kernel and development packages. A Secure Boot system needs a trusted signing key for out-of-tree modules.

```sh
sudo dnf install dkms kernel-devel-matched "kernel-devel-$(uname -r)" gcc make systemd-devel pkgconf-pkg-config
test -f "/usr/src/kernels/$(uname -r)/Makefile"
sudo install -d /usr/src/vortex_ec-0.3.1.mv2
sudo install -m 0644 kernel/{Kbuild,Makefile,dkms.conf,vortex_ec.c,vortex_control.h} /usr/src/vortex_ec-0.3.1.mv2/
sudo dkms add vortex_ec/0.3.1.mv2
sudo dkms install -j 1 vortex_ec/0.3.1.mv2
sudo modprobe vortex_ec
sudo cat /sys/devices/platform/vortex_ec/ec_manual
```

Proceed only if both flags read `cpu=0 gpu=0` before starting the service. The MV config starts cooling earlier than the built-in CPU curves. The following fresh-install commands preserve an existing configuration.

```sh
echo vortex_ec | sudo tee /etc/modules-load.d/vortex_ec.conf
make -C daemon -j1
if [ "$(cat /sys/class/dmi/id/board_name)" = N6506MV ] && [ ! -e /etc/vortex/vortexd.conf ]; then
    sudo install -Dm0644 fedora/n6506mv.conf /etc/vortex/vortexd.conf
fi
sudo make -C daemon install
sudo systemctl daemon-reload
sudo systemctl enable --now vortexd.service
vortex status
```

Verify that both speeds respond before relying on the service. Inspect `journalctl -b -u vortexd` and `journalctl -kb -g vortex_ec` on errors. If a D-Bus policy update has not been picked up, reload the system bus configuration using the distribution’s supported method.

### Desktop integration

* **GNOME 50** uses GJS, GTK 4 and libadwaita. Run `bash gnome/install` as the desktop user. Open **Fan Control** immediately. At next login, **Fan Boost** appears in Quick Settings if user extensions are enabled. The arrow shows temperatures, both fan speeds, a return to automatic mode and links to settings.
* **Fedora with TuneD** can use the optional [MV profile overrides](fedora/README.md). They avoid firmware profile writes that can briefly wake the RTX. Keep existing TuneD customizations backed up.
* **Plasma 6** can install the original cards with `kpackagetool6 -t Plasma/Applet -i widget/org.vortex.fan` and `kpackagetool6 -t Plasma/Applet -i widget/org.vortex.temps`.

## Safety and upgrades

The kernel requests firmware control after a missing heartbeat for 10 seconds, CPU temperature at or above 98°C, CPU sensor errors, EC failures, system sleep, shutdown or unload. It checks both mode flags and retries a failed release. An unresponsive controller can still prevent a handoff. See [recovery](docs/recovery.md).

The MV configuration requests full speed at 90°C CPU, 85°C active GPU or 70°C SSD composite. Missing expected SSD readings, an unreadable active GPU or sustained lost fan feedback also trigger a full-speed request when the CPU sensor is usable. No SSD power or thermal-management settings are written. See [design](docs/design.md) for the decision order and [hardware](docs/hardware.md) for the measured results.

[DKMS](https://github.com/dkms-project/dkms/blob/main/dkms.8.in) has `AUTOINSTALL="yes"`. The Fedora kernel-install hook attempts a rebuild, and `vortexd` starts after the boot-time DKMS service when present. Check each new kernel before depending on it. New kernel APIs, missing headers or signing problems can break a build. A BIOS or EC version change intentionally blocks loading. New GNOME major versions need separate extension compatibility testing.

```sh
dkms status -m vortex_ec
modinfo -k "$(uname -r)" -F version vortex_ec
systemctl is-enabled vortexd.service
systemctl is-active vortexd.service
vortex status
```

## Remove

Remove optional desktop integrations first. Use `bash gnome/install remove` for GNOME. For Plasma run `kpackagetool6 -t Plasma/Applet -r org.vortex.fan` and the equivalent for `org.vortex.temps`. Restore any TuneD files you changed from your own backup.

```sh
sudo systemctl disable --now vortexd.service
sudo cat /sys/devices/platform/vortex_ec/ec_manual
```

Check for `cpu=0 gpu=0` before continuing. If either flag stays set or the read fails, follow [recovery](docs/recovery.md).

```sh
sudo make -C daemon uninstall
sudo systemctl daemon-reload
sudo rm -f /etc/modules-load.d/vortex_ec.conf
sudo modprobe -r vortex_ec
sudo dkms remove vortex_ec/0.3.1.mv2 --all
```

This leaves the source directory, configuration and saved manual percentage in place.

## Credits and license

Timur Mirzoev developed the EC protocol support, the original daemon and the Plasma widgets for N6506MJ. The original Windows tool built on [AsusFanControl](https://github.com/Karmel0x/AsusFanControl) by Karmel0x. No vendor firmware or Windows code is distributed here.

Independent community project, unaffiliated with ASUS. [GPL-2.0-only](LICENSE).
