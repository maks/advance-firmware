#include "System/Profiler/StreamingPerf.h"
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

#include "Adapters/adv/audio/record.h"
#include "Adapters/adv/midi/advMidiService.h"
#include "Adapters/adv/system/advUsbRoleManager.h"
#include "Adapters/adv/system/assets/error_bitmaps.h"
#include "Adapters/adv/system/charger.h"
#include "Adapters/adv/system/critical_error_message.h"
#include "Adapters/adv/system/input.h"
#include "Adapters/adv/usb/usb_utils.h"
#include "Application/Application.h"
#include "Application/Model/Config.h"
#include "Application/Model/UsbHostPowerPolicy.h"
#include "Services/Midi/MidiService.h"
#include "System/Console/nanoprintf.h"
#include "advEventManager.h"
#include "advGUIWindowImp.h"
#include "etl/map.h"
#include "platform.h"
#include "tim.h"
#include "timers.h"
#include "tlv320aic3204.h"
#include "tusb.h"
#include <UIFramework/SimpleBaseClasses/EventManager.h>

#ifdef SERIAL_REPL
#include "SerialDebugUI.h"
#endif

#include "advRemoteUI.h"

bool advEventManager::finished_ = false;
bool advEventManager::redrawing_ = false;
uint16_t advEventManager::buttonMask_ = 0;

bool advEventManager::isRepeating_ = false;
unsigned long advEventManager::time_ = 0;
unsigned int advEventManager::keyRepeat_ = 25;
unsigned int advEventManager::keyDelay_ = 500;
unsigned int advEventManager::keyKill_ = 5;
// repeating_timer_t advEventManager::timer_ =    repeating_timer_t();
static TimerHandle_t timer;
static StaticTimer_t timerBuffer;
#ifdef RTOS_STATS
static TimerHandle_t timerStats;
static StaticTimer_t timerStatsBuffer;
#endif

#ifdef SERIAL_REPL
SerialDebugUI advEventManager::serialDebugUI_ = SerialDebugUI();
char advEventManager::inBuffer[INPUT_BUFFER_SIZE] = {0};
#endif

QueueHandle_t eventQueue;
static uint8_t g_eventQueueStorage[EVENT_QUEUE_LENGTH * EVENT_QUEUE_ITEM_SIZE];

namespace {
constexpr TickType_t kUsbRoleSwitchDebounceTicks = pdMS_TO_TICKS(150);
constexpr uint32_t kUsbRoleManagerPollMs = 200;
constexpr TickType_t kUsbRoleSwitchRetryTicks = pdMS_TO_TICKS(250);
constexpr TickType_t kUsbHostPowerRetryTicks = pdMS_TO_TICKS(1500);
constexpr uint8_t kUsbRhport = 0u;
constexpr uint32_t kUsbOtgFsResetHoldDelayMs = 1u;
constexpr uint32_t kUsbOtgFsResetReleaseDelayMs = 1u;

enum class UsbStackMode : uint8_t {
  disconnected = 0,
  device = 1,
  host = 2,
};

struct UsbRoleSwitchController {
  UsbStackMode activeMode;
  UsbStackMode pendingDesiredMode;
  TickType_t desiredChangedAtTick;
  TickType_t lastTransitionAttemptTick;
  TickType_t lastHostPowerAttemptTick;
  // Last successfully applied charger state, kept separate from the
  // requested policy. A failed write never counts as applied.
  UsbHostPowerPolicy::AppliedState appliedHostPower;
  bool hostPowerBoostEnableFailed;
  bool hostPowerBoostDisableFailed;
  // Latched per-connection power policy; released on detach.
  UsbHostPowerPolicy::Session powerSession;
  bool desiredModePending;
};

const char *usbStackModeToString(UsbStackMode mode) {
  switch (mode) {
  case UsbStackMode::device:
    return "device";
  case UsbStackMode::host:
    return "host";
  case UsbStackMode::disconnected:
  default:
    return "disconnected";
  }
}

UsbStackMode detectActiveUsbStackMode() {
  if (usbHostModeActive()) {
    return UsbStackMode::host;
  }
  if (tud_inited()) {
    return UsbStackMode::device;
  }
  return UsbStackMode::disconnected;
}

UsbStackMode desiredUsbStackMode() {
  const AdvUsbTypeCStatus *status = advUsbRoleManagerGetStatus();
  if (advUsbStatusIsHost(status)) {
    return UsbStackMode::host;
  }
  return UsbStackMode::device;
}

UsbRoleSwitchController makeUsbRoleSwitchController() {
  const UsbStackMode activeMode = detectActiveUsbStackMode();
  // Early boot applies a charger state through setHostPowerEnabled(); start
  // from that confirmed state when it exists, otherwise from unknown until
  // this controller applies and confirms a known state.
  UsbHostPowerPolicy::AppliedState appliedHostPower =
      UsbHostPowerPolicy::AppliedState::Unknown;
  if (chargerHostPowerStateIsKnown()) {
    appliedHostPower = chargerHostPowerStateEnabled()
                           ? UsbHostPowerPolicy::AppliedState::On
                           : UsbHostPowerPolicy::AppliedState::Off;
  }
  return UsbRoleSwitchController{
      .activeMode = activeMode,
      .pendingDesiredMode = activeMode,
      .desiredChangedAtTick = xTaskGetTickCount(),
      .lastTransitionAttemptTick = 0,
      .lastHostPowerAttemptTick = 0,
      .appliedHostPower = appliedHostPower,
      .hostPowerBoostEnableFailed = false,
      .hostPowerBoostDisableFailed = false,
      .powerSession = {.active = false, .latchedEnabled = false},
      .desiredModePending = false,
  };
}

void hardResetUsbOtgFsController() {
  __HAL_RCC_USB_OTG_FS_FORCE_RESET();
  HAL_Delay(kUsbOtgFsResetHoldDelayMs);
  __HAL_RCC_USB_OTG_FS_RELEASE_RESET();
  HAL_Delay(kUsbOtgFsResetReleaseDelayMs);
}

bool transitionUsbStackToHost() {
  if (tud_inited() && !tud_deinit(kUsbRhport)) {
    Trace::Error("USBROLE: failed to deinit TinyUSB device stack");
    return false;
  }

  resetUSBMidiSoftwareState();
  hardResetUsbOtgFsController();

  const tusb_rhport_init_t hostInit = {
      .role = TUSB_ROLE_HOST,
      .speed = TUSB_SPEED_AUTO,
  };
  if (!tusb_init(kUsbRhport, &hostInit)) {
    Trace::Error("USBROLE: failed to init TinyUSB host stack");
    return false;
  }

  suppressDwc2OtgInt();
  Trace::Log("USBROLE", "TinyUSB host stack init ok");
  return true;
}

bool transitionUsbStackToDisconnected() {
  if (tuh_inited() && !tuh_deinit(kUsbRhport)) {
    Trace::Error("USBROLE: failed to deinit TinyUSB host stack");
    return false;
  }

  if (tud_inited() && !tud_deinit(kUsbRhport)) {
    Trace::Error("USBROLE: failed to deinit TinyUSB device stack");
    return false;
  }

  resetUSBMidiSoftwareState();
  hardResetUsbOtgFsController();
  return true;
}

bool transitionUsbStackToDevice() {
  if (tuh_inited() && !tuh_deinit(kUsbRhport)) {
    Trace::Error("USBROLE: failed to deinit TinyUSB host stack");
    return false;
  }

  resetUSBMidiSoftwareState();
  hardResetUsbOtgFsController();

  const tusb_rhport_init_t deviceInit = {
      .role = TUSB_ROLE_DEVICE,
      .speed = TUSB_SPEED_AUTO,
  };
  if (!tusb_init(kUsbRhport, &deviceInit)) {
    Trace::Error("USBROLE: failed to init TinyUSB device stack");
    return false;
  }

  return true;
}

void serviceUsbRoleSwitchController(UsbRoleSwitchController &controller) {
  // Publish a task-safe snapshot of the power state for the Devices screen.
  const auto publishPowerStatus = [&controller]() {
    const UsbHostPowerStatus status = {
        .policyRequested = UsbHostPowerPolicy::GetRequested(),
        .appliedKnown = (controller.appliedHostPower !=
                         UsbHostPowerPolicy::AppliedState::Unknown),
        .appliedOn = (controller.appliedHostPower ==
                      UsbHostPowerPolicy::AppliedState::On),
        .boostEnableFailed = controller.hostPowerBoostEnableFailed,
        .boostDisableFailed = controller.hostPowerBoostDisableFailed,
    };
    usbHostRecordPowerStatus(status);
  };

  controller.activeMode = detectActiveUsbStackMode();
  // The desired stack mode follows the cable role only; the boost policy is
  // applied separately below.
  const UsbStackMode desiredMode = desiredUsbStackMode();
  const bool cableIsHost = (desiredMode == UsbStackMode::host);

  // Latch the requested power policy when a host session starts and retain
  // it through enumeration and any retry for that attachment. Release it on
  // detach so the device-mode path keeps boost off with charging available.
  if (cableIsHost && !controller.powerSession.active) {
    UsbHostPowerPolicy::SessionBegin(controller.powerSession,
                                     UsbHostPowerPolicy::GetRequested());
    Trace::Log("USBROLE", "host session start latched power=%u",
               controller.powerSession.latchedEnabled ? 1u : 0u);
  } else if (!cableIsHost && controller.powerSession.active) {
    Trace::Log("USBROLE", "host session end releasing latched power");
    UsbHostPowerPolicy::SessionEnd(controller.powerSession);
  }

  const bool desiredBoost =
      UsbHostPowerPolicy::SessionBoostDesired(controller.powerSession);

  // Apply the charger state the policy requests. Returns true once the
  // applied state matches the policy so callers may proceed. Retries reuse
  // the existing interval so the charger is not written or logged on every
  // USB task iteration.
  const auto syncHostPower = [&controller, desiredBoost,
                              &publishPowerStatus]() -> bool {
    if (UsbHostPowerPolicy::MatchesDesired(controller.appliedHostPower,
                                           desiredBoost)) {
      // A previously failed attempt is stale once the applied state matches
      // the policy again (for example, after a detach released the session).
      if (controller.hostPowerBoostEnableFailed ||
          controller.hostPowerBoostDisableFailed) {
        controller.hostPowerBoostEnableFailed = false;
        controller.hostPowerBoostDisableFailed = false;
        usbHostSetStartupFailed(false);
      }
      return true;
    }

    const TickType_t tick = xTaskGetTickCount();
    if ((controller.lastHostPowerAttemptTick != 0) &&
        ((tick - controller.lastHostPowerAttemptTick) <
         kUsbHostPowerRetryTicks)) {
      return false;
    }

    if (!setHostPowerEnabled(desiredBoost)) {
      controller.lastHostPowerAttemptTick = xTaskGetTickCount();
      controller.hostPowerBoostEnableFailed = desiredBoost;
      controller.hostPowerBoostDisableFailed = !desiredBoost;
      usbHostSetStartupFailed(desiredBoost);
      Trace::Error("USBROLE: charger write failed host power=%u "
                   "enable_failed=%u disable_failed=%u",
                   desiredBoost ? 1u : 0u,
                   controller.hostPowerBoostEnableFailed ? 1u : 0u,
                   controller.hostPowerBoostDisableFailed ? 1u : 0u);
      logHostPowerDiagnostics(desiredBoost ? "host-enable"
                                           : "host-disable-fail");
      return false;
    }

    controller.lastHostPowerAttemptTick = 0;
    controller.appliedHostPower = desiredBoost
                                      ? UsbHostPowerPolicy::AppliedState::On
                                      : UsbHostPowerPolicy::AppliedState::Off;
    controller.hostPowerBoostEnableFailed = false;
    controller.hostPowerBoostDisableFailed = false;
    usbHostSetStartupFailed(false);
    Trace::Log("USBROLE", "host power %s applied", desiredBoost ? "on" : "off");
    logHostPowerDiagnostics(desiredBoost ? "host-enable" : "host-disable");
    return true;
  };

  // Clear pending work when the cable role changed: a detach during the
  // debounce interval or a power retry cancels that host attempt.
  if (controller.desiredModePending &&
      (controller.pendingDesiredMode != desiredMode)) {
    Trace::Log("USBROLE", "usb_task role change cancels pending %s",
               usbStackModeToString(controller.pendingDesiredMode));
    controller.desiredModePending = false;
    controller.lastTransitionAttemptTick = 0;
  }

  const TickType_t now = xTaskGetTickCount();

  if (desiredMode == controller.activeMode) {
    // Steady state: keep the applied charger state matching the policy, but
    // never start a stack transition.
    (void)syncHostPower();
    controller.desiredModePending = false;
    controller.lastTransitionAttemptTick = 0;
    publishPowerStatus();
    return;
  }

  if (!controller.desiredModePending) {
    controller.pendingDesiredMode = desiredMode;
    controller.desiredChangedAtTick = now;
    controller.lastTransitionAttemptTick = 0;
    controller.desiredModePending = true;
    Trace::Log("USBROLE", "usb_task debounce start active=%s desired=%s",
               usbStackModeToString(controller.activeMode),
               usbStackModeToString(desiredMode));
    publishPowerStatus();
    return;
  }

  // Pre-host preparation is tied to the pending stack transition, not to
  // the boost state: an intentional boost-off must not cause a
  // disconnect/restart loop.
  if ((controller.pendingDesiredMode == UsbStackMode::host) &&
      (controller.activeMode == UsbStackMode::device)) {
    Trace::Log("USBROLE", "usb_task prepare host active=%s",
               usbStackModeToString(controller.activeMode));
    if (!transitionUsbStackToDisconnected()) {
      return;
    }
    controller.activeMode = detectActiveUsbStackMode();
    controller.lastTransitionAttemptTick = 0;
    publishPowerStatus();
    return;
  }

  if ((now - controller.desiredChangedAtTick) < kUsbRoleSwitchDebounceTicks) {
    publishPowerStatus();
    return;
  }

  // Apply the requested charger state before the stack transition. For
  // unpowered host mode this requires a successful boost-off write before
  // the host stack starts; an unknown state is applied and confirmed here.
  if (!syncHostPower()) {
    publishPowerStatus();
    return;
  }

  if ((desiredMode == UsbStackMode::host) &&
      !UsbHostPowerPolicy::HostStartupAllowed(controller.appliedHostPower,
                                              desiredBoost)) {
    return;
  }

  if ((controller.lastTransitionAttemptTick != 0) &&
      ((now - controller.lastTransitionAttemptTick) <
       kUsbRoleSwitchRetryTicks)) {
    return;
  }

  controller.lastTransitionAttemptTick = now;
  Trace::Log("USBROLE", "usb_task transition active=%s desired=%s boost=%u",
             usbStackModeToString(controller.activeMode),
             usbStackModeToString(desiredMode), desiredBoost ? 1u : 0u);

  const bool switched = (desiredMode == UsbStackMode::host)
                            ? transitionUsbStackToHost()
                            : transitionUsbStackToDevice();
  if (!switched) {
    return;
  }

  controller.activeMode = detectActiveUsbStackMode();
  Trace::Log("USBROLE", "usb_task transition result active=%s desired=%s",
             usbStackModeToString(controller.activeMode),
             usbStackModeToString(desiredMode));
  if (controller.activeMode == desiredMode) {
    controller.desiredModePending = false;
    controller.lastTransitionAttemptTick = 0;
  }
  publishPowerStatus();
}
} // namespace

#ifdef SERIAL_REPL
#define INPUT_BUFFER_SIZE 80
char inBuffer[INPUT_BUFFER_SIZE];
#endif

/* configUSE_STATIC_ALLOCATION is set to 1, so the application must provide an
 * implementation of vApplicationGetIdleTaskMemory() to provide the memory that
 * is used by the Idle task. */
void vApplicationGetIdleTaskMemory(StaticTask_t **ppxIdleTaskTCBBuffer,
                                   StackType_t **ppxIdleTaskStackBuffer,
                                   uint32_t *pulIdleTaskStackSize) {
  /* If the buffers to be provided to the Idle task are declared inside this
   * function then they must be declared static - otherwise they will be
   * allocated on the stack and so not exists after this function exits. */
  static StaticTask_t xIdleTaskTCB;
  static StackType_t uxIdleTaskStack[configMINIMAL_STACK_SIZE];

  /* Pass out a pointer to the StaticTask_t structure in which the Idle
   * task's state will be stored. */
  *ppxIdleTaskTCBBuffer = &xIdleTaskTCB;

  /* Pass out the array that will be used as the Idle task's stack. */
  *ppxIdleTaskStackBuffer = uxIdleTaskStack;

  /* Pass out the size of the array pointed to by *ppxIdleTaskStackBuffer.
   * Note that, as the array is necessarily of type StackType_t,
   * configMINIMAL_STACK_SIZE is specified in words, not bytes. */
  *pulIdleTaskStackSize = configMINIMAL_STACK_SIZE;
}
/*-----------------------------------------------------------*/

/* configUSE_STATIC_ALLOCATION is set to 1, so the application must provide an
 * implementation of vApplicationGetIdleTaskMemory() to provide the memory that
 * is used by the Idle task. */
void vApplicationGetPassiveIdleTaskMemory(
    StaticTask_t **ppxPassiveIdleTaskTCBBuffer,
    StackType_t **ppxPassiveIdleTaskStackBuffer,
    uint32_t *pulPassiveIdleTaskStackSize, BaseType_t xPassiveIdleTaskIndex) {
  /* If the buffers to be provided to the Idle task are declared inside this
   * function then they must be declared static - otherwise they will be
   * allocated on the stack and so not exists after this function exits. */
  static StaticTask_t xPassiveIdleTaskTCB;
  static StackType_t uxPassiveIdleTaskStack[configMINIMAL_STACK_SIZE];

  /* Pass out a pointer to the StaticTask_t structure in which the Idle
   * task's state will be stored. */
  *ppxPassiveIdleTaskTCBBuffer = &xPassiveIdleTaskTCB;

  /* Pass out the array that will be used as the Idle task's stack. */
  *ppxPassiveIdleTaskStackBuffer = uxPassiveIdleTaskStack;

  /* Pass out the size of the array pointed to by *ppxIdleTaskStackBuffer.
   * Note that, as the array is necessarily of type StackType_t,
   * configMINIMAL_STACK_SIZE is specified in words, not bytes. */
  *pulPassiveIdleTaskStackSize = configMINIMAL_STACK_SIZE;
}
/*-----------------------------------------------------------*/

/**
 * @brief This is to provide the memory that is used by the RTOS daemon/time
 * task.
 *
 * If configUSE_STATIC_ALLOCATION is set to 1, so the application must provide
 * an implementation of vApplicationGetTimerTaskMemory() to provide the memory
 * that is used by the RTOS daemon/time task.
 */
void vApplicationGetTimerTaskMemory(StaticTask_t **ppxTimerTaskTCBBuffer,
                                    StackType_t **ppxTimerTaskStackBuffer,
                                    uint32_t *pulTimerTaskStackSize) {
  /* If the buffers to be provided to the Timer task are declared inside this
   * function then they must be declared static - otherwise they will be
   * allocated on the stack and so not exists after this function exits. */
  static StaticTask_t xTimerTaskTCB;
  static StackType_t uxTimerTaskStack[configTIMER_TASK_STACK_DEPTH];

  /* Pass out a pointer to the StaticTask_t structure in which the Idle
   * task's state will be stored. */
  *ppxTimerTaskTCBBuffer = &xTimerTaskTCB;

  /* Pass out the array that will be used as the Timer task's stack. */
  *ppxTimerTaskStackBuffer = uxTimerTaskStack;

  /* Pass out the size of the array pointed to by *ppxTimerTaskStackBuffer.
   * Note that, as the array is necessarily of type StackType_t,
   * configMINIMAL_STACK_SIZE is specified in words, not bytes. */
  *pulTimerTaskStackSize = configTIMER_TASK_STACK_DEPTH;
}

extern "C" void vApplicationIdleHook(void) {
  static uint32_t idleCounter = 0;
  if (++idleCounter % 10000 == 0) {
    Trace::Debug("Idle task alive\n");
  }
}

extern "C" void vApplicationStackOverflowHook(TaskHandle_t xTask,
                                              char *pcTaskName) {
  UNUSED(xTask);
  Trace::Error("RTOS stack overflow in task: %s", pcTaskName);

  // Use static buffers to avoid using the actively overflowing stack
  static char detailLine[33];
  static const char *detailLines[1];

  detailLines[0] = detailLine;

  // pcTaskName itself might be pointing to corrupted memory because of the
  // overflow
  npf_snprintf(detailLine, sizeof(detailLine), "Task: %.25s", pcTaskName);

  critical_error_message(&g_deadBitmap, "Stack Overflow", detailLines, 1,
                         DEFAULT_ERROR_MESSAGE_DELAY_SEC);

  taskDISABLE_INTERRUPTS();
  for (;;) {
  }
}

#ifdef RTOS_STATS
// Declared in FreeRTOSConfig.h
uint32_t GetRuntimeCounterValue(void) { return __HAL_TIM_GET_COUNTER(&htim2); }
#define MAX_TASKS 10
static TaskStatus_t pxTaskStatusArray[MAX_TASKS];
static TaskStatus_t pxTaskStatusArrayPrev[MAX_TASKS];
static etl::map<etl::string<20>, unsigned long, MAX_TASKS> stats{};
static unsigned long prevRuntime = 0;
void timerStatsHandler(TimerHandle_t xTimer) {
  UNUSED(xTimer);

  volatile UBaseType_t uxArraySize, x;
  unsigned long ulTotalRunTime, ulStatsAsPercentage, deltaPercentage = 0;

  //   Take a snapshot of the number of tasks in case it changes while this
  //     function is executing.
  uxArraySize = uxTaskGetNumberOfTasks();
  // Generate raw status information about each task.
  uxArraySize =
      uxTaskGetSystemState(pxTaskStatusArray, uxArraySize, &ulTotalRunTime);

  // For percentage calculations.
  ulTotalRunTime /= 100UL;
  //  Avoid divide by zero errors.

  Trace::Debug("%-16s %12s %12s %12s %12s", "Name", "time", "life", "5sec",
               "stack high watermark");
  if (ulTotalRunTime > 0) {
    // For each populated position in the pxTaskStatusArray array,
    // format the raw data as human readable ASCII data.
    for (uint32_t x = 0; x < uxArraySize; x++) {
      if (stats.contains(pxTaskStatusArray[x].pcTaskName)) {
        unsigned long runtimeDelta = ulTotalRunTime - prevRuntime;
        if (runtimeDelta > 0) {
          deltaPercentage = (pxTaskStatusArray[x].ulRunTimeCounter -
                             stats[pxTaskStatusArray[x].pcTaskName]) /
                            runtimeDelta;
        } else {
          deltaPercentage = 0;
        }
      } else {
        deltaPercentage = 0;
      };
      stats[pxTaskStatusArray[x].pcTaskName] =
          pxTaskStatusArray[x].ulRunTimeCounter;

      //       What percentage of the total run time has the task used?
      //         This will always be rounded down to the nearest integer.
      //         ulTotalRunTimeDiv100 has already been divided by 100.
      ulStatsAsPercentage =
          pxTaskStatusArray[x].ulRunTimeCounter / ulTotalRunTime;
      Trace::Debug("%-16s %12lu %11lu%% %11lu%% %12lu",
                   pxTaskStatusArray[x].pcTaskName,
                   pxTaskStatusArray[x].ulRunTimeCounter, ulStatsAsPercentage,
                   deltaPercentage, pxTaskStatusArray[x].usStackHighWaterMark);
    }
    prevRuntime = ulTotalRunTime;
  }

  size_t minEver = xPortGetMinimumEverFreeHeapSize();
  Trace::Debug("Min ever FreeRTOS heap free: %u bytes", (unsigned)minEver);

  size_t freeHeap = xPortGetFreeHeapSize();
  Trace::Debug("FreeRTOS heap free: %u bytes", (unsigned)freeHeap);
}
#endif

// timer callback at a rate of PICO_CLOCK_HZ
void timerHandler(TimerHandle_t xTimer) {
  UNUSED(xTimer);
  Event ev(CLOCK);
  xQueueSend(eventQueue, &ev, 0);
}

uint32_t readFromUSBCDC(char *buf, uint32_t len) {
  uint32_t count = 0;
  if (tud_inited() && tud_cdc_available()) {
    count = tud_cdc_read(buf, len);
  }
  return count;
}

void ProcessEvent(void *) {
  uint32_t previousDispatch = 0;
  Event event(EventType::LAST);
  for (;;) {
    if (xQueueReceive(eventQueue, &event, portMAX_DELAY) == pdTRUE) {
      const uint32_t now = DWT->CYCCNT;
      if (previousDispatch != 0) {
        StreamingPerfScope::Record(streamingPerf.uiGap, now - previousDispatch);
      }
      previousDispatch = now;
      if (event.type_ == BUTTON_CHANGE) {
        StreamingPerfScope::Record(streamingPerf.inputQueueWait,
                                   now - event.queuedCycles_);
      }
      StreamingPerfScope perf(streamingPerf.uiDispatch);
      advGUIWindowImp::ProcessEvent(event);
      if (event.type_ == BUTTON_CHANGE) {
        StreamingPerfScope::Record(streamingPerf.inputDispatchLatency,
                                   DWT->CYCCNT - event.queuedCycles_);
      }
    }
  }
}

void USBDevice(void *) {
  UsbRoleSwitchController controller = makeUsbRoleSwitchController();
  UBaseType_t taskPriority = tskIDLE_PRIORITY + 2;
  TickType_t lastRoleServiceTick = xTaskGetTickCount();
  for (;;) {
    // The FUSB303 interrupt event can be dropped when the UI event queue is
    // full, which would otherwise leave the cable role stale and keep a
    // released host session (and its latched power) stuck. The FUSB303 keeps
    // its interrupt asserted until cleared, so this periodic refresh also
    // recovers missed edges.
    const TickType_t roleTick = xTaskGetTickCount();
    if ((roleTick - lastRoleServiceTick) >=
        pdMS_TO_TICKS(kUsbRoleManagerPollMs)) {
      lastRoleServiceTick = roleTick;
      advUsbRoleManagerService();
    }
    serviceUsbRoleSwitchController(controller);
    // Device isochronous packets must be re-armed ahead of mixer preparation
    // (priority 6). Host/disconnected modes retain their existing priority.
    const UBaseType_t desiredPriority = tud_inited() ? 7 : tskIDLE_PRIORITY + 2;
    if (desiredPriority != taskPriority) {
      taskPriority = desiredPriority;
      vTaskPrioritySet(nullptr, taskPriority);
    }
    handleUSBInterrupts();
    pumpUSBMidiTxQueue();
  }
}

advEventManager::advEventManager() {}

advEventManager::~advEventManager() {}

bool advEventManager::Init() {
  EventManager::Init();

  eventQueue = xQueueCreateStatic(EVENT_QUEUE_LENGTH, EVENT_QUEUE_ITEM_SIZE,
                                  g_eventQueueStorage, &eventQueueBuffer);
  if (eventQueue == nullptr) {
    Trace::Error("Failed to create event queue");
    return false;
  }

#ifdef RTOS_STATS
  timerStats =
      xTimerCreateStatic("StatsTimer", 5000 / portTICK_PERIOD_MS, pdTRUE,
                         (void *)0, timerStatsHandler, &timerStatsBuffer);
  xTimerStart(timerStats, 100);
#endif

  // TODO: fix this, there is a timer service that should be used. Also all of
  // this keyRepeat logic is already implemented in the eventdispatcher
  // Application/Commands/EventDispatcher.cpp
  //  add_repeating_timer_ms(1, timerHandler, NULL, &timer_);
  timer =
      xTimerCreateStatic(/* Just a text name, not used by the RTOS kernel. */
                         "advTimer",
                         /* The timer period in ticks, must be greater than
                         0.
                          */
                         PICO_CLOCK_INTERVAL, // PICO_CLOCK_HZ timer for
                                              // timeHandler to create UI redraw
                                              // events

                         /* The timers will auto-reload themselves when they
                          * expire.
                          */
                         pdTRUE,
                         /* The ID is used to store a count of the number of
                            times the timer has expired, which is initialised
                            to 0. */
                         (void *)0,
                         /* Each timer calls the same callback when it
                         expires.
                          */
                         timerHandler, &timerBuffer);

  if (xTimerStart(timer, pdMS_TO_TICKS(100)) != pdPASS) {
    Trace::Error("Failed to start timer");
    return false;
  } else {
    Trace::Debug("Timer started with period: %d ticks", PICO_CLOCK_INTERVAL);
    return true;
  }
}

int advEventManager::MainLoop() {
  int loops = 0;
  int events = 0;

  static StackType_t InputEventsStack[2000];
  static StaticTask_t InputEventsTCB;
  xTaskCreateStatic(ProcessInputEvent, "InEvent", 2000, NULL, 2,
                    InputEventsStack, &InputEventsTCB);

  static StackType_t SerialInputStack[1000];
  static StaticTask_t SerialInputTCB;
  xTaskCreateStatic(ProcessSerialInputEvent, "SerialInEvent", 1000, NULL, 2,
                    SerialInputStack, &SerialInputTCB);

  static StackType_t ProcessEventStack[2048];
  static StaticTask_t ProcessEventTCB;
  xTaskCreateStatic(ProcessEvent, "ProcEvent", 2048, NULL, 1, ProcessEventStack,
                    &ProcessEventTCB);

  RecordHandle = xTaskCreateStatic(Record, "Record", 1000, NULL, 1, RecordStack,
                                   &RecordTCB);

  static StackType_t USBDeviceStack[2048];
  static StaticTask_t USBDeviceTCB;
  xTaskCreateStatic(USBDevice, "USB Device", 2048, NULL, tskIDLE_PRIORITY + 2,
                    USBDeviceStack, &USBDeviceTCB);

  vTaskStartScheduler();
  // we never get here

  // TODO: HW Shutdown
  return 0;
}

void advEventManager::PostQuitMessage() {
  // Trace:Log("EVENT", "quit");
  finished_ = true;
}

int advEventManager::GetKeyCode(const char *name) { return -1; }

void advEventManager::ProcessSerialInputEvent(void *) {
  MidiService *midiService = MidiService::GetInstance();
  bool remoteUIConnected = false;
  for (;;) {
#ifdef SERIAL_REPL
    // Process serial debug input
    serialDebugUI_.readSerialIn(inBuffer, INPUT_BUFFER_SIZE);
#endif

    bool newRemoteUIConnected = tud_cdc_connected();
    if (newRemoteUIConnected && !remoteUIConnected) {
      Event ev(REDRAW);
      xQueueSend(eventQueue, &ev, 0);
    }
    remoteUIConnected = newRemoteUIConnected;

    // Process UART input for remote UI if enabled
    char uartBuffer[16];
    uint32_t readBytes = readFromUSBCDC(uartBuffer, sizeof(uartBuffer));
    if (readBytes > 0) {
      Trace::Debug("Received %lu bytes from UART",
                   static_cast<unsigned long>(readBytes));
      // For now, we'll just trigger a redraw when any data is received
      // You can add more sophisticated command handling here as needed
      Event ev(REDRAW);
      xQueueSend(eventQueue, &ev, 0);
    }

    // Poll MIDI service to process any pending MIDI messages
    if (midiService) {
      advMidiService *ptMidiService = (advMidiService *)midiService;
      if (ptMidiService) {
        ptMidiService->poll();
      }
    }
    vTaskDelay(pdMS_TO_TICKS(50)); // process at approx 20Hz
  }
}

void advEventManager::ProcessInputEvent(void *) {
  uint32_t previousScan = DWT->CYCCNT;
  for (;;) {
    const uint32_t scan = DWT->CYCCNT;
    StreamingPerfScope::Record(streamingPerf.inputScanGap, scan - previousScan);
    previousScan = scan;
    uint16_t newMask, sendMask;

    if (redrawing_)
      return;
    bool gotEvent = false;

    // Get current mask
    newMask = scanKeys();

    // compute mask to send
    sendMask = (newMask ^ buttonMask_) |
               (newMask & (KEY_LEFT | KEY_RIGHT | KEY_UP | KEY_DOWN));
    unsigned long now = millis();
    // see if we're repeating
    if (newMask == buttonMask_) {
      if ((isRepeating_) && ((now - time_) > keyRepeat_)) {
        gotEvent = (sendMask != 0);
      }
      if ((!isRepeating_) && ((now - time_) > keyDelay_)) {
        gotEvent = (sendMask != 0);
        if (gotEvent)
          isRepeating_ = true;
      }
    } else {
      if ((now - time_) > keyKill_) {
        gotEvent = (sendMask != 0);
        if (gotEvent)
          isRepeating_ = false;
      }
    }
    if (gotEvent) {
      // Get time here so delay is independant of processing speed
      time_ = millis();

      Event ev(BUTTON_CHANGE, sendMask, newMask);
      if (xQueueSend(eventQueue, &ev, 0) == pdPASS) {
        // Only acknowledge the sampled state after its transition is queued.
        // Project loading can block the consumer long enough for CLOCK events
        // to fill the queue. If a button release is dropped but committed
        // here, AppWindow retains that button forever. Leaving buttonMask_
        // unchanged makes the input task retry the transition on its next
        // scan once queue space is available.
        buttonMask_ = newMask;
      }
      //            Trace::Debug("%d: mask=%x",gTime_,sendMask) ;
      //                Trace::Debug("~Pe") ;
    }
    //    Trace::Debug("Input task running, stack free: %d\n",
    //                 uxTaskGetStackHighWaterMark(NULL));
    //    Trace::Debug("Tick count: %lu\n", xTaskGetTickCount());
    vTaskDelay(pdMS_TO_TICKS(10)); // scan at 100 Hz, debounce/repeat above
    //    Trace::Debug("Inputs task");
  }
}

void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin) {
  switch (GPIO_Pin) {
  case SD_DET_Pin: {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    if (eventQueue == nullptr) {
      return;
    }
    if (HAL_GPIO_ReadPin(SD_DET_GPIO_Port, SD_DET_Pin) == GPIO_PIN_RESET) {
      // SD card inserted
      Event ev(SD_DET_INSERT);
      xQueueSendFromISR(eventQueue, &ev, &xHigherPriorityTaskWoken);
    } else {
      // SD card removed
      Event ev(SD_DET_REMOVE);
      xQueueSendFromISR(eventQueue, &ev, &xHigherPriorityTaskWoken);
    }
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
  } break;
  case CHARGER_INT_Pin: {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    Event ev(CHARGER_INT_EVENT);
    if (eventQueue != nullptr) {
      xQueueSendFromISR(eventQueue, &ev, &xHigherPriorityTaskWoken);
    }
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    break;
  }
  case USB_INT_Pin: {
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    Event ev(USB_ROLE_INT_EVENT);
    if (eventQueue != nullptr) {
      xQueueSendFromISR(eventQueue, &ev, &xHigherPriorityTaskWoken);
    }
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    break;
  }
  }
}
