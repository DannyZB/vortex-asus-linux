// SPDX-License-Identifier: GPL-2.0-only
import Adw from 'gi://Adw?version=1';
import Gio from 'gi://Gio';
import GioUnix from 'gi://GioUnix';
import Gtk from 'gi://Gtk?version=4.0';
import {FanClient, countdown, profileName, rpm, stateLabel, temp, warning} from './client.js';

function metric(title) {
    const box = new Gtk.Box({orientation: Gtk.Orientation.VERTICAL, spacing: 4,
        hexpand: true, margin_top: 14, margin_bottom: 14});
    box.append(new Gtk.Label({label: title, css_classes: ['dim-label']}));
    const value = new Gtk.Label({label: '—', css_classes: ['title-2']});
    box.append(value);
    return {box, value};
}

function pair(first, second) {
    const row = new Gtk.Box({homogeneous: true});
    row.append(first.box);
    row.append(second.box);
    return row;
}

function openWindow(app) {
    if (app.active_window) {
        app.active_window.present();
        return;
    }

    const window = new Adw.ApplicationWindow({application: app, title: 'Fan Control',
        default_width: 448, default_height: 630});
    const overlay = new Adw.ToastOverlay();
    const toast = title => overlay.add_toast(new Adw.Toast({title, timeout: 5, use_markup: false}));
    const view = new Adw.ToolbarView();
    const header = new Adw.HeaderBar();
    const title = new Adw.WindowTitle({title: 'Fan Control', subtitle: 'Connecting…'});
    header.title_widget = title;
    view.add_top_bar(header);
    overlay.child = view;
    window.content = overlay;

    const body = new Gtk.Box({orientation: Gtk.Orientation.VERTICAL, spacing: 16,
        margin_top: 12, margin_bottom: 18, margin_start: 18, margin_end: 18});
    view.content = new Gtk.ScrolledWindow({hscrollbar_policy: Gtk.PolicyType.NEVER,
        child: new Adw.Clamp({maximum_size: 484, child: body})});

    const summary = new Gtk.Box({orientation: Gtk.Orientation.VERTICAL, css_classes: ['card']});
    const fan = new Gtk.Box({spacing: 12, margin_top: 18, margin_start: 18, margin_end: 18});
    const icon = Gio.File.new_for_uri(import.meta.url).get_parent().get_child('vortex-fan-symbolic.svg');
    fan.append(new Gtk.Image({gicon: new Gio.FileIcon({file: icon}), pixel_size: 36,
        css_classes: ['accent']}));
    const labels = new Gtk.Box({orientation: Gtk.Orientation.VERTICAL, hexpand: true, spacing: 2});
    const reason = new Gtk.Label({label: 'Reading sensors', xalign: 0, wrap: true,
        css_classes: ['heading']});
    const floor = new Gtk.Label({label: 'Waiting for vortexd', xalign: 0, wrap: true,
        css_classes: ['dim-label', 'caption']});
    labels.append(reason);
    labels.append(floor);
    fan.append(labels);
    const duty = new Gtk.Label({label: '—', css_classes: ['title-1'],
        tooltip_text: 'Fan speed requested by vortexd'});
    fan.append(duty);
    const bar = new Gtk.ProgressBar({margin_start: 18, margin_end: 18, margin_top: 14,
        margin_bottom: 15});
    summary.append(fan);
    summary.append(bar);
    summary.append(new Gtk.Separator());
    const ssd = metric('SSD composite');
    const cpu = metric('CPU package');
    const fan1 = metric('CPU fan');
    const fan2 = metric('GPU fan');
    summary.append(pair(ssd, cpu));
    summary.append(new Gtk.Separator());
    summary.append(pair(fan1, fan2));
    body.append(summary);

    const boost = new Gtk.Button({label: 'Boost for 2 Minutes', halign: Gtk.Align.CENTER,
        css_classes: ['suggested-action', 'pill'], sensitive: false});
    body.append(boost);
    const controls = new Gtk.ListBox({selection_mode: Gtk.SelectionMode.NONE,
        css_classes: ['boxed-list']});
    body.append(controls);
    const power = new Adw.ActionRow({title: 'Power Mode', subtitle: 'Waiting for GNOME',
        activatable: true});
    const modeIcon = new Gtk.Image({icon_name: 'power-profile-balanced-symbolic'});
    power.add_prefix(modeIcon);
    power.add_suffix(new Gtk.Image({icon_name: 'go-next-symbolic'}));
    power.connect('activated', () => {
        try {
            const settings = GioUnix.DesktopAppInfo.new('gnome-power-panel.desktop');
            if (!settings?.launch([], null))
                toast('Open Power in GNOME Settings to change the profile.');
        } catch (error) {
            toast(error.message);
        }
    });
    controls.append(power);
    const minimum = new Adw.ExpanderRow({title: 'Minimum Fan Speed', subtitle: 'Automatic',
        sensitive: false});
    minimum.add_prefix(new Gtk.Image({icon_name: 'preferences-system-symbolic'}));
    const sliderRow = new Gtk.Box({spacing: 8, margin_start: 12, margin_end: 14,
        margin_top: 10, margin_bottom: 10});
    const slider = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 25, 100, 5);
    slider.hexpand = true;
    slider.set_round_digits(0);
    slider.set_value(50);
    const selected = new Gtk.Label({label: '50%', width_chars: 5, css_classes: ['heading']});
    slider.update_property([Gtk.AccessibleProperty.LABEL], ['Fan speed in percent']);
    slider.connect('value-changed', () => {
        selected.label = Math.round(slider.get_value()) + '%';
    });
    const apply = new Gtk.Button({label: 'Apply', valign: Gtk.Align.CENTER});
    sliderRow.append(slider);
    sliderRow.append(selected);
    sliderRow.append(apply);
    minimum.add_row(sliderRow);
    controls.append(minimum);
    const follow = new Gtk.Button({label: 'Follow Power Mode', visible: false,
        halign: Gtk.Align.CENTER, css_classes: ['pill']});
    body.append(follow);
    const detail = new Gtk.Label({label: '', wrap: true, justify: Gtk.Justification.CENTER,
        css_classes: ['dim-label', 'caption']});
    body.append(detail);

    let boosting = false;
    let previousMinimum;
    const client = new FanClient(s => {
        const ready = s?.BoostSeconds !== undefined && s.Control !== 'paused';
        boosting = ready && s.BoostSeconds > 0;
        boost.sensitive = ready;
        boost.label = boosting ? 'End Boost  ·  ' + countdown(s.BoostSeconds) : 'Boost for 2 Minutes';
        follow.visible = ready && s.Override && !boosting;
        follow.label = s?.PowerProfile ? 'Follow Power Mode' : 'Follow AC / Battery';
        const fixed = s?.NvmeTemp === -1 && s.NvmeFloor === 0;
        minimum.title = fixed ? 'Fixed Fan Speed' : 'Minimum Fan Speed';
        minimum.sensitive = ready && (fixed || s.NvmeTemp >= 0) && !boosting;
        if (!minimum.sensitive)
            minimum.expanded = false;
        if (ready && previousMinimum !== s.ManualPercent) {
            previousMinimum = s.ManualPercent;
            slider.set_value(Math.max(25, s.ManualPercent));
        }
        minimum.subtitle = s?.Mode === 'manual' ? s.ManualPercent + (fixed ? '% fixed' : '% minimum') :
            boosting ? 'Boost active' : ready ? 'Automatic' : 'Unavailable';
        title.subtitle = s ? (s.PowerSourceKnown === false ? 'Power source unknown' :
            s.OnAC ? 'Plugged in' : 'On battery') + '  ·  ' +
            (s.GpuActive ? 'RTX ' + temp(s.GpuTemp) : 'RTX asleep') : 'Offline';
        reason.label = s ? stateLabel(s) : 'Fan service offline';
        reason.css_classes = warning(s) || !s ? ['heading', 'warning'] : ['heading'];
        floor.label = s?.NvmeTemp >= 0 ? 'SSD minimum ' + s.NvmeFloor + '%' :
            fixed ? 'SSD cooling inactive' : s ? 'SSD temperature unavailable' : 'Waiting for vortexd';
        duty.label = s?.Percent >= 0 ? s.Percent + '%' : '—';
        bar.fraction = s?.Percent >= 0 ? s.Percent / 100 : 0;
        ssd.value.label = temp(s?.NvmeTemp);
        cpu.value.label = temp(s?.CpuTemp);
        fan1.value.label = rpm(s?.CpuRpm);
        fan2.value.label = rpm(s?.GpuRpm);
        power.subtitle = s ? profileName(s.PowerProfile) : 'Open GNOME Power Settings';
        modeIcon.icon_name = 'power-profile-' + (s?.PowerProfile || 'balanced') + '-symbolic';
        if (!ready)
            detail.label = s?.Control === 'paused' ? 'Paused for sleep' :
                'Start or update vortexd to enable controls.';
        else if (boosting)
            detail.label = 'Both fans return to automatic control when the timer ends.';
        else if (minimum.expanded || s.Mode === 'manual')
            detail.label = fixed ?
                'Fixed speed replaces the curve. Temperature and fan fault protections still apply.' :
                'Fans can run faster if needed. Returning to automatic control clears the minimum.';
        else if (s.Override)
            detail.label = 'Fan override active  ·  ' + s.ModeName;
        else
            detail.label = 'Both fans follow the highest cooling demand.';
    }, toast);
    boost.connect('clicked', () => client.setMode(boosting ? 'auto' : 'boost'));
    follow.connect('clicked', () => client.setMode('auto'));
    minimum.connect('notify::expanded', () => client.refresh());
    apply.connect('clicked', () => {
        client.setMinimum(Math.round(slider.get_value()));
        minimum.expanded = false;
    });
    window.connect('map', () => client.setLive(true));
    window.connect('unmap', () => client.setLive(false));
    window.connect('close-request', () => {
        client.destroy();
        return false;
    });
    window.present();
}

const app = new Adw.Application({application_id: 'io.github.dannyzb.Vortex'});
app.connect('activate', openWindow);
app.run(ARGV);
