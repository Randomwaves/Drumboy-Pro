# Drumboy Pro firmware V1.11 — release notes

2026-12-27. Changes since V1.10. Project and drumkit files stay in the same format: files saved with V1.10 or
earlier load as before.

## Important: REV and EQ keys swapped

The key layout now follows the new DSP flow (GLOBAL · DSP). For this, the two keys at the end of the right keypad rows
have changed places:

| Row | V1.10 | V1.11 |
|---|---|---|
| upper | FILTER 1 · FILTER 2 · EQ | FILTER 1 · FILTER 2 · **REV** |
| lower | EFFECT 1 · EFFECT 2 · REV | EFFECT 1 · EFFECT 2 · **EQ** |

New units have the new legends. **On a unit with the old legends, after the update the key printed "EQ" opens REVERB
and the key printed "REV" opens EQ.**

## New

- **FX screens show the sound going in and out.** FILTER 1 / 2, PARAM EQ, EFFECT (DELAY, CHORUS, FLANGER, PHASER),
  REVERB and MIXER draw a test sound before (gray) and after (white with a cyan fill) the module:
  - FILTER: a saw wave over the frequency response.
  - EQ: a spectrum before and after, with the EQ curve and the band points.
  - DELAY: a note and its echoes.
  - CHORUS / FLANGER / PHASER: the wave at both ends of the LFO swing.
  - REVERB: a click and its left / right tail; DAMPING as a magenta line.
  - MIXER: three notes after MASTER, MASTER MUTE, PAN and the LIMITER; the limiter ceiling as a dashed line.
- The info rows above these screens show:
  - FILTER: the type and frequency.
  - EQ: the LO / HI gain.
  - EFFECT: the type and the time or sweep.
  - REVERB: RT60, PRE and CUT.
  - MIXER: OUT (or MUTE), LIMIT and PAN.
- **GLOBAL · DSP:** REVERB is drawn on top, then EFFECT 1 and EFFECT 2. An EFFECT that is off keeps its type name.
- **Menu icons:** a capital and a small letter, for example Fl FILE, Dk DRUMKIT, Mx MIXER, Re REVERB, Eq EQ.

## Changed

- **COMPRESSOR default THRESHOLD is −18 dB** (was −6 dB). This applies to new and cleared projects only; saved projects
  keep their value.
- **Brighter fills on the screens:** the cyan fill under the curves is lighter, as on Synthgirl.
- **Value bars on MEASURE, LFO RATE and LFO PHASE**, as on the other values.
- Unused screen code removed (no visible change).

## Fixed

- **Recording keeps fills:** a recorded hit no longer deletes the fill of the beat before it; the fill is fitted to the
  new length.
- **Beats merged down to one:** the last remaining beat keeps its fill and its full length.
- **HP / LO MUTE:** an output muted at the lowest volume sounds again after unmuting (it stayed silent, also after turning
  the volume up).
- **MIDI OUT:** no hanging note when MIDI OUT is switched off NOTE or its channel is changed while a note sounds.
- **SD card:**
  - A card error or power loss during SAVE, CLEAR or the conversion of old files no longer costs the slot being written.
  - A file marked read-only on a computer can be saved and cleared.
  - After instrument folders or samples were added or removed on a computer, re-inserting the card keeps the samples of the
    layers (they were reported missing and unloaded).
