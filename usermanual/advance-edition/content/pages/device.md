---
title: Device Management
template: page
---

The device screen allows you to manage settings for the Advance device hardware itself.

**Note:** the Advance saves its device settings to the sdcard, so if you replace the sdcard in your Advance, the device configuration will reset to factory defaults.

![screen capture of device screen](image/device-screen-small.png)

<hr>

## MIDI

The MIDI section contains settings for MIDI input and output.

- **Output Device:** Selects the MIDI output interface. Available options are:
    * Off
    * TRS
    * USB
    * TRS+USB

- **Ctrl Surface:** Enable or disable automatic MIDI control surface input handling. Available options are:
    * Off
    * Auto

- **Transport/Sync:** Controls whether the Advance sends MIDI clock sync messages. Available options are:
    * Off
    * Send

- **Input Device:** Selects the MIDI input interface. Available options are:
    * Off
    * TRS
    * USB
    * TRS+USB

## Remote UI

This setting enables or disables sending commands to a computer attached via USB to the Advance running a "remote UI" application that can mirror the display from the Advance.

The [official picoTracker remote UI web application is available here](https://ui.xiphonics.com).

***NOTE:*** The remote ui webapp ONLY works in _Chromium_ based _desktop_ browsers.

## USB disk access

The **USB Disk** action on the Device screen lets a computer access the inserted SD card as a USB mass-storage device. Connecting a USB host or inserting a card does not enable access by itself; use this action to prepare and export the card. Tracker writing and project changes are paused while the session is active.

When finished, select the action again and eject the disk from the computer before disconnecting USB. The Device screen shows **Preparing**, **Connecting**, **Restoring**, **Reloading**, or **Check card** while the firmware is changing ownership and revalidating the card. Card removal and reinsertion must also be followed by the recovery flow; do not remove the card simply to return control to the tracker.

After the Advance returns from a USB disk session, it automatically reloads the current project from the remounted SD card using the normal autosave-first selection. Ordinary tracker writes remain blocked until that reload succeeds; if the project cannot be loaded, select the USB Disk action to retry or use the card recovery flow before saving.

## Instrument Audition

This setting enables or disables automatic instrument audition when you edit sound-changing parameters in the Instrument and Voice screens. It is `On` by default.

See [Auditioning Instruments](instruments.html#auditioning-instruments) for the complete behavior.

## Import Resampler

This setting allows the selection of the sample rate converter used during sample import. Available options are:
* None
* Linear
* Sinc
* Sinc HQ

Check the sample instrument section for more details.

## Display Brightness

The display brightness setting allows you to adjust the backlight level of the Advance's LCD display. The brightness value is shown in hexadecimal and can be set from `0F` (minimum) to `FF` (maximum). The default value is `FF` (maximum brightness).

Adjusting the brightness can help with battery life (lower brightness uses less power) and visibility in different lighting conditions.

## Output Volume

The output volume setting controls the master audio output level. The value ranges from `0` (muted) to `100` (maximum). The default value is `40`.

## Audio Output

Selects where the Advance routes its stereo master audio output. Available options are:
* **Analog**: headphones and line output jacks only
* **USB**: USB Audio Class (UAC2) output to a connected computer or host only
* **USB+Analog**: sends master audio to both USB and the analog outputs simultaneously

## SD Card Format

The Advance supports both **FAT32** and **exFAT** formatted SD cards during normal operation.

{% callout type=warn %}
exFAT is **not yet supported in the bootloader**. You cannot install firmware updates from an exFAT-formatted SD card. Use a FAT32-formatted SD card when updating firmware.
{% endcallout %}

## Battery Health

The device screen displays the current battery state of charge (State of Health) as a percentage on the right-hand side of the screen. If the battery reading is not available, `NA` will be shown instead.

## Theme Settings

The Theme Settings screen allows you to customize the appearance of the Advance interface, including fonts and colors. To access the Theme Settings screen, select the "Theme settings" option on the Device screen.

See the [Theme Settings](theme.html) chapter for more details.

## Updating Firmware

First copy the new firmware file you want to install to the top level directory of your sdcard using your computer and then insert it back into your Advance.

{% callout type=note %}
The sdcard can hold a maximum of 10 firmware `.bin` files in the top level directory. If you keep more than 10 firmware files there, delete the ones you no longer need before updating.
{% endcallout %}

Then go to the Device Screen and select the `Update firmware` menu item. You will be prompted to confirm that you want to reboot and lose any unsaved changes. This will reboot the Advance into its "bootloader" mode.

If the sequencer is currently playing, the update will be blocked with a "Not while playing" message - stop playback first.

Once the Advance has booted into the bootloader mode, you will see the bootloader user interface on the screen:

![bootloader image](image/bootloader.png)

You can now use the arrow buttons to select the `.bin` firmware file to install from the sdcard and press <span class="minikeys">ENTER</span> to install the firmware.

Once installation of the new firmware is completed, you can use the arrow keys to move the selection to the `Reboot` on screen option to reboot into normal mode and be running the newly installed firmware.

{% callout type=note %}
If the Advance boots to the **SD card missing** screen, hold <span class="minikeys">EDIT</span>+<span class="minikeys">NAV</span> for **5 seconds** to enter bootloader mode directly. A countdown is shown on screen.

If for some reason you cannot boot your Advance into normal mode (for example after a crash), you can force it into _bootloader_ mode: press and hold the **boot button**, accessible through the small hole below the sdcard slot, while you press and keep holding the **power button** for approximately **8 seconds**. The Advance will then reboot into the bootloader mode.
{% endcallout %}
