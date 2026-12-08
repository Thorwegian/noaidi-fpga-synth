# The CSP graph

Copyright © 2026 Thor H. Linløkken <thj@thj.no>
License: CERN-OHL-S v2

The diagram a control program is written as, in `csp_graph.hpp` beside this
file, and the model it stands for. How the CSP computes what the diagram means
is the compiler's, and [csp2_isa.md](../../../docs/csp2_isa.md) is the
instruction set it compiles to.

**The diagram may say what a value is and what happens when it leaves its range;
it may not say how the machine computes it, stores it or tests it.** That rule is
the reason for the rest of this file: it is why no operation states a width, why none
states an order, a scale or an address, and why there is no sign bit to read.
Each of those is a machine's way of doing something the diagram describes in
terms of the value itself, and a machine without them pays no price for a
diagram that never asked.

## A program written as a graph

A diagram is a program written as a graph rather than as steps. Every value has
one definition, the leaves are the diagram's sources, the roots are its sinks,
and what stands between them is exact.

A compiler sees an expression DAG in single assignment form, whose backward walk
is the listing it generates machine code from; whoever runs it sees each sink as
a function of the last pass and of what comes from outside the diagram.

## Operations, pins and wires

A diagram is made of one kind of thing, the **operation**. An operation has a
wall, pins in the wall, and an inside.

- **The inside is a rule or a diagram.** A **computation** is an operation whose
  inside is a rule: a sum, a product, a comparison. Any other operation's inside
  is a diagram, which is operations joined by wires, and so it goes on inward
  until every inside is a rule. An envelope is an operation, a voice that holds
  two envelopes is another, and the diagram as a whole is the outermost one.
- **A pin sits in the wall, on one of the operation's two sides.** Seen from
  inside, the **source side** is where values come in and the **sink side** is
  where they go out. Values flow from left to right: sources flow into sinks,
  which is what makes the diagram a directed graph.
- **Source and sink are said from where one stands.** Standing inside an
  operation, its own source side gives values and its own sink side takes them.
  The operations it holds are seen from outside, so their source sides are sinks
  to feed and their sink sides are sources to read. A pin is one value in two
  books: the sink of the operation outside the wall is the source of the one
  inside.
- **A wire joins a source to a sink on one side of every wall**, and a pin does
  the same through a wall. Neither changes the value. The value and its bound
  live at the source, and a sink holds nothing but what feeds it.
- **A wire lies in one inside, and runs from a source to a sink as seen from
  there.** It starts at a source-side pin of the operation whose inside it lies
  in, or at a sink-side pin of an operation held there. It ends at a sink-side
  pin of the first, or at a source-side pin of one held there. A wire that
  starts at a sink or ends at a source is refused, and so is one that joins two
  insides where no pin passes it through the wall.

## Locations

Most of a diagram stores nothing. A **location** holds a value, and it is one of
two things:

- a **parameter**, a pin that states its bound. The pins of the outermost
  operation are parameters, since nothing in the diagram stands on the other
  side of that wall: its sources are what the diagram is given and its sinks are
  what it gives. An event reported from outside the diagram is a parameter too:
  a button's press is one, and so is a setpoint handed to a controller.
- a **state**, which is what a **delay** holds. A delay is z⁻¹, the one
  operation with a memory: the pass writes it and the next pass reads it, so
  what it gives is last pass's value. Nothing else writes it, and its value is
  **live** into the next pass, which is what makes it a state. Nothing outside
  the diagram reaches the program's state except through its parameters, so no
  part of the state is written behind the program's back.

A change in a parameter is detected inside the diagram, not reported to it: a
delay keeps the parameter's last value, and a comparator says which of the two
is higher. For a key that is the pass in which it goes down, and with the two
swapped, the pass in which it comes up.

## What a parameter states

**Every parameter states its bound, and a diagram that leaves one out is not a
diagram.** It is not a check the compiler makes, it is what a parameter is: the
value enters or leaves the diagram here, and how much of it there is, is the one
thing the diagram cannot work out for itself. A pin of the outermost operation
that states none is refused. So is a pin that states one anywhere else: inside
the diagram a bound is inferred, never stated.

A parameter of a real states three things:

- an **extent**, the size of the range it may take: a value is less than it from
  zero, never equal to it;
- a **smallest step**, the finest increment it needs;
- **signed or unsigned**, since not every parameter is signed, and a value
  known to be unsigned is cheaper.

That is a real's bound. A natural's is one number, **its max**, the highest value
its set holds, because every natural's step is one and none is signed: a switch's
max is 1 and a machine of three states has max 2.
A real's magnitude is the extent of its range and a natural's max is the top of
its set, so a real holds its extent divided by its step, twice that when it is
signed, and a natural holds one more than its max; the formula below is the one
place the difference is written.

A stated bound admits at least two values: a real's magnitude is at least two
steps, and a natural's max at least one. A bound that admits one value encodes
nothing and is refused: a value that cannot vary is a constant, and a constant is
not a parameter.

A real whose step is 1 or more is a defect. Either it is measured in too coarse
a unit, as hertz is when a tenth of a hertz must be set, or it is an enumeration,
which belongs in a natural's set where it costs `clog2` of its size.

A magnitude is the **extent** of the range, and the range is half open: a value
is less than its magnitude from zero, never equal to it. `(0, 1)` is the range of
a magnitude of 1, and 1 is not one of its values. So a signed 16-bit sample is a
magnitude of 1 at a step of 2^-15, Q4.14 is 8 at 2^-14, a phase is one turn at
its step, and no format is written a step less than the number it is named by.

## The bound, and the bits it takes

A bound admits as many values as its range holds: for a real, the extent divided
by the step, and twice that when it is signed, since the range runs below zero as
well; for a natural, its max plus one, since every natural's step is one and
none is signed. The bits are that count's logarithm:

    bits = (signed ? 1 : 0) + clog2(magnitude / step)   a real
    bits = clog2(max + 1)                              a natural

- a signed 16-bit sample, a magnitude of 1 at a step of 2^-15: 65536 values,
  sixteen bits, sign included;
- Q4.14, a magnitude of 8 at a step of 2^-14, signed: 262144 values, eighteen
  bits, which is a sign, three of extent and fourteen of fraction, and 1.0 in it
  is `2^14`, `0x4000`;
- a 12-bit ADC, nought to one at a step of 2^-12: 4096 values, twelve bits,
  unsigned;
- a duty cycle, nought to one at 2^-8: 256 values, eight bits, and the step is the
  designer's choice rather than a hardware fact;
- a machine of three states, max 2: two bits.

The bits are arithmetic on two numbers already in hand, and it is done in
integers, so it is exact at every power of two. How a value is laid out in a
word is the compiler's, as a C compiler settles what an `int` is.

## What is known about a value

Three facts are known about a value, and none of them implies another:

- **the value**, exactly, when it is a constant, or when the signs of what it
  reads settle it (below). Nothing else knows a value, and nothing in the diagram
  computes one;
- **the sign**, which is three-valued: the value cannot be negative, it cannot be
  positive, or it may be either. A parameter states it, a constant's is its
  value's, and an operation derives it from its operands' signs. It is not a bit,
  since "may be either" and "cannot be positive" are different claims and a
  single bit cannot carry both;
- **the magnitude and the step**, which are the format and nothing else. They are
  what the bits are counted from. A constant has no format of its own: both are
  the size of its value (*The constants*).

Each fact settles what it settles, and the others are silent.

The **sign** alone settles what it decides, and what it settles is **folded**:
the result is then one of its operands, or a number, and nothing is computed for
it.

- a comparison whose first operand cannot be positive and whose second cannot be
  negative is never true, and folds to 0. Zero against an unsigned value is the
  case: zero is never the higher. The other way round is not settled, since the
  two may both be zero;
- a maximum of a value that cannot be negative and one that cannot be positive
  is the first of them, and a minimum is the second. So a maximum of an unsigned
  value with zero is the value itself, and a minimum is zero;
- an absolute value of a value that cannot be negative is the value.

Zero is both: it cannot be negative and it cannot be positive. The sign settles
a difference as well, whose subtracted operand cannot be positive and so adds no
magnitude above zero (*Sum*).

The **value** alone settles the forms 0, 1 and -1, whose rules are in *The
constants*, and it folds two constants into one.

The **magnitude and the step** settle the width of the value and whether it fits
the sink it reaches.

## The walk

A diagram is understood by walking it, and the walk goes both ways.

**Forward**, from a parameter and from a state's value, gathering what each
value **can be**: a parameter's bound is the one the parameter states, and a
state's is closed on what is written into it. The forward walk gives the bound.

**Backward**, from a sink, and this is the direction the program comes
from. Mirror the diagram, so that the sinks sit on the left: the list of
sinks is then the program listing, and the wires that end in them
are the assignments. Each sink's assignment is one expression, built from the
wires that feed it.

A part of the diagram that two sinks both need is computed once and the listing
contains it once, which is what the walk's memory gives. The walk gives the
listing its order, since a value is computed after everything it depends on.

A delay is cut in two by the walk, as a register cuts a loop: what it gives
exists when the walk starts, so reading it is reading a register, and what it is
given becomes an assignment further down the list. The walk therefore does not
follow what a delay is given from where it reads the delay: it comes back to it
when everything the sinks read has been walked, so a sink may read the very
value that is written into the state.

**The walk knows whose inside it stands in.** It goes in through a wall at a pin
of the sink side and comes out at a pin of the source side of the same
operation, so the walls are found without any operation recording where it
sits. A wire that runs the wrong way, or through a wall where there is no pin,
is met as a pin that does not belong to the inside the walk stands in.

The walk also finds what a sink does not depend on, which is dead and gets no
row.

**The boundaries state their bounds.** A sink parameter states what the value it
receives requires, the way a source parameter states the precision of the value
it gives: the interface says how precise a value is where it enters or leaves the
diagram, and the diagram works in between. A sink's bound is therefore a fact about
the interface, not something inherited from what feeds it.

That requirement travels inward with the walk, and a value's step is coarsened to
the finest step of what reads it (*A value's step*). It is the implicit cast of a
value assigned to a coarser sink, and it is the one place precision is safe to
lose.

The coarsening is legal only across a **stateless** path. A strip that crosses a
state takes the state's own increment with it: an integrator accumulating one code
per cycle at 2^-28 does not lose accuracy when its term is narrowed to 2^-14, it stops
moving. So a state keeps the bits its arithmetic needs, and everything between a
value and its sink that holds nothing may be narrowed.

A pin that is fed answers for the location it is on: its bound is the location's,
and the value written into it is the bound of the pin that feeds it. So a
parameter and a register are asked the same question, and answered the same way.

Where a value arrives at a location and reaches further from zero than the
location's bound does, on either side, **the diagram is refused**: the value is
wider than the location, or it can be negative where the location is unsigned. A
parameter's bound is the limit of what the diagram
delivers and a state's is what its register holds, so neither is the walk's to
widen, and the walk does not cut the value down to size to hide it. The wire
shrinks at that spot, and where it shrinks is where the diagram has to say what
happens to the part that does not fit.

Such a bound is **enforced**: a bound that could follow what feeds it is inferred
from it, so a bound that does not fit is one the diagram states rather than
derives, and the excess is what the diagram still owes at that spot.

**A location says what it does with a value too wide for it, where it is
declared.** Its *overflow* is `refuse`, `saturate` or `wrap`, and `refuse` is
what every location starts as: the diagram is then refused, as above. `Saturate`
and `wrap` permit the magnitude to shrink where the value arrives, and tell the
compiler what to emit where the value crosses the bound: the edge, or the mask.
The bound itself does not move; what moves is the permission to arrive outside
it. A location has one pin that is fed, so its overflow is a fact about the
location and not about what is written into it: a phase goes round and a level
takes the edge, whatever feeds them.

**The walk establishes bounds, never values.** The model has no evaluator:
nothing in it computes a value at a pass. What it computes is a bound, a
width and an order.

## The program

What the backward walk ends in is the diagram written as a program, and an
operation gives its own as text. It is in the manner of Pascal and Ada, for a
person to read and for a compiler to be handed, and it is not meant to compile
as either. An assignment puts what receives first, as programmers read code.

- every labelled value is declared, with its bound as its type and what it is
  beside it: a source, a sink, a state, or inferred;
- there is one assignment for each sink parameter and one for each state the
  sinks read. A labelled computation is a value of its own, assigned once, and a
  value with no label is written where it is read;
- a state that is read gives last pass's value, so the states are assigned last,
  together;
- what a location does with a value too wide for it is written where the value
  is assigned, as `saturate` or `wrap`;
- a multiplexer of two pins is a choice by a condition, and of more a case. A
  stack is declared as an array, an assignment between stacks stands for every
  operation of them, and a value selected from a stack is indexed by the natural
  that says which operation;
- what the signs settle is written folded, and a product by -1 as a negation;
- an operation inside the diagram is not written as one. Its pins pass a value
  through its wall unchanged, so the program is flat.

Where the backward walk refuses the diagram there is no program: a pin left
without a source, a value that depends on itself with no state in between, or a
wire that runs the wrong way leaves no expression to write. The operation then
gives what refuses the diagram in the program's place, each refusal as a comment
line.

## The computations

Everything between locations is a computation, and computations are exact: they
store nothing, they wrap nothing and they saturate nothing. A computation takes
its **operands** on its source side and gives one **result** on its sink side.
Each computation has
its own section, and the section says all there is to know about it: what it
takes, what it gives, the bound that follows, and what makes it a violation.

### Sum

Any number of operands.

- **type**: a real, since a natural is not arithmetic;
- **bound**: the finer of the steps, and a magnitude counted on each side of
  zero. The operands that can be positive add up on one side, those that can be
  negative add up on the other, and the magnitude is the larger of the two
  sides. A mixing bus of sixteen channels of magnitude 8 claiming 128 is
  correct: a console is built to take it;
- **sign**: it can be negative if any operand can, and positive if any can;
- **zero**: a sum with zero is the other operand;
- **difference**: a sum with the negation of an unsigned value is a case of the
  same counting. The negation cannot be positive, so it adds nothing above
  zero, and where the other operand cannot be negative the magnitude is the
  larger of the two, not the sum. Where the other operand can be negative the
  two add below zero, because then nothing bounds the far side;
- **the state being closed**: a sum that writes a state leaves that state's own
  term out of it, since the term is the one value a change does not read
  (*A state's step*). Nothing else is left out.

### Product

Any number of operands.

- **type**: a real;
- **bound**: the magnitudes multiplied and the steps multiplied, which is what
  makes a product of two values at 2^-14 deliver 2^-28. It is the one
  computation that refines a step rather than inheriting one, and what the product
  is carried at is the step of what reads it, like every other value
  (*A value's step*);
- **sign**: the product of its operands' signs. One operand that may be either
  lets the product change sign, and two that cannot be positive give a product
  that cannot be negative;
- **settling**: an operand whose bound is not yet known leaves the product
  unknown, except that a product by zero is zero whatever the other factor is
  (*The constants*).

### Absolute value

One operand.

- **type**: a real;
- **bound**: unsigned, and its magnitude is the operand's;
- **folded**: of a value that cannot be negative, it is the value.

### Minimum and maximum

Two operands.

- **type**: a real;
- **bound**: the finer of the steps, and a reach on each side of zero. A maximum
  reaches as far above zero as the operand that reaches furthest, and below zero
  only as far as the one that reaches least, so it can be negative only when
  both operands can. A minimum is the mirror image, and can be positive only
  when both can. So a minimum of two unsigned values keeps the smaller
  magnitude, a maximum of them the larger, a maximum with zero cannot be
  negative and a minimum with zero cannot be positive;
- **folded**: where one operand cannot be negative and the other cannot be
  positive, a maximum is the first of them and a minimum the second, at that
  operand's bound;
- **settling**: an operand whose bound is not yet known leaves the result
  unknown.

### Comparator

Two operands, of one data type, natural or real.

- **gives**: a bit: 1 where the first operand is higher than the second, and 0
  where it is not, which is also where the two are equal. It is the one
  computation whose result is not of its operands' type;
- **bound**: a set of two, max 1 and unsigned;
- **folded**: where the first operand cannot be positive and the second cannot
  be negative, it is 0 (*What is known about a value*).

### Multiplexer

Its values arrive on a wide pin, and it gives one of them. It may select from a
stack as well, and then it gives that value from one operation of the stack. So
what it selects from is a table, the operations of a stack one way and the pins
of a wide pin the other (*Stacks and wide pins*), and it takes a natural for
each, its **indices**: one says which operation and the other says which pin.

- **gives**: the value its indices select, unchanged. It routes a value and
  changes nothing about it;
- **an index left out**: an index with nothing to select is left out. That is
  the pin's where there is one pin, and the operation's where the values are
  wired as any other pin's are, from one operation or one for one;
- **an index's set**: an index is one of what it selects among, so its max is
  one less than how many there are: the operations of the stack for one, the
  pins for the other. An index of any other set is a violation;
- **one set**: its values are all of one data type and their max is equal for all
  of them, which is to say they are members of one set. A mix of reals and
  naturals, or a disagreement in max, is a violation: a multiplexer that chooses
  between different kinds of thing is not choosing one of anything;
- **bound**: the largest magnitude and the smallest step of its values. It can
  be negative if any of them can, and positive if any can. The operations of a
  stack are alike, so which of them is selected changes no bound;
- **the state being closed**: where a state is closed, a multiplexer leaves that
  state's own value out, since a state that keeps its value adds nothing to what
  it can be (*A state's step*);
- **settling**: a value whose bound is not yet known leaves the result unknown.

## What a location's bound is

- a **state** takes the bound of what is written into its delay, with its own
  term left out, and keeps it. That is what closes a loop instead of widening
  it, and its step is the step of the smallest change, below;
- a **parameter** states its own, as the boundary section says.

A constant is not a location, since it holds nothing, and its bound is its value
(*The constants*).

## A state's step

A state's step is the step of the **smallest change** its delay receives. The
change is what arrives at the delay with the state's own term left out: the state
is what a change is added to, and it is the one value a change does not read. A step that
counted the state would be a fraction of itself, the loop's rate times its own
step, and no step but zero is a fraction of itself. Leaving it out is what makes
the step a fact about the change rather than about the answer.

So a change's step is the step of what it reads, never the step of the bound
written into the state. In the envelope the change is the rate times the
distance, and the distance is the target less the level: with the level left
out, the distance's step is the target's, 2^-10, and the change's step is
2^-20 × 2^-10, which is the level's step. The state's magnitude is still what
the loop closes on; only its step is the change's.

**The only value left out is the state's own**, and only from the sums it appears
in, negated or not, and from the multiplexers it is a value of. Every other
operand must have a bound: a computation whose
bound is not settled is not settled, and the walk does not approximate it by the
operands it happens to know.

A change may read another state, whose step is settled before the state that
reads it is. **A cycle of states has no first one**, since each waits on the
other's step before it can have its own, and the walk refuses it. A state nothing
reads is in no sink's expression, so the walk never reaches it and gives it no
bound.

## A value's step, and what reads it

A value is never carried with a step finer than the finest step of what reads
it. Its magnitude is untouched; only the step is coarsened. Rounding before a
reader is the same value the reader would have rounded to, so the bits between a
value's own step and its reader's are computed and thrown away: nothing is lost
that the reader could see.

A value's readers are the pins that hold it, and a reader's step is the step at
which it holds them:

- a **computation** reads its operands at the step of its own result, since the
  result is what the reader after it sees;
- a **comparison** reads at no step, and so do a **multiplexer's indices**: a
  bit and a natural are not carried at a step;
- a **delay** reads what it is given at its state's own step, which *A state's
  step* settles;
- a **sink parameter** reads at the step it states, which is its format.

A pin that states nothing is not a reader. It passes a value through a wall, so
what it feeds reads the value behind it.

The finest of them governs: a value read by a state at 2^-30 and by a sink at
2^-14 is carried at 2^-30, since the sink takes a finer value and the state would
lose the bits.

The rule is a **fixed point**. Coarsening a result coarsens what it reads — a
computation's operands take its result's step — so the walk carries each location's
step inward through the computations and repeats until no value moves. Steps only
coarsen, and a value's step is bounded above by the coarsest location it reaches, so
the walk settles.

**A location is not narrowed.** A state's step is the one *A state's step* gives it
and a parameter's is the one it states: they are what the diagram works between,
not what it works out, and narrowing either would misstate a value at the
boundary or stop a state moving.

## When a bound is not yet known

A bound is not dropped and no operand is left out of a computation, with one
exception: the term a state's own step is being computed from, which the closing
walk leaves out (*A state's step*). A bound that is not yet known leaves the
result's bound unknown for now, and the walk comes back to it: a change that
reads another state takes that state's bound first, and a state's own value is
the ordinary case, settled by closing the loop on what is written into it.

When the walk is done, **every operand and every result has a bound, or the
diagram is refused.** A computation cannot be left unanalysed and cannot be
approximated by the operands that happen to be known, since a sum with one operand
unknown is not the sum of the others.

A product by zero is the exception, and only because it settles whatever the other
factor is. That is the next section.

## The constants

A constant is a computation that takes no operands and gives the number it says.
It holds nothing, so it takes no data memory: what the compiler emits is the
number itself, in the instruction that uses it, and its width is nothing.

**Its bound is its value.** The magnitude and the step are both the size of it,
because a constant has no resolution of its own and a scale multiplies both: four
at 2^-20 is 4.0 at 2^-18 in a product, and leaves a sum's 2^-20 alone. A
natural constant is the exception, since its value is one member of a set: it
states that set, so a constant standing for one of a machine's states states 2.

0, 1 and -1 are forms the compiler folds rather than products it computes: an
annihilation, an identity and a negation. Their bounds say the same, so an
identity and a negation need nothing more; **the annihilation is the one place
where an unknown factor is no obstacle**:

- a product by 0 is zero even where another factor has no bound;
- a product by 1 is the other factor, at the same magnitude and step;
- a product by -1 is the other factor with its sign flipped, at the same
  magnitude and step;
- a sum with 0 is the other operand.

## Data types

A **natural** is a finite set of values, known when the diagram is built: a bool
or an enumeration, such as a machine's three states. A multiplexer of them must
take all its values from one set.

Naturals are for state machines and for indexing, not for arithmetic. A natural
is compared, chosen between and stored, and it says which: which operation of a
stack, which pin of a wide pin. A state machine's next state is a multiplexer's
value. Its index may be the state, with what follows each state as its values,
which is a table; or a truth, with the state itself as the value where nothing
moves it.

A **real** is a number with a fractional part: hertz, octaves, cents, a ratio. A real does not select: a natural selects.

## The one assumption

The rule that closes a loop is an assumption about how diagrams are written:
**no loop runs away.** A state that is fed a scaled version of itself converges
on a bound, and the walk closes it there. A state that enters through a product
with another value closes into nothing, and that is a shape to avoid rather than
one to calculate.

The assumption settles the state's **magnitude**. Its step is not an assumption:
it is the step of the smallest change, which is the step of what the change reads
(*A state's step*).

## How it is written

- **An operation is a C++ type** derived from the base type, as the nodes of a
  DOM are. The diagram and its compiler ask an operation what it is with RTTI,
  as Java code would with `instanceof`.
- **A pin is a member of its operation**, declared on the side it sits on, as
  seen from inside: a `Source` is what the operation is given and a `Sink` is
  what it delivers. A computation has its operands and its result, a delay has
  one of each, and a constant has a result and nothing else.
- **A wire is an assignment between pins, what receives first**: this pin is fed
  by that one. A pin is fed by one pin and may feed many, so what feeds a pin is
  the pin's own to keep, and a wire is nothing more than that.
- **An expression builds operations.** `a + b` is a sum and `a * b` a product;
  `-a` is a product by -1 and `a - b` a sum with one; `a > b` is a comparator;
  `abs`, `min` and `max` are the computations of those names; and a number
  stands for a constant. It is shorthand: what an expression builds is what the
  wiring written out builds, operand for operand.
- **A delay is read and written by its name.** In an expression it is what it
  gives, last pass's value, and what is assigned to it is what it is given:
  `phase = phase + rate`. `phase += rate` says the same, and only a delay has
  it, since any other value added to itself would depend on itself.
- **An operation that an expression builds has no name, and the pin it feeds
  keeps it.** A value that is read in more than one place, or that a person will
  want to find, is given a name first, as a `Value`, and is computed once.
- **An operation that holds a diagram has the operations of its inside as
  members**, and its constructor wires them. It is written as one of itself,
  from inside its own wall: it reads its own sources and feeds its own sinks,
  and of the operations it holds it feeds the sources and reads the sinks.
- **A parameter is a pin that states its bound**, where it is declared. A sink
  parameter says its overflow there as well, and so does a delay.
- **A pin that states nothing passes a value through its wall.** Its data type,
  its bound, its step and its count are those of the pin that feeds it, and the
  walk passes through it. What is recognised in a diagram is recognised through
  a wall as well: a state's own term, a negation, a constant.
- An operation records nothing about where it sits. It has no parent, and what
  it holds is found by following its wires.
- A natural's members are named by a C++ enumeration where they have names, as
  a machine's states do. The constant that stands for a state and the entry a
  table holds for it are then written with one name, and cannot disagree.
- Nothing is hidden, and nothing needs a label. A label is optional, for what a
  person will want to find by name. The operation whose program is asked for
  keeps the labels, and the program calls a value by its label.

## Stacks and wide pins

- **Operations stack**, like cards. A **stack** is one operation standing for
  many copies, and its count is how many. A small set is individual operations:
  a channel's LFO 1 and LFO 2.
- A stack's pins are the same pin of every copy, and the copies are identical in
  shape, so a pin has one bound whichever copy it is.
- **A parameter states its count**, as it states its bound, since the boundary
  is where a stack enters the diagram and where it leaves. Every other count
  follows from the wiring: a computation has the count of what feeds it, a state
  the count of what is written into its delay, a pin that states nothing the
  count of the pin that feeds it, and a constant is one. A multiplexer that
  selects an operation has the count of its index, since each operation that
  reads selects for itself.
- So an operation is written as one of itself: one voice, which selects among
  the channels and knows nothing of the voices beside it. How many there are is
  said at the parameters and never inside the operation.
- A value that nothing stacked feeds is one value, whatever reads it. The copies
  of a stack differ only in what they are given.
- **Pins are wide**, like a ribbon cable. A **wide pin** is several pins side by
  side.
- A stack is wired to a stack of the same count, one for one, and one operation
  is wired to a stack and feeds every operation of it.
- Two stacks of different counts are not wired together, since nothing would say
  which reads which, and a stack that feeds one operation is the same case. A
  multiplexer between them says it (*Multiplexer*): each operation of one stack
  then selects an operation of the other.
- A multiplexer selects among operations and among pins, and the two together
  are a table. What that becomes on the chip, a count of blocks, a stride, an
  address, a loop over the stack, is the compiler's.

## The ideal evaluation

- The diagram is evaluated on the host, at the precision the host works in, which
  the chip never sees, and it is exact everywhere except at locations.
- It reports each location's peak over a performance beside its bound. A peak
  outside the bound is a fault; a bound far wider than the peak is resolution
  given away.
- It is what settles a claim: the sums and products of the walk assert a bound
  without ever holding a value, and only running the diagram shows whether the
  bound is met.

## What the diagram refuses

- two pins joined that do not have the same data type,
- a value that depends on itself with no state in between,
- a pin left without a source, other than a multiplexer's index that has nothing
  to select,
- a wire that starts at a sink or ends at a source, as seen from the inside it
  lies in,
- a wire that passes through a wall where there is no pin,
- a pin of the outermost operation that states no bound, and a pin of any other
  operation that states one,
- a stated bound that admits one value and no more,
- a multiplexer whose values disagree in max, or mix reals and naturals,
- a multiplexer's index whose set is not what it selects among, or one left out
  where there are several pins to select from,
- two stacks of different counts wired together with no multiplexer to say which
  operation,
- a real whose step is one or more,
- an operand or a result whose bound the walk never settles,
- a value that reaches further on either side of zero than the location it is
  written into, where the location refuses the shrink.

## What is not the diagram's

Formats, the width of a location, the pass rate, rows,
cycles, the order of the program, which instances run as a vector loop, and the
rearranging.

How a value is turned into codes is the compiler's, from the bound the diagram
states and from the requirement at the sink. The diagram says what a value is and
what it does at the edge of its range; it says nothing about how either is done.
