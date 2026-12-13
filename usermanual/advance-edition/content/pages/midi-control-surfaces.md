---
<!--
SPDX-License-Identifier: BSD-3-Clause

Copyright (c) 2026 xiphonics, inc.
-->


title: MIDI Control Surfaces
template: page
---

## Overview

picoTracker Advance allows the use of USB MIDI control surfaces in addition to regular MIDI note input. When a recognised control surface is connected, picoTracker takes over the device when the Advance is placed into **Live mode** on the **Song screen**, using it as a hands-on live launcher and mixer.

### Compatible MIDI USB Devices  (As of June, 2026)

***NOTE:*** The USB devices listed below have been tested for compatibility with the Advance, however xiphonics does not guarantee
proper operation of such devices with the Advance. Xiphonics also takes no responsibility for any damage or inconvenience caused by the use of them.

* The specification of the USB devices listed below is subject to change for certain reasons of the manufacturers. Please note that they may not operate properly with Advance depending on the changes.
* For detailed specification and information on the USB devices listed below, please contact their respective manufacturers.

The only compatible MIDI controllers for the control surface feature are: 

* [Akai APC mini mk3](https://www.akaipro.com/mpk-mini-mk3/)
* [Novation LaunchPad mk3](https://novationmusic.com/products/launchkey-mini-mk3).
* [M-VAVE SMC-Mixer](https://device.report/m/5b9ccd9b9645219f07aacd143715420b9d9a17f84fde85c8ce487b20d85ab17b) (DAW mode, Mackie Control)
* Teenage Engineering SP-1 with the community [feldd](https://feldd.com/sp-1) firmware (USB-MIDI mode)

The Launchpad Mini Mk3 and the APC Mini Mk2 keep their existing Live-mode grid behavior. The SMC-Mixer works at the same time as a Launchpad Mini Mk3: the Launchpad continues to launch song chains in Live mode, while the SMC-Mixer provides channel faders, transport, and voice-parameter encoders from any screen.

The only compatible USB Hubs that can be used with the above controls to connect to the Advance are:

* [Acer USB C to USB A Splitter 4 Port](amazon.com.au/dp/B0CS2PNXNM)
* [UGREEN USB C Hub 4 Ports](https://www.amazon.com.au/dp/B07PY87TBD?th=1)


## Akai APC Mini Mk2

The APC Mini Mk2 is the most fully featured control surface for picoTracker Advance. It provides the most complete hardware integration with a generous layout of pads, faders, and transport controls.

### Connection

Connect the APC Mini Mk2 directly to the picoTracker Advance USB port using a standard USB-C to USB-B cable or via a compatible USB Hub (see above). The APC Mini Mk2 is self-powered and works natively in USB Host mode on the Advance. No additional adapters are required.

### Grid Mapping

The APC Mini Mk2's **8x8 pad grid** maps directly to the first 8 song channels and the first 8 song rows:

* APC columns 1–8 map to song channels 1–8
* APC rows map to song rows 00–07

Pressing a pad queues that song step on the corresponding channel in Live mode.

### Faders

The APC Mini Mk2 features **9 faders**, which provide direct control over the project mixer:

* **Faders 1–8** control the volume of song channels 1–8 respectively
* **Fader 9** (the master fader on the right) controls the master output volume

Fader movements are reflected in real-time on the picoTracker display.

### Track Buttons (Scroll Controls)

The 4 arrow buttons below the grid serve as song window scroll controls in Live mode:

| Track Button | Function |
|---|---|
| Up | Scroll song window up one row (fine up) |
| Down | Scroll song window down one row (fine down) |
| Left | Scroll song window up one page (page up) |
| Right | Scroll song window down one page (page down) |

### Scene Buttons (Launch + Shift)

The 8 scene buttons on the right side of the grid provide song row launching:

* **Scene buttons 1-8** launch the corresponding song row (all 8 channels on that row)

Additionally **with Shift held:**
* **Scene button 8** (bottom-right) acts as the transport button — toggles Live playback start/stop

### LED Feedback

The APC Mini Mk2's RGB pads provide rich visual feedback:

* **Queued steps** are shown in yellow
* **Currently playing steps** are shown in pulsing green
* **Inactive cells** are dimmed
* Colors are theme-aware and adapt to the current Advance theme
* The scene buttons illuminate to indicate row launch state

### Song Window Indicator

When a control surface is active, the Song screen displays a visual indicator on the left side of the row numbers showing the portion of the song window currently mapped to the control surface grid. This helps you understand which rows are accessible from the hardware pads.

## Novation Launchpad Mini Mk3 (Supported with Caveats)

The Launchpad Mini Mk3 is also compatible as a control surface, but with some important caveats to be aware of.

### Caveat: USB Adapter Required

The Launchpad Mini Mk3 uses a **USB-C connector**, so can be connected to the picoTracker Advance's USB port via a USB-C to USB-C cable.

{% callout type=warn | Make sure that you use a usb-c cable that supports data and not just charging!  %}

### Grid Mapping

The Launchpad Mini Mk3's **8x8 grid** maps directly to the first 8 song channels and the first 8 song rows:

* Launchpad columns map to song channels 1–8
* The top Launchpad row is song row 00
* The bottom Launchpad row is song row 07

Pressing a grid pad queues that song step on that channel in Live mode.

### Playback Controls

The following Launchpad controls are currently supported:

* The **8x8 grid** queues individual channel steps
* The **Top 7** only **right-hand scene buttons** queue full song rows
* The **top row buttons** provide scroll controls and transport:
  * Up button — Scroll song window up one row (fine up)
  * Down button — Scroll song window down one row (fine down)
  * Left button — Scroll song window up one page (page up)
  * Right button — Scroll song window down one page (page down)
  * User button — Toggles Live playback start/stop

### Channel Mute Control

The bottom-right button (Solo/Mute) on the right-hand column acts as a **mute modifier**.

While holding the mute modifier, press a pad on the **top row** above the 8x8 grid to act on that channel:

* Press and hold the mute modifier
* Press a top-row grid pad to mute that channel
* If you release the grid pad first while still holding the modifier, the mute is reverted (momentary mute)
* If you release the modifier first, the mute stays latched and becomes a toggle mute
* Repeating the same latched mute gesture on a muted channel will unmute it

This gives you both **momentary mute** and **toggle mute** behaviour, matching the same release-order logic as the onboard Song screen mute combo.

### Transport Control

* **User Button** acts as the transport button — toggles Live playback start/stop

### LED Feedback

The Launchpad LEDs reflect the current live state:

* Queued steps are shown in yellow
* Currently playing steps are shown in pulsing green
* While the mute modifier is held, the grid column shows (red) mute state for each channel

## M-VAVE SMC-Mixer

The SMC-Mixer connects over USB MIDI and presents itself to the Advance as a Mackie Control surface when it is switched to **DAW mode** (selected on the device itself). It works alongside a Launchpad Mini Mk3 on a compatible USB hub, and its controls are active from any screen whenever a project is loaded — they are not limited to Live mode.

### Setup

* Switch the SMC-Mixer to **DAW mode** using its mode control before connecting it to the Advance.
* Connect the SMC-Mixer to the Advance directly or through one of the compatible USB hubs above, together with the Launchpad Mini Mk3 if you use both.
* The control surface setting on the device (MIDI → Control Surface) must be **Auto** for the SMC-Mixer to be picked up automatically.

### Faders

The **8 channel faders** control the project mixer levels of song channels 1–8:

* Fader movement uses pickup: the level only starts changing once the fader reaches (or crosses) the level currently applied by the software.
* If the mixer level is changed from the Advance screen while you are moving a fader, pickup restarts against the new level.

### Transport

* **Play** starts the sequencer from the current song row using the normal song start / Live queue setup. It is a no-op if Song, Live, Chain, or Phrase playback is already running, and it is ignored while an audition is active.
* **Stop** (the pause-labelled button) stops the sequencer. Voices held by a direct-note audition keep sounding and remain yours to release.
* Transport works from any screen and does not disturb file previews or selection resampling.

### Mute and Solo buttons

* **Mute 1–8** toggles the mute of song channels 1–8, the same as the mute action on the grid surfaces. It works in both Song and Live mode.
* **Solo 1–8** solos song channels 1–8: while at least one channel is soloed, all other channels are muted. Pressing Solo on a soloed channel again turns the solo off and restores the previously muted channels.
* A channel you mute yourself with the **Mute** button keeps its mute when a solo ends; only the mutes applied by the solo are released automatically.
* Stopping playback or changing the project releases all solos.
* The Mute and Solo lamps reflect the current channel mute and solo states.

### Select buttons

* **Select 1–8** chooses which song channel the eight encoders edit. Selecting a channel does not move the tracker cursor.

### Encoders

The **8 rotary encoders** edit the voice parameters of the instrument on the selected song channel:

| Encoder | Parameter |
|---|---|
| 1 | Filter cutoff |
| 2 | Filter resonance |
| 3 | Amp level |
| 4 | Pan |
| 5 | Filter attack |
| 6 | Filter decay |
| 7 | Filter sustain |
| 8 | Filter release |

* While the sequencer is running, the encoders edit the instrument currently assigned to the selected song channel by the mixer.
* While the sequencer is stopped, the encoders edit the instrument currently selected for editing on the Advance, so you can program sounds before playback.
* Each encoder tick moves one step and picks up from the parameter's current value, so external edits are always reflected. Instruments without a modern audio voice ignore the encoders.

### Limitations

* The SMC-Mixer must be in DAW mode; in User mode it is not recognized.

## Teenage Engineering SP-1 (feldd firmware)

The SP-1 works with the Advance only when running the unofficial community firmware [feldd](https://feldd.com/sp-1), which turns it into a generic USB-MIDI controller configured from a browser. The Advance does not treat it as a control surface: it is ordinary MIDI input, so its faders and mute buttons work from any screen while a project is loaded and the `MIDI IN` device setting is enabled. The MIDI **Control Surface** setting does not apply.

### Setup

1. Flash feldd onto the SP-1 and open its configurator at feldd.com in a Chromium-based browser.
2. Enable `MIDI IN` on the Advance's Device screen.
3. Create two profiles, one per bank of four song channels, and map the controls as follows:

| Control | Profile for channels 1–4 | Profile for channels 5–8 |
|---|---|---|
| Faders 1–4 | CC 7 on MIDI channels 1–4 | CC 7 on MIDI channels 5–8 |
| Track buttons 1–4 | CC 80, toggle type, MIDI channels 1–4 | CC 80, toggle type, MIDI channels 5–8 |

4. Swap between the two banks by stepping profiles with **•• + Vol** on the SP-1.

Use the **set-on-press** or **toggle** button type for the track buttons. Do not use the **momentary** type: it sends a message on press and again on release, so each press toggles the mute twice and nothing changes.

### Transport

The SP-1's Play button can start and stop the sequencer: set it to feldd's **transport** button type with **value 0** (play/stop toggle). This sends MIDI real-time Start and Stop messages, which the Advance handles like the play button on the Song screen. Note that the toggle follows the SP-1's own internal play state, so after starting or stopping playback from the Advance's screens the next button press may not match what is displayed.

### Faders

Fader movement uses the same CC 7 pickup behaviour as any other controller: the channel level only starts changing once the fader reaches the level currently applied by the software.

### Mute buttons

Each track button toggles the mute of its song channel, the same as the CC 80 mute convention and the mute buttons on the control surfaces. It works in both Song and Live mode.

### Limitations

* The SP-1's track LEDs cannot be driven over MIDI — feldd controls them from a host application — so mute and channel state is only visible on the Advance's screens.
* Buttons must be mapped to MIDI in the feldd configurator; keystroke mappings are not recognised.

## General Notes

### When Control Surface is Active

The Launchpad Mini Mk3 and APC Mini Mk2 grid and transport integration is active only when the Advance is in **Live mode** and a compatible USB control surface is connected and detected. The SMC-Mixer's faders, encoders, select buttons, and transport work from any screen while a project is loaded.

### Song Window Sync

Both controllers support automatic song window scrolling to keep the visible portion of the song aligned with the currently playing position. The grid display on the Song screen shows which rows are mapped to the hardware controller, helping you understand the current window position.

### Limitations

Current control surface support is intentionally focused:

* The Launchpad Mini Mk3 and APC Mini Mk2 grid controls are only active in **Live mode**; the SMC-Mixer works in any mode
* Fader control on the APC Mini Mk2 is limited to channel and master volume
* SMC-Mixer LED feedback currently covers the Mute and Solo lamps.
* Not all buttons are assigned (some are reserved for future features)
