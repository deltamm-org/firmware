# SCT3258 boot slot

The SCT3258 baseband chip runs only after the MCU has loaded a 2 KB boot
program into it, at every power-on. That program is not DeltaMM's: it
comes from the user's own factory firmware file. The image therefore
keeps it in a marked slot that a build can leave empty, so the image can
be published without it and filled later on the user's side. A slot
filled after linking gives the same bytes as one filled at configure time.

Without a program the chip does not start: DMR is off, and so is the FM
receive audio, which also passes through the chip. Beeps still work.

## Layout (format version 1)

One 2080-byte object in the image's read-only data, 4-byte aligned. All
numbers are little-endian.

| Offset | Size | Field | Empty slot | Filled slot |
| --- | --- | --- | --- | --- |
| 0 | 16 | marker: ASCII `DMM-SCT3258-BOOT`, no NUL | same | same |
| 16 | 4 | format version | 1 | 1 |
| 20 | 4 | capacity in bytes | 2048 | 2048 |
| 24 | 4 | program length | 0 | 2048 |
| 28 | 4 | CRC-32 (as zlib) of the 2048 data bytes | 0 | CRC |
| 32 | 2048 | the program | all zero | program |

The marker occurs exactly once in an image. The firmware uses the program
only when the length equals the capacity and the CRC matches; otherwise
it reports that the image has no boot program.

`drivers/baseband/include/dmm/drivers/baseband/sct3258_boot_slot.h`
defines the layout. The board's linker script keeps the slot in its own
input section (`.sct3258_boot_slot`), and the firmware reads it through a
compiler barrier, so a slot changed after linking is read as stored.

## Filling the slot

- At configure time: `-DDMM_STOCK_FIRMWARE=<factory .CDD>`. The build
  finds the file by its SHA-256, cuts the program out at the offset known
  for that file and checks the program's hash
  (`cmake/BasebandBootBlob.cmake`). Without the option the slot stays
  empty.
- After the build: `dmm-radio fill-boot <image.bin> <factory .CDD>
  <output.bin>` does the same checks and fills an empty slot.
  `dmm-radio prepare` fills an empty slot from the factory file it is
  given.

A tool that fills the slot refuses an image without the marker or with
it more than once, a slot that is cut off, a version other than 1, a
capacity other than 2048, a slot that is already filled or otherwise not
empty, and a factory file it does not know or whose program does not
match.

`dmm-radio flash` warns before sending an image whose slot is empty.
