/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 *
 * Inherited BSD-licensed material remains BSD-3-Clause.
 * New original contributions by xiphonics, inc. are GPL-3.0-only.
 * Previously granted BSD permissions are preserved. See LICENSING.md.
 */

#include "advSystem.h"
#include "Adapters/adv/audio/advAudio.h"
#include "Adapters/adv/filesystem/advFileSystem.h"
#include "Adapters/adv/gui/GUIFactory.h"
#include "Adapters/adv/midi/advMidiService.h"
#include "Adapters/adv/system/advSamplePool.h"
#include "Adapters/adv/timer/advTimer.h"
#include "Application/Model/Config.h"
#include "Application/Player/SyncMaster.h"
#include "BatteryGauge.h"
#include "System/System/DeviceIdentity.h"
#include "advUsbRoleManager.h"
#include "assets/error_bitmaps.h"
#include "charger.h"
#include "critical_error_message.h"
#include "input.h"
#include "platform.h"
#include "rng.h"
#include "rtc.h"
#include "tim.h"
#include "tlv320aic3204.h"
#include <assert.h>
#include <fcntl.h>
#include <memory.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

EventManager *advSystem::eventManager_ = NULL;
bool advSystem::invert_ = false;
int advSystem::lastBattLevel_ = 100;
unsigned int advSystem::lastBeatCount_ = 0;

int advSystem::MainLoop() {

  eventManager_->InstallMappings();
  return eventManager_->MainLoop();
};

void advSystem::Boot() {

  // Start high resolution timer
  HAL_TIM_Base_Start(&htim2);

  // Install System
  __attribute__((
      section(".DATA_RAM"))) static char systemMemBuf[sizeof(advSystem)];
  System::Install(new (systemMemBuf) advSystem());

  // Install GUI Factory
  __attribute__((
      section(".DATA_RAM"))) static char guiMemBuf[sizeof(GUIFactory)];
  I_GUIWindowFactory::Install(new (guiMemBuf) GUIFactory());

  // Install Timers
  __attribute__((
      section(".DATA_RAM"))) static char timerMemBuf[sizeof(advTimerService)];
  TimerService::GetInstance()->Install(new (timerMemBuf) advTimerService());

  // Handle wake up - needs to happen before we turn display on!
  const bool standbyFlag = __HAL_PWR_GET_FLAG(PWR_FLAG_SB);
  const uint32_t wakeFlags = PWR->WKUPFR;
  const bool rtcWakeFlag = __HAL_RTC_WAKEUPTIMER_GET_FLAG(&hrtc, RTC_FLAG_WUTF);

  if (standbyFlag) {
    // Always deactivate the timer, if it's not enabled this has no effect
    HAL_RTCEx_DeactivateWakeUpTimer(&hrtc);
    // Determine actual source
    if (wakeFlags & PWR_WKUPFR_WKUPF2) {
      Trace::Log("POWERON", "Woke up from power button");
    } else if (rtcWakeFlag) {
      Trace::Log("POWERON", "Woke up from RTC - back to sleep");
      powerOff();
    } else {
      Trace::Log("POWERON", "Woke up from unknown source");
    }
  } else {
    Trace::Log("POWERON", "Woke up from deep sleep");
  }

  // Install FileSystem
  __attribute__((
      section(".DATA_RAM"))) static char fsMemBuf[sizeof(advFileSystem)];
  FileSystem::Install(new (fsMemBuf) advFileSystem());

  // Backlight must be on before any early error screens (e.g. missing SD card)
  HAL_TIM_PWM_Start(&htim13, TIM_CHANNEL_1);

  // First check for SDCard
  auto fs = FileSystem::GetInstance();
  if (!fs->exists("/")) {
    Trace::Log("PICOTRACKERSYSTEM", "SDCARD MISSING!!\n");
    critical_sdcard_missing_message(DEFAULT_ERROR_MESSAGE_DELAY_SEC);
  }

  // Install MIDI
  // **NOTE**: MIDI install MUST happen before Audio install because it triggers
  // reading config file and config file needs to have MidiService already
  // installed in order to apply midi settings read from the config file
  __attribute__((
      section(".DATA_RAM"))) static char midiMemBuf[sizeof(advMidiService)];
  MidiService::Install(new (midiMemBuf) advMidiService());

  // Install Sound
  AudioSettings hint;
  hint.bufferSize_ = 1024;
  hint.preBufferCount_ = 8;
  __attribute__((
      section(".DATA_RAM"))) static char audioMemBuf[sizeof(advAudio)];
  Audio::Install(new (audioMemBuf) advAudio(hint));

  // Install SamplePool
  static char samplePoolMemBuf[sizeof(advSamplePool)];
  SamplePool::Install(new (samplePoolMemBuf) advSamplePool());

  // Clear sticky wake flags so a later software reboot is not mistaken for a
  // standby/RTC wake.
  __HAL_RTC_WAKEUPTIMER_CLEAR_FLAG(&hrtc, RTC_FLAG_WUTF);
  PWR->WKUPCR = 0xFFFFFFFFU;
  __HAL_PWR_CLEAR_FLAG(PWR_FLAG_SB);
  __HAL_PWR_CLEAR_FLAG(PWR_FLAG_WU);

  // Configure the battery fuel gauge - will only update if ITPOR bit is set
  configureBatteryGauge();
  configureCharger();
  if (!advUsbRoleManagerInit()) {
    Trace::Error("USBROLE: detector init failed");
    (void)setHostPowerEnabled(false);
  } else {
    // Apply the same policy as the USB task: boost only for a host cable
    // role with the USB host power setting on. The persisted config is
    // already loaded here because MidiService and Audio installation above
    // construct Config before this point.
    const bool hostPowerRequested =
        advUsbStatusIsHost(advUsbRoleManagerGetStatus()) &&
        Config::GetInstance()->IsUsbHostPowerEnabled();
    const bool applied = setHostPowerEnabled(hostPowerRequested);
    Trace::Log("USBROLE", "boot host power policy requested=%u applied=%u",
               hostPowerRequested ? 1u : 0u, applied ? 1u : 0u);
  }

  eventManager_ = I_GUIWindowFactory::GetInstance()->GetEventManager();
  eventManager_->Init();
};

void advSystem::Shutdown() { delete Audio::GetInstance(); };

unsigned long advSystem::GetClock() { return xTaskGetTickCount(); }

void advSystem::GetBatteryState(BatteryState &state) {
  auto soc = getBatterySOC();
  state.voltage_mv = getBatteryVoltage();
  state.temperature_c = getBatteryTemperature();
  ChargingStatus status = getChargingStatus();

  state.charging = (status == PRE_CHARGE || status == FAST_CHARGE);
  if (soc < 0) {
    state.error = true;
  } else {
    state.percentage = soc;
    state.error = false;
  }
}

void advSystem::SetDisplayBrightness(unsigned char value) {
  platform_brightness(value);
}

void advSystem::Sleep(int millisec) {
  //	if (millisec>0)
  //		assert(0) ;
}

void advSystem::PostQuitMessage() { eventManager_->PostQuitMessage(); }

unsigned int advSystem::GetMemoryUsage() { return 0; }

void advSystem::PowerDown() { powerOff(); }

void advSystem::SystemPutChar(int c) {
  HAL_UART_Transmit(&DEBUG_UART, (uint8_t *)&c, 1, 0x000F);
}

uint32_t advSystem::GetRandomNumber() {
  if (!randomSeeded_) {
    if (HAL_RNG_GenerateRandomNumber(&hrng, &randomState_) != HAL_OK ||
        randomState_ == 0) {
      Trace::Error("Error seeding random number generator");
      randomState_ = 0x6D2B79F5U;
    }
    randomSeeded_ = true;
  }

  randomState_ ^= randomState_ << 13;
  randomState_ ^= randomState_ >> 17;
  randomState_ ^= randomState_ << 5;
  return randomState_;
}

uint32_t advSystem::GetDeviceIdentitySeed() {
  return DeviceIdentity::SeedFromUidWords(HAL_GetUIDw0(), HAL_GetUIDw1(),
                                          HAL_GetUIDw2());
}

void advSystem::SystemBootloader() { platform_bootloader(); }

void advSystem::SystemReboot() { platform_reboot(); }

uint32_t advSystem::Micros() { return micros(); }

uint32_t advSystem::Millis() { return millis(); }
