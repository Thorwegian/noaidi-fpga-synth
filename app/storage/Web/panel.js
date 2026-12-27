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
// and Program Change.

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
// The library: the banks and their programs, by name.
const BANKS_REQUEST = 0x40;
const BANK = 0x41;
const PROGRAMS_REQUEST = 0x42;
const PROGRAMS = 0x43;
const BANKS_END = 0x44;
// The banks were edited, here or elsewhere.
const CHANGED = 0x50;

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

const text = new TextDecoder();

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
            } else if (op === EFFECT_SELECT) {
                const [unit, effect] = fields;
                show(`effect/${unit}`, effect);
            } else if (op === EFFECT_PARAMETER) {
                const [unit, parameter, value] = fields;
                const effect = values.get(`effect/${unit}`);
                show(`parameter/${unit}/${effect}/${parameter}`, value);
            } else if (op === TEST_TONE) {
                testTone.ariaPressed = fields[0] > 0;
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
}

// The synth's state and its library, asked for anew. A channel the answer
// names no program for holds none.
function sync() {
    programs.fill(undefined);
    banks.clear();
    strips.forEach((_, number) => silence(number));
    send(STATE_REQUEST);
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

turnTo(channel);
connect();
