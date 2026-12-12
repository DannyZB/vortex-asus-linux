# If a fan seems stuck

Manual mode lives in the embedded controller (EC), a separate microcontroller that keeps running from the battery even
when the laptop is off. Vortex therefore hands the fans back to the EC itself whenever something goes wrong. The steps
below go from automatic to manual, soft to hard.

## 1. Automatic (nothing to do)

The kernel module `vortex_ec` returns both fans to EC auto (select → manual 0 → PWM 0, then checks that the EC reports
auto, one retry) when:
- the service sends no heartbeat for 10 s (crashed, hung or stopped);
- the CPU reaches 98 °C, or the CPU temperature cannot be read;
- an EC write or the verification fails;
- the module is unloaded;
- before suspend/hibernate, and on reboot/power-off.

The service `vortexd` itself runs the fans at 100 % at CPU ≥ 95 °C (or GPU ≥ 90 °C on AC with the dGPU active) and
hands them to the EC after 3 failed temperature reads in a row. systemd restarts it on failure (watchdog 10 s).

If the module finds the EC still in manual mode when it loads (for example after a forced power-off), it returns it to
auto.

## 2. By hand from Linux

1. Check: `sudo cat /sys/devices/platform/vortex_ec/ec_manual` → `cpu=0 gpu=0` means the EC is in control.
2. `sudo systemctl stop vortexd` — the service hands the fans back on stop.
3. `sudo rmmod vortex_ec` — unloading the module always returns both fans to EC auto.

## 3. Restart or power off

A normal reboot or shutdown returns the fans to the EC first. A forced power-off (holding the power button) may leave
the EC in manual mode; the module fixes that on the next load (see above). Without the module, use step 4.

## 4. EC reset

ASUS's official method for laptops with a built-in battery:
1. Shut down and unplug the charger.
2. Hold the power button for **40 seconds**.
3. Plug in the charger and power on.

The EC restarts with its factory tables, so manual mode is cleared.

## 5. BIOS setup

In BIOS setup the EC runs its own fan tables unless it is held in manual mode, so it is a safe place to wait. Entering
BIOS setup does not by itself clear the EC's manual mode.

## Not yet verified

- Whether the EC drops manual mode by itself after some timeout (Vortex re-sends the setting every 30 s anyway).
- Whether a forced power-off or S5 alone clears manual mode.
