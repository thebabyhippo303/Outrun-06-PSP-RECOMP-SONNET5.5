#!/usr/bin/env python3
"""GTK desktop launcher adapted from the Nimbus Ratatouille and UNI launchers."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GdkPixbuf, GLib, Gtk, Pango

ROOT = Path(__file__).resolve().parents[1]
WORK = Path(os.environ.get("WORK", ROOT / "work")).absolute()
SETTINGS = WORK / "launcher-settings.json"
SAVE = WORK / "memstick/memstick/SAVEDATA"
sys.path.insert(0, str(ROOT / "scripts"))
from check_disc import check, check_elf, prepare, ERRORS
sys.path.insert(0, str(ROOT / "tools"))
from routes import LESSONS, SWITCH, until

SCALES = (1, 2, 3, 4, 6, 8)
WINDOWS = ("480x272", "960x544", "1280x720", "1440x816", "1920x1080", "2560x1440")
DEFAULTS = {"iso": "", "scale": 1, "window": WINDOWS[1], "nickname": "Nimbus",
            "fullscreen": False, "hud": True, "sound": True, "gamepad": True, "volume": 100, "pause": True}
REPO = "https://github.com/thebabyhippo303/HXH-WONDR-ADV-PSP-RECOMP-ASTRA-6.3"

CSS = b"""
* { font-family: "Lato", "Noto Sans", sans-serif; font-size: 15px; color: #f5faf3; }
window, dialog, .root { background: #0c191a; }
.card { background: #142626; border-radius: 16px; border: 1px solid #294040; }
.brand { font-size: 15px; font-weight: 900; letter-spacing: 3px; color: #c9fa74; }
.kicker { font-size: 12px; font-weight: 800; letter-spacing: 1.4px; color: #abd0bb; }
.title { font-size: 28px; font-weight: 900; letter-spacing: -0.6px; }
.subtitle { font-size: 18px; font-weight: 700; }
.dim { font-size: 13px; color: #a6bbb6; }
.mono { font-family: "DejaVu Sans Mono", monospace; font-size: 12px; color: #b5c8c3; }
.ok { color: #cdf78b; font-weight: 700; }
.alert { color: #ffbe88; font-weight: 700; }
.cover { background: #10211d; }
.badge { background: #203630; color: #c9fa74; font-size: 12px; font-weight: 800;
         letter-spacing: 1px; border-radius: 9px; padding: 6px 11px; }
button, entry, combobox button {
  background: #1c3434; color: #f5faf3; border: 1px solid #35504e;
  padding: 7px 12px; border-radius: 9px; font-weight: 700;
  box-shadow: none; text-shadow: none; -gtk-icon-shadow: none;
}
entry { background: #102122; font-weight: 500; }
button:hover { background: #2c4846; }
button:focus, entry:focus { border-color: #b5eb62; }
button:disabled, entry:disabled, combobox:disabled { opacity: .52; }
button.play { background: #c0f458; border: 1px solid #ceff6f; padding: 11px 16px; }
button.play label { font-weight: 900; color: #132218; font-size: 19px; }
button.play:hover { background: #d1ff7e; }
button.flat { background: transparent; border-color: transparent; padding: 6px 8px; }
button.flat label { color: #bbd4cc; font-size: 14px; }
button.flat:hover { background: #243b39; }
button.seg { min-width: 36px; padding: 7px 6px; border-radius: 8px; }
button.seg:checked { background: #bff55b; border-color: #bff55b; }
button.seg:checked label { color: #19291e; font-weight: 900; }
scale trough { background: #395251; min-height: 4px; border: none; }
scale highlight { background: #bff55b; border: none; }
scale slider { background: #efffe2; border: none; }
switch { background: #395251; border: none; border-radius: 20px; min-width: 42px; min-height: 24px; }
switch:checked { background: #aedf55; }
switch slider { background: #edf4ed; border: none; border-radius: 16px; margin: 3px; min-width: 18px; min-height: 18px; }
switch:checked slider { background: #163220; }
separator { background: #2e4846; min-height: 1px; }
textview text { background-color: #0c191a; color: #e8f3ed; font-family: monospace; font-size: 12px; }
"""


def load_settings():
    data = DEFAULTS.copy()
    try:
        saved = json.loads(SETTINGS.read_text())
        for key in DEFAULTS:
            if type(saved.get(key)) is type(DEFAULTS[key]):
                data[key] = saved[key]
    except (OSError, ValueError, AttributeError):
        pass
    data["volume"] = max(0, min(100, data["volume"]))
    if data["scale"] not in SCALES:
        data["scale"] = 1
    if data["window"] not in WINDOWS:
        data["window"] = WINDOWS[1]
    return data


def save_settings(settings):
    with tempfile.NamedTemporaryFile("w", dir=WORK, delete=False) as f:
        json.dump(settings, f, indent=2, ensure_ascii=False)
        f.write("\n")
    os.replace(f.name, SETTINGS)


def find_disc(settings):
    for text in (os.environ.get("OUTRUN_ISO"), os.environ.get("ISO"),
                 settings["iso"], WORK / "disc.iso", ROOT / "disc.iso"):
        if text and Path(text).expanduser().is_file():
            return Path(text).expanduser().absolute()
    return next(iter(sorted(ROOT.glob("*.[iI][sS][oO]"))), None)


def style(widget, cls):
    widget.get_style_context().add_class(cls)
    return widget


def label(text, cls=""):
    w = Gtk.Label(label=text, xalign=0)
    return style(w, cls) if cls else w


def box(spacing=0, *, vertical=False, padding=0):
    w = Gtk.Box(orientation=Gtk.Orientation.VERTICAL if vertical else Gtk.Orientation.HORIZONTAL,
                spacing=spacing)
    w.set_border_width(padding)
    return w


def add(parent, child, expand=False):
    parent.pack_start(child, expand, expand, 0)
    return child


def button(text, cb, cls=""):
    w = Gtk.Button(label=text)
    w.connect("clicked", cb)
    return style(w, cls) if cls else w


def short(widget, limit):
    widget.set_max_width_chars(limit)
    widget.set_ellipsize(Pango.EllipsizeMode.MIDDLE)
    return widget


class Launcher(Gtk.Window):
    def __init__(self, initial):
        super().__init__(title="Wonder Adventure  ·  Nimbus")
        self.settings = load_settings()
        self.job = None
        self.disc = None
        self.proc = None
        self.set_position(Gtk.WindowPosition.CENTER)
        self.set_resizable(False)
        self.set_icon_name("applications-games")
        provider = Gtk.CssProvider()
        provider.load_from_data(CSS)
        Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), provider,
                                                 Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
        Gtk.Settings.get_default().set_property("gtk-application-prefer-dark-theme", True)
        root = style(box(16, vertical=True, padding=22), "root")
        self.add(root)
        nav = add(root, box(14))
        add(nav, label("NIMBUS", "brand"))
        add(nav, label("PSP   /   LINUX", "kicker"), True)
        add(nav, button("Controls", self.controls, "flat"))
        add(nav, button("Save folder", self.open_saves, "flat"))
        add(nav, button("GitHub ↗", lambda *_: self.open_uri(REPO), "flat"))

        body = add(root, box(24))
        left = add(body, box(11, vertical=True))
        self.art = add(left, style(Gtk.Image(), "cover"))
        self.art.set_size_request(480, 272)
        self.art.set_from_icon_name("media-optical", Gtk.IconSize.DIALOG)
        add(left, label("Hunter × Hunter", "title"))
        row = add(left, box(8))
        add(row, label("Wonder Adventure", "subtitle"), True)
        add(row, label("ULUS-10064   /   JP", "badge"))
        self.status = add(left, short(label("Choose your disc", "dim"), 48))
        actions = add(left, box(10))
        self.play = add(actions, button("▶   Play", self.on_play, "play"), True)
        self.practice = add(actions, button("Practice…", self.on_practice))
        self.practice.set_tooltip_text("Practice a Chapter 1 lesson with a separate save")
        self.play.set_can_default(True)
        self.play.grab_default()

        settings = add(body, style(box(13, vertical=True), "card"), True)
        self.panel = add(settings, box(9, vertical=True, padding=20), True)
        self.build_settings()
        bottom = add(root, box(8))
        add(bottom, label("Kit 07    /    hashi-lib    /    Eye of Providence", "dim"), True)
        self.notice = add(bottom, short(label("", "dim"), 48))
        add(bottom, button("Logs", lambda *_: self.open_uri(WORK.as_uri()), "flat"))
        self.connect("delete-event", self.on_close)
        self.connect("destroy", Gtk.main_quit)
        self.connect("key-press-event", self.on_key)
        self.refresh()
        if initial or find_disc(self.settings):
            self.load_disc(initial or find_disc(self.settings))

    def build_settings(self):
        p = self.panel
        header = add(p, box(8))
        add(header, label("GAME DISC", "kicker"), True)
        self.choose = add(header, button("Browse…", self.choose_disc))
        self.build = add(header, button("Build", self.on_build))
        self.filename = add(p, short(label("Choose an ISO or ZIP", "mono"), 39))
        add(p, Gtk.Separator())
        name_row = add(p, box(12))
        add(name_row, label("Nickname"), True)
        self.nick = add(name_row, Gtk.Entry())
        self.nick.set_width_chars(13)
        self.nick.set_max_length(8)
        self.nick.set_text(self.settings["nickname"])
        self.nick.set_tooltip_text("Used when the game asks for a name. Up to eight UTF-16 units.")
        self.nick.connect("changed", self.on_name)
        self.nick.set_activates_default(True)
        summary = add(p, box(8))
        add(summary, label("Internal resolution"), True)
        self.pixels = add(summary, label("", "mono"))
        segments = add(p, box(6))
        segments.set_homogeneous(True)
        self.scale_buttons = {}
        for val in SCALES:
            b = style(Gtk.ToggleButton(label="4K" if val == 8 else f"{val}×"), "seg")
            b.set_tooltip_text(f"Render at {480 * val} × {272 * val}")
            b.connect("clicked", self.on_scale, val)
            self.scale_buttons[val] = add(segments, b, True)
        self.update_scale_buttons()
        row = add(p, box(10))
        add(row, label("Window size"), True)
        self.window_combo = add(row, Gtk.ComboBoxText())
        for size in WINDOWS:
            self.window_combo.append(size, size.replace("x", " × "))
        self.window_combo.set_active_id(self.settings["window"])
        self.window_combo.connect("changed", self.on_window_changed)
        add(p, Gtk.Separator())
        self.toggles = {}
        volume = add(p, box(12))
        add(volume, label("Volume"))
        self.gain = add(volume, Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, 100, 5), True)
        self.gain.set_digits(0)
        self.gain.set_value_pos(Gtk.PositionType.RIGHT)
        self.gain.set_value(self.settings["volume"])
        self.gain.set_sensitive(self.settings["sound"])
        self.gain.connect("value-changed", self.on_volume)
        for key, text, hint in (("fullscreen", "Fullscreen", "F11"),
                                ("hud", "Performance HUD", "F1"), ("sound", "Sound", ""),
                                ("gamepad", "Gamepad", "SDL3"),
                                ("pause", "Pause when inactive", "P")):
            row = add(p, box(12))
            add(row, label(text), True)
            add(row, label(hint, "mono"))
            toggle = add(row, Gtk.Switch())
            toggle.set_active(self.settings[key])
            self.toggles[key] = toggle
            toggle.connect("notify::active", self.on_switch, key)

    def update_scale_buttons(self):
        cur = self.settings["scale"]
        self.updating_scale = True
        for val, b in self.scale_buttons.items():
            b.set_active(val == cur)
        self.updating_scale = False
        self.pixels.set_text(f"{480 * cur} × {272 * cur}")

    def on_scale(self, button, val):
        if self.updating_scale:
            return
        self.settings["scale"] = val
        self.update_scale_buttons()
        save_settings(self.settings)

    def on_name(self, entry):
        self.settings["nickname"] = entry.get_text()
        self.refresh()
        save_settings(self.settings)

    def on_window_changed(self, combo):
        if combo.get_active_id():
            self.settings["window"] = combo.get_active_id()
            save_settings(self.settings)

    def on_volume(self, scale):
        self.settings["volume"] = round(scale.get_value())
        save_settings(self.settings)

    def on_switch(self, switch, prop, key):
        state = switch.get_active()
        self.settings[key] = state
        if key == "sound":
            self.gain.set_sensitive(state)
        if key == "fullscreen":
            self.window_combo.set_sensitive(not state)
        save_settings(self.settings)
        return False

    def on_close(self, *_):
        if self.job:
            self.notice.set_text("Please wait for the current task to finish.")
        return bool(self.job)

    def on_key(self, widget, event):
        if event.keyval == Gdk.KEY_F1:
            self.controls()
            return True
        if event.keyval == Gdk.KEY_q and event.state & Gdk.ModifierType.CONTROL_MASK and not self.job:
            self.close()
            return True
        return False

    def error(self, summary, details):
        dlg = Gtk.MessageDialog(transient_for=self, modal=True, message_type=Gtk.MessageType.ERROR,
                                buttons=Gtk.ButtonsType.CLOSE, text=summary)
        dlg.format_secondary_text(str(details)[:800])
        dlg.run()
        dlg.destroy()

    def open_uri(self, uri):
        try:
            Gtk.show_uri_on_window(self, uri, Gdk.CURRENT_TIME)
        except GLib.Error as e:
            self.error("Could not open link", e)

    def open_saves(self, *_):
        try:
            SAVE.mkdir(parents=True, exist_ok=True)
            self.open_uri(SAVE.as_uri())
        except OSError as e:
            self.error("Could not open saves", e)

    def choose_disc(self, *_):
        dlg = Gtk.FileChooserDialog(title="Choose Wonder Adventure", transient_for=self,
                                    action=Gtk.FileChooserAction.OPEN)
        dlg.add_buttons("Cancel", Gtk.ResponseType.CANCEL, "Open", Gtk.ResponseType.ACCEPT)
        formats = Gtk.FileFilter()
        formats.set_name("PSP disc images and ZIP archives")
        for pat in ("*.[iI][sS][oO]", "*.[zZ][iI][pP]"):
            formats.add_pattern(pat)
        dlg.add_filter(formats)
        if self.disc:
            dlg.set_current_folder(str(self.disc.parent))
        selected = dlg.get_filename() if dlg.run() == Gtk.ResponseType.ACCEPT else None
        dlg.destroy()
        if selected:
            self.load_disc(Path(selected))

    def load_disc(self, path):
        self.job = "Checking disc…" if path.suffix.lower() != ".zip" else "Importing disc…"
        self.refresh()

        def worker():
            try:
                iso = prepare(path, WORK)
                GLib.idle_add(self.disc_ready, iso, None)
            except ERRORS as e:
                GLib.idle_add(self.disc_ready, None, str(e))
        threading.Thread(target=worker, daemon=True).start()

    def disc_ready(self, iso, error):
        self.job = None
        if error:
            self.refresh()
            self.error("Could not load disc", error)
            return
        self.disc = iso
        self.settings["iso"] = str(iso)
        save_settings(self.settings)
        self.filename.set_text(iso.name)
        self.filename.set_tooltip_text(str(iso))
        self.art.set_from_icon_name("media-optical", Gtk.IconSize.DIALOG)
        try:
            data = check(iso, art=True)
            loader = GdkPixbuf.PixbufLoader.new_with_type("png")
            loader.set_size(480, 272)
            loader.write(data)
            loader.close()
            self.art.set_from_pixbuf(loader.get_pixbuf())
        except ERRORS + (GLib.Error,):
            pass
        self.notice.set_text("")
        self.refresh()

    def refresh(self):
        ready = os.access(ROOT / "build/outrun_host", os.X_OK)
        try:
            check_elf(WORK / "ULUS10064.elf")
        except ERRORS:
            ready = False
        name = self.settings["nickname"]
        valid = name.strip() and len(name.encode("utf-16le")) <= 16
        state = self.job
        if not state:
            if not self.disc:
                state = "Choose your ISO or ZIP to get started."
            elif not ready:
                state = "Disc verified. Build the core to play."
            elif not valid:
                state = "Enter a nickname of 1–8 UTF-16 units."
            else:
                state = "●   Ready to play"
        enabled = bool(self.disc and ready and valid and not self.job)
        self.status.set_text(state)
        self.status.get_style_context().remove_class("ok")
        if enabled:
            style(self.status, "ok")
        self.play.set_sensitive(enabled)
        self.practice.set_sensitive(enabled)
        self.choose.set_sensitive(not self.job)
        self.build.set_sensitive(bool(self.disc and not self.job))
        self.build.set_label("Rebuild" if ready else "Build")
        self.window_combo.set_sensitive(not self.settings["fullscreen"])
        self.panel.set_sensitive(not self.job)

    def on_build(self, *_):
        if not self.disc or self.job:
            return
        self.job = "Building the native core…"
        self.refresh()
        dlg = Gtk.Dialog(title="Build Wonder Adventure", transient_for=self, modal=True)
        dlg.set_default_size(760, 460)
        child = dlg.get_content_area()
        child.set_border_width(12)
        view = Gtk.TextView(editable=False, monospace=True, wrap_mode=Gtk.WrapMode.WORD_CHAR)
        scroll = add(child, Gtk.ScrolledWindow(), True)
        scroll.add(view)
        close = dlg.add_button("Close", Gtk.ResponseType.CLOSE)
        close.set_sensitive(False)
        dlg.connect("delete-event", lambda *_: bool(self.job))
        dlg.connect("response", lambda dialog, *_: dialog.destroy() if not self.job else None)
        dlg.show_all()
        buf = view.get_buffer()
        end = buf.create_mark(None, buf.get_end_iter(), False)

        def append(text):
            buf.insert(buf.get_end_iter(), text)
            view.scroll_to_mark(end, 0, False, 0, 0)

        def done(rc):
            self.job = None
            close.set_sensitive(True)
            self.notice.set_text("Build finished" if rc == 0 else "Build failed. See build.log")
            append("\n" + self.notice.get_text() + "\n")
            self.refresh()

        def worker():
            rc = 1
            try:
                with (WORK / "build.log").open("w") as log:
                    p = subprocess.Popen([ROOT / "scripts/build_all.sh", self.disc], cwd=ROOT,
                                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                         text=True, errors="replace", bufsize=1)
                    for line in p.stdout:
                        log.write(line)
                        GLib.idle_add(append, line)
                    rc = p.wait()
            except OSError as e:
                GLib.idle_add(append, str(e))
            GLib.idle_add(done, rc)
        threading.Thread(target=worker, daemon=True).start()

    def on_practice(self, *_):
        dlg = Gtk.Dialog(title="Chapter 1 practice", transient_for=self, modal=True)
        dlg.add_buttons("Cancel", Gtk.ResponseType.CANCEL, "Start practice", Gtk.ResponseType.OK)
        area = dlg.get_content_area()
        area.set_border_width(20)
        area.set_spacing(15)
        add(area, label("Choose a lesson", "title"))
        combo = add(area, Gtk.ComboBoxText())
        for name, _, _ in LESSONS:
            combo.append_text(name)
        hint = add(area, label("", "ok"))
        hint.set_line_wrap(True)
        hint.set_max_width_chars(46)
        combo.connect("changed", lambda c: hint.set_text(LESSONS[c.get_active()][2]))
        combo.set_active(0)
        add(area, Gtk.Separator())
        add(area, label("The game will replay the opening at high speed.\n"
                        "Take control when YOUR TURN appears.\n"
                        "Each practice run uses its own save in work/practice.", "dim"))
        dlg.show_all()
        accepted = dlg.run() == Gtk.ResponseType.OK
        index = combo.get_active()
        dlg.destroy()
        if accepted:
            self.on_play(lesson=LESSONS[index])

    def on_play(self, *_args, lesson=None):
        if self.job or not self.disc or not self.play.get_sensitive():
            return
        s = self.settings
        for key, toggle in self.toggles.items():
            s[key] = toggle.get_active()
        save_settings(s)
        args = [ROOT / "scripts/run.sh", self.disc, "--scale", str(s["scale"]),
                "--window", s["window"], "--nickname", s["nickname"], "--volume", str(s["volume"])]
        if lesson:
            _, field, _ = lesson
            parent = WORK / "practice"
            try:
                parent.mkdir(exist_ok=True)
                folder = Path(tempfile.mkdtemp(dir=parent, prefix="session-"))
            except OSError as e:
                self.error("Could not create an isolated practice save", e)
                return
            args[args.index("--scale")+1] = "1"
            args.extend(["--memstick", folder, "--log", folder / "run.log",
                         "--route", until(SWITCH, field), "--fast-until", str(field),
                         "--scale-at", f"{field-30}:{s['scale']}"])
        if s["fullscreen"]:
            args.append("--fullscreen")
        if not s["hud"]:
            args.append("--no-hud")
        if not s["sound"]:
            args.append("--no-audio")
        if not s["pause"]:
            args.append("--background-play")
        if not s["gamepad"]:
            args.append("--no-gamepad")
        try:
            with (WORK / "host-stdout.log").open("wb") as out:
                self.proc = subprocess.Popen(args, cwd=ROOT, stdout=out, stderr=subprocess.STDOUT)
        except OSError as e:
            self.error("Could not launch the game", e)
            return
        self.job = f"Practicing {lesson[0]}" if lesson else "Game running"
        self.refresh()
        self.iconify()
        GLib.timeout_add(300, self.poll_proc)

    def poll_proc(self):
        rc = self.proc.poll()
        if rc is None:
            return True
        self.proc = self.job = None
        self.deiconify()
        self.present()
        self.refresh()
        if rc:
            msg = (WORK / "host-stdout.log").read_text(errors="replace")[-600:].strip()
            self.error(f"The game exited with code {rc}", msg or "See run.log for details.")
        return False

    def controls(self, *_):
        dlg = Gtk.Dialog(title="Controls", transient_for=self, modal=True)
        dlg.add_button("Close", Gtk.ResponseType.CLOSE)
        area = dlg.get_content_area()
        area.set_border_width(20)
        area.set_spacing(14)
        add(area, label("Controls", "title"))
        grid = add(area, Gtk.Grid(column_spacing=36, row_spacing=9))
        for i, (action, keys) in enumerate((
                ("Move or aim", "I  J  K  L"), ("D-pad", "Arrow keys"),
                ("Circle  ·  Confirm", "X"), ("Cross  ·  Jump / Back", "Z  or  Space"),
                ("Square / Triangle", "A  /  S"), ("L / R  ·  Hold R to dash", "Q  /  E"),
                ("Start / Select", "Enter  /  Backspace"), ("Toggle HUD / resolution", "F1  /  F2"),
                ("Pause / Mute", "P  /  M"), ("Volume", "[  /  ]"),
                ("Fullscreen / Quit", "F11  /  Esc"))):
            grid.attach(label(action), 0, i, 1, 1)
            grid.attach(label(keys, "ok"), 1, i, 1, 1)
        add(area, Gtk.Separator())
        add(area, label("SDL3 controller", "subtitle"))
        add(area, label("Move or aim with the left stick. Use the D-pad for menus.\n"
                        "East confirms and south jumps or goes back.\n"
                        "Shoulders act as L and R. Back acts as Select.", "dim"))
        add(area, label("Press X at the notice, then Enter at the title.\n"
                        "Up + X selects New Game. Choose Yes with Left, then X.\n"
                        "For the rod lesson, press Down to equip and S to aim.", "dim"))
        dlg.show_all()
        dlg.run()
        dlg.destroy()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disc", nargs="?", type=Path, help="Optional local ISO or ZIP")
    args = parser.parse_args()
    os.umask(0o077)
    WORK.mkdir(exist_ok=True, parents=True)
    os.environ["WORK"] = str(WORK)
    with (WORK / ".launcher.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise SystemExit("A launcher is already open for this save location.")
        app = Launcher(args.disc)
        app.show_all()
        Gtk.main()


if __name__ == "__main__":
    main()
