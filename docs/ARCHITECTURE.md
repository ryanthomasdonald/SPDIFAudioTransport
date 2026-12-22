# Architecture and Decision Log

Living document: what this player must do, how it works, and why it was built that way.
Read it before changing code, and update it when a decision is made or a theory is
proved or disproved.

Each claim is marked with where it comes from:

- **[Ryan]** stated by the project owner
- **[code]** read from this repo or its git history
- **[PJRC]** from the official Teensy 4.1 page, schematic or datasheets (section 8)
- **[LCD]** from the display module's official page, schematic or datasheets (section 8)
- **[library]** read from the current Teensy library source (the installed version may differ)
- **[theory]** reasoning that has not been confirmed on the hardware

Unless noted, "the player" means the known-good code on `main` (`fe6ee2e`).

## 1. North Star: bit-accurate, gapless playback

[Ryan] An album must play back as a bitstream that is 100% identical to the CD's.

- After the last audio bit of track 01 enters the RAM buffer, the very next bit must be
  the first **audio data** bit of track 02. WAV headers and metadata are not audio data.
- **Zero** bits added and **zero** bits dropped at a track transition.
- Any change that compromises this is a failure or the wrong path, whatever else it improves.

What follows from this:

- No mixer, volume, EQ, resampling or dithering in the signal path.
- Silence inserted because the output ran dry (an underrun) also breaks the rule, even
  though no samples are lost.
- The player can only be as accurate as the files. Matching the CD itself also depends on
  the rip and on how EAC split it into tracks.
- Final acceptance is Ryan listening on the real hardware.

## 2. Hardware connections

| Part | Connection | Source |
| --- | --- | --- |
| microSD (built-in slot) | SDIO, CPU-polled (`FIFO_SDIO`) | [library] |
| PSRAM, 16 MB | its own QSPI memory bus | [PJRC] schematic |
| Display, ST7796 | SPI; CS 10, DC 8, RST 9 | [code] |
| Touch, FT6336U | I2C, 400 kHz | [code] |
| S/PDIF output | pin 14, fed by DMA | [library] |

The display, SD card, PSRAM and S/PDIF output do **not** share a data bus. They share
the CPU. [PJRC] The schematic shows the SD card and PSRAM on separate groups of chip pins.

### Wiring

[Ryan] Actual connections. Every pin the code uses matches.

| Display pin | Goes to | Notes |
| --- | --- | --- |
| VCC | 5 V breadboard rail | |
| GND | breadboard ground | shared by everything |
| LCD_CS / LCD_RST / LCD_RS | 10 / 9 / 8 | |
| SDI (MOSI) / SCK | 11 / 13 | |
| SDO (MISO) | 12 | the player never reads from the display |
| LED | not connected | [LCD] pulled up on the module, so the backlight is always on |
| CTP_SCL / CTP_SDA | 19 / 18 | see "Display module limits" |
| CTP_RST | 7 | nothing in the current code drives this pin |
| CTP_INT | not connected | |
| SD_CS | not connected | [LCD] pulled up on the module, so its SD slot stays off |

- [Ryan] Teensy pin 14 feeds an optical module, then the DAC. A direct wire to a coaxial
  input contact inside the DAC also decoded correctly.
- [Ryan] For portable use, one 5 V USB brick powers the Teensy (over USB) and the DAC.
- [Ryan] A 0.1 uF electrolytic capacitor sits across the rail at the display.
- [Ryan] The display still uses long jumper wires; a shorter rewire is planned.

### Power

- [PJRC] The SD card is wired straight to the 3.3 V rail with no switch, so it stays powered
  through a reset or re-flash. Only removing power resets it.
- [PJRC] Do not power VIN while a USB cable is connected, unless the VUSB-VIN pads on the
  underside have been cut apart. The two are joined, so power can flow back into the computer.
- [PJRC] The 3.3 V pin should supply at most 250 mA to external parts, and Teensy 4.1 is not
  meant to be powered through that pin.
- [Ryan] The bench supply feeds 5 V to VIN and GND. It is never on while USB is used for
  flashing. The display is powered from the breadboard power rail, not from a Teensy pin.

### Display module limits

- **Touch lines are pulled toward 5 V (measurement pending).** [LCD] The module's schematic pulls the
  touch lines CTP_SDA and CTP_SCL up to its own VCC through 10K resistors (R4, R6). VCC is
  5 V here, so those lines should rest above 3.3 V. [PJRC] Teensy 4.1 pins accept at most 3.3 V.
- [LCD] VCC may be 3.3 V or 5 V. At 3.3 V the backlight is dimmer.
- [LCD] The ST7796S datasheet gives a minimum write clock cycle of 66 ns, about 15.2 MHz.
  The library's default is 16 MHz, already slightly above that. Raising the SPI speed is
  therefore not a sound fix for the menu dropouts. (The module page names the chip ST7796U,
  but supplies the ST7796S datasheet.)
- [LCD] The touch chip expects its reset line to be held low at power-on, then needs at least
  300 ms after reset before it reports touches. CTP_RST has no pull resistor on the module,
  and the code leaves pin 7 undriven, so the touch reset state at boot is not controlled.
- [LCD] A touch interrupt pin (CTP_INT) goes low on touch. The code polls over I2C instead.

## 3. How audio flows on `main`

    SD card -> 8 MB PSRAM ring (two 4 MB banks) -> AudioPlayQueue L/R -> S/PDIF

- `playFreshAlbumStart()` fills the whole ring before playback starts, in 4 KB reads,
  running on into following tracks if the first one is short.
- When playback crosses into one bank, the other is refilled from `loop()` in 16 KB reads.
- `updateAudioEngine()`, also called from `loop()`, moves one 128-sample stereo block
  (512 bytes) per pass from the ring into the two queues.
- The audio library then sends one block to S/PDIF every 2.9 ms from an interrupt.
- Two track indexes exist: `currentTrackIndex` (being loaded) and
  `activePlaybackTrackIndex` (being heard). They can differ by several tracks.

The bank and read sizes came from the AI-assisted prototyping. No measurements behind
them are recorded. [Ryan: built with Google's AI Mode as an experiment]

## 4. Decisions and history

### Custom RAM buffer instead of the library's WAV player

- [Ryan] The Teensy Audio Library gave play/skip features out of the box, but track
  transitions were not gapless. His explanation: it does an SD lookup when moving to the
  next track. The rolling RAM buffer was built to avoid that.
- [library] This is consistent with the source. `AudioPlaySdWav::play()` stops, opens the
  file, and then parses its header. In addition, when a file ends partway through a
  128-sample block, the rest of that block is **filled with zeros**. So even an instant
  file open would add samples unless a track's length were a multiple of 128.
- [code] An intermediate design used two `AudioPlaySdWav` players and preloaded the next
  track in the idle one. The RAM buffer replaced it in `9aec273`. `activeEngineIsA` and
  most `ENGINE_*` states are leftovers from it.

### "Did we try interrupts?"

[Ryan] doesn't remember for certain. [code] The history shows:

- Early versions **disabled** audio interrupts around SD and display work
  (`AudioNoInterrupts()`, commented "LOCK BUS"). `2c88ce9` removed that from SD access as
  a cold-boot fix. One call survives, in the artist menu's BACK handler.
- No version before `758cacb` **fed** audio from an interrupt.

### Calling the audio engine while drawing text: tried and reverted

[code] `6fbba09` called `updateAudioEngine()` for each word drawn. `a4aebac`
("restabilized via manual revert") removed it. That commit also changed the refill
checks, so the history does not show which change caused the instability.

### Interrupt-fed engine (`758cacb`, branch `claude-engine-rewrite-archive`): not accepted

Replaced the whole engine at once. A PC simulation gave bit-exact output, but on the real
hardware SD startup failed, only five artists were found, playback was slow to start, and
music alternated with buzzing. Going back to the old firmware fixed it. The cause is
**unknown** (section 5).

[Ryan] The likely mistake was changing too much at once. `first-claude-redo` was reset to
the known-good `fe6ee2e`; the old commits are kept on the archive branch for reference only.

Lesson: one small change at a time, each tested on the hardware.

## 5. Known problems

### Menu drawing interrupts playback (on `main`)

[Ryan] Drawing menu screens interrupts the audio. Suspected cause: audio and display
share a data bus, and the audio side is starved.

The starvation half fits the evidence; the shared bus does not (section 2). `loop()` does
both the drawing and the feeding of the audio queues, so no audio is queued during a draw.
The PSRAM ring still holds plenty of audio, but nothing moves it along.

| Estimate | Value |
| --- | --- |
| Audio queued ahead (`AudioMemory(120)`, 2 blocks per 2.9 ms) | at most ~170 ms |
| Filling the screen once (480 x 320 x 16 bits at the library's 16 MHz) | ~154 ms |
| Full menu page (background, then panels on top), before text | ~307 ms |

A full page therefore takes longer than the queue lasts. [theory: calculated, not measured]

- `AudioPlayQueue` holds at most 80 blocks per channel (~230 ms), so a deeper queue
  **alone** would not cover a full page.
- The BACK button from the artist menu to the player is a separate case: it switches the
  audio interrupt off for the whole redraw, so the output goes silent however much is queued.

### Bit-accuracy risks on `main`

- The README says headers are parsed, but the code always skips 44 bytes and then plays to
  the end of the file. Metadata before or after the audio would be played as sound. Plain
  44-byte-header files are unaffected.
- [theory] Left and right are queued by two separate calls. If the audio interrupt lands
  between them while the queues are empty, one channel could run a block (2.9 ms) ahead of
  the other until both queues empty again.

### Wrong track after Prev, Next, or Stop then Play (on `main`)

[code] These buttons use the track being **loaded**, not the one being **heard**.

### SD failures with `758cacb` (unsolved)

- [Ryan] On the old firmware, "SD CARD ERROR" did not come back once the on-boot library
  sort was stable. It returned as soon as `758cacb` was flashed.
- First `SD.begin()` failed with `0x17` (ACMD41, card initialization); a retry succeeded.
- A card left stuck by re-flashing is now an unlikely cause. The bench supply is off during
  flashing, so moving from USB to bench power restarts the card, and the error still appeared.
- Memory is not the cause: ~295 KB of RAM1 was free.
- A slow fallback clock is unlikely: after a successful start the library always runs the
  card at 25 or 50 MHz.
- No underrun messages appeared in the log Ryan sent.
- [code] Earlier commits also fought cold-boot problems and suspected electrical noise on
  the jumper wires (`2c88ce9`, `0461cf0`). Whether that is related is unknown.

## 6. Ground rules

- [Ryan] Do not change the visual design.
- [Ryan] Ryan approves anything that could affect gapless playback, by listening.
- [Ryan] Work on bugs one at a time, in small steps.
- [Ryan] The library limits (150 artists, 20 albums each, 30 tracks each) were only working
  values and can change as the player is hardened.

## 7. Open questions

- Reference tracks: Ryan will supply EAC-ripped WAV files with gapless transitions for
  bit-level analysis. Record the results here.
- How large should the library be able to grow?
- Add an objective bit-accuracy check alongside listening, such as a checksum of the audio
  sent to S/PDIF compared with one calculated from the WAV files on a PC?

## 8. References

- Teensy 4.1 page, with links to all datasheets: https://www.pjrc.com/store/teensy41.html
- Schematic: https://www.pjrc.com/teensy/schematic41.png
- Processor manual: https://www.pjrc.com/teensy/IMXRT1060RM_rev3_annotations.pdf
  (chapter 40 covers S/PDIF)
- PSRAM datasheet: https://www.pjrc.com/store/APS6404L_3SQR.pdf
- 3D models, for the case: https://forum.pjrc.com/threads/61169-3D-Model-for-Teensy-4-1
- Display module page, with all documents: https://www.lcdwiki.com/3.5inch_IPS_SPI_Module_ST7796
- Display module schematic:
  https://www.lcdwiki.com/res/MSP3525_MSP3526/3.5inch_SPI_Module_MSP3525_MSP3526_Schematic.pdf
- Display controller datasheet: https://www.lcdwiki.com/res/MSP3525_MSP3526/ST7796S-Sitronix.pdf
- Display 3D model, for the case: https://www.lcdwiki.com/res/MSP3525_MSP3526/MSP3526_3D.zip
