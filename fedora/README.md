# Fedora 44 on the N6506MV

Use the usual **Power Mode** submenu. GNOME asks `tuned-ppd` for a profile. TuneD applies Intel P-state preferences. Vortex listens for the same `ActiveProfile` over D-Bus and selects the cooling curve. The app and extension only talk to Vortex for fan changes. No extra power daemon is needed.

| Selection | TuneD on AC | TuneD on battery | Intel preference on AC / battery | Turbo requested |
|---|---|---|---|---|
| Power Saver | powersave | powersave | power / power | off |
| Balanced | balanced | balanced-battery | balance_performance / balance_power | off |
| Performance | throughput-performance | throughput-performance | performance / performance | off |

The Performance override uses the dynamic Intel P-state governor named `powersave` with performance preference and an 8–100% range. It preserves a 1 MiB read-ahead setting and disables the server profile’s VM and sysctl overrides. These are choices for this Intel HWP machine. Inspect the files before adopting them elsewhere. Install all four profile overrides to keep CPU turbo off. The Fedora `balanced-battery` profile on this machine explicitly enables boost after including `balanced`, so it needs its own override. The two-minute Vortex boost changes fan speed only.

## Why profiles could jump back

A local `include` line used an absolute file path. The TuneD loader expects a profile name. That broke Performance activation. Here each local profile includes the distribution’s profile of the same name, so the packaged settings can still be updated. The optional ACPI profile monitor could also treat an intermediate firmware setting during a switch as a competing selection. The supplied `ppd.conf` turns off that monitor. Application holds can still change the effective profile. Inspect the current holds with the following command.

```sh
busctl --system get-property org.freedesktop.UPower.PowerProfiles /org/freedesktop/UPower/PowerProfiles org.freedesktop.UPower.PowerProfiles ActiveProfileHolds
```

## Why a profile switch could wake the RTX

The .313 firmware’s `FANL` method sends `Notify(NPCF, 0xC0)` even if the requested mode only changes cooling. The machine maps `NPCF` to `NVDA0820`. NVIDIA 615.78.08 [receives that event](https://github.com/NVIDIA/open-gpu-kernel-modules/blob/615.78.08/kernel-open/nvidia/nv-acpi.c#L147-L154) and [takes and releases a GPU power reference](https://github.com/NVIDIA/open-gpu-kernel-modules/blob/615.78.08/src/nvidia/arch/nvalloc/unix/src/osapi.c#L6181-L6206). A transient resume during an old Power Saver to Balanced switch was observed even with Vortex stopped. The driver path explains that observation, though no kernel call trace was captured.

The profiles disable TuneD’s `[acpi]` plugin. CPU and fan settings still change. ASUS firmware power limits stay at the existing platform preset, which can differ from GNOME. Hotkeys, AC events, other software or firmware can still change it. Leaving the old TuneD profile can restore its previous preset once. Avoid competing ASUS profile writers if GNOME owns the selection. Keep firmware thermal protection enabled.

On the test MV, the first transition out of the old setup briefly resumed the GPU. After it suspended, switching to Performance, Balanced and Power Saver changed the fan mode and Intel preference on all 22 logical CPUs. The firmware preset stayed at Balanced and neither the NVIDIA GPU nor its HDMI audio function accumulated any additional runtime-active milliseconds during those switches.

The two fan motors are independent of [NVIDIA runtime power management](https://download.nvidia.com/XFree86/Linux-x86_64/615.78.08/README/dynamicpowermanagement.html). On the tested machine, this read-only check shows current status and cumulative active milliseconds, without opening the graphics device.

```sh
cat /sys/bus/pci/devices/0000:01:00.0/power/{runtime_status,runtime_active_time}
```

## Existing thermal guard

The optional [thermal guard](thermal-guard) is separate from Vortex. Vortex does not install it. On the N6506MV the guard samples the hottest local PCIe NVMe composite and the drive’s SMART temperature alarm alongside CPU-area sensors. It reads neither the drive’s internal sensor 1 nor NVIDIA temperature. Each source keeps its own state. The higher request wins, and losing an expected reading cannot reduce that source’s request.

| MV drive condition | Action in the existing guard | Release below |
| --- | --- | --- |
| 70°C | Request ACPI fan cooling if available | 65°C |
| 75°C | Also request processor cooling state 1 | 70°C |
| 80°C or drive temperature alarm | Request processor cooling state 3 and disable CPU turbo | 75°C with alarm clear |

These are software thresholds for this laptop, chosen to act ahead of its 83.85°C drive warning. The guard never enables turbo. Other boards retain CPU-area monitoring without the MV storage policy.

The guard skips ACPI fan writes whenever `vortex_ec` is present, including when `vortexd` is stopped. Storage transitions include measured RPM when readable. A processor cooling request can reduce system heat, but cannot limit storage traffic or guarantee a fan response. Stop heavy disk work on a warning. Save work and shut down if the alarm persists or temperatures keep rising.

For an existing guard installation, confirm the service path with `systemctl cat thermal-guard`. Preserve the installed script before replacing it, keep it root-owned and executable, and check `journalctl -b -u thermal-guard` after activation. The service loads changes on restart. Revert by restoring the saved script and restarting the same service.

## Files and activation

| Source | Destination |
|---|---|
| `fedora/n6506mv.conf` | `/etc/vortex/vortexd.conf` |
| `fedora/tuned/ppd.conf` | `/etc/tuned/ppd.conf` |
| `fedora/tuned/profiles/<name>/tuned.conf` | `/etc/tuned/profiles/<name>/tuned.conf` |

These files are optional. Back up existing files first and record which ones did not exist. Install only the selected files as root-owned, mode 0644. Keep the vendor files under `/usr/lib/tuned` intact. Review any existing custom profiles or additional services that write the same controls.

Reload a changed fan curve with `sudo systemctl reload vortexd`. Check `journalctl -b -u vortexd -n 20` for parser errors. A rejected file falls back to built-in settings. A change to the TuneD mapping takes effect at the next boot or after restarting `tuned-ppd`. A changed TuneD profile takes effect when next applied. To undo, restore your previous files, removing only those you added, then reapply the original settings.

After a kernel upgrade, use `dkms status -m vortex_ec` and `modinfo -k KERNEL_RELEASE vortex_ec` for the intended boot target. Confirm the target release actually has the module. If the driver fails to load, avoid heavy work, retain a known working boot entry and check the build or signing error. After login, `vortex status` should show temperatures and both RPMs. The [GNOME installation](../README.md#desktop-integration) is per user and separate from the boot service.
