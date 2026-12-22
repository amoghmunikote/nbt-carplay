# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Valentin Radu
"""The BMW NBT Emulator's iDrive controller as the car's: keys on MOST (user 2026-12-06: emulate what our programs
expect, don't change them for the emulator).

In the car the controller sends its events on MOST, FBlock E5 instance 01 (the older CCS protocol): C10 knob turns,
C20 keys {01, 1D, counter, status 1 pressed / 0 released, tilt 1 up 2 right 4 down 8 left, cluster 00 hard keys /
1D tilt / 1E knob, sensor (hard key bit: 01 MENU, 02 BACK, 04 OPTION, 08 COM, 10 MEDIA, 20 NAV, 40 TEL)}
(nbt_knob's decoder, src/headunit/knob/ref/car/ccs_decoder.hpp). iDrive and nbt_knob both receive them. The
emulator's viewer instead posts its keys into HmiMain3D's own input queue ("keyboard HAL"), which nothing else sees.
Its sources already have a controller on MOST (native_controls.NativeCcsPeripheral, sent through mtp2most), with the
knob, push, BACK, OPTION and MENU. Imported by scripts/emulator.py's viewer start, this:
  - starts the run without the keyboard HAL, so the viewer's keys go through that controller (iDrive sends its knob
    configuration, C30, first; until then keys are refused, "controller_configured" in controller-events.jsonl);
  - adds the tilts and the other hard keys of the car's controller (MEDIA, NAV, TEL, COM);
  - adds "press:<key>" and "release:<key>" actions (a key held as long as the caller waits, e.g. a long BACK);
  - makes the viewer's buttons and keys hold as the car's do (user 2026-12-06: long presses from the interface): a
    button sends the press when the mouse button goes down and the release when it comes up, a key on its key down
    and key up (Esc / Backspace BACK, Enter OK, M MENU, O OPTION, left / right tilt, F1 MENU, F3 MEDIA, F4 NAV,
    F5 TEL; Windows repeats the key down while a key is held: only the first counts). The knob (up / down, wheel) and
    Shift+up / down stay single steps. RADIO is not on the controller (in the car it is on the audio panel): it
    does nothing here.
Nothing in the emulator's folder is changed: its modules are patched in memory.
"""
import native_controls
import run_hmi

TILTS = {"tilt_up": 1, "tilt_right": 2, "tilt_down": 4, "tilt_left": 8}
HARD_KEYS = {"com": (0, 0x08), "media": (0, 0x10), "nav": (0, 0x20), "tel": (0, 0x40)}
HELD = ("select", "back", "menu", "option", "media", "nav", "tel", *TILTS)   # keys the viewer holds
BUTTON_LABELS = {"OK": "select", "Back": "back", "Menu": "menu", "OPTION": "option", "MEDIA": "media", "NAV": "nav",
                 "TEL": "tel", "\u25c0": "tilt_left", "\u25b6": "tilt_right", "\u25b2": "tilt_up",
                 "\u25bc": "tilt_down"}
KEYS = {"Escape": "back", "BackSpace": "back", "Return": "select", "m": "menu", "M": "menu", "o": "option",
        "O": "option", "Left": "tilt_left", "Right": "tilt_right", "F1": "menu", "F3": "media", "F4": "nav",
        "F5": "tel"}

_run = run_hmi.run


def _run_without_hal(*args, **kwargs):
    kwargs["keyboard_hal"] = False
    return _run(*args, **kwargs)


Peripheral = native_controls.NativeCcsPeripheral
_press, _release = Peripheral.press, Peripheral.release


def _tilt(self, name, down):
    with self._lock:
        cfg = self._configured()
        if down == (name in self.pressed):
            return []
        (self.pressed.add if down else self.pressed.discard)(name)
        payload = bytes((1, 29, cfg.handle, 1 if down else 0, TILTS[name] if down else 0, 0x1D, 0))
        return [self._status(0xE5, 1, 0xC20, payload)]


def _press_key(self, name):
    return _tilt(self, name, True) if name in TILTS else _press(self, name)


def _release_key(self, name):
    return _tilt(self, name, False) if name in TILTS else _release(self, name)


def _click(self, name):
    if name.startswith("press:"):
        return self.press(name[6:])
    if name.startswith("release:"):
        return self.release(name[8:])
    with self._lock:
        return self.press(name) + self.release(name)


def _hold_controls(app):
    """The viewer's buttons and keys: the press on the way down, the release on the way up."""
    held = {}                         # name -> where it was pressed (button / keyboard)

    def down(name, source):
        if name in held:
            return "break"            # the key's repeat
        if app.active_extension:      # the emulator's own phone screens take the plain action, as before
            return app._send_action(name, source)
        held[name] = source
        return app._send_action("press:" + name, source)

    def up(name, source):
        if name not in held:
            return "break"
        del held[name]
        return app._send_action("release:" + name, source)

    for button in app.control_buttons:
        name = BUTTON_LABELS.get(str(button.cget("text")))
        if not name:
            continue
        button.configure(command=lambda: None)
        # no "break": the button's own class binding still draws it pressed
        button.bind("<ButtonPress-1>", lambda event, n=name, b=button:
                    down(n, "button") and None if b.instate(["!disabled"]) else None, add="+")
        button.bind("<ButtonRelease-1>", lambda event, n=name: up(n, "button") and None, add="+")
    for key, name in KEYS.items():
        app.root.bind("<KeyPress-%s>" % key, lambda event, n=name: down(n, "keyboard"))
        app.root.bind("<KeyRelease-%s>" % key, lambda event, n=name: up(n, "keyboard"))

    def release_keys(event):          # the window lost the focus with a key held: its key up never comes
        if event.widget is app.root:  # (a held mouse button gets its release anyway: Tk's grab, whose start
            for name in [n for n, source in held.items() if source == "keyboard"]:   # is a focus out too)
                up(name, "focus_lost")
    app.root.bind("<FocusOut>", release_keys, add="+")


def _install_viewer():
    import viewer
    viewer.VIEWER_ACTIONS = tuple(viewer.VIEWER_ACTIONS) + tuple(
        "%s:%s" % (kind, name) for kind in ("press", "release") for name in HELD)
    init = viewer.LiveViewer.__init__

    def __init__(self, *args, **kwargs):
        init(self, *args, **kwargs)
        _hold_controls(self)
    viewer.LiveViewer.__init__ = __init__


def install():
    run_hmi.run = _run_without_hal
    Peripheral.BUTTONS = dict(Peripheral.BUTTONS, **HARD_KEYS)
    Peripheral.press, Peripheral.release, Peripheral.click = _press_key, _release_key, _click
    _install_viewer()
