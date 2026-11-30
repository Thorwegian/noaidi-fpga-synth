# The CSP graph

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

The diagram a control program is written as, in `csp_graph.hpp` beside this
file, and the model it stands for. The diagram's author is the sound engine
(`../sound_engine.cpp`), which decides which diagram is constructed: a person
writes none by hand. How the CSP computes what the diagram means is the
compiler's, and [csp2_isa.md](../../../docs/csp2_isa.md) is the instruction set
it compiles to.

**The diagram may say what a value is and what happens when it leaves its range;
it may not say how the machine computes it, stores it or tests it.** That rule is
the reason for the rest of this file: it is why no node states a width, why none
states an order, a scale or an address, and why there is no sign bit to read and
no comparison fused to a multiplexer. Each of those is a machine's way of doing
something the diagram describes in terms of the value itself, and a machine
without them pays no price for a diagram that never asked.

The instrument's requirements are written down here, as they are meant.

## A program written as a graph

A diagram is a program written as a graph rather than as steps. Every value has
one definition, the leaves are the firmware's parameters, the roots are the
partials' parameters, and what stands between them is exact. A compiler sees an
expression DAG in single assignment form, whose backward walk is the listing it
generates machine code from; the instrument sees each partial's parameter as a
function of the last pass and of what the firmware provides.

## Locations

A diagram is made of **locations**, which hold a value, and **computations**,
which compute one and store nothing. A location is one of two things:

- a **parameter**, a value at the diagram's boundary. The firmware provides
  parameters to the diagram through their sources, and the diagram provides
  parameters to the partials through their sinks. An event the firmware reports
  is a parameter too: the gate is one, and so is the velocity a note was struck
  with.
- a **state**, which is z⁻¹: the pass writes it and the next pass reads it, so
  what it gives is last pass's value. Nothing else writes it, and its value is
  **live** into the next pass, which is what makes it a state. The firmware
  reaches the diagram through its parameters and nowhere else, so no part of the
  program's state is written behind the program's back.

## What a parameter states

**Every parameter states its bound, and a diagram that leaves one out is not a
diagram.** It is not a check the compiler makes, it is what a parameter is: the
value enters or leaves the graph here, and how much of it there is, is the one
thing the graph cannot work out for itself. So the type carries the bound rather
than offering it, and a parameter without one cannot be built.

A parameter of a real states three things:

- a **maximum magnitude**, how far from zero it can go;
- a **smallest step**, the finest increment it needs;
- **signed or unsigned**, since not every parameter is signed, and a value
  known to be unsigned is cheaper.

That is a real's bound. An integer's is one number, **how many values its set
holds**, because a step is a unit and an integer has no units: a bool holds 2,
thirty-two voices hold 32, three stages hold 3.

A real whose step is 1 or more is a defect. Either it is measured in too coarse
a unit, as hertz is when a tenth of a hertz must be set, or it is an enumeration,
which belongs in an integer's set where it costs `clog2` of its size.

A magnitude is inclusive, and all of them are. The vector `(0, 1)` has a
magnitude of 1, and 1 is a value a bound of 1 admits. A Q4.14 word, whose
largest value is 8 less one step, therefore has a magnitude of `8 - 2^-14` and
not 8.

The step is not the diagram's to work out. It comes from above, from the synth
engine and the rest of the firmware, which may do non-linear mappings and
therefore has to calculate it. The diagram is told.

A sink parameter is the hardware's: its magnitude and its step are the sink
word's format, which the platform describes (#679). The diagram states no
musical range of its own at a sink.

## The bound, and the bits it takes

A real's bound admits as many distinct values as there are steps from zero up
to its magnitude and back down, which is one more than the steps, and an
integer's bound admits exactly its count:

    a real:    bits = (signed ? 1 : 0) + clog2(floor(magnitude / step) + 1)
    an integer: bits = clog2(count)

- the gain, `8 - 2^-14` at a step of 2^-14: 131072 distinct values, 17 bits, and
  the sign makes 18, which is Q4.14;
- the envelope's level, 1.3 at 2^-28: 29 bits, unsigned;
- a gate, a set of 2: one bit;
- an index over 32 voices: five bits.

The bits are arithmetic on two numbers already in hand, and the count is done in
integers, so it is exact at every power of two. How a value is laid out in a
word is the compiler's, as a C compiler settles what an `int` is.

## The walk

A diagram is understood by walking it, and the walk goes both ways.

**Forward**, from a parameter and from a state's value, gathering what each
value **can be**: a parameter's bound is what the firmware states, and a state's
is closed on its own source. The forward walk gives the bound.

**Backward**, from a partial's sink, and this is the direction the program comes
from. Mirror the diagram, so that the partials sit on the left: the list of
partial parameters is then the program listing, and the wires that end in them
are the assignments. Each parameter's assignment is one expression, built from
the wires that feed it.

A part of the diagram that two parameters both need is computed once and the
listing contains it once, which is what the walk's memory gives. The walk gives the
listing its order, since a value is computed after everything it depends on.

A state is cut in two by the walk, as a register cuts a loop: its output exists
when the walk starts, so reading it is reading a register, and its input becomes
an assignment further down the list.

The walk also finds what a sink does not depend on, which is dead and gets no
row.

**The boundaries state their bounds.** A partial's parameter states what its
output format requires, the way a parameter's source states the precision of an
input: the interface says how precise a value is where it enters or leaves the
graph, and the graph works in between. A sink's bound is therefore a fact about
the instrument's interface, not something inherited from what feeds it.

That requirement travels inward with the walk, and where a value's derived bound
is finer than the requirement that can reach it, the finer bits may be dropped.
It is the implicit cast of a value assigned to a coarser output, and it is the one
place precision is safe to lose.

The drop is legal only across a **stateless** path. A strip that crosses a state
takes the state's own increment with it: a level stepping one code per pass at
2^-28 does not lose accuracy when its step becomes 2^-14, it loses the envelope.
So a state keeps the bits its arithmetic needs, and everything between a value
and its sink that holds nothing may be narrowed.

Where a bound arrives at a partial's parameter and does not fit the requirement,
the compiler reports it rather than cutting it down to size: the hardware at the
partials is the physical limit of the instrument.

**The walk establishes bounds, never values.** The model has no evaluator:
nothing in it computes a node's value at a pass. What it computes is a bound, a
width and an order.

## The computations

Everything between locations is a computation, and computations are exact: they
store nothing, they wrap nothing and they saturate nothing.

- **sum** of any number of operands,
- **product** of any number of operands,
- **absolute value**,
- **minimum**,
- **maximum**,
- **comparison**: two inputs of one data type, and one bit out, which of them is
  higher,
- **multiplexer**: one of its sources, chosen by an integer, which is
  the select input.

A computation has one data type, with one exception and one distinction:

- a **comparison** takes two values of one type, integer or real, and gives an
  integer of two values. It is the one computation whose result is not of its
  operands' type;
- a **multiplexer** takes its index as an integer and its values as what its
  sources are, and gives those unchanged: it routes a value rather than
  changing it;
- **sum**, **product**, **absolute value**, **minimum** and **maximum** are
  reals, since an integer is not arithmetic.

## How a bound is carried

- a **multiplexer** takes the largest magnitude and the smallest step of what it
  chooses between, and is unsigned only if every source is;
- a **multiplier** takes the magnitudes multiplied and the steps multiplied,
  which is what makes a product of two values at 2^-14 need 28 fraction bits,
  and why an envelope's level is a dword;
- a **sum** takes the magnitudes added and the finer step. A mixing bus of
  sixteen channels of magnitude 8 claiming 128 is correct: a console is built to
  take it;
- a **minimum or a maximum** takes the finer step and the larger magnitude,
  except that a minimum of two unsigned values keeps the smaller, since it can
  only be less than either of them;
- an **absolute value** is unsigned, and its magnitude is the operand's;
- a **comparator** gives one bit, a magnitude of 1 at a step of 1, unsigned.
- a **state** takes the bound of its source with the state's own output treated
  as unknown, and keeps it. That is what closes a loop instead of widening it.

An integer's bound is a count, and its own rules carry it: a multiplexer's values
are those of its sources together, so their counts add; a comparator's count is
2; a constant's is 1; a state's is its source's.

A count that comes from a union is an upper bound, since the model sees sizes and
not values. Three tables that hold stage numbers two at a time count as six where
the numbers themselves are three. The compiler, which can see the values, may
tighten the count; the model may not guess.

Signedness propagates with the bound: a sum or a product is signed if any
operand is; a multiplexer is unsigned only if all its sources are; minimum and
maximum are unsigned only when both are.

An unknown operand is dropped where dropping is sound: at a sum, a multiplexer, a
minimum or a maximum, the bound is what the known operands give. At a product it
is not, since a product without one of its factors has no bound at all.

## The recognised constants

0, 1 and -1 are forms the compiler recognises rather than products it computes:
an annihilation, an identity and a negation. A constant needs no bound for
them, and a product of a value and one of them is not a product at all:

- a product by 0 is zero even where the other factor has no bound, which is the
  one case where an unknown factor is no obstacle;
- a product by 1 is the other factor, bound and all;
- a product by -1 is the other factor with its sign flipped, at the same
  magnitude and step;
- a sum with 0 is the other operand.

A constant that is none of the three states its own bound.

## Data types

An **integer** is a finite set of values, known when the diagram is built: a
bool, an enumeration or an index. 32 voices, 16 channels, three stages of an
envelope. The set is the parameter's to state, where the firmware provides the
value, and otherwise it is counted from what the value selects and from what
selects it.

Integers are for state machines and counters, not for arithmetic. An integer is
compared, chosen between and stored. A state machine advances by a table: the
next stage is a multiplexer whose index is the stage and whose sources are what
follows each one.

A **real** is a number with a fractional part, as the instrument means it:
hertz, octaves, cents, a level, a phase. A phase is a real that wraps, and it
does not select: an integer selects.

## A state's bound, and the one assumption

The rule that closes a loop is an assumption about how diagrams are written: no
loop in the CSP runs away. The fanciest loop the instrument has is the ADSR,
which always converges on one of its targets; there is no filter of the kind
whose output wanders by itself. A loop whose state enters through a gain closes
into no bound, and that is a shape to avoid rather than to calculate.

## Worked: the envelope

The aim at 1.3, the sustain and the zero arrive as parameters, and the multiplexer
over them takes a magnitude of 1.3. The rates are other parameters. The
multiplier gives rate times distance, with the steps multiplied, and the sum
takes the multiplier's bound while the level's own output is unknown, so the
level's bound is rate times 1.3 and the loop closes on it. A sign bit spent, and
it terminates.

The stage is a state of three values whose bound comes from its own table, and
the gate that drives it is a firmware parameter of one bit.

## How it is written

The raw form comes first, and every diagram can be written in it.

- A type is a struct with one enumeration of its pins, its instances as members,
  and its connections as assignments: this pin holds that node's pin.
- A sink is wired to a source, and a source is a node and one of its pins. A
  node records nothing about where it sits: no parent, no children. A constant
  is a node with no operands.
- Every node is a C++ type derived from the base type, as the nodes of a DOM
  are. The diagram and its compiler ask a node what it is with RTTI, as Java
  code would with `instanceof`.
- A type's pins are one enumeration, sinks and sources together, ending in
  `count`.
- A module is wiring. Each of its pins is wired to a source: a sink pin the one
  connected to it from outside, a source pin the one inside that gives it.
- Nothing is hidden, and nothing needs a label. A label is optional, for what a
  person will want to find by name.

## Arrays

- The diagram has arrays of nodes, for the big sets: the channels, the voices, the
  partials. An array is one node with a size. A small set is individual nodes: a
  channel's LFO 1 and LFO 2.
- An array is wired as a whole, with one statement for each pin. A sink may be
  the same for every element, each wired to the same source. Or it may differ,
  each element wired to its own, and between two arrays that is a fat wire,
  element for element.
- A pin that takes a fat wire either takes it element for element, or selects:
  it is wired to one element, the one an integer picks.
- An array is the candidate for a vector loop, the chip's loop over elements.
  Whether it becomes one is the compiler's.

## The ideal evaluation

- The diagram is evaluated on the host, where double precision costs nothing
  because the chip never sees it, and it is exact everywhere except at locations.
- It reports each location's peak over a performance beside its bound. A peak
  outside the bound is a fault; a bound far wider than the peak is resolution
  given away.
- It is what settles a claim: the sums and products of the walk assert a bound
  without ever holding a value, and only running the diagram shows whether the
  bound is met.

## What the diagram refuses

- two pins joined that do not have the same data type,
- a value that depends on itself with no state in between,
- a fat wire onto an array of another size,
- a pin left without a source.

## What is not the diagram's

Formats, the width of a location, the pass rate, rows,
cycles, the order of the program, which instances run as a vector loop, and the
rearranging.

A phase's increment is the case that shows why none of it needs stating. How a
rate in hertz becomes a step, and how the step wraps, is known to the compiler
three ways: from the requirement at the engine's end, from the bound of the
location the step goes into, and from the platform it is described. So the diagram
adds a rate to a phase and says nothing more.

## The instrument's requirements

- an LFO's rate of 0.1 to 20 Hz, anywhere in the synth;
- a pitch resolution of 1.5 cents, which is 1024 pitches to the octave at 1.17
  cents each.
