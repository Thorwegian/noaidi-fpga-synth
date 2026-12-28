// panel.js — the synth's control panel: the CC map as controls, and the mixer
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2
//
// The panel is docs/midi_schema.md drawn as controls: each entry of the
// tables below is one control, so a new CC is a new line here. It speaks
// MIDI 1.0 with the synth over the synth's MIDI port at ws://<synth>/midi
// (app/main/websocket_midi.hpp): a binary frame holds whole messages, each
// with its status byte.
//
// The synth is the one that knows its state. The panel asks for all of it
// when the port opens (the SysEx state request) and shows what comes back;
// a control that is moved sends its message and shows the value it sent.
// The banks and their programs it asks for by name (the library's ops), and
// a channel's program is chosen and heard the standard way, by Bank Select
// and Program Change. The presets' manager edits the banks with the
// library's edit frames, the ones the console's `bank` command makes.

// ---- the CC map ------------------------------------------------------------

const CENTRE = 64;

const knob = (number, name, home) => ({kind: "knob", number, name, home});
const fader = (number, name, home) => ({kind: "fader", number, name, home});
const choice = (number, name, options) =>
        ({kind: "choice", number, name, options});
const select = (number, name, options) =>
        ({kind: "select", number, name, options});

// A switch's positions, by the value that selects each.
const WAVES = {
    saw: 0,
    pulse: 32,
    triangle: 64,
    sine: 96
};
const OSCILLATOR_WAVES = {
    ...WAVES,
    noise: 127
};
const LFO_DESTINATIONS = {
    "pulse width": 0,
    "osc 2 pitch": 32,
    "pitch": 64,
    "cutoff": 96,
    "amplitude": 127
};

// A part's controls, by the module of index.html that holds them.
const PART = {
    "oscillator-1": [
        choice(20, "wave", OSCILLATOR_WAVES),
        knob(14, "pitch", CENTRE),
        knob(15, "fine", CENTRE),
        knob(25, "pulse width"),
    ],
    "oscillator-2": [
        choice(21, "wave", OSCILLATOR_WAVES),
        knob(22, "pitch", CENTRE),
        knob(23, "fine", CENTRE),
        knob(85, "pulse width"),
    ],
    "mix": [
        knob(24, "balance", CENTRE),
        choice(26, "voice mode", {"2 plain": 0, "7 + 1": 64, "4 + 4": 127}),
        knob(27, "unison spread"),
        knob(28, "stereo spread"),
        // The preset's own level, 0 dB at 100: the sound's, where the
        // mixer's volume is the channel's.
        knob(119, "gain", 100),
    ],
    "filter": [
        knob(74, "cutoff"),
        knob(106, "fine"),
        knob(71, "resonance"),
        knob(31, "key track", CENTRE),
        choice(29, "type", {"low-pass": 0, "band-pass": 64, "high-pass": 127}),
        choice(30, "slope", {"12 dB": 0, "24 dB": 127}),
    ],
    "amp-envelope": [
        knob(73, "attack"), knob(75, "decay"), knob(79, "sustain"),
        knob(72, "release")
    ],
    "mod-envelope": [
        knob(102, "attack"),
        knob(103, "decay"),
        knob(104, "sustain"),
        knob(105, "release"),
        knob(107, "to cutoff", CENTRE),
        knob(108, "to pitch", CENTRE),
    ],
    "lfo-1": [
        choice(113, "shape", WAVES),
        knob(76, "rate"),
        knob(77, "depth"),
        knob(115, "fine"),
        knob(78, "delay"),
        choice(114, "destination", LFO_DESTINATIONS),
    ],
    "lfo-2": [
        choice(111, "shape", WAVES),
        knob(109, "rate"),
        knob(110, "depth"),
        knob(116, "fine"),
        knob(89, "delay"),
        choice(112, "destination", LFO_DESTINATIONS),
    ],
    "wheel": [
        choice(3, "destination", {
            "lfo 1 depth": 0,
            "lfo 2 depth": 32,
            "cutoff": 64,
            "osc 2 pitch": 96
        }),
        knob(9, "amount"),
    ],
    "velocity": [knob(86, "to volume"), knob(87, "to filter")],
};

// A channel's strip on the mixer. Unity is 100 on the volume.
const STRIP = [
    knob(91, "send 1"), knob(93, "send 2"), knob(10, "pan", CENTRE),
    fader(7, "volume", 100)
];

// The effects a send can run, in the order of their numbers, with their
// parameters (SysEx ops 0x20 and 0x21). A delay's time is a note division
// at the tempo (effects_core.hpp).
const DIVISIONS = [
    "1/16",
    "1/8",
    "1/4",
    "1/2",
    "1/8 dotted",
    "1/4 dotted",
    "1/2 dotted",
    "1/8 triplet",
    "1/4 triplet",
    "1/16 dotted",
];
const EFFECTS = {
    off: [],
    delay: [
        select(0, "time left", DIVISIONS),
        select(1, "time right", DIVISIONS),
        knob(2, "feedback"),
        knob(4, "low cut"),
        knob(3, "high cut"),
    ],
    reverb: [knob(0, "decay"), knob(2, "low cut"), knob(1, "high cut")],
    chorus: [knob(0, "rate")],
};

const CHANNELS = 16;
const SENDS = 2;

// The channel mode messages that end every note of a channel.
const ALL_SOUND_OFF = 120;
const ALL_NOTES_OFF = 123;

// ---- the wire --------------------------------------------------------------

// A SysEx frame's start and the synth's signature (docs/midi_schema.md).
const SYSEX = [0xF0, 0x7D, 0x4E, 0x4F];
const STATE_REQUEST = [...SYSEX, 0x10, 0xF7];
const EFFECT_SELECT = 0x20;
const EFFECT_PARAMETER = 0x21;
const TEST_TONE = 0x30;
// The USB sound card's playback buffer: the samples it holds, two septets;
// from the synth with the smallest and the largest size, the step, and the
// output latency in microseconds, two septets.
const PLAYBACK_BUFFER = 0x31;
// The library: the banks and their programs, by name.
const BANKS_REQUEST = 0x40;
const BANK = 0x41;
const PROGRAMS_REQUEST = 0x42;
const PROGRAMS = 0x43;
const BANKS_END = 0x44;
// The library's edits (docs/midi_schema.md, "Editing"), and their outcome.
const SAVE = 0x45;
const CLEAR = 0x46;
const RENAME = 0x47;
const MOVE = 0x48;
const COPY = 0x49;
const NEW_BANK = 0x4A;
const CLEAR_BANK = 0x4B;
const RENAME_BANK = 0x4C;
const MOVE_BANK = 0x4D;
const OUTCOME = 0x4F;
// Where a move or a copy lands: on what is at the row, or before it.
const REPLACE = 0;
const INSERT = 1;
// The banks were edited, here or elsewhere.
const CHANGED = 0x50;
// The meters, asked for (1) or no longer (0), and the one there is: the
// gain the master limiter applies, three septets.
const METERS = 0x60;
const LIMITER = 0x61;

// A 14-bit number as two septets, the higher first, and read back.
const septets = (number) => [number >> 7, number & 0x7F];
const number14 = (bytes, at) => bytes[at] << 7 | bytes[at + 1];

// A name's bytes, which the synth packs seven into eight: a byte of their
// top bits, the first byte's highest, then the seven without them.
function unpack(packed) {
    const bytes = [];
    for (let at = 0; at < packed.length; at += 8) {
        packed.subarray(at + 1, at + 8)
                .forEach((byte, place) => bytes.push(
                                 byte | (packed[at] >> (6 - place) & 1) << 7));
    }
    return Uint8Array.from(bytes);
}

// The other way, for a name the panel sends.
function pack(bytes) {
    const packed = [];
    for (let at = 0; at < bytes.length; at += 7) {
        const group = bytes.subarray(at, at + 7);
        packed.push(group.reduce(
                            (tops, byte, place) =>
                                    tops | byte >> 7 << (6 - place),
                            0),
                    ...group.map((byte) => byte & 0x7F));
    }
    return packed;
}

const text = new TextDecoder();
const letters = new TextEncoder();

// An address names one value of the synth's:
//   cc/<channel>/<controller>                 a controller of a part
//   effect/<send>                             the effect a send runs
//   parameter/<send>/<effect>/<parameter>     a parameter of that effect
// Channels count from 0 here, as on the wire; sends from 1, as in the SysEx.
function encode(address, value) {
    const [kind, ...fields] = address.split("/");
    const [first, second, third] = fields.map(Number);
    switch (kind) {
    case "cc":
        return [0xB0 | first, second, value];
    case "effect":
        return [...SYSEX, EFFECT_SELECT, first, value, 0xF7];
    case "parameter":
        return [...SYSEX, EFFECT_PARAMETER, first, third, value, 0xF7];
    }
}

// The whole messages of a frame. The synth sends channel messages and SysEx.
function* messages(frame) {
    for (let start = 0; start < frame.length;) {
        const status = frame[start];
        const end = status === 0xF0
                            ? frame.indexOf(0xF7, start) + 1
                            : start + ((status & 0xE0) === 0xC0 ? 2 : 3);
        if (end <= start) {
            return;
        }
        yield frame.subarray(start, end);
        start = end;
    }
}

let socket;

function send(bytes) {
    if (socket.readyState === WebSocket.OPEN) {
        socket.send(Uint8Array.from(bytes));
    }
}

// What a moved control sends is the latest value of each address, in at
// most fifty frames a second: a change leaves at once when the port is
// rested, and the changes of the next 20 ms leave together after it. The
// synth applies edits no faster than that, so a swept knob never queues.
const FRAME_PERIOD_MS = 20;
const waiting = new Map();
let resting = false;

function transmit(address, bytes) {
    waiting.set(address, bytes);
    if (!resting) {
        flush();
    }
}

function flush() {
    resting = waiting.size > 0;
    if (resting) {
        send([...waiting.values()].flat());
        waiting.clear();
        setTimeout(flush, FRAME_PERIOD_MS);
    }
}

// An edit of the library is answered with its outcome: the fault's number,
// 0 when the edit was done, and the fault in words. The synth does one
// edit at a time, and so does the panel. An outcome that does not come is
// a fault too.
const OUTCOME_WAIT_MS = 5000;
let awaited; // the edit that waits: its op, and what takes its outcome

function edit(op, fields, name) {
    return new Promise((resolve) => {
        const timer = setTimeout(
                () => outcome(op, -1, "The synth did not answer"),
                OUTCOME_WAIT_MS);
        awaited = {op, resolve, timer};
        const packed = name === undefined ? [] : pack(letters.encode(name));
        send([...SYSEX, op, ...fields, ...packed, 0xF7]);
    });
}

function outcome(op, fault, words) {
    if (awaited?.op === op) {
        clearTimeout(awaited.timer);
        awaited.resolve({fault, words});
        awaited = undefined;
    }
}

function hear(message) {
    const [status, first, second] = message;
    const channel = status & 0x0F;
    switch (status & 0xF0) {
    case 0x80:
        sound(channel, 0);
        break;
    case 0x90:
        sound(channel, second);
        break;
    case 0xB0:
        if (first === 0 || first === 32) {
            bankSelect[channel][first / 32] = second;
        } else if (first === ALL_NOTES_OFF || first === ALL_SOUND_OFF) {
            silence(channel);
        }
        show(`cc/${channel}/${first}`, second);
        break;
    case 0xC0:
        hold(channel, {bank: number14(bankSelect[channel], 0), program: first});
        break;
    case 0xF0:
        if (SYSEX.every((byte, at) => message[at] === byte)) {
            const [op, ...fields] = message.subarray(SYSEX.length);
            if (op >= BANK && op <= BANKS_END) {
                library(op, message.subarray(SYSEX.length + 1, -1));
            } else if (op === CHANGED) {
                askForBanks();
            } else if (op === OUTCOME) {
                outcome(fields[0], fields[1],
                        text.decode(unpack(
                                message.subarray(SYSEX.length + 3, -1))));
            } else if (op === EFFECT_SELECT) {
                const [unit, effect] = fields;
                show(`effect/${unit}`, effect);
            } else if (op === EFFECT_PARAMETER) {
                const [unit, parameter, value] = fields;
                const effect = values.get(`effect/${unit}`);
                show(`parameter/${unit}/${effect}/${parameter}`, value);
            } else if (op === TEST_TONE) {
                testTone.ariaPressed = fields[0] > 0;
            } else if (op === PLAYBACK_BUFFER) {
                showBuffer(number14(fields, 0), number14(fields, 2),
                           number14(fields, 4), fields[6],
                           number14(fields, 7));
            } else if (op === LIMITER) {
                showLimiter(fields[0] << 14 | fields[1] << 7 | fields[2]);
            }
        }
        break;
    }
}

const testTone = document.getElementById("test-tone");
const link = document.getElementById("link");
const surface = document.querySelector("main");

function connected(open) {
    link.textContent = open ? "" : "No connection to the synth";
    surface.inert = !open;
    if (!open) {
        restLimiter(); // what is not heard of is not shown as working
    }
}

// The synth's state and its library, asked for anew. A channel the answer
// names no program for holds none.
function sync() {
    programs.fill(undefined);
    banks.clear();
    strips.forEach((_, number) => silence(number));
    send(STATE_REQUEST);
    send([...SYSEX, METERS, 1, 0xF7]);
    askForBanks();
    showProgram();
}

// The port closes when the synth restarts or the cable is pulled: ask again
// every second, and ask for the state anew when it answers.
function connect() {
    socket = new WebSocket(`ws://${location.host}/midi`);
    socket.binaryType = "arraybuffer";
    socket.onopen = () => {
        connected(true);
        sync();
    };
    socket.onmessage = (event) => {
        if (event.data instanceof ArrayBuffer) {
            for (const message of messages(new Uint8Array(event.data))) {
                hear(message);
            }
        }
    };
    socket.onclose = () => {
        connected(false);
        setTimeout(connect, 1000);
    };
}

// ---- the controls ----------------------------------------------------------

// By address: the synth's value as far as the panel knows it, and the
// control that shows it.
const values = new Map();
const widgets = new Map();

function show(address, value) {
    values.set(address, value);
    widgets.get(address)?.write(value);
    redraw();
}

function bind(widget, address) {
    widgets.delete(widget.address);
    widget.address = address;
    widgets.set(address, widget);
    widget.write(values.get(address) ?? 0);
}

function clone(template) {
    const content = document.getElementById(template).content;
    return content.firstElementChild.cloneNode(true);
}

// The shapes printed beside a wave's name, on a 24 by 12 grid.
const GLYPHS = {
    saw: "M2 10 12 2V10L22 2V10",
    pulse: "M2 10V2H12V10H22V2",
    triangle: "M2 6 7 2 17 10 22 6",
    sine: "M2 6C5-2 9-2 12 6S19 14 22 6",
    noise: "M2 6 4 3 6 9 8 2 10 8 12 5 14 10 16 3 18 7 20 4 22 6",
};

// A knob travels its range in this many pixels of a vertical drag.
const KNOB_TRAVEL = 160;

// A control on a range input, which is what the keyboard and a screen
// reader operate: a fader as the browser draws it, a knob drawn around it.
function range(element, definition) {
    const input = element.querySelector("input");
    const output = element.querySelector("output");
    const widget = {
        input,
        // As a hand moves it: the input's own event carries the change on.
        move(value) {
            input.valueAsNumber = value;
            input.dispatchEvent(new Event("input", {bubbles: true}));
        },
        read: () => input.valueAsNumber,
        write(value) {
            input.valueAsNumber = value;
            output.value = value;
            element.style.setProperty("--value", value);
        },
    };
    if (definition.home !== undefined) {
        element.addEventListener("dblclick",
                                 () => widget.move(definition.home));
    }
    return widget;
}

let groups = 0; // of radio buttons, each under a name of its own

// Each kind of control reads and writes one value.
const KINDS = {
    knob(element, definition) {
        const widget = range(element, definition);
        // A knob whose home is its centre is drawn from the centre.
        element.classList.toggle("centred", definition.home === CENTRE);
        element.addEventListener("pointerdown", (down) => {
            const from = widget.read();
            element.setPointerCapture(down.pointerId);
            element.onpointermove = (move) => widget.move(Math.round(
                    from + (down.clientY - move.clientY) * 127 / KNOB_TRAVEL));
            element.onpointerup = element.onpointercancel =
                    () => { element.onpointermove = null; };
            down.preventDefault();
            widget.input.focus();
        });
        return widget;
    },

    fader: range,

    choice(element, definition) {
        const group = `choice-${++groups}`;
        const radios =
                Object.entries(definition.options).map(([name, value]) => {
                    const option = clone("option");
                    const radio = option.querySelector("input");
                    radio.name = group;
                    radio.value = value;
                    option.querySelector("span").textContent = name;
                    // A name with a capital of its own is printed as it is
                    // written: the B of dB.
                    option.classList.toggle("as-written",
                                            name !== name.toLowerCase());
                    if (name in GLYPHS) {
                        option.querySelector("path").setAttribute("d",
                                                                  GLYPHS[name]);
                    } else {
                        option.querySelector("svg").remove();
                    }
                    element.querySelector(".options").append(option);
                    return radio;
                });
        const distance = (radio, value) =>
                Math.abs(Number(radio.value) - value);
        return {
            read: () => Number(radios.find((radio) => radio.checked).value),
            // A value between two positions shows as the nearer one.
            write(value) {
                const nearer = (best, radio) =>
                        distance(radio, value) < distance(best, value) ? radio
                                                                       : best;
                radios.reduce(nearer).checked = true;
            },
        };
    },

    select(element, definition) {
        const menu = element.querySelector("select");
        menu.append(...definition.options.map((name, value) =>
                                                      new Option(name, value)));
        return {
            read: () => Number(menu.value),
            write(value) {
                menu.value = value;
            },
        };
    },
};

function build(definition) {
    const element = clone(definition.kind);
    element.querySelector(".name").textContent = definition.name;
    // The name is the control's alone: a label that wraps the input would
    // read the value out as part of it.
    (element.querySelector("input[type=range], select") ?? element).ariaLabel =
            definition.name;
    const widget = KINDS[definition.kind](element, definition);
    element.addEventListener("input", () => {
        const value = widget.read();
        widget.write(value);
        values.set(widget.address, value);
        transmit(widget.address, encode(widget.address, value));
        redraw();
    });
    return Object.assign(widget, {element, definition});
}

// ---- the part --------------------------------------------------------------

let channel = 0; // the part the part's page shows

const part = Object.entries(PART).flatMap(([module, definitions]) => {
    const built = definitions.map(build);
    for (const widget of built) {
        widget.element.title = `CC ${widget.definition.number}`;
    }
    const controls = document.getElementById(module);
    controls.append(...built.map((widget) => widget.element));
    // A module is as wide as its share of the row's controls.
    controls.closest(".module").style.flexGrow = definitions.length;
    return built;
});

function turnTo(page) {
    channel = page;
    for (const widget of part) {
        bind(widget, `cc/${channel}/${widget.definition.number}`);
    }
    showProgram();
    redraw();
}

const pages = document.getElementById("pages");
for (let number = 0; number < CHANNELS; ++number) {
    const page = clone("channel");
    page.querySelector("input").value = number;
    page.querySelector("input").checked = number === channel;
    page.querySelector("span").textContent = number + 1;
    pages.querySelector(".channels").append(page);
}
pages.addEventListener("change", () => {
    const page = new FormData(pages).get("page");
    if (page !== "mixer") {
        turnTo(Number(page));
    }
});

document.getElementById("sync").addEventListener("click", sync);
// The synth tells the other panels and not the one that sent it.
function end(mode) {
    send([0xB0 | channel, mode, 0]);
    silence(channel);
}
document.getElementById("notes-off")
        .addEventListener("click", () => end(ALL_NOTES_OFF));
document.getElementById("sound-off")
        .addEventListener("click", () => end(ALL_SOUND_OFF));

// The test tone is the whole synth's: the gateware's sine in place of both
// outputs. The button shows what the synth reports, in its state and when
// another surface switches the tone.
testTone.addEventListener("click", () => {
    const on = testTone.ariaPressed !== "true";
    testTone.ariaPressed = on;
    send([...SYSEX, TEST_TONE, Number(on), 0xF7]);
});

// ---- the program -----------------------------------------------------------

// The synth's banks by number, as it names them: a bank's name, how many
// presets it holds, and its rows' names by number. A row with no name is
// empty.
const banks = new Map();

// The banks the synth has named since they were last asked for: when it
// has named them all, a bank that is not among them is gone.
let named = new Set();

// The banks, asked for anew: when the port opens, and when the synth says
// they were edited. What is shown stays until the answer replaces it.
function askForBanks() {
    named = new Set();
    banks.forEach((bank) => bank.asked = false);
    send([...SYSEX, BANKS_REQUEST, 0xF7]);
}

// The program each channel holds, as {bank, program}: none when its preset
// came another way than by a Program Change.
const programs = new Array(CHANNELS);

// The Bank Select each channel last heard, which its next Program Change
// applies.
const bankSelect = Array.from({length: CHANNELS}, () => [0, 0]);

// A bank's number is its section's and its row in the section, the two
// halves of its Bank Select (docs/storage_format.md, "Banks"). The Tests
// section is the lab's: its scripts choose it by number, and the panel
// does not show it.
const sectionOf = (number) => number >> 7;
const TESTS_SECTION = 127;

// The banks that hold presets, in the order of their numbers. A bank
// without any has nothing in it to choose, so it is not offered.
const offered = () =>
        [...banks.keys()]
                .filter((number) => sectionOf(number) !== TESTS_SECTION &&
                                    banks.get(number).count)
                .sort((one, other) => one - other);

// The rows of a bank that hold a preset, in their order.
const rowsOf = (number) => (banks.get(number)?.presets ?? [])
                                   .flatMap((name, row) => name ? [row] : []);

// The bank the menus show: that of the channel's own program, and none when
// the channel holds no program of a bank they offer.
function shownBank() {
    const own = programs[channel]?.bank;
    return offered().includes(own) ? own : undefined;
}

const {
    bank: bankMenu,
    preset: presetMenu,
    previousBank,
    nextBank,
    previousPreset,
    nextPreset,
} = document.getElementById("program").elements;

function library(op, payload) {
    if (op === BANK) {
        const number = number14(payload, 0);
        const bank = banks.get(number) ?? {presets: []};
        bank.name = text.decode(unpack(payload.subarray(4)));
        bank.count = number14(payload, 2);
        if (bank.count === 0) {
            bank.presets = [];
        }
        banks.set(number, bank);
        named.add(number);
        // A bank's names are asked for when the bank is first heard of: the
        // arrows step by the rows that hold a preset.
        if (bank.count && !bank.asked &&
            sectionOf(number) !== TESTS_SECTION) {
            bank.asked = true;
            send([...SYSEX, PROGRAMS_REQUEST, ...septets(number), 0xF7]);
        }
    } else if (op === PROGRAMS) {
        const bank = banks.get(number14(payload, 0));
        const entries = unpack(payload.subarray(3));
        // A bank's rows come from its first on: what was known of it goes.
        if (bank && payload[2] === 0) {
            bank.presets = [];
        }
        // An entry is a byte of flags, then the name up to its zero byte.
        for (let number = payload[2], at = 0; bank && at < entries.length;
             ++number) {
            const end = entries.indexOf(0, at + 1);
            bank.presets[number] = text.decode(entries.subarray(at + 1, end));
            at = end + 1;
        }
    } else if (op === BANKS_END) {
        for (const number of [...banks.keys()]) {
            if (!named.has(number)) {
                banks.delete(number);
            }
        }
    }
    showProgram();
}

function hold(number, program) {
    programs[number] = program;
    if (number === channel) {
        showProgram();
    }
}

// A menu's rows, each a label and its value, drawn anew only when they
// change: an open menu is left alone. The row without a value is what the
// menu says when none of the others is chosen, and cannot be chosen.
function fill(menu, rows) {
    const drawn = JSON.stringify(rows);
    if (menu.dataset.rows !== drawn) {
        menu.dataset.rows = drawn;
        menu.replaceChildren(...rows.map(([label, value]) => {
            const row = new Option(label, value);
            row.hidden = row.disabled = value === "";
            return row;
        }));
    }
}

function showProgram() {
    const own = programs[channel];
    const shown = shownBank();
    const bank = banks.get(shown);
    const rows = rowsOf(shown);
    // A bank's number is printed as its Bank Select's two halves.
    fill(bankMenu, [
        ["No bank", ""],
        ...offered().map((number) => [
            `${septets(number).join("/")}  ${banks.get(number).name}`,
            number
        ]),
    ]);
    bankMenu.value = shown ?? "";
    fill(presetMenu, [
        ["No program", ""],
        ...rows.map((row) => [
            `${String(row).padStart(3, "\u2007")}  ${bank.presets[row]}`,
            row
        ]),
    ]);
    // A channel on an empty row has the init sound and no preset.
    presetMenu.value = rows.includes(own?.program) ? own.program : "";
    const none = offered().length === 0;
    bankMenu.disabled = previousBank.disabled = nextBank.disabled = none;
    presetMenu.disabled = !bank;
    previousPreset.disabled = nextPreset.disabled = none;
    drawManager();
}

// Bank Select, then the Program Change that applies it
// (docs/storage_format.md, "Banks"). The synth tells the other surfaces and
// not the one that sent it, so the panel takes its own word for it.
function choose(program) {
    bankSelect[channel] = septets(program.bank);
    send([
        0xB0 | channel,
        0,
        bankSelect[channel][0],
        0xB0 | channel,
        32,
        bankSelect[channel][1],
        0xC0 | channel,
        program.program,
    ]);
    hold(channel, program);
}

// The bank a step on or back from the one shown, round from the last to
// the first; from none, the first or the last.
function steppedBank(direction) {
    const numbers = offered();
    const at = numbers.indexOf(shownBank());
    return at < 0 ? numbers.at(direction > 0 ? 0 : -1)
                  : numbers.at((at + direction) % numbers.length);
}

// The program a step on or back from the channel's own: the next row of
// the bank that holds a preset, and past the bank's first or last preset
// the last preset of the bank before or the first of the bank after.
function steppedPreset(direction) {
    const shown = shownBank();
    if (shown !== undefined) {
        const own = programs[channel].program;
        const program =
                direction > 0 ? rowsOf(shown).find((row) => row > own)
                              : rowsOf(shown).findLast((row) => row < own);
        if (program !== undefined) {
            return {bank: shown, program};
        }
    }
    const bank = steppedBank(direction);
    return {bank, program: rowsOf(bank).at(direction > 0 ? 0 : -1) ?? 0};
}

// A bank is turned to, as with a synth's bank buttons: its first preset
// becomes the channel's.
const turnToBank = (number) =>
        choose({bank: number, program: rowsOf(number)[0] ?? 0});

bankMenu.addEventListener("change",
                          () => turnToBank(Number(bankMenu.value)));
presetMenu.addEventListener(
        "change",
        () => choose({bank: shownBank(), program: Number(presetMenu.value)}));
previousBank.addEventListener("click", () => turnToBank(steppedBank(-1)));
nextBank.addEventListener("click", () => turnToBank(steppedBank(1)));
previousPreset.addEventListener("click", () => choose(steppedPreset(-1)));
nextPreset.addEventListener("click", () => choose(steppedPreset(1)));

// ---- the presets' manager --------------------------------------------------

// A bank is a table of 128 rows by their Program Change numbers, and a
// section a table of 128 banks by the lower half of their Bank Select
// (docs/storage_format.md, "Banks"). The manager shows both as they are,
// the empty rows too, and edits them as a spreadsheet's rows are edited:
// with the toolbar, with the keys the legend lists, and by dragging.

// The sections the manager shows, by number (app/main/banks.hpp).
const SECTIONS = new Map([[0, "GM"], [1, "Factory"], [2, "User"]]);
const ROWS = 128;

// On an Apple computer the Command key does what Ctrl does elsewhere, and
// a drag copies with Option held where elsewhere it is Ctrl.
const APPLE = navigator.platform.startsWith("Mac") ||
              navigator.platform === "iPhone";
const COMMAND = APPLE ? "metaKey" : "ctrlKey";
const COPYING = APPLE ? "altKey" : "ctrlKey";

// A cell of the manager is a bank, {bank}, or a row of one,
// {bank, program}, as a channel's program is.
const isRow = (cell) => cell.program !== undefined;
const same = (one, other) =>
        one.bank === other.bank && one.program === other.program;
const wire = (cell) =>
        [...septets(cell.bank), ...(isRow(cell) ? [cell.program] : [])];

// A bank's own name, without its section's before it.
const ownName = (bank) => bank.name.slice(bank.name.indexOf("/") + 1);

// The name at a cell; none where the row is empty.
function nameAt(cell) {
    const bank = banks.get(cell.bank);
    return !bank ? "" : isRow(cell) ? bank.presets[cell.program] ?? ""
                                    : ownName(bank);
}

// A cell as a question names it, and a bank as a heading does.
const numbered = (number) =>
        `${septets(number).join("/")}  ${banks.get(number).name}`;
const called = (cell) =>
        isRow(cell) ? `${nameAt(cell)} in ${banks.get(cell.bank).name}`
                    : banks.get(cell.bank).name;

const manager = document.getElementById("presets");
const [bankTable, programTable] = manager.querySelectorAll(".table");
const sections = manager.querySelector(".sections");

function lines(table) {
    return Array.from({length: ROWS}, (_, number) => {
        const line = clone("line");
        line.ariaRowIndex = number + 1;
        line.querySelector(".number").textContent = number;
        table.append(line);
        return line;
    });
}
const bankLines = lines(bankTable);
const programLines = lines(programTable);

for (const [number, name] of SECTIONS) {
    const tab = clone("channel");
    tab.querySelector("input").name = "section";
    tab.querySelector("input").value = number;
    tab.querySelector("span").textContent = name;
    sections.append(tab);
}

// A section's banks and a bank's rows are each a sheet of their own, as a
// spreadsheet's are: a sheet keeps the cell the keys were last on in it, a
// section its bank and a bank its row, and where it was scrolled to.
const lastBank = new Map(); // by section
const lastRow = new Map();  // by bank

// What the manager shows: a section's banks and one bank's rows. The cell
// the keys and the toolbar act on is that bank, or the row of it.
const shown = {
    section: 2,
    bank: 2 << 7,
    rows: false,
    get program() {
        return lastRow.get(this.bank) ?? 0;
    },
    set program(row) {
        lastRow.set(this.bank, row);
    },
};

// For each table, the sheet it shows and where each of its sheets was
// scrolled to. A table hears of every scroll, the player's and the panel's.
const sheets = new Map([bankTable, programTable].map(
        (table) => [table, {scrolled: new Map()}]));
for (const [table, sheet] of sheets) {
    table.addEventListener("scroll", () => {
        if (manager.open) {
            sheet.scrolled.set(sheet.key, table.scrollTop);
        }
    });
}

// The table turns to a sheet: scrolled to where the sheet was left, and to
// the top the first time.
function turnSheet(table, key) {
    const sheet = sheets.get(table);
    if (sheet.key !== key) {
        sheet.key = key;
        table.scrollTop = sheet.scrolled.get(key) ?? 0;
    }
}
const at = () => shown.rows ? {bank: shown.bank, program: shown.program}
                            : {bank: shown.bank};

const lineOf = (cell) => isRow(cell) ? programLines[cell.program]
                                     : bankLines[cell.bank & 0x7F];

// The cell a line of the tables stands for; none for anything else.
function cellOf(element) {
    const line = element?.closest(".line");
    if (!line) {
        return undefined;
    }
    const row = line.ariaRowIndex - 1;
    if (line.parentElement === bankTable) {
        return {bank: shown.section << 7 | row};
    }
    return banks.has(shown.bank) ? {bank: shown.bank, program: row}
                                 : undefined;
}

let clip;         // what was cut or copied: {cell, cut}
let busy = false; // an edit waits for its outcome
let refusal = ""; // why the last edit was refused, in the synth's words

function mark(line, cell, chosen) {
    const own = programs[channel];
    const title = line.querySelector(".title");
    if (!title.querySelector("input")) {
        title.textContent = nameAt(cell);
    }
    line.ariaSelected = chosen;
    title.tabIndex = chosen ? 0 : -1;
    line.classList.toggle("active", same(cell, at()));
    // The lamp of what the channel holds.
    line.classList.toggle("held",
                          own !== undefined &&
                                  (isRow(cell) ? same(cell, own)
                                               : cell.bank === own.bank));
    line.classList.toggle("cut", Boolean(clip?.cut) && same(cell, clip.cell));
}

function holding() {
    const own = programs[channel];
    const part = `Channel ${channel + 1}`;
    if (!own || !banks.has(own.bank)) {
        return `${part} holds no program`;
    }
    const where = `row ${own.program} of ${numbered(own.bank)}`;
    return nameAt(own) ? `${part} holds ${nameAt(own)}, ${where}`
                       : `${part} is on the empty ${where}`;
}

function drawManager() {
    if (!manager.open) {
        return;
    }
    // The bank whose rows show may be gone, by an edit made elsewhere.
    shown.rows &&= banks.has(shown.bank);
    sections.elements.section.value = shown.section;
    turnSheet(bankTable, shown.section);
    turnSheet(programTable, shown.bank);
    bankLines.forEach((line, row) => {
        const cell = {bank: shown.section << 7 | row};
        mark(line, cell, cell.bank === shown.bank);
        line.querySelector(".count").textContent =
                banks.get(cell.bank)?.count ?? "";
    });
    const open = banks.has(shown.bank);
    programLines.forEach(
            (line, program) => mark(line, {bank: shown.bank, program},
                                    program === shown.program));
    programTable.inert = !open;
    document.getElementById("bank-title").textContent =
            open ? numbered(shown.bank)
                 : `No bank at ${septets(shown.bank).join("/")}`;
    for (const button of manager.querySelectorAll(".toolbar button")) {
        button.disabled = busy || !ACTIONS[button.value].able(at());
    }
    const status = manager.querySelector(".status");
    status.textContent = refusal || holding();
    status.classList.toggle("refused", refusal !== "");
}

// The keys and the toolbar act on this cell from here on, and it takes the
// keyboard.
function turnToCell(cell) {
    shown.section = sectionOf(cell.bank);
    shown.bank = cell.bank;
    lastBank.set(shown.section, cell.bank);
    shown.rows = isRow(cell);
    if (isRow(cell)) {
        shown.program = cell.program;
    }
    drawManager();
    lineOf(cell).querySelector(".title").focus();
    lineOf(cell).scrollIntoView({block: "nearest"});
}

// A name typed into a cell, where it stands: Enter gives it, and Escape or
// a click elsewhere gives none.
function type(cell, suggestion) {
    const title = lineOf(cell).querySelector(".title");
    const input = document.createElement("input");
    input.value = suggestion;
    input.ariaLabel = "Name";
    input.autocomplete = "off";
    input.spellcheck = false;
    title.replaceChildren(input);
    input.focus();
    input.select();
    return new Promise((resolve) => {
        // Once: taking the input out of the page blurs it.
        let ended = false;
        const end = (name, keep) => {
            if (!ended) {
                ended = true;
                resolve(name);
                input.remove();
                drawManager();
                if (keep) {
                    title.focus();
                }
            }
        };
        input.addEventListener("keydown", (event) => {
            event.stopPropagation();
            if (event.key === "Enter") {
                end(input.value, true);
            } else if (event.key === "Escape") {
                event.preventDefault(); // which would close the manager
                end(undefined, true);
            }
        });
        input.addEventListener("blur", () => end(undefined, false));
    });
}

// A question, with the verb of its yes. Without a verb it is something
// said, with one button to close it.
const asking = document.getElementById("asking");

function ask(question, verb) {
    const [no, yes] = asking.querySelectorAll("button");
    asking.querySelector("p").textContent = question;
    no.hidden = verb === undefined;
    yes.textContent = verb ?? "Close";
    asking.returnValue = "";
    asking.showModal();
    return new Promise(
            (resolve) => asking.addEventListener(
                    "close", () => resolve(asking.returnValue === "yes"),
                    {once: true}));
}

// An edit of the manager's: sent, and whether the synth did it. What it
// refused it says in the status line.
async function perform(op, fields, name) {
    busy = true;
    refusal = "";
    drawManager();
    const {fault, words} = await edit(op, fields, name);
    busy = false;
    refusal = fault ? words : "";
    drawManager();
    return !fault;
}

// The name of the preset the channel holds; none when it holds none.
function heldName() {
    const own = programs[channel];
    return own ? nameAt(own) : "";
}

// The channel's sound goes to the row under the name typed there. A save
// replaces what is at its row, as on a hardware synth.
async function saveHere() {
    const cell = at();
    const name = await type(cell, nameAt(cell) || heldName());
    if (name && (!nameAt(cell) ||
                 await ask(`Replace ${called(cell)}?`, "Replace"))) {
        await perform(SAVE, [channel, ...wire(cell)], name);
    }
}

async function rename() {
    const cell = at();
    const name = await type(cell, nameAt(cell));
    if (name && name !== nameAt(cell)) {
        await perform(isRow(cell) ? RENAME : RENAME_BANK, wire(cell), name);
    }
}

// A bank is made at the bank row the keys are on when that is empty, and
// else at the section's first empty row.
async function newBank() {
    const empty = (row) => !banks.has(shown.section << 7 | row);
    const row = !shown.rows && empty(shown.bank & 0x7F)
                        ? shown.bank & 0x7F
                        : bankLines.findIndex((_, number) => empty(number));
    if (row >= 0) {
        const cell = {bank: shown.section << 7 | row};
        turnToCell(cell);
        const name = await type(cell, "");
        if (name) {
            await perform(NEW_BANK, wire(cell), name);
        }
    }
}

// F2 and a double click name the cell, an empty one too: an empty bank row
// becomes a bank, and an empty row of a bank takes the channel's sound.
const nameCell = () =>
        nameAt(at()) ? rename() : isRow(at()) ? saveHere() : newBank();

// A preset or a bank goes to another row: moved or copied, onto what is
// at the row or before it. Replacing asks first.
async function transfer(from, to, {copy, landing}) {
    if (landing === REPLACE &&
        (same(from, to) ||
         nameAt(to) && !await ask(`Replace ${called(to)} with ${
                               called(from)}?`,
                                  "Replace"))) {
        return;
    }
    const op = !isRow(from) ? MOVE_BANK : copy ? COPY : MOVE;
    if (await perform(op, [landing, ...wire(from), ...wire(to)])) {
        if (!copy) {
            clip = undefined;
        }
        turnToCell(to);
    }
}

function keep(cut) {
    clip = {cell: at(), cut};
    drawManager();
}

const paste = (landing) =>
        transfer(clip.cell, at(), {copy: !clip.cut, landing});

// What was cut or copied can go to the cell: a preset to a row, a bank to
// a bank row, while it is still where it was taken from.
const pasteable = (cell) =>
        clip !== undefined && isRow(clip.cell) === isRow(cell) &&
        nameAt(clip.cell) !== "";

async function clear() {
    const cell = at();
    const lost = isRow(cell) ? "Its file is deleted."
                             : `Its folder is deleted, with the ${
                                       banks.get(cell.bank)
                                               .count} presets in it.`;
    if (await ask(`Clear ${called(cell)}? ${lost}`, "Clear")) {
        await perform(isRow(cell) ? CLEAR : CLEAR_BANK, wire(cell));
    }
}

// The manager's edits: each a button of the toolbar, and most a key.
// `able` says whether it can be done at the cell the keys are on.
const ACTIONS = [
    {
        label: "Load",
        keys: ["Enter"],
        able: (cell) => isRow(cell) && nameAt(cell) !== "",
        run: () => choose(at()),
    },
    {label: "Save here", keys: ["s"], command: true, able: isRow, run: saveHere},
    {
        label: "Rename",
        keys: ["F2"],
        able: (cell) => nameAt(cell) !== "",
        run: rename,
    },
    {label: "New bank", able: () => true, run: newBank},
    {
        label: "Cut",
        keys: ["x"],
        command: true,
        able: (cell) => nameAt(cell) !== "",
        run: () => keep(true),
    },
    {
        label: "Copy",
        keys: ["c"],
        command: true,
        able: (cell) => isRow(cell) && nameAt(cell) !== "",
        run: () => keep(false),
    },
    {
        label: "Paste",
        keys: ["v"],
        command: true,
        able: pasteable,
        run: () => paste(REPLACE),
    },
    {
        label: "Insert",
        keys: ["v"],
        command: true,
        shift: true,
        able: pasteable,
        run: () => paste(INSERT),
    },
    {
        label: "Clear",
        keys: ["Delete", "Backspace"],
        able: (cell) => nameAt(cell) !== "",
        run: clear,
    },
];

// A key as the legend prints it, with the Apple keys' signs on an Apple
// computer.
function printed({keys: [key], command, shift}) {
    const held = [command && (APPLE ? "\u2318" : "Ctrl"), shift && "Shift"]
                         .filter(Boolean);
    const name = key.length === 1 ? key.toUpperCase() : key;
    return [...held, name].join(APPLE && !shift ? "" : "+");
}

ACTIONS.forEach((action, number) => {
    const button = document.createElement("button");
    button.type = "button";
    button.value = number;
    button.textContent = action.label;
    if (action.keys) {
        button.title = printed(action);
    }
    button.addEventListener("click", action.run);
    manager.querySelector(".toolbar").append(button);
});

// The legend: the keys of the edits, and what the pointer and the arrows
// do.
const LEGEND = [
    ...ACTIONS.filter((action) => action.keys)
            .map((action) => [printed(action), action.label]),
    ["Double click", "Rename, or name an empty row"],
    ["Drag", "Move"],
    [`${APPLE ? "Option" : "Ctrl"} + drag`, "Copy"],
    ["Shift + drag", "Insert"],
    ["\u2191 \u2193  Page Up  Page Down", "Row"],
    ["Home  End", "First row, last row"],
    ["\u2190 \u2192", "Banks, presets"],
    ["Escape", "Close"],
];
for (const [key, does] of LEGEND) {
    const entry = clone("shortcut");
    entry.querySelector("dt").textContent = key;
    entry.querySelector("dd").textContent = does;
    manager.querySelector(".legend dl").append(entry);
}

// The rows a table shows at once but one, which Page Up and Page Down step
// by.
const page = () => Math.max(
        1, Math.floor(bankTable.clientHeight / bankLines[0].offsetHeight) - 1);

function step(rows) {
    const from = shown.rows ? shown.program : shown.bank & 0x7F;
    const row = Math.min(ROWS - 1, Math.max(0, from + rows));
    turnToCell(shown.rows ? {bank: shown.bank, program: row}
                          : {bank: shown.section << 7 | row});
}

const STEPS = {
    ArrowUp: () => step(-1),
    ArrowDown: () => step(1),
    PageUp: () => step(-page()),
    PageDown: () => step(page()),
    Home: () => step(-ROWS),
    End: () => step(ROWS),
    ArrowLeft: () => turnToCell({bank: shown.bank}),
    ArrowRight() {
        if (banks.has(shown.bank)) {
            turnToCell({bank: shown.bank, program: shown.program});
        }
    },
    F2: nameCell,
};

// The keys. Those with Command or Ctrl act wherever the keyboard is in the
// manager; the plain ones in the tables alone, where a button's or a
// tab's own keys are not in the way. A name being typed keeps its keys.
manager.addEventListener("keydown", (event) => {
    if (drag) {
        if (event.key === "Escape") {
            event.preventDefault(); // which would close the manager
            drop(event);
        } else {
            heed(event);
        }
        return;
    }
    if (event.target.matches("input") || busy) {
        return;
    }
    const key = event.key.length === 1 ? event.key.toLowerCase() : event.key;
    const inTable = event.target.closest(".table") !== null;
    const action = ACTIONS.find(
            (action) => action.keys?.includes(key) &&
                        Boolean(action.command) === event[COMMAND] &&
                        Boolean(action.shift) === event.shiftKey);
    // F2 is among the steps: it names an empty cell too, which Rename's
    // button does not.
    if (inTable && key in STEPS && !event[COMMAND]) {
        event.preventDefault();
        STEPS[key]();
    } else if (action && (action.command || inTable)) {
        event.preventDefault();
        if (action.able(at())) {
            action.run();
        }
    }
});
manager.addEventListener("keyup", (event) => {
    if (drag) {
        heed(event);
    }
});

manager.addEventListener("dblclick", (event) => {
    if (cellOf(event.target) && !event.target.matches("input") && !busy) {
        nameCell();
    }
});

// The keyboard came to a cell by Tab: the keys act on it.
manager.addEventListener("focusin", (event) => {
    const cell = cellOf(event.target);
    if (cell && event.target.matches(".title") && !same(cell, at())) {
        turnToCell(cell);
    }
});

sections.addEventListener("change", () => {
    shown.section = Number(sections.elements.section.value);
    // The bank the section was left on; the first time its first bank, or
    // its first row when it has none.
    shown.bank = lastBank.get(shown.section) ??
                 Math.min(shown.section << 7 | ROWS - 1,
                          ...[...banks.keys()].filter(
                                  (number) =>
                                          sectionOf(number) === shown.section));
    shown.rows = false;
    drawManager();
});

// A drag of a row to another: a move, a copy with the copying key held,
// and an insert with Shift held, as in a spreadsheet. The pointer's own
// events carry it, which tell the keys held in every browser.
const DRAG_START = 4; // pixels the pointer travels before a press is a drag
let drag;             // {cell, x, y} from the press; a timer once it drags

// The keys held say what the drop will do.
function heed(event) {
    drag.copy = isRow(drag.cell) && event[COPYING];
    drag.landing = event.shiftKey ? INSERT : REPLACE;
    aim();
}

// The line under the pointer is where the drop goes, when it is of the
// dragged cell's kind.
function aim() {
    const over = cellOf(document.elementFromPoint(drag.x, drag.y));
    drag.target = over && isRow(over) === isRow(drag.cell) ? over : undefined;
    manager.querySelector("[data-drop]")?.removeAttribute("data-drop");
    if (drag.target) {
        lineOf(drag.target).dataset.drop =
                drag.landing === INSERT ? "insert" : "replace";
    }
    manager.dataset.drag = drag.copy ? "copy" : "move";
}

// Near a table's upper or lower edge the table scrolls under the pointer.
function scrollUnder() {
    const table = document.elementFromPoint(drag.x, drag.y)?.closest(".table");
    if (table) {
        const {top, bottom} = table.getBoundingClientRect();
        const line = bankLines[0].offsetHeight;
        table.scrollTop += drag.y < top + line     ? -line
                           : drag.y > bottom - line ? line
                                                    : 0;
        aim();
    }
}

// The drag ends: with the pointer's release over a line, in a transfer.
function drop(event) {
    const {cell, target, copy, landing, timer} = drag;
    clearInterval(timer);
    drag = undefined;
    manager.querySelector("[data-drop]")?.removeAttribute("data-drop");
    delete manager.dataset.drag;
    if (timer !== undefined && target && event.type === "pointerup") {
        transfer(cell, target, {copy, landing});
    }
}

manager.addEventListener("pointerdown", (down) => {
    const cell = cellOf(down.target);
    if (cell && down.button === 0 && !down.target.matches("input") && !busy) {
        turnToCell(cell);
        if (nameAt(cell)) {
            drag = {cell, x: down.clientX, y: down.clientY};
        }
    }
});
// The press on a line moves the keyboard to its cell and nowhere else.
manager.addEventListener("mousedown", (down) => {
    if (cellOf(down.target) && !down.target.matches("input")) {
        down.preventDefault();
    }
});
manager.addEventListener("pointermove", (move) => {
    if (!drag) {
        return;
    }
    if (drag.timer === undefined) {
        if (Math.hypot(move.clientX - drag.x, move.clientY - drag.y) <
            DRAG_START) {
            return;
        }
        manager.setPointerCapture(move.pointerId);
        drag.timer = setInterval(scrollUnder, 50);
    }
    drag.x = move.clientX;
    drag.y = move.clientY;
    heed(move);
});
manager.addEventListener("pointerup", (up) => drag && drop(up));
manager.addEventListener("pointercancel", (cancel) => drag && drop(cancel));

// The manager opens on what the channel holds, or where it was left.
function manage() {
    const own = programs[channel];
    manager.showModal();
    // A table that was out of sight is at its top: its sheets are turned
    // to anew.
    sheets.forEach((sheet) => delete sheet.key);
    turnToCell(own && banks.has(own.bank) && SECTIONS.has(sectionOf(own.bank))
                       ? own
                       : at());
}

document.getElementById("manage").addEventListener("click", manage);
manager.querySelector("[name=close]")
        .addEventListener("click", () => manager.close());

// Save, on the part's page: the channel's sound goes back to the preset it
// holds, after a question. A channel that holds none has nothing to
// replace, and its sound is saved in the manager, at a row chosen there.
const saveButton = document.getElementById("save");
const SAVED_SHOWN_MS = 1500;

async function saveOwn() {
    const own = programs[channel];
    if (!own || !nameAt(own)) {
        manage();
    } else if (await ask(`Replace ${called(own)}?`, "Replace")) {
        const {fault, words} =
                await edit(SAVE, [channel, ...wire(own)], nameAt(own));
        if (fault) {
            ask(words);
        } else {
            saveButton.textContent = "Saved";
            setTimeout(() => { saveButton.textContent = "Save"; },
                       SAVED_SHOWN_MS);
        }
    }
}

saveButton.addEventListener("click", saveOwn);
// The save key, where the browser would save the page.
document.addEventListener("keydown", (event) => {
    if (event.key.toLowerCase() === "s" && event[COMMAND] && !manager.open) {
        event.preventDefault();
        if (!asking.open && !surface.inert) {
            saveOwn();
        }
    }
});

// ---- the part's curves -----------------------------------------------------

const controller = (number) => values.get(`cc/${channel}/${number}`) ?? 0;

// An envelope as its knobs stand, on a 100 by 40 grid: a quarter of the
// width for each time at its longest and a quarter for the held note.
function envelope(attack, decay, sustain, release) {
    const peak = controller(attack) / 127 * 25;
    const settled = peak + controller(decay) / 127 * 25;
    const level = 38 - controller(sustain) / 127 * 36;
    const silent = 75 + controller(release) / 127 * 25;
    return `M0 38 L${peak} 2 L${settled} ${level} H75 L${silent} 38`;
}

// The filter's response by the laws of docs/midi_schema.md: the cutoff is a
// note (128 units a semitone, fine in 128ths), the resonance is
// Q = 2^(5.5 × value / 127) / √2, and 24 dB is two such sections in a row.
// The grid's width is notes 0 to 136, its height +30 to -54 dB.
function response() {
    const cutoff = controller(74) + controller(106) / 128;
    const q = 2 ** (5.5 * controller(71) / 127) / Math.SQRT2;
    const type = controller(29) * 3 >> 7; // low-pass, band-pass, high-pass
    const sections = controller(30) < CENTRE ? 1 : 2;
    let path = "";
    for (let x = 0; x <= 100; ++x) {
        const ratio = 2 ** ((x * 1.36 - cutoff) / 12);
        const gain = [1, ratio / q, ratio * ratio][type] /
                     Math.hypot(1 - ratio * ratio, ratio / q);
        const decibels = 20 * Math.log10(gain) * sections;
        const y = Math.min(40, Math.max(0, (30 - decibels) / 84 * 40));
        path += `${x ? "L" : "M"}${x} ${y.toFixed(1)}`;
    }
    return path;
}

const CURVES = {
    "filter-response": response,
    "amp-envelope-shape": () => envelope(73, 75, 79, 72),
    "mod-envelope-shape": () => envelope(102, 103, 104, 105),
};

// The curves are drawn once a frame, however many values changed in it.
let drawing = false;

function redraw() {
    if (!drawing) {
        drawing = true;
        requestAnimationFrame(() => {
            drawing = false;
            for (const [display, curve] of Object.entries(CURVES)) {
                document.querySelector(`#${display} path`)
                        .setAttribute("d", curve());
            }
        });
    }
}

// ---- the limiter's meter ---------------------------------------------------

// The master limiter's gain reduction. The synth sends the gain the
// limiter applies while the panel has asked for its meters: each reading
// that differs from the last, of sixty a second, linear, unity at this.
const LIMITER_UNITY = 0x40000;
// The meter's slot is this deep; panel.css's colour bands, to 6 dB and to
// 12 dB, are shares of it.
const LIMITER_SCALE_DB = 24;
// The deepest reduction stays on show this long after it was reached.
const LIMITER_HELD_MS = 1500;

const limiter = document.getElementById("limiter");
const limiterFigure = limiter.querySelector("output");
// In dB: the reduction as last heard, and the deepest of the last moments
// with the timer that lets go of it.
const limiting = {now: 0, deepest: 0, release: undefined};

function holdDeepest(decibels) {
    limiting.deepest = decibels;
    clearTimeout(limiting.release);
    if (decibels > 0) {
        // What it has come back to by then is held in its turn.
        limiting.release = setTimeout(() => {
            holdDeepest(limiting.now);
            drawLimiter();
        }, LIMITER_HELD_MS);
    }
}

function drawLimiter() {
    const share = (decibels) => Math.min(1, decibels / LIMITER_SCALE_DB);
    limiter.style.setProperty("--reduction", share(limiting.now));
    limiter.style.setProperty("--held", share(limiting.deepest));
    limiter.classList.toggle("working", limiting.deepest > 0);
    limiter.ariaValueNow = Math.min(LIMITER_SCALE_DB, limiting.now);
    limiter.ariaValueText = `${limiting.now.toFixed(1)} dB`;
    limiterFigure.value = limiting.deepest.toFixed(1);
}

function showLimiter(gain) {
    // No gain at all is drawn as the least there is, 108 dB down.
    limiting.now = 20 * Math.log10(LIMITER_UNITY / Math.max(gain, 1));
    if (limiting.now >= limiting.deepest) {
        holdDeepest(limiting.now);
    }
    drawLimiter();
}

function restLimiter() {
    limiting.now = 0;
    holdDeepest(0);
    drawLimiter();
}

// ---- the mixer -------------------------------------------------------------

const strips = Array.from({length: CHANNELS}, (_, number) => {
    const strip = clone("strip");
    strip.querySelector("h2").textContent = number + 1;
    strip.ariaLabel = `Channel ${number + 1}`;
    for (const definition of STRIP) {
        const widget = build(definition);
        bind(widget, `cc/${number}/${definition.number}`);
        strip.append(widget.element);
    }
    return strip;
});
document.getElementById("strips").append(...strips);

// A strip's meter shows that its channel is played: it stands at the
// velocity of the newest note while a key is down and falls when the last
// is up. The notes, which the synth passes on to its panels, not the sound.
const held = new Array(CHANNELS).fill(0);

function sound(number, velocity) {
    held[number] = Math.max(0, held[number] + (velocity ? 1 : -1));
    if (velocity) {
        strips[number].style.setProperty("--level", velocity / 127);
    }
    strips[number].classList.toggle("sounding", held[number] > 0);
}

// Every note of a channel has ended, or what is held is not known.
function silence(number) {
    held[number] = 0;
    strips[number].classList.remove("sounding");
}

for (let number = 1; number <= SENDS; ++number) {
    const unit = clone("unit");
    unit.querySelector("h2").textContent = `Send ${number}`;
    const names = Object.keys(EFFECTS);
    const effect = build(
            choice(null, "effect",
                   Object.fromEntries(names.map((name, at) => [name, at]))));
    bind(effect, `effect/${number}`);
    unit.append(effect.element);
    names.forEach((name, at) => {
        const parameters = document.createElement("div");
        parameters.className = "controls";
        parameters.dataset.effect = at;
        for (const definition of EFFECTS[name]) {
            const widget = build(definition);
            bind(widget, `parameter/${number}/${at}/${definition.number}`);
            parameters.append(widget.element);
        }
        unit.append(parameters);
    });
    document.getElementById("rack").append(unit);
}

// ---- the USB sound card ----------------------------------------------------

// A setting is a row: its name on the left, and on the right its value,
// with the unit the value is in.
function setting(name, ...value) {
    const row = clone("setting");
    row.querySelector(".name").textContent = name;
    row.querySelector(".value").append(...value);
    return row;
}

// The playback's buffer: how many samples the synth holds of what the
// computer plays through it (docs/midi_schema.md, op 0x31), worded and laid
// out as audio software does it: the size in a menu, in samples, and the
// latency it gives on a line of its own. Fewer samples are less delay;
// more ride out more of what a computer does late. The synth names the
// sizes there are and the output latency of the one it holds, in its
// state, when a surface or the console sets the size, and when it refuses
// one: the rows show what it reports.
const usbAudio = clone("unit");
usbAudio.id = "usb-audio";
usbAudio.querySelector("h2").textContent = "USB audio";
const bufferMenu = document.createElement("select");
const outputLatency = document.createElement("output");
outputLatency.className = "as-written";
const settings = document.createElement("div");
settings.className = "settings";
settings.append(setting("Buffer Size", bufferMenu, "Samples"),
                setting("Output Latency", outputLatency));
usbAudio.append(settings);
document.getElementById("rack").append(usbAudio);

function showBuffer(samples, lowest, highest, step, latencyMicroseconds) {
    const sizes = [];
    for (let size = lowest; step > 0 && size <= highest; size += step) {
        sizes.push(size);
    }
    const shown = Array.from(bufferMenu.options, (option) => Number(option.value));
    if (sizes.length !== shown.length
        || sizes.some((size, at) => size !== shown[at])) {
        bufferMenu.replaceChildren(
                ...sizes.map((size) => new Option(size, size)));
    }
    bufferMenu.value = samples;
    outputLatency.value = `${(latencyMicroseconds / 1000).toFixed(1)} ms`;
}

bufferMenu.addEventListener("change", () => {
    send([...SYSEX, PLAYBACK_BUFFER, ...septets(Number(bufferMenu.value)),
          0xF7]);
});

turnTo(channel);
connect();
