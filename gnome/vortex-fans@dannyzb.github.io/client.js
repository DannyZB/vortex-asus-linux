// SPDX-License-Identifier: GPL-2.0-only
// Shared by the GNOME panel and the on-demand GTK window. Only vortexd owns the fans.
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

export const BUS = 'org.vortex.Fan1';
const PATH = '/org/vortex/Fan1';
const PROPS = 'org.freedesktop.DBus.Properties';

export const profileName = p => ({
    'power-saver': 'Power Saver',
    balanced: 'Balanced',
    performance: 'Performance',
})[p] ?? 'AC / battery defaults';
export const temp = value => value >= 0 ? `${Math.round(value)} °C` : '—';
export const rpm = value => value >= 0 ? `${value.toLocaleString()} RPM` : '—';
export const countdown = sec => `${Math.floor(sec / 60)}:${String(sec % 60).padStart(2, '0')}`;
export const stateLabel = s => ({
    curve: 'CPU / GPU curve',
    nvme: 'SSD curve',
    manual: s.NvmeFloor > 0 ? 'Manual minimum' : 'Manual speed',
    max: 'Maximum cooling',
    boost: 'Temporary boost',
    emergency: 'High temperature',
    'rpm-fail': 'Check fans · RPM missing',
    'gpu-fail': 'GPU temperature unavailable',
    'nvme-fail': 'SSD temperature unavailable',
    'write-fail': 'Fan controller unavailable',
    hold: 'Holding last speed',
    'ec-auto': 'Firmware control',
    paused: 'Paused for sleep',
})[s.Control] ?? 'Reading sensors';
export const warning = s => s && (s.Control?.endsWith('-fail') ||
    ['emergency', 'hold', 'ec-auto'].includes(s.Control));

export class FanClient {
    constructor(update, report) {
        this._update = update;
        this._report = report;
        this._watch = Gio.bus_watch_name(Gio.BusType.SYSTEM, BUS, Gio.BusNameWatcherFlags.NONE,
            (bus, name, owner) => {
                this._disconnect();
                this._bus = bus;
                this._cancel = new Gio.Cancellable();
                this._signal = bus.signal_subscribe(owner, PROPS, 'PropertiesChanged', PATH, BUS,
                    Gio.DBusSignalFlags.NONE, (_b, _s, _p, _i, _m, args) => {
                        const changes = args.recursiveUnpack()[1];
                        if (['Mode', 'OnAC', 'PowerSourceKnown', 'PowerProfile', 'Control'].some(k => k in changes))
                            this.refresh();
                    });
                this.refresh();
            }, () => {
                this._disconnect();
                this._update(null);
            });
    }

    // Refresh the live gauges only while the corresponding UI is open.
    setLive(live) {
        if (live && !this._timer) {
            this.refresh();
            this._timer = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, 1, () => {
                this.refresh();
                return GLib.SOURCE_CONTINUE;
            });
        } else if (!live && this._timer) {
            GLib.Source.remove(this._timer);
            this._timer = 0;
        }
    }

    refresh() {
        if (!this._bus)
            return;
        if (this._reading) {
            this._refreshQueued = true;
            return;
        }
        this._refreshQueued = false;
        const cancel = this._cancel;
        this._reading = true;
        this._bus.call(BUS, PATH, PROPS, 'GetAll', new GLib.Variant('(s)', [BUS]),
            new GLib.VariantType('(a{sv})'), Gio.DBusCallFlags.NO_AUTO_START, 2500, cancel,
            (bus, result) => {
                if (cancel.is_cancelled())
                    return;
                this._reading = false;
                try {
                    this._update(bus.call_finish(result).recursiveUnpack()[0]);
                } catch (e) {
                    this._update(null);
                    this._report(e.message);
                }
                if (this._refreshQueued)
                    this.refresh();
            });
    }

    setMode(mode) {
        this._request('SetMode', new GLib.Variant('(s)', [mode]));
    }

    setMinimum(percent) {
        this._request('SetManualPercent', new GLib.Variant('(u)', [percent]));
    }

    _request(method, args) {
        if (!this._bus || this._writing)
            return;
        const cancel = this._cancel;
        this._writing = true;
        this._bus.call(BUS, PATH, BUS, method, args, null,
            Gio.DBusCallFlags.NO_AUTO_START, 4000, cancel, (bus, result) => {
                if (cancel.is_cancelled())
                    return;
                this._writing = false;
                try {
                    bus.call_finish(result);
                } catch (e) {
                    this._report(e.message);
                }
                this.refresh();
            });
    }

    _disconnect() {
        this._cancel?.cancel();
        if (this._signal)
            this._bus.signal_unsubscribe(this._signal);
        this._signal = 0;
        this._bus = null;
        this._reading = this._writing = false;
    }

    destroy() {
        this.setLive(false);
        Gio.bus_unwatch_name(this._watch);
        this._disconnect();
    }
}
