#!/usr/bin/env python3
#
#   Copyright © 2026 Thor H. Linløkken <thj@thj.no>
#   License: CERN-OHL-S v2
#
"""gen_panel.py -- generate the Noaidi Open Stage Control session.

The panel IS the CC map (docs/midi_schema.md) rendered as knobs: each
entry below is one widget, so extending the schema means adding a line
here and rerunning. Emits noaidi-part.json, one part's controls, and
noaidi-panel.json, the session, next to itself.

    python3 tools/osc_panel/gen_panel.py

The session is two tabs, one per part (a part is the MIDI channel of
its own number), each a fragment widget of the same noaidi-part.json, and
a global FX tab for the two effects sends:
the layout exists once, and a tab differs from its neighbour in one
variable, `channel`. The fragments are scoped, so o-s-c prefixes a tab's
widget ids and each part keeps knob positions of its own.

Conventions: /control preArgs are [channel(1-based), cc]; every widget
targets the 'noaidi' MIDI device declared by run.sh (--midi noaidi:...).
Defaults mirror the boot preset (app/storage/Presets/Factory/Pads/
Supersaw.toml) so the panel opens showing it (widgets send nothing
until touched).

Layout notes (o-s-c v1.31): panel widgets do NOT render their label,
so every section carries an explicit text-widget header; children of
flex panels need expand:true to share space, fixed height otherwise.
"""
import json
import os

TARGET = "midi:noaidi"
PART_COUNT = 2
PART_FILE = "noaidi-part.json"
# The part's channel is a variable of its fragment, and every panel hands
# its variables on to its children (o-s-c's default for `variables`).
CHANNEL = "@{parent.variables.channel}"

def channel_and(cc):
    # A string, not a list: o-s-c parses a property to JSON after the
    # substitution, but leaves a number inside a list as text.
    return f"[{CHANNEL}, {cc}]"

# Widget labels do not render for knobs/faders/switches in v1.31
# (buttons and text widgets do), so every control is wrapped with an
# explicit text caption underneath.
# The caption's @{ccNN} reference is o-s-c's live-value syntax: the
# readout updates as the control moves.

def captioned(widget, caption):
    return {
        "type": "panel",
        "id": f"wrap_{widget['id']}",
        "layout": "vertical",
        "expand": True,
        "widgets": [
            widget,
            {
                "type": "text",
                "id": f"cap_{widget['id']}",
                "value": caption,
                "default": caption,
                "align": "center",
                "height": 34,
                "wrap": True,
                "css": "font-size: 11px;",
            },
        ],
    }

def knob(cc, label, default=64, bipolar=False):
    w = {
        "type": "knob",
        "id": f"cc{cc}",
        "label": False,
        "address": "/control",
        "preArgs": channel_and(cc),
        "target": TARGET,
        "range": {"min": 0, "max": 127},
        "decimals": 0,       # MIDI CC is an integer: no "63.50" readout
        "default": default,
        "doubleTap": True,   # double-tap resets to default
        "expand": True,
    }
    if bipolar:
        w["origin"] = 64     # value bar grows from center
    return captioned(w, f"{label} ({cc}): @{{cc{cc}}}")

def fader(cc, label, default=0):
    wrapped = knob(cc, label, default)
    wrapped["widgets"][0]["type"] = "fader"
    return wrapped

def switch(cc, label, values, default):
    w = {
        "type": "switch",
        "id": f"cc{cc}",
        "label": False,
        "address": "/control",
        "preArgs": channel_and(cc),
        "target": TARGET,
        "values": values,
        "default": default,
        "expand": True,
    }
    return captioned(w, f"{label} ({cc})")

def button(cc, label, value):
    # buttons DO render their label (in-widget) - no caption needed
    return {
        "type": "button",
        "id": f"cc{cc}",
        "label": label,
        "mode": "push",
        "address": "/control",
        "preArgs": channel_and(cc),
        "target": TARGET,
        "on": value,
        "off": None,         # nothing on release
        "expand": True,
    }

def sysex_button(label, hex_bytes):
    # a SysEx frame (docs/midi_schema.md "SysEx"), o-s-c's /sysex address
    # with the bytes as a hex string. "tap": the press only — a "push"
    # button also sends its off value on release, and for /sysex that is an
    # empty frame o-s-c's MIDI bridge refuses ("'message' must not be empty")
    return {
        "type": "button",
        "id": f"sysex_{label.lower()}",
        "label": label,
        "mode": "tap",
        "address": "/sysex",
        "preArgs": [],
        "target": TARGET,
        "on": hex_bytes,
        "expand": True,
    }

def test_tone_switch():
    # The test tone is the whole synth's, not a part's, so it is on the FX
    # tab: SysEx op 0x30 (docs/midi_schema.md). O.S.C. hands a switch's
    # onValue its label.
    script = (
        "var on = value === 'On' || Number(value) > 0\n"
        f"send('{TARGET}', '/sysex', 'f0 7d 4e 4f 30 ' + (on ? '01' : '00') + ' f7')\n"
    )
    w = {
        "type": "switch",
        "id": "test_tone",
        "label": False,
        "values": {"Off": 0, "On": 1},
        "default": 0,
        "bypass": True,
        "onValue": script,
        "expand": True,
    }
    return captioned(w, "Test Tone")

def number_input(widget_id, caption):
    # a typed number, sent by the Select button rather than on its own
    w = {
        "type": "input",
        "id": widget_id,
        "label": False,
        "numeric": True,
        # commit every keystroke: otherwise the value commits only on
        # Enter or blur, and SELECT would read the previous number
        "asYouType": True,
        "default": 0,
        "bypass": True,
        "expand": True,
        "css": "font-size: 18px;",
    }
    return captioned(w, caption)

def program_select():
    # Bank Select (CC 0 = bank // 128, CC 32 = bank % 128) then Program
    # Change, in that order: a bank applies at the next Program Change
    # (docs/storage_format.md "Banks").
    script = (
        "if (value !== 1) return\n"
        "var bank = Math.max(0, Math.min(16383, Math.round(get('bank_number') || 0)))\n"
        "var program = Math.max(0, Math.min(127, Math.round(get('program_number') || 0)))\n"
        "var channel = getProp('parent', 'variables').channel\n"
        f"send('{TARGET}', '/control', channel, 0, Math.floor(bank / 128))\n"
        f"send('{TARGET}', '/control', channel, 32, bank % 128)\n"
        f"send('{TARGET}', '/program', channel, program)\n"
    )
    return [
        number_input("bank_number", "Bank"),
        number_input("program_number", "Program"),
        {
            "type": "button",
            "id": "program_select",
            "label": "SELECT",
            "mode": "push",
            "on": 1,
            "off": 0,
            "bypass": True,      # the script sends; the button itself does not
            "onValue": script,
            "expand": True,
        },
    ]

def section(title, widgets):
    slug = title.lower().replace(" ", "_").replace("&", "and")
    return {
        "type": "panel",
        "id": f"sec_{slug}",
        "layout": "vertical",
        "expand": True,
        "widgets": [
            {
                "type": "text",
                "id": f"hdr_{slug}",
                "value": title.upper(),
                "default": title.upper(),
                "align": "center",
                "height": 26,
                "css": "font-size: 13px; letter-spacing: 3px; opacity: 0.7;",
            },
            {
                "type": "panel",
                "id": f"row_{slug}",
                "layout": "horizontal",
                "expand": True,
                "widgets": widgets,
            },
        ],
    }

def row(slug, sections):
    """Sections side by side: the part's height is scarcer than its width.

    `sections` maps each section's title to its widgets, and a section
    is as wide as its share of the row's widgets, so every widget in
    the row has the same width. The share is CSS: o-s-c's `expand`
    gives every child the same flex-grow of 1, whatever number it holds.
    """
    return {
        "type": "panel",
        "id": f"{slug}_row",
        "layout": "horizontal",
        "expand": True,
        "widgets": [{**section(title, widgets),
                     "css": f"flex-grow: {len(widgets)};"}
                    for title, widgets in sections.items()],
    }

WAVES = {"Saw": 0, "Pulse": 32, "Tri": 64, "Sine": 96}              # an LFO's shapes
OSC_WAVES = {"Saw": 0, "Pulse": 32, "Tri": 64, "Sine": 96, "Noise": 127}  # five-way: value × 5 / 128
# what an LFO moves, five-way as the waves: the pulse width, oscillator 2's
# pitch, both oscillators' pitch, the cutoff, the amplitude
LFO_DESTINATIONS = {"PWM": 0, "Osc2": 32, "Pitch": 64, "Cutoff": 96, "Amp": 127}
# what the mod wheel moves, four-way: an LFO's depth, the cutoff, oscillator
# 2's pitch
WHEEL_DESTINATIONS = {"LFO1": 0, "LFO2": 32, "Cutoff": 64, "Osc2": 96}

part_widgets = [
    row("osc", {
        # PITCH/FINE default 64 = center: double-tap is the way
        # back to unison. NOTE: osc2 BOOTS at -12 (the sine sub),
        # so its Pitch dial reads center until first touched: the
        # double-tap home wins over boot-state display.
        "Oscillator 1": [
            switch(20, "Wave", OSC_WAVES, 0),
            knob(14, "Pitch", 64, bipolar=True),
            knob(15, "Fine", 64, bipolar=True),
            knob(25, "Pulse Width", 0),   # unipolar: 0=square, 127=5%
        ],
        "Oscillator 2": [
            switch(21, "Wave", OSC_WAVES, 96),
            knob(22, "Pitch", 64, bipolar=True),
            knob(23, "Fine", 64, bipolar=True),
            knob(85, "Pulse Width", 0),   # unipolar
        ],
        "Mix and Unison": [
            knob(24, "Osc Balance", 64, bipolar=True),
            switch(26, "Voice Mode",
                   {"2 plain": 0, "7+1": 64, "4+4": 127}, 64),
            knob(27, "Unison Spread", 24),
            knob(28, "Stereo Spread", 127),   # continuous:
                                              # 0 centered, 127 hard pan
        ],
    }),
    section("Filter", [
        knob(74, "Cutoff", 64),
        knob(106, "Cutoff Fine", 0),
        knob(71, "Resonance", 12),           # boot reso r=0x200 ≈ cc 12 (532)
        switch(29, "Type", {"LP": 0, "BP": 64, "HP": 127}, 0),
        switch(30, "Slope", {"12 dB": 0, "24 dB": 127}, 127),
        knob(31, "Key Track", 64, bipolar=True),   # center = 100%
    ]),
    row("env", {
        "Amp Envelope  -  knob up = longer": [
            knob(73, "Attack", 51),
            knob(75, "Decay", 111),
            knob(79, "Sustain", 120),
            knob(72, "Release", 107),
        ],
        "Filter (MOD) Envelope": [
            knob(102, "Attack", 51),
            knob(103, "Decay", 111),
            knob(104, "Sustain", 120),
            knob(105, "Release", 107),
            knob(107, "Env>Cutoff", 87, bipolar=True),  # 64 = off; square-law
                                                        #: 87 ~ boot +2 oct
            knob(108, "Env>Pitch", 64, bipolar=True),    # 64 = off; the same
                                                        # square law over ±48 st
        ],
        "Effects Sends": [
            knob(91, "Send 1", 0),   # 0 = off (-inf); 0 dB at 127
            knob(93, "Send 2", 0),   # the same law
        ],
    }),
    section("LFOs", [
        knob(76, "LFO1 Rate", 64),
        knob(77, "LFO1 Coarse", 0),          # pitch: whole semitones of span, 4 steps each
        knob(115, "LFO1 Fine", 24),          # + fine/128 semitone; startup
                                             # depth 16 = span 0.1875 = 0 + 24
        switch(113, "LFO1 Shape", WAVES, 64),
        switch(114, "LFO1 Dest", LFO_DESTINATIONS, 64),
        knob(78, "LFO1 Delay", 0),           # square law, 0 = none, 127 = 10 s
        knob(109, "LFO2 Rate", 85),          # 3 Hz
        knob(110, "LFO2 Coarse", 0),
        knob(116, "LFO2 Fine", 0),
        switch(111, "LFO2 Shape", WAVES, 64),
        switch(112, "LFO2 Dest", LFO_DESTINATIONS, 0),
        knob(89, "LFO2 Delay", 0),
    ]),
    section("Global", [
        # knobs, because vertical sliders are nearly unusable here.
        # No mod-wheel control: the physical keyboard has it. What it
        # moves and how far are the preset's, and those are here.
        knob(119, "Gain", 100),              # the preset's own level
        knob(7, "Volume", 103),              # boot volume 0xCF ≈ cc 103 (206)
        knob(10, "Pan", 64, bipolar=True),
        switch(3, "Wheel Dest", WHEEL_DESTINATIONS, 0),
        knob(9, "Wheel Amount", 22),         # square law to the destination's
                                             # top: 22 is half a semitone of
                                             # an LFO's depth on the pitch
        knob(86, "Vel>Vol", 64),        # amp-env AMOUNT (OB-8 "Vol")
        knob(87, "Vel>Filt", 64),       # MOD-env AMOUNT (OB-8 "Filt")
                                        # 0 = velocity OFF, full preset amount
        sysex_button("SYNC", "f0 7d 4e 4f 10 f7"),   # the state request: the synth sends every part's preset
        button(123, "NOTES OFF", 0),
        button(120, "SOUND OFF", 0),
    ] + program_select()),
    # No virtual keyboard: the physical keyboard covers notes,
    # velocity and both wheels. This panel exists precisely for the
    # MIDI a keyboard CANNOT send.
]


def fx_switch(send):
    # A toggle group like the LFO destination switches: one of OFF, DELAY,
    # REVERB, CHORUS lit, sending SysEx op 0x20 on change.
    # O.S.C. hands a switch's onValue its label ("REVERB"), not the
    # mapped number; map either form to the effect number.
    script = (
        "var names = {OFF: 0, DELAY: 1, REVERB: 2, CHORUS: 3}\n"
        "var e = names[value] !== undefined ? names[value] "
        ": (Math.round(Number(value)) & 127)\n"
        "var h = function (n) { var x = n.toString(16); "
        "return x.length < 2 ? '0' + x : x; }\n"
        f"send('{TARGET}', '/sysex', 'f0 7d 4e 4f 20 ' + h({send}) + ' ' "
        "+ h(e) + ' f7')\n"
    )
    w = {
        "type": "switch",
        "id": f"fx{send}_effect",
        "label": False,
        "values": {"OFF": 0, "DELAY": 1, "REVERB": 2, "CHORUS": 3},
        "default": 2 if send == 1 else 1,
        "horizontal": True,
        "css": "flex-direction: row !important;",
        "bypass": True,
        "onValue": script,
        "expand": True,
    }
    return captioned(w, f"send {send} effect")


def fx_param(send, tag, param, caption, default, lo=0, hi=127):
    script = (
        "var v = Math.round(value) & 127\n"
        "var h = function (n) { var x = n.toString(16); "
        "return x.length < 2 ? '0' + x : x; }\n"
        f"send('{TARGET}', '/sysex', 'f0 7d 4e 4f 21 ' + h({send}) + ' ' "
        f"+ h({param}) + ' ' + h(v) + ' f7')\n"
    )
    w = {
        "type": "knob",
        "id": f"fx{send}_{tag}_p{param}",
        "label": False,
        "range": {"min": lo, "max": hi},
        "decimals": 0,
        "default": default,
        "doubleTap": True,
        "bypass": True,
        "onValue": script,
        "expand": True,
    }
    return captioned(w, caption)


# The widgets of an effect's parameters are fx<send>_<tag>_p<parameter>:
# an effect's number to its tag and how many parameters it has on the tab.
EFFECT_WIDGETS = {1: ("dl", 5), 2: ("rv", 3), 3: ("ch", 1)}


def from_synth():
    """What the synth says of the effects and the test tone, shown.

    They belong to no part, so they come as the SysEx frames that set them
    (docs/midi_schema.md, ops 0x20, 0x21 and 0x30), in a state response and
    whenever another surface or the console changes one. O.S.C. hands every
    frame it receives to this widget as a string of hexadecimal bytes
    (run.sh asks for that with `sysex`), and the script moves the widgets
    without running their own scripts, which would send the change back.
    A parameter's frame names no effect: it is the one its send was last
    said to run.
    """
    script = (
        "var bytes = String(value).split(' ').map(function (x) { return parseInt(x, 16) })\n"
        "if (bytes[1] !== 0x7d || bytes[2] !== 0x4e || bytes[3] !== 0x4f) return\n"
        "var quiet = {script: false, send: false}\n"
        f"var widgets = {json.dumps(EFFECT_WIDGETS)}\n"
        "locals.effect = locals.effect || {}\n"
        "if (bytes[4] === 0x20) {\n"
        "  locals.effect[bytes[5]] = bytes[6]\n"
        "  set('fx' + bytes[5] + '_effect', bytes[6], quiet)\n"
        "} else if (bytes[4] === 0x21) {\n"
        "  var shown = widgets[locals.effect[bytes[5]]]\n"
        "  if (shown && bytes[6] < shown[1]) "
        "set('fx' + bytes[5] + '_' + shown[0] + '_p' + bytes[6], bytes[7], quiet)\n"
        "} else if (bytes[4] === 0x30) {\n"
        "  set('test_tone', bytes[5], quiet)\n"
        "}\n"
    )
    return {
        "type": "script",
        "id": "from_synth",
        "address": "/sysex",
        "preArgs": [],
        "target": TARGET,
        "bypass": True,
        "onValue": script,
    }


def fx_tab():
    widgets = [from_synth(), section("test", [test_tone_switch()])]
    for s in (1, 2):
        widgets.append(section(f"send {s} effect", [fx_switch(s)]))
        rev = section(f"send {s} reverb", [
            fx_param(s, "rv", 0, f"Decay, 0.3-2 s (@{{fx{s}_rv_p0}})", 90),
            fx_param(s, "rv", 2, f"Low cut, 20 Hz-2 kHz (@{{fx{s}_rv_p2}})", 79),
            fx_param(s, "rv", 1, f"High cut, 0.5-20 kHz (@{{fx{s}_rv_p1}})", 67),
        ])
        rev["visible"] = f"#{{@{{fx{s}_effect}} == 2}}"
        widgets.append(rev)
        dly = section(f"send {s} delay", [
            fx_param(s, "dl", 0, f"Time L, 0-9 (@{{fx{s}_dl_p0}})", 2, 0, 9),
            fx_param(s, "dl", 1, f"Time R, 0-9 (@{{fx{s}_dl_p1}})", 1, 0, 9),
            fx_param(s, "dl", 2, f"Feedback, 0-95 % (@{{fx{s}_dl_p2}})", 47),
            fx_param(s, "dl", 4, f"Low cut, 20 Hz-2 kHz (@{{fx{s}_dl_p4}})", 75),
            fx_param(s, "dl", 3, f"High cut, 0.5-20 kHz (@{{fx{s}_dl_p3}})", 79),
        ])
        dly["visible"] = f"#{{@{{fx{s}_effect}} == 1}}"
        widgets.append(dly)
        cho = section(f"send {s} chorus", [
            fx_param(s, "ch", 0, f"Rate, 0.05-2 Hz (@{{fx{s}_ch_p0}})", 36),
        ])
        cho["visible"] = f"#{{@{{fx{s}_effect}} == 3}}"
        widgets.append(cho)
    return {
        "type": "tab",
        "id": "tab_fx",
        "label": "FX",
        "layout": "vertical",
        "widgets": widgets,
    }


def session(root):
    return {"version": "1.31.1", "content": {"type": "root", "id": "root", **root}}

# A fragment file is a session whose root's first child is the fragment.
part = session({
    "widgets": [{
        "type": "panel",
        "id": "part",
        "layout": "vertical",
        "width": "100%",
        "height": "100%",
        "widgets": part_widgets,
    }],
})

def part_tab(channel):
    return {
        "type": "tab",
        "id": f"tab_{channel}",
        "label": str(channel),
        "layout": "vertical",
        "widgets": [{
            "type": "fragment",
            "id": f"part_{channel}",
            "file": PART_FILE,
            "scoped": True,
            "props": {"variables": {"channel": channel}},
            "expand": True,
        }],
    }

panel = session({
    "tabsPosition": "left",
    "tabs": [part_tab(channel) for channel in range(1, PART_COUNT + 1)]
            + [fx_tab()],
    # o-s-c's menu button is a 34rem square in the top left corner, on top
    # of the tab bar: the tabs start below it.
    "css": "> inner > .navigation { padding-top: 34rem; }",
})

def write(name, content):
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), name)
    with open(path, "w") as f:
        json.dump(content, f, indent=2)
    return path

def count(w):
    if "preArgs" in w:
        return 1
    return sum(count(x) for x in w.get("widgets", []))

write(PART_FILE, part)
out = write("noaidi-panel.json", panel)
print(f"wrote {out}: {PART_COUNT} parts of "
      f"{sum(count(s) for s in part_widgets)} controls")
