# Update mode

The D878UVII's boot loader (the first 16 KB of MCU flash) can rewrite the
firmware image above it. `dmm-radio flash` speaks its protocol, so a
radio can be flashed from Linux, macOS or Windows.

## Entering update mode

Switch the radio off. Hold **PTT and PF3** (the top key) and switch it on.
The display stays dark and the red LED blinks. The radio shows up as the
same USB serial device as in normal use (USB IDs 28e9:018a).

PTT and PF1 at power-on is a different start-up: the factory firmware asks
"Initialize the radio?". Press Exit there.

## Using `dmm-radio flash`

Start the tool with the radio switched on normally (factory firmware or
DeltaMM), then switch the radio to update mode while the tool waits:

```sh
dmm-radio flash --wait 600 <file.CDD>
```

The `.spi` and `.CDI` files must sit next to the `.CDD` file with the same
name. Any D878UVII firmware set works: DeltaMM's update files from
`dmm-radio prepare` (or the `update-files` build target), or the factory
files, to go back to the factory firmware.

Before sending anything, the tool checks that:

- a verified full backup of the connected radio exists (the same
  setting as for `prepare`, `dmm-radio config backup-before-flash`);
- the `.spi` header names the D878UVII, the `.CDI` header loads the
  image, and both give the `.CDD` file's length;
- the image starts with a stack pointer in RAM and a reset handler inside
  the image, and ends below the radio data;
- the radio answers in update mode and reports the model `D878UV2`.

In update mode the radio cannot tell which radio it is, so the tool
reads that (the radio id, as in the backup folder name) before, while
the radio still runs its firmware. On factory firmware this is a short
programming session: the radio shows PC READ and restarts. The radio
then switched to update mode must be the same one. Without `--wait`, the
tool only reads and checks the radio and prints its id. For a radio
already in update mode, give that id with `--radio <id>` (`dmm-radio
list` shows the backed-up radios); when the radio can be read and
`--radio` names another one, the tool refuses.

With `--wait <seconds>`, the tool waits that long for a radio in update
mode, so it can be started before or after the radio is switched on in
it; it finds the radio by itself, so `--port` does not go with it. A
radio running its factory firmware has the same USB IDs as one in update
mode (DeltaMM's ports also say `DeltaMM` as their serial number), so the
tool asks each radio that appears, and one already connected, whether it
is in update mode. One that does not answer is taken as switched on
normally, and the tool waits for it to be switched off and back on in
update mode.

After the transfer ends, the radio starts the new firmware by itself, and
the tool waits up to 15 s for DeltaMM to answer on USB and prints its
version.

If the transfer stops, the tool names the address where it stopped. The
boot loader is never written, so the radio stays in update mode: run
`flash` again with the same files or with the factory ones, and with
`--radio <id>` (the tool prints the id to use).
