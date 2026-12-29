# package: device types that are not in the firmware

The firmware is put together from entries of linker sets: a device type, a block type, a command module. A package is
such entries outside the firmware: a source written as a component's would be, compiled on its own, with its descriptors.
So a driver moves from the firmware into a package, or back, with no change in it. The ones of runIT are in `packages/`.

This module has what the two sides share, the interfaces and the image, and the packages on the board: writing them into the
flash, loading and removing them. The tool that builds a package is `tools/package`.

## Interfaces

A module that packages work with has an interface: the headers it opens to them, the functions and variables they may
use, the linker set they add entries to, and a version. It is a component of its own next to the module and registers
itself, so nothing here lists the modules. The core has one for errors, time, memory and a few functions of C; the
devices have one with their registry's set. The VM needs none: the block of a device type is data (vm_blocks.md).

Each interface has its own version, so a change of one leaves the packages that do not use it alone.

What gets a place in an interface is a function that works on the state of the firmware, or a variable of it. A helper
that only wraps such a call is compiled into the package, so it can change without breaking the ones that are out.

## The image

One image is for one chip: a header, the modules it works with, the code, the constants, and a list of the words that
hold an address. An address is stored as an offset, and the list says what it is an offset in: the code, the constants,
or which place of which interface. No name is in the image and nothing is looked up. When the addresses are put in, a
call costs one instruction more than a near call in the firmware, as every far call does.

The header also has the package's name and version, so a board can say what is on it, and the image's role: a driver, or the
simulation of its chips, each built for every chip a board can have. The interface of the simulated hardware is only in
the firmware for QEMU, so a real board refuses the second kind as it refuses any interface it does not have. A simulated
board takes both, each in a slot of its own.

The entries for a module's set are the same records a component would add, one after another in the constants. One
package can have several.

Code and constants are apart because the chips read them through different windows on the flash. There is no writable
data: a device keeps its state in its struct, a block in its state in the program.

## On the board

Packages have a partition of their own, cut into equal slots. A slot has two halves: the image as it came, and its code
and constants with the addresses of this board, which the CPU runs and reads in the flash. Nothing of a package is
copied to RAM.

1. An image is written into the first half, in order. One is written at a time.
2. It is checked: whole, for this chip and these options, each interface there in its version with enough places, every
   address inside what it points into. What does not fit is refused, and stays only as an image.
3. The second half is compared with what it has to be, and written when it differs. Then both ways to the flash, the one
   for code and the one for data, have to show it.
4. Its entries go to their modules, all or none. A module refuses what it has already.

A start does steps 2 to 4 for every image, before the first device is made. So a package needs no care when the firmware
changes: its addresses are other ones then, and step 3 writes them. An installation that was cut off fails the check. With
the same firmware nothing is written.

A package goes only when its modules let its entries go: the devices refuse while a device is of one of its types. Its second
half stays until the next package takes the slot, because an error on its way may still name a file of it.

Two commands never work on the packages at once: the second one is refused, it does not wait. Erasing the flash stops the
program for a moment, as every write of it does.

## What holds the two sides together

A package runs on a firmware with the same version of each interface it uses. A version covers the places and their
signatures, and the types in the headers the interface opens. A place added at the end does not change it: a package says
how many it needs. Making the kit for `tools/package` compares both with the recorded ones and stops when they differ, so a
version is not forgotten. A package has its sources in it, so one for an older version can be built again.

There is no protection between a package and the firmware: its code can do anything, and a fault in it is a fault of the
board.
