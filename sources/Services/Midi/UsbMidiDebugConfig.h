/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#pragma once

// Temporary integration-testing aid for USB host MIDI: shows the host port
// table and the most recent raw packet on the Device screen and logs SMC
// fader and dropped-packet events to the debug UART. Set to 0 to compile
// out all of this instrumentation. Disabled now that the unpowered USB host
// experiment has passed initial bench verification; re-enable for future
// integration debugging.
#define ENABLE_USB_MIDI_DEBUG 0