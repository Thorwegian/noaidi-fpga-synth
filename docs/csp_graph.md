# The CSP graph

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

The diagram a control program is written as, in
`app/main/csp/csp_graph.hpp`: components joined by what their pins hold.
This is the one place the instrument's requirements are written down, as
they are meant. The graph's author is the sound engine
(`app/main/sound_engine.cpp`), which decides what graph is constructed;
these are what it asks for, and a person writes no graph by hand. What the diagram means is fixed here; how the CSP computes it
is the compiler's, and [csp2_isa.md](csp2_isa.md) is the instruction set
it compiles to.

## What a pin carries

There are two data types, and what a value is *for* is a role the graph
reads from where the value sits.

- **An integer** wraps. It is used as a phase, a position in a cycle, one
  cycle being its whole range; as a select index, the number of an element;
  and as the result of a comparison, the integer of a two-value select.
- **A control value** is fixed point, and saturates at its limit. It is a
  number as the author means it: an octave, a cent, a level, a step.

A pin carries one of the three. Two pins may be joined only when they
carry the same one, so a phase can never be multiplied or added to a
control value, and a select can never be an operand.

## Operators are typed

An operator cares about the data type of its operands, and the same
operation on the two data types is two operations:

- a **sum of phases** is an integer addition, and it wraps because that is
  what integers do;
- a **sum of control values** is fixed point, and it saturates at its
  limit;
- a **product of phases** does not exist;
- a **select index** is an integer, so a mux's select is an integer operand
  and a comparison's result is an integer of two values;
- **any integer may select, a phase included.** Switching on a phase is an
  effect, not an error: the graph checks the data type and says nothing about
  what the integer means.
- A select outside a mux's range is the mux's question. Wrapping is one way a
  mux could answer an overflow; nothing feeds a phase into a mux yet.

So nothing has to say that a wrap is wanted: the operand's type says it,
and the author never chooses. The one operation that moves between the
types is a **cast**, which reads a phase and gives a control value.

## The phase

A phase is an integer used as a position in a cycle, and the integer
type is what wraps: most integer arithmetic in the world does, so
nothing has to be said to make it wrap.

- **Only ever added, never multiplied.** A phase is advanced by a step
  and read; there is no product of two phases and no reason for one.
- **A cycle is its whole range**, so a phase is always inside it and
  never saturates.
- It is not a control value, and a control value is not a phase. The one
  crossing is a component of its own, which reads a phase and gives a
  control value.
- Because a phase is an integer, its **resolution** is the only thing
  that decides how wide it has to be. A slow rate is a small increment,
  and an increment smaller than the phase's least significant bit is a
  phase that does not move.

## A rate is steps per pass

The CSP does not know what a hertz is. A rate inside the program is an
integer number of phase steps per pass, added to the phase each pass. A
knob's rate in hertz is the firmware's, and turning it into steps per
pass is the conversion that leads from a requirement to a format.

## What the sound engine states, at the two ends

Nothing inside the graph states a range. The sound engine states two
kinds of bound, at the two ends, and they are violated in opposite
directions.

- **A requirement**, at the firmware's end: the range a value **must be
  able to take**, with the smallest step it asks for, in the wish's own
  units. It is a floor on the design. A format that cannot
  hold it is refused, naming the requirement.
- **A limit**, at a partial's end: the range a value **must stay
  inside**, enforced by the hardware. It is a ceiling. A value past it
  saturates, which is a fault the ideal evaluation reports and the
  compiler avoids by giving the signal a scale with headroom.

The requirements the instrument has, as they are meant:

- **An LFO's rate**: 0.1 to 20 Hz, anywhere in the synth. At the pass
  rate this is 4.2 × 10⁻⁶ to 8.3 × 10⁻⁴ cycles a pass, so the phase's
  least significant bit has to be no larger than the smaller of the two,
  and 18 bits are exactly enough.
- **A pitch**: 1.5 cents, the smallest difference a person hears at the
  sizes this instrument works at. 1024 steps an octave is 1.17 cents,
  the nearest binary fit, and the fit is the compiler's to choose.

Every other range follows from the components. The graph tracks no role:
it checks the data type, and what a value is for is read from where it
sits.

## What the graph refuses

- two pins joined that do not carry the same kind,
- a value that depends on itself with no z⁻¹ between,
- a fat wire onto an array of another size,
- a pin left without a source,
- a feedback loop whose range never settles.

## What is not the graph's

Formats, the scale of a value, the accumulator's width, rows, cycles, the
order of the program, which instances run as a vector loop, and the
rearranging. Those are the compiler's, and they are settled from what the
the sound engine states here.
