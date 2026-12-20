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
// fader and dropped-packet events to the debug UART.
//
// Disabled by default in Release/NDEBUG builds so shipped firmware carries
// none of this instrumentation. Enabled in Debug builds for integration
// testing. Force it on for any build with
// -DENABLE_USB_MIDI_DEBUG=1 (e.g. via add_compile_definitions).
#ifndef ENABLE_USB_MIDI_DEBUG
#if defined(NDEBUG)
#define ENABLE_USB_MIDI_DEBUG 0
#else
#define ENABLE_USB_MIDI_DEBUG 1
#endif
#endif