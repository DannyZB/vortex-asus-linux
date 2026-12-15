// SPDX-License-Identifier: GPL-2.0-only
import Gio from 'gi://Gio';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';
import {QuickMenuToggle, SystemIndicator} from 'resource:///org/gnome/shell/ui/quickSettings.js';
import {FanClient, countdown, profileName, rpm, stateLabel, temp, warning} from './client.js';

export default class VortexExtension extends Extension {
    enable() {
        const quick = Main.panel.statusArea.quickSettings;
        this._icon = new Gio.FileIcon({file: this.dir.get_child('vortex-fan-symbolic.svg')});
        this._indicator = new SystemIndicator();
        this._tile = new QuickMenuToggle({
            title: 'Fan Boost',
            subtitle: 'Connecting…',
            menuButtonAccessibleName: 'Open fan controls',
            gicon: this._icon,
        });
        this._indicator.quickSettingsItems.push(this._tile);
        const menu = this._tile.menu;
        this._temperatures = new PopupMenu.PopupMenuItem('', {reactive: false, can_focus: false});
        this._fans = new PopupMenu.PopupMenuItem('', {reactive: false, can_focus: false});
        menu.addMenuItem(this._temperatures);
        menu.addMenuItem(this._fans);
        menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());
        this._auto = menu.addAction('Follow Power Mode', () => this._client.setMode('auto'));
        this._boost = menu.addAction('Full speed for 2 minutes', () => this._client.setMode('boost'));
        menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());
        menu.addSettingsAction('Fan Control', 'io.github.dannyzb.Vortex.desktop');
        menu.addSettingsAction('Power Settings', 'gnome-power-panel.desktop');
        this._tile.connect('clicked', () => {
            if (this._state?.BoostSeconds === undefined) {
                Main.notify('Fan Control', 'Start or update vortexd to enable timed cooling.');
                return;
            }
            this._client.setMode(this._state.BoostSeconds > 0 ? 'auto' : 'boost');
        });
        this._client = new FanClient(s => this._render(s), message => Main.notifyError('Fan Control', message));
        this._menuSignal = quick.menu.connect('open-state-changed', (_m, open) => this._client.setLive(open));
        quick.addExternalIndicator(this._indicator);
    }

    _render(s) {
        this._state = s;
        const boosting = (s?.BoostSeconds ?? 0) > 0;
        this._tile.checked = boosting;
        this._auto.setSensitive(!!s);
        this._boost.setSensitive(s?.BoostSeconds !== undefined && !boosting);
        this._auto.setOrnament(s && !s.Override ? PopupMenu.Ornament.CHECK : PopupMenu.Ornament.NONE);
        this._boost.setOrnament(boosting ? PopupMenu.Ornament.CHECK : PopupMenu.Ornament.NONE);
        if (!s) {
            this._tile.subtitle = 'Offline';
            this._tile.menu.setHeader(this._icon, 'Fan Control', 'Waiting for vortexd');
            this._temperatures.label.text = 'Temperature unavailable';
            this._fans.label.text = 'Fan speeds unavailable';
            return;
        }
        this._auto.label.text = s.PowerProfile ? 'Follow Power Mode' : 'Follow AC / Battery';
        const duty = s.Percent >= 0 ? `${s.Percent}%` : '—';
        if (warning(s))
            this._tile.subtitle = 'Check cooling';
        else if (boosting)
            this._tile.subtitle = `${countdown(s.BoostSeconds)} remaining`;
        else if (s.NvmeFloor === 0)
            this._tile.subtitle = `CPU ${temp(s.CpuTemp)} · ${duty}`;
        else
            this._tile.subtitle = `SSD ${temp(s.NvmeTemp)} · ${duty}`;
        this._tile.menu.setHeader(this._icon, profileName(s.PowerProfile), `${stateLabel(s)} · ${duty}`);
        this._temperatures.label.text = `CPU  ${temp(s.CpuTemp)}     SSD  ${temp(s.NvmeTemp)}`;
        this._fans.label.text = `${rpm(s.CpuRpm)}   /   ${rpm(s.GpuRpm)}`;
    }

    disable() {
        Main.panel.statusArea.quickSettings.menu.disconnect(this._menuSignal);
        this._client.destroy();
        this._tile.destroy();
        this._indicator.destroy();
        this._client = this._state = this._icon = this._tile = this._indicator = null;
        this._auto = this._boost = this._temperatures = this._fans = null;
    }
}
