# Advance exFAT and USB SD card access implementation plan

## Objective and scope

Start with §§1–11 for scope and acceptance. Follow §12 A–H for the implementation order, code locations, recovery decisions and tests.

Enable the Advance to use factory-formatted SDXC cards and expose its SD card as a normal removable USB disk when the user explicitly enables disk access on the Device screen while connected to a computer. Users should be able to copy, rename and delete projects and samples in Finder, Explorer and Linux file managers without removing the card or installing a desktop utility.

Deliver in two independently reviewable phases. Phase 1 adds exFAT support and proves normal tracker functionality on FAT32 and exFAT. Phase 2 adds read/write USB Mass Storage Class (MSC) support. Preserve FAT32 compatibility and the existing USB audio, MIDI, remote UI, charging and USB host behavior outside disk access mode. The feature is Advance-specific. No automatic formatting, conversion of existing volumes or persistent USB disk enable preference is required.

This plan is based on committed revision `3eedf20b` (`v4-experiment`, Stream Advance recordings to SD), in an isolated `usb-sdcard-access` worktree. Other in-progress changes in the original checkout are excluded. Reconcile integration points with any subsequently merged recording or sampler changes before implementation.

## Why exFAT first

FAT32 records four bytes per allocated or free cluster. A free-space scan requires transferring the allocation table; exFAT can count one-bit allocation bitmap entries instead. The table below assumes nominal decimal card capacity, 32 KiB allocation units, 800 KB/s effective USB throughput and one metadata copy. The times cover only a complete free-space metadata scan.

| Card | FAT32 table | FAT32 transfer | exFAT bitmap | exFAT transfer |
| --- | ---: | ---: | ---: | ---: |
| 32 GB | 3.91 MB | 4.88 s | 122 KB | 0.15 s |
| 64 GB | 7.81 MB | 9.77 s | 244 KB | 0.31 s |
| 128 GB | 15.63 MB | 19.53 s | 488 KB | 0.61 s |

For 128 KiB exFAT allocation units the 128 GB bitmap is about 122 KB. FAT32's valid FSInfo free-cluster hint can help some hosts, but Linux may disregard it without the `usefree` option. Small FAT32 allocation units can greatly increase the delay. A 32 GB FAT32 card with 4 KiB allocation units has about 31 MB of FAT per copy, around 39 seconds at the assumed rate. Dirty volumes, host repair tools, directory traversals, repeated reads and transport overhead can add time. USB Full Speed remains limited to 12 Mbit/s signaling; measure practical payload throughput before setting final performance guarantees.

SDHC factory formatting uses FAT32 up to 32 GB; SDXC uses exFAT above 32 GB. Thus supporting exFAT directly benefits common 64 and 128 GB cards while existing large FAT32 cards remain accessible. Reference the sources at the end of this plan.

## Phase 1 — exFAT support

### 1. Establish the baseline

- Build committed Advance Debug and Release using the repository's existing CMake workflow. Record binary size, RAM usage, boot time, card mount time, sample load and streaming metrics, recording underruns and playback behavior with a known FAT32 card. Keep representative project backups and card image fixtures outside tracked sources.
- Inspect the vendored FatFs version and local changes in `sources/Externals/FatFs`. Confirm exFAT fixes relevant to that version, including FSInfo handling, bitmap traversal and directory validation. Use the bundled implementation unless a concrete bug requires an update.
- Inspect the full production FatFs build configuration, including `ff.c`, `ffunicode.c`, filesystem heap and mutex hooks, long-name allocation strategy and task stack sizes. Review FatFs and exFAT distribution terms before shipping commercial firmware using primary published licensing information applicable to the bundled version.
- Identify direct FatFs calls outside `advFileSystem` (recording, streaming, startup, configuration, persistence, file browser, theme and firmware update paths). Search for `FIL`, `FILINFO`, `FSIZE_t`, `f_size`, `f_tell`, `f_lseek`, `f_expand`, `f_truncate`, `f_read`, `f_write`, `f_getfree`, `disk_read` and `disk_write`. Record each caller's size assumptions and maximum supported file size.

### 2. Enable the filesystem implementation

In `sources/Adapters/adv/config/ffconf.h`, enable `FF_FS_EXFAT=1`. Confirm `FF_USE_LFN >= 1` and Unicode support is compiled and available. Keep 512-byte logical sector sizes and the existing reentrancy and file-lock settings. `FF_LBA64=0` is sufficient for cards in scope, as even a 128 GB card fits in a 32-bit sector count. Rebuild every target that shares the FatFs declarations with consistent options; a mixed-width `FIL` ABI is invalid.

Current mount entry points are `advFileSystem` construction and `SD_DET_INSERT` in `sources/Adapters/adv/gui/advGUIWindowImp.cpp`. They currently call `f_mount(..., 0)` which registers the filesystem lazily. Verify the filesystem by an immediate checked mount or a successful root access before reporting the card ready. Handle `FR_NO_FILESYSTEM`, absent media, I/O errors and unsupported partition layout without assuming formatting is necessary.

Test factory single-partition MBR SDHC and SDXC cards and superfloppy volumes with no partition table. Inspect GPT support in the bundled FatFs with current config; document supported partition schemes. Do not enable GPT or multi-partition support merely to satisfy card capacities in scope. A card with an unsupported layout should produce the existing mount failure behavior with clear diagnostic information.

### 3. Audit sizes and application boundaries

Enabling exFAT changes `FSIZE_t` from 32 to 64 bits. Audit from disk to application before assuming it is a one-line change.

| Location | Implementation tasks |
| --- | --- |
| `sources/Adapters/adv/filesystem/advFileSystem.cpp` and `.h` | Review `PI_File::Seek`, `Tell`, `Seek64`, `Tell64`, `Read`, `Write`, `Close`, `Sync`, file pooling, `ListDirectoryPage`, `CopyFile`, and `GetFreeSpaceBytes`. Existing `Seek64` rejects targets above `UINT32_MAX`; determine and document deliberate application limit, implement checked addition and conversion against actual filesystem/format limits where appropriate. Preserve legacy signed seek semantics and handle overflow. |
| `sources/System/FileSystem` | Trace file sizes and offsets through abstract interfaces, directory entries, `FileHandle`, metadata and file copy operations. Keep portable interfaces and WASM behavior compatible. |
| Sample loading and streaming | Inspect WAV RIFF chunk parsing, data offsets, byte-to-frame multiplication, seek offsets, read request sizes, sector alignment and cache refill computations. Reject unsupported large audio files before allocating or narrowing. |
| `sources/Adapters/adv/audio/record.cpp` | Verify recording duration limits, 64-bit free-space and expected-byte arithmetic, WAV header fields and finalization. Standard RIFF/WAV retains its 32-bit chunk length constraints even on exFAT. Preserve existing recording limits; RF64 is outside scope. |
| `sources/Application/Persistency` and project management | Verify project saves, autosave, config, sample copy/import/export, backup/rename and error propagation on both filesystems. Existing project formats do not need changing. |
| File browser and display | Verify long names, Unicode within existing encoding capabilities, extension filtering, paging and file-size formatting. Avoid signed/unsigned truncation and show capacity/free space using adequate integer widths. |

Use the existing `Seek64`/`Tell64` capabilities when an operation legitimately needs large offsets. Continue to bound individual I/O requests by FatFs `UINT` and underlying buffer length. Explicitly reject unsupported files with a normal recoverable error rather than wrap their sizes or offsets. `GetFreeSpaceBytes` already multiplies clusters by sectors and 512 using 64-bit arithmetic; validate it for larger volumes. Ensure sector-count and sector-size ioctl values are correct, and that SD DMA alignment/cache management remains valid.

### 4. Filesystem and performance verification

Use expendable cards or verified backups. Test 8/16/32 GB FAT32 and 32/64/128 GB exFAT, including typical factory allocation units and a nearly full filesystem. Include FAT32 64/128 GB regression coverage for users who previously reformatted SDXC cards. Test fresh, populated, fragmented and many-small-file layouts.

- Cold boot with each supported card, root and nested directory enumeration, creation and deletion, long filenames, rename, move and copy. Compare copied content checksums with the original. Measure mount and first free-space query separately.
- Load existing projects unchanged, save, reload, autosave, change theme/device settings, import sample libraries, audition, edit and slice samples, play streamed instruments and record WAV files. Compare playback performance, SD I/O latency and audio underruns to FAT32 baseline.
- Verify a file beyond 4 GiB can be listed safely and the tracker either accesses it correctly through relevant APIs or rejects an unsupported use predictably. Test offsets around signed 32-bit and unsigned 32-bit boundaries without allocating enormous audio buffers. Ensure large arbitrary files do not prevent browsing or opening normal projects.
- Verify card fullness and zero free space, disk write failures, mount errors, removal during idle and active I/O, reinsert, reboot and recovery. Use filesystem check tools and hashes after controlled tests.
- Build Debug and Release, run applicable existing host tests, add targeted regressions for size/offset issues if existing tests miss them, and run clang-format on modified C/C++ files. Document supported formatting, card sizes and any file-format limits in the Advance manual.

Phase 1 exit gate: user manual testing passes on representative FAT32 and factory exFAT SDXC cards, no new sample streaming or recording regression, and no USB behavior changes attributable to enabling exFAT. Suggested commit title `Support exFAT SD cards on Advance`.

## Phase 2 — USB disk access

### 5. Device screen UX

Add an Advance-only `USB Disk Access` action within `DeviceView` (`sources/Application/Views/DeviceView.cpp`, `.h`). Use the existing action field, focus, modal and FourCC conventions. The screen currently has a tight vertical layout, with credits and battery information near the bottom; inspect `DrawView`, `drawSectionHeaders`, text regions and action field capacity before placing the row. Keep all existing controls reachable. Prefer the existing action-field interaction convention over a persistent `Config` option.

| Condition | Display / behavior |
| --- | --- |
| No enumerated computer connection | `USB Disk Access: Unavailable` (or concise `Connect USB host`) |
| Advance acting as USB host | Unavailable; existing USB host MIDI continues normally |
| Computer connected, card mounted, tracker idle | `USB Disk Access: Off`, user can enable |
| Playing, recording or an unfinished file operation | Explain the blocking operation; user can stop it then retry |
| Preparing export | `Preparing USB disk...` |
| MSC media available | `USB Disk Access: On` plus `Eject on computer when done` |
| Host requests media eject | `Restoring SD card...` then `Off` |
| Cable removed | Drain transfers and enter §12 F recovery unless clean eject was confirmed |
| I/O or mount failure | Concise error and retry/reinsert action through normal card handling |

On enable, present one brief confirmation that USB access pauses tracker operation and tell the user to eject the disk on the computer when finished. Preserve unsaved project changes by successfully saving through the established persistence path before exporting, or cancel the transition if saving fails. A proposed initial interaction is to remain on Device screen with an active status and permit returning to normal views only after disk access ends. Disable play, record, project navigation, firmware update and config writes during the export. Retain display refresh and safe status controls. If the user presses the action again, show the OS eject instruction while connected; after confirmed eject, return automatically if reconciliation succeeds. If an OS only unmounts without issuing an observable device-eject command, explain that the user can disconnect the USB cable after system eject and confirm it on the tracker per §12 F. Do not claim that idle traffic means host caches are flushed.

The session state must never be saved to SD or automatically re-enabled on boot, cable reconnect or card replacement. GUI refresh via `DeviceView::AnimationUpdate` can poll an atomic state snapshot or receive normal GUI events, as is already done for USB audio status. Never draw or mutate UI fields inside USB callbacks. Revalidate prerequisites when executing the request, even if the field was enabled at the time of selection. Guard relevant code for `ADV` and preserve WASM build compatibility.

### 6. Connection detection and USB configuration

Use `advUsbRoleManager` (`sources/Adapters/adv/system/advUsbRoleManager.*`) for cable role, and actual TinyUSB device configuration/mount state (`tud_mount_cb`, `tud_umount_cb` in `usb_utils.cpp`) for host enumeration. VBUS alone is insufficient because charging-only connections exist. Require device role, valid attachment, successful USB enumeration, card present and locally mounted before enable. Handle suspend and bus reset as transport events distinct from a physical detach or OS eject. Investigate current role-manager and charger interactions; do not alter host power policy as part of MSC.

Recommend a dedicated MSC-only device personality for the first implementation. Present the existing composite CDC/MIDI/Audio configuration in normal use; switch to disk personality only after local filesystem ownership has been relinquished. This avoids possible STM32H7 endpoint and FIFO exhaustion and USB audio bandwidth reservation. Proposed engineering decision for review: temporarily disconnect existing USB MIDI/audio/remote UI sessions while disk access is active; restore them on exit. Maintain analog/USB selection preferences across the switch. If coexistence is later desired, benchmark endpoint resources, class driver behavior and bandwidth in a separate step.

- Enable `CFG_TUD_MSC 1` and a sector-multiple `CFG_TUD_MSC_EP_BUFSIZE` (start at 4096 bytes) in `sources/Adapters/adv/config/tusb_config.h`. Verify MSC class sources are included by the Advance CMake build and callback availability in the vendored stack.
- Add a complete single-interface MSC descriptor using bulk IN and OUT endpoint addresses valid for the STM32H7 DWC2 controller and 64-byte Full Speed packets. Audit total lengths, interface numbers, endpoint counts/directions, FIFO sizing, configuration attributes, VID/PID allocation, product strings and stable serial. Prefer a distinct allocated PID for the different device personality to avoid host descriptor caching. Do not invent a production USB PID without verifying allocation.
- Use the existing USB task and role-manager lifecycle to perform logical detachment and reconnect or full device-stack restart if required. Keep a single descriptor personality stable for the entire USB enumeration. Ensure device callbacks and class contexts cannot observe changing descriptors mid-session. Handle failure to re-enumerate with a timeout and safe rollback. Confirm cable role remains device during transition.
- Preserve the normal USB callbacks and software state resets for MIDI/audio/CDC. On return, restore normal descriptors, queues and registration; verify reconnect with host applications. Charging should continue across mode switches.

### 7. SD ownership and lifecycle controller

First complete the checked persistence and project recovery work in §12 C–D. Implement one Advance-side controller that serializes requests, SD card events, USB lifecycle notifications and completion of outstanding I/O. Use a FreeRTOS task or existing appropriate event-driven control context; keep GUI and TinyUSB callbacks responsive. A task-level state machine is sufficient. The names below describe responsibilities and can be adapted to existing conventions.

| State | SD owner | Allowed operations |
| --- | --- | --- |
| Local | Tracker | FatFs, normal app operations; MSC unavailable |
| Preparing | Tracker, draining | Block new app work; finish existing writes and close files |
| Exported | USB host | Raw MSC requests only; FatFs unmounted |
| Returning | Controller | Stop new MSC I/O; drain and sync, remount |
| Unavailable/error | None | No exposure until validated recovery |

Core invariant: the host and FatFs must never both have access to the volume. `FF_FS_REENTRANT`, SD DMA mutexes and `FF_FS_LOCK` protect local operations but cannot synchronize host filesystem caches with the tracker. Apply the ownership gate to real entry points, including direct FatFs users. Avoid a check-then-use race by pairing admission with an active-operation count/scope, or by using an existing equivalent synchronization design. An operation that acquired access before closing the gate must finish or report cancellation before unmounting. Existing file handles and directory iterators cannot survive a remount. Track media/USB session generation to reject late I/O completions and cached state from a previous card.

**Enable sequence**

1. Validate connection, current state, card presence, and idle transport. Prevent new playback, audition, recording, import, copy and background autosave work. Coordinate with Player, streaming worker and recording service; wait for actual I/O quiescence rather than only checking an idle flag.
2. Save pending project and device configuration through the checked APIs under the scoped maintenance permit in §12 E. `AppWindow::AutoSave` currently treats DeviceView as autosave-safe. Add an explicit ownership/transition check to autosave eligibility. `DeviceView::OnFocusLost` and some settings call `Config::Save`; handle dirty config before export and prevent further writes while active. Verify close and sync results, including errors hidden by pooled handle disposal. Cancel enable when data cannot be safely saved.
3. Close every open file and directory, including streaming handles and background consumers. Flush FatFs metadata and require the SD controller/card to be ready. `f_mount(nullptr, SDPath, 0)` clears volume registration; it is not a replacement for closing and syncing files. Keep the physical card initialized and the low-level disk driver available for MSC.
4. Set ownership to USB only when the filesystem is unmounted and no app I/O remains. Cache validated physical sector count and size for this session. Activate the MSC personality. Report ready only when all prerequisites hold. If the cable disconnects at any intermediate point, roll back only if the host had no media access. Otherwise follow §12 F.

**Return sequence**

1. Receive successful SCSI eject (START STOP UNIT with LOEJ and START=0), physical cable detach, or an appropriate fatal transport/card event. Distinguish eject from ordinary power-management commands and temporary bus reset. A successful SYNCHRONIZE CACHE alone does not relinquish host ownership.
2. Stop admitting new MSC requests. On SCSI eject, verify write completion and sync before accepting eject, then wait for matching successful status completion per §12 G before disconnecting the USB device. Drain active or queued requests, wait for SD write completion/card transfer-ready status, invalidate caches and ensure no pending callback can access buffers or the card after teardown. On forced detach/removal, cancel safely, wait for DMA to stop and report any uncertainty. Never assume the host flushed pending writes on unexpected disconnect.
3. Restore normal USB configuration when still in device role. For clean eject remount with checked root access. Route uncertain exits through §12 F before normal use. Card replacement during export requires new initialization and explicit user enable for a new export. Coordinate with `SD_DET_REMOVE` and `SD_DET_INSERT`, whose existing handler unlinks disk driver, deinitializes SDMMC or reinitializes/mounts the card; prevent those paths from racing MSC requests or mounting while exported.
4. Reopen/invalidate caches as appropriate: refresh project/file browser lists, clear old file handles and sample streaming caches, reopen referenced files only after validating they still exist. Compare both project versions and config per §12 D before loading anything. Preserve recoverable RAM state and inhibit all automatic writes until reconciliation succeeds. Refresh available SD space and UI state.
5. Resume normal local operations and display `Off` when all transition work succeeds. If remount or project restoration fails, use a clear failure status and existing recovery flow, leaving filesystem consumers blocked until the card is valid. Repeated enables/disables and duplicate detach/eject events must be idempotent.

### 8. MSC block backend and SCSI behavior

Reuse `sources/Adapters/adv/sdcard/diskio.c`, `sd_diskio.c` and the existing `SD_DMA_Driver`. Current driver already has aligned staging storage, DMA completion signaling, an I/O mutex, multi-sector reads/writes and card detection. Expose the complete physical card beginning at LBA 0 including partition table or superfloppy boot sector. Passing a partition-relative offset or synthesizing a filesystem would change host semantics and is unnecessary. Use the existing driver registration if it remains valid during FatFs unmount; otherwise introduce a shared raw-block API reusing the driver rather than duplicating HAL and synchronization logic. The MSC entry point must authorize access based on export state and session generation; tracker callers must be gated separately.

Implement the callbacks declared in the vendored `sources/Externals/tinyusb/src/class/msc/msc_device.h` according to the local class driver:

| Callback | Required behavior |
| --- | --- |
| `tud_msc_inquiry_cb` | Fixed-width padded vendor/product/revision identifying the removable Advance disk; no uninitialized bytes. |
| `tud_msc_test_unit_ready_cb` | Only ready for the active validated USB-owned media. Indicate not ready/no medium during removal and transitions. |
| `tud_msc_capacity_cb` | Validated actual block count from `GET_SECTOR_COUNT` and block size from `GET_SECTOR_SIZE`. Return number of blocks, as TinyUSB computes the last LBA. Reject unsupported geometry. |
| `tud_msc_read10_cb` | Read requested byte range through common disk backend, return actual bytes transferred or appropriate error. |
| `tud_msc_write10_cb` | Write requested byte range only within active writable media, wait for actual operation completion before success. |
| `tud_msc_is_writable_cb` | True only when the current session allows writes. |
| `tud_msc_start_stop_cb` | Implement load/eject semantics, preserve ownership for ordinary stop/start and schedule return on successful eject. |
| `tud_msc_prevent_allow_medium_removal_cb` | Respect supported media removal locking semantics; physical removal is still possible and must be handled. |
| `tud_msc_scsi_cb` | Support required commands absent from built-in TinyUSB handling, notably SYNCHRONIZE CACHE if not already handled. Return appropriate illegal-request sense for unsupported commands. |
| Completion callbacks | Coordinate output draining, status completion and generation-safe session transitions. |

A single LUN is sufficient. Check local TinyUSB behavior for READ FORMAT CAPACITIES, MODE SENSE, GET MAX LUN, REQUEST SENSE, BOT reset recovery, and medium-change notifications. Advertise coherent removable/write-cache characteristics. Support real SCSI sense reporting (not ready/medium absent, illegal request/LBA out of range, medium or hardware error, write protected, unit attention on media change where applicable). Avoid spoofing successful data transfer or unsupported commands. Use a whole-device eject/re-enumeration on every session initially, which also ensures changed capacity is discovered afresh.

For each read/write request calculate byte address and range with 64-bit checked arithmetic. Validate LUN, `lba`, `offset`, `bufsize`, media generation and extent against capacity. A 32-bit sector count is sufficient, but byte addresses exceed 32 bits at 4 GiB. TinyUSB's 4 KiB or larger endpoint buffer normally allows aligned multi-sector transfers; verify actual callback chunk and offset semantics. Either handle legal partial-sector requests with an aligned scratch buffer and read-modify-write for writes, or explicitly establish the aligned-only contract against local TinyUSB before rejecting unexpected requests. Never perform an unconditional sector-rounding write beyond requested bytes. Return error on out-of-bounds requests. Handle zero-length commands according to SCSI/TinyUSB semantics.

Start with synchronous, bounded reads/writes only if measured SD latency fits the USB service budget. Vendored TinyUSB exposes `TUD_MSC_RET_ASYNC` and `tud_msc_async_io_done`; this permits a dedicated storage worker to perform slow SD transactions without blocking the USB device task. Prefer this path for production if latency or disconnect behavior warrants it. Retain buffer ownership until asynchronous completion; confirm TinyUSB reset/deinit does not reuse a pending buffer before DMA has stopped. Design completion/cancellation rules before activating async I/O. Use one bounded in-flight request initially; do not report success or start the next BOT command while previous data is still being written. Never wait for USB task events from within the USB task, or hold the SD mutex while waiting for the controller to drain requests.

`SD_DMA_ioctl(CTRL_SYNC)` currently returns `RES_OK` directly. Verify that `SD_DMA_write` waits for both DMA completion and the card's transfer-ready state. Strengthen the sync operation to acquire appropriate synchronization, check presence/status and wait with a bounded timeout for writes to finish, as needed. Reuse it for both local handoff and host SYNCHRONIZE CACHE/eject. Prefer write-through for the first implementation, without deferred dirty caches. Honor supported force-unit-access semantics or write-through equivalence. Propagate errors back to USB and UI. Confirm HAL SD timeout and interrupt recovery paths cannot leave an old completion pending for the next operation.

### 9. USB and SD performance work

Measure before tuning. Use the existing SD driver profiling (`StreamingPerf`) and `Trace`, supplemented with bounded per-session counters. Collect quantities in RAM and emit summary logs outside active transfer; per-sector CDC logging would distort measurements and CDC is unavailable in MSC-only mode. Use debugger or console paths appropriate to the build.

Measure initial enumeration, first readiness, first boot-sector read, total bytes and commands by LBA range until desktop disk appears, until first directory browse and until free-space display, and sustained sequential read/write payload throughput. Track SD read/write service time, DMA errors, USB callback time, stalls, retries and peak buffer/stack usage. Use Linux `usbmon`/Wireshark SCSI traces, Windows USBPcap/Wireshark, and macOS Disk Utility/disk arbitration observations or external analyzer if available. Map the captured LBAs to partition boot sector, FAT, allocation bitmap and directories. Linux kernel documents `usbmon`; inspect actual operations so timing assumptions can be corrected.

Benchmark 512 B, 4 KiB, 8 KiB, 16 KiB and 32 KiB MSC class buffer sizes (local TinyUSB requires size below `UINT16_MAX`). Full Speed max packet remains 64 bytes regardless of software buffer. Choose the smallest buffer giving stable near-maximum throughput and acceptable latency. Preserve valid DMA-accessible storage placement, alignment, cache-line maintenance, and bounds using the existing SD driver bounce-buffer policy. Measure direct aligned multi-sector transfer versus staging copies; increase SD staging size only if concrete bottleneck. Avoid using scarce memory or increasing latency without measurable benefit.

For FAT32, ensure clean local metadata and accurate valid FSInfo when naturally updated during normal FatFs operations. If profiling shows missing/unknown free cluster hints on normal cards, investigate an optional bounded local refresh before export; verify FatFs writes real counts to disk. Do not add a full scan to every enable request, rewrite filesystem internals manually or supply fake FAT entries. OS policy ultimately governs whether FSInfo is trusted. A host full FAT scan still transfers those bytes even from cached SDRAM. Investigate sequential read-ahead only for demonstrated SD command overhead; avoid preloading entire tables at enable. Long FAT scans should show the same active disk status as ordinary access, with no GUI freeze.

Performance objectives for a clean, typical factory-formatted card, to be validated on hardware:

- Aim for host volume browse-ready within 3 seconds of MSC enumeration on 64/128 GB exFAT (separate user confirmation, project-save, detach and enumeration time from disk scan time). Investigate repeatable cases over 5 seconds using traces. OS indexing and integrity checks are reported separately.
- Mounting FAT32 should be consistent with measured allocation-table size, transfer rate and host requests; no additional firmware-wide FAT scan triggered merely by export. Document expected behavior on existing large FAT32 volumes rather than promise a hard universal bound.
- Initial sustained sequential payload target around 800 KB/s in both directions with a capable card and idle host. Report actual values, compare with measured SD baseline and USB Full Speed bandwidth and tune based on findings. Verify small-file copy latency and UI responsiveness during transfers.

### 10. Verification matrix and acceptance scenarios

Capture hardware and firmware revision, build type, host/version, USB port/hub, card model, formatting, partition scheme, allocation unit size, free space and whether the volume was clean. Measure cold mount with host caches cleared by eject/disconnect or fresh session, multiple repetitions per main case and median/worst observed. Verify actual transfer content with hashes and run host filesystem check on test media after orderly and fault tests.

| Card | Primary filesystem | Additional cases |
| --- | --- | --- |
| 8/16 GB | FAT32 | Existing populated project card |
| 32 GB | FAT32 | 4/8/32 KiB clusters, exFAT optional |
| 64 GB | Factory exFAT | Existing FAT32 conversion, empty and populated |
| 128 GB | Factory exFAT | Existing FAT32 conversion, typical 128 KiB clusters, nearly full |

Run normal scenarios on current Windows, macOS and Linux (at least one common desktop automounter). Test each primary filesystem/card combination, plus representative alternate layouts and adverse cases. Use built-in file managers and ordinary file copy operations.

| Scenario | Expected result |
| --- | --- |
| Computer connects, disk disabled | Existing USB functions enumerate; card remains locally available, no storage export. |
| Charging-only cable / charger / USB MIDI peripheral | Disk access unavailable; existing charging or USB-host behavior preserved. |
| Enable when idle, project dirty | Save succeeds first; disk appears automatically with correct name and capacity. |
| Enable during play, recording, import or failed save | User sees an actionable status; local ownership remains intact. |
| Copy projects and samples both directions, browse, rename, delete, many small files | Native file manager works, checksums match, no missed or out-of-range sectors. |
| Host modifies or deletes active saved project/sample | After eject, local state is refreshed or recovery UI shown; no silent overwrite by autosave. |
| Host copies an arbitrary file larger than 4 GiB onto exFAT | USB transfer works given enough capacity, even if app-specific audio formats cannot consume it. |
| Host ejects through Explorer/Finder/desktop | Correct SCSI command handling; disk stops accepting requests before local remount; original USB personality returns. |
| OS unmounts only | Disk remains under host ownership until observed eject or physical disconnect. User can disconnect safely after OS eject. |
| Disconnect or remove card during read/write | No deadlock, stale DMA or concurrent filesystem access. Acknowledge possible host-side data loss from abrupt removal; report mount failure if volume is damaged. |
| USB bus reset, suspend/resume, hub disconnect, rapid reconnect, duplicate eject | No premature local access or stale completion; session recovers or exits cleanly. |
| Reinsert different SD card during active mode | No accidental export or stale capacity. Explicit new enable required. |
| Failed sector read/write, invalid requests, SD timeout | SCSI error and bounded recovery; host receives real failure, GUI remains responsive. |
| Repeated entry/exit (at least 30 cycles), repeated large sequential operations | No leaking file slots, task resources, DMA buffers, USB endpoints or stack. |
| Existing USB MIDI, audio, remote UI use before and after mode | Re-enumeration restores normal endpoints and preferences; host-mode MIDI and role switching still operate. |
| Short write, failed close, interrupted replacement | No export, previous version recoverable, no false save success. |
| Both project files changed or conflicting | Explicit recovery choice before load or automatic writes. |
| Power button, low battery or forced shutdown in each state | Apply §12 F, verify bounded shutdown and no competing writes. |
| SD stall and watchdog deadlines | No unexpected reset, charging and UI remain functional. |
| Unconfirmed detach with readable root | No automatic writes until §12 F recovery completes. |
| Offline use after eject | Project management, streamed playback, recording, sample import, config saves and autosaves work on both formats. |

Add focused deterministic tests for ownership transitions, duplicate/stale events, range math above 4 GiB and partial I/O if not already covered, using existing repository test conventions. Real hardware testing is mandatory for USB descriptor/FIFO behavior, DMA and host filesystem semantics. Run normal Advance builds, existing host/WASM tests and clang-format; inspect memory and flash map changes. Confirm no unrelated source churn.

### 11. Documentation, changesets and review sequence

Update the Advance user manual Device screen entry with the exact row and button interaction, computer connection prerequisites, temporary interruption of tracker use and USB MIDI/audio/remote UI, native eject instructions for each OS, expected FAT32 versus exFAT mounting behavior, and supported SD formatting. Explain that users can keep existing FAT32 cards. Formatting advice should recommend backing up before a user chooses to reformat; never auto-format.

Suggested development sequence after Phase 1 has been reviewed and manually verified:

1. Harden checked project and config saves, replacement recovery and autosave conflict handling (§12 C–D). Commit title `Verify project and config writes before export`.
2. Add serialized card ownership and quiesce/remount workflow with no host media exposure yet. Test failure/rollback and active-project reconciliation. Commit title `Add exclusive SD card ownership for USB`.
3. Add MSC personality, raw block backend and single-LUN SCSI handling. Initially verify with a controlled test card before exposing read/write in the production UI. Commit title `Expose SD card through USB mass storage`.
4. Wire Device screen action, connection eligibility, active state, eject and recovery to the controller. Validate end-to-end and preserve normal USB class behavior. Commit title `Add Device screen USB disk access`.
5. Profile on three host OSes, apply demonstrated performance optimizations, document UX and mount/throughput results. Commit title `Tune and document USB disk transfers`.

Phase 2 exit gate: user can enable disk access from Device screen on an enumerated computer USB connection, browse and write FAT32/exFAT cards normally, eject and resume tracker usage, and recover from disconnect/error without dual ownership. Report measured exFAT and FAT32 mounting differences on large cards. A speedup on every host is not an acceptance requirement. Provide a measured results table and manual test firmware for each phase before considering integration.

## 12. Implementation handoff

Use the steps below in order. Sections 1–11 define scope and acceptance criteria. This section supplies the implementation details and resolves open choices in those sections. Proposed module and test names below are new unless identified as existing. Keep each step buildable. Record the files changed, automated results, manual observations and remaining hardware checks with each review. Do not enable production writes until the fault tests pass.

### A. Set up and prove the baseline

1. Work from the root of the isolated worktree. Check `git status --short --branch` and `git rev-parse --short HEAD`. Preserve unrelated changes. At a different revision, locate functions by name and check their callers again. Paths beginning with `adv/` below mean `sources/Adapters/adv/`.
2. Follow `.github/workflows/build.yml` for toolchain prerequisites and keep the same sampler selection for before/after measurements. Run these commands from the worktree root. Use separate build trees so a host compiler cannot leak into the cross-build.

```bash
cmake -S tests -B build-host -DCMAKE_BUILD_TYPE=Debug
cmake --build build-host --parallel 4
ctest --test-dir build-host --output-on-failure
cmake -S sources -B build-adv-debug -DADV=true -DCMAKE_BUILD_TYPE=Debug
cmake --build build-adv-debug --parallel 4
cmake -S sources -B build-adv-release -DADV=true -DCMAKE_BUILD_TYPE=Release
cmake --build build-adv-release --parallel 4
```

3. Record existing failures separately. After changes to shared interfaces, build WASM with the Emscripten environment enabled and `tools/build-wasm.sh Release`. Rebuild all consumers after changing FatFs options. Run `clang-format -i` on the edited C/C++ files only, then `git diff --check`. Use fixed-width integer types, designated initializers, bounded ETL strings, Trace and nanoprintf. Follow existing licensing headers. Keep STM32 and FreeRTOS dependencies out of host tests and portable views.
4. Add doctest cases to the appropriate executable in `tests/CMakeLists.txt`, following `tests/adv_usb_host_power_policy_tests.cpp` for isolated policy logic. Link the production policy code into the tests. Use fake I/O, clocks and event sources for the hardware boundary. Verify test registration with `ctest --test-dir build-host -N` and check the new cases actually run in the executable. Run the full suite after each step.
5. Use a backed-up, expendable card. Prepare known projects with and without autosaves, a streamed sample, and recognizable different versions of a project made by the tracker. Save reference copies and hashes off-card. Identify the card by model and capacity before fault testing. Never test destructive failures on the only copy of user data.

### B. Phase 1 implementation order

1. Trace `adv/config/ffconf.h` through the include paths for FatFs and each adapter. Capture baseline values of `sizeof(FSIZE_t)`, `sizeof(FIL)`, `sizeof(FATFS)`, file pool allocation and linker RAM totals. At the baseline `FF_USE_LFN=2`, `FF_FS_LOCK=12` and `FF_FS_REENTRANT=1`. Inspect the exFAT branch of the FatFs name-buffer macros in `ff.c` to count additional stack storage. Enable exFAT as described in §2. Verify the Advance build sees 64-bit file sizes and 32-bit LBAs with compile-time assertions in the adapter.
2. Factor the startup and insertion paths into one checked mount routine. Maintain separate flags for physical presence, registered driver, mounted volume and permission to use it. Link and initialize once per insertion. Request immediate mount, open the root, close the directory and check every result. Publish ready only after success. On failure unregister the volume, retain the underlying error for diagnostics, unwind only resources acquired, and permit retry. Never unlink the driver merely to switch to MSC. Verify a missing or corrupt card does not enter normal project loading.
3. Make a worksheet for §3 with one row per conversion listing input type, maximum, destination, rejection result and test. Fix `PI_File::Seek64` before its callers. Choose base zero/current/end for the three valid origins, reject other origins, reject an offset greater than limit minus base before adding, then check both the seek result and actual position. Preserve signed backward seeks in the signed API, including minimum negative values. Reject invalid reads beyond EOF before a writable seek could extend the file. Keep any intentional application cap explicit. Check multiplication before computing byte counts, reject negative legacy arguments and split requests exceeding either the FatFs or return-type limit. Preserve existing byte-count conventions.
4. For WAV input, validate each header and padded chunk against remaining file length before advancing. Check frame count, channels, bytes per frame and allocation against destination limits before narrowing. For recording, bound payload by remaining RIFF length after header overhead, application duration and usable free space. Test exact fit and one byte beyond each limit with fake lengths. Directory listing must still advance past an unsupported file.
5. Measure stack headroom before and after using the FreeRTOS high-water-mark API available in this build. Confirm the relevant configuration option and convert stack units to bytes using `sizeof(StackType_t)` where the API reports words. Capture minimum remaining bytes per calling task after deep directory scans, maximum names, project save/load, streaming and recording. Include startup stack separately if mounting before scheduler start. Record allocated bytes, minimum free bytes and workload for both builds. Compare against project margins, investigate near exhaustion and remeasure any stack increases against total RAM. Repeat for new controller, USB and storage tasks in Phase 2.
6. Run §4 and obtain Phase 1 manual results before changing USB behavior. Keep an image of the working Phase 1 firmware for comparison.

### C. Phase 2 prerequisite — make saving verifiable

Start with a failing test for each error below. This change must work with MSC disabled.

1. Follow `sources/System/FileSystem/I_File.h`, `FileHandle.h` and `adv/filesystem/advFileSystem.cpp`. Add a per-open write failure flag initialized on every pool allocation/open. In `PI_File::Write`, latch failures for invalid size arithmetic, FatFs errors and any short write, including `FR_OK` with fewer bytes written. A later successful call must never clear it. Treat a valid zero-byte request as a no-op. Inspect the XML printer's character and bulk output paths, including `sources/Externals/TinyXML2/tinyxml2_printer_only.cpp`. Ensure both reach the checked sink. Cover serializer errors occurring before the sink too. Avoid broad vendor edits.
2. Provide a checked finalization operation on the owning handle. Finish the XML printer's scope first. Capture the write flag, attempt sync and close even after a write error when the media is still valid, and combine all outcomes without short-circuiting cleanup. Consume the handle exactly once. The existing deleter calls `Dispose()`, which calls `Close()` again on Advance. Refactor so successful close releases the slot once and failed close cannot silently free a still-registered FatFs object. Keep failed objects quarantined until safe retry or volume invalidation. Never retry an old handle against replacement media. Preserve ordinary RAII cleanup and update WASM and test doubles if the interface changes.
3. In `sources/Application/Persistency/PersistencyService.cpp`, change `SaveProjectData` and in `sources/Application/Model/Config.cpp` change `Config::Save` to serialize to a separate sibling file. Opening the destination with mode w truncates the last good copy too early. Share a checked replacement helper. Validate path lengths including suffixes, reserve only documented application-owned temporary/backup names, reject collisions and serialize saves to the same target. Never remove an unknown file to make room.
4. Write and finalize the temporary file. Verify expected output length and readability. Under exclusive local access, move an existing destination to its unused backup name, then move the temporary file to the destination. `advFileSystem::MoveFile` uses `f_rename`, so arrange for the target name to be free. Verify the installed file and sync media before removing the backup. On failure before installation retain the old file. If installation fails after moving the old file, restore the backup when safe. If restoration fails preserve all candidates, block export and report recovery required. Treat cleanup failure as unresolved until reconciled. Multiple FAT renames are not a power-loss atomic transaction.
5. Handle interruption on startup before loading config or choosing a project. With a missing destination and a known valid backup, offer restoration. With multiple candidates, unknown provenance or invalid content, preserve them and request recovery. Never promote an incomplete temporary file or silently delete a host file. For an explicit save only, clear the prior autosave after verified installation. Distinguish absence from deletion failure. Report a remaining stale autosave and prevent automatic selection until resolved.
6. Return `PERSIST_SAVED` only after verified completion. Preserve the timed retry behavior of `AppWindow::AutoSave()`, whose boolean means an attempt was handled. Use a separate checked save-for-export result distinguishing clean, saved, cancelled and failed. Skip unnecessary writes when dirtiness is known. If tracking is unreliable, compare the serialized state with the current recoverable version or ask the user to save before continuing. Never infer success from elapsed time.
7. Inject open failure, short character/bulk output, full card, sync failure, close failure, each failed rename, backup cleanup failure, autosave deletion failure and removal between steps. Simulate restart at every rename boundary. Assert no USB activation, previous data recoverable, no double disposal, no leaked reusable slot and a visible error. Repeat a successful save after recovery. Check hashes of the original explicit save after autosave.

### D. Project reconciliation policy

Use this conservative default for the initial implementation. Preserve the user's explicit save point. Explain any required recovery choice on screen.

1. While application edits are frozen, save dirty project state to `autosave.dat` via the checked autosave path. Do not make an implicit explicit save to `ptsav.dat`. Flush pending Device settings before changing USB mode. Cancel for a project without a valid save destination and direct the user to Save As. If no project is loaded, skip project serialization and return to selection on exit.
2. After successful saves, capture the project directory, active version, presence, length and streaming content digest of **both** files and the relevant config file. Distinguish missing from unreadable. Do not rely on timestamps or length alone. Compute in bounded chunks outside the GUI/USB task. Preserve this snapshot in RAM across the session. Close handles before unmount. Invalidate all sample and browser caches on return, even when project bytes match.
3. Following a clean return on the same card, compare the snapshot before calling any loader that prefers autosave. Revalidate referenced samples, format and lengths before resuming audio. Use the following decision table. Keep autosave, deferred config saves and shutdown saves inhibited until resolution succeeds.

| Observation | Action |
| --- | --- |
| Both project files unchanged | Reload the previous active version and reopen validated samples. |
| Only explicit file changed and no autosave exists before or after | Validate the new file and load it. |
| Only autosave changed and explicit file unchanged | Offer the changed autosave or the explicit save if present. |
| Explicit file changed while an autosave exists, both changed, or either was removed | Show the available versions by name. Offer to keep RAM state via Save As to a new destination or choose a disk version. Never apply normal autosave precedence silently. |
| Project moved, card replaced, comparison failed, or sample missing/invalid | Keep playback stopped. Offer project selection, relink where supported, or Save As for recoverable state. Do not recreate deleted paths automatically. |
| Config changed or deleted | Suppress stale focus-loss writes. Validate before applying, defer reboot-only settings as needed and require confirmation before recreating a missing config. |

4. Ensure the load path accepts the chosen filename explicitly. Selecting the explicit file while an autosave remains requires resolving that autosave before the next automatic load. Offer a new project destination or confirmed archival of the conflicting version. Validate before mutating the live project. If the loader clears RAM before it can report failure, implement a preflight or require a verified recovery copy before destructive loading. On cancel remain in recovery. Resume writes only after the selected project path, dirty flags, config state and handles match the new session.
5. Test all rows, including a same-size edit with the same timestamp, deletion of only the autosave, a malformed replacement, a renamed directory and a different card with identical paths. Trigger timed autosave, focus loss and shutdown during the prompt. Verify the host files remain byte-for-byte unchanged until an explicit choice authorizes a write.

### E. Build the ownership controller before attaching MSC

1. Create a small portable state machine, for example `SdAccessPolicy`, and an Advance adapter under `adv/system/` to execute its actions. Register sources with the owning CMake targets. Keep policy inputs as values and outputs as requested actions. Use a single task to change state. Send commands to the task that owns each subsystem and await acknowledgements via events. Run view and project mutations on the application thread. Never block the GUI waiting for a callback it must itself process.
2. Store state, reason, card generation, USB session, transport epoch, active local operations, open handles, pending MSC request and shutdown intent. Expose a coherent read-only snapshot to the GUI. Increment card generation on removal/replacement, session on each enable and transport epoch on reset. Tag commands and replies. Late replies may release resources belonging to their original request but must never advance a newer session.
3. Gate local admission and increment the active count under the same short lock. Release through a scope guard on every return. Cover direct FatFs calls, directory handles and queued work, including recording and streaming. Track open handles separately from active calls. Never hold this lock across I/O or queue waits. Allow already admitted operations to finish, including their nested calls. Stop producers before waiting for zero. Use a scoped, generation-bound maintenance permit issued only for a specific controller action to the executing task. This permits final saves, handle closure, mount checks and reconciliation while ordinary admission is closed. Pass it to nested operations explicitly. Never bypass the gate with a global saving flag.
4. Convert `adv/gui/advGUIWindowImp.cpp` insertion/removal handling into controller events. Mark absence immediately so no new requests start. Defer driver unlink and SDMMC deinitialization until outstanding DMA and callbacks have retired. Preserve removal even if the event queue is full using a latched flag and task notification. Handle queue overflow by closing admission and reporting failure.
5. Implement and test each transition using a fake USB adapter first.

| Event | Required actions and next state |
| --- | --- |
| Enable in Local | Recheck role, enumeration, card, project load, player, audition, recording, file jobs and shutdown. Refuse busy requests. Freeze edits and close normal admission atomically with entering Preparing. |
| Preparing | Stop background producers, await acknowledgements, drain local operations, close idle streaming handles, run C–D saves and snapshot under permit, close remaining objects, check zero handles and operations, sync, unregister volume. Validate geometry and start MSC enumeration with new session. |
| Preparation fails before unmount | Keep MSC disabled. Restore local services only if media and handles remain valid. Retain dirty state on failure. Otherwise enter recovery. |
| Enumeration succeeds | Accept readiness only for configured MSC on the expected session. Open raw admission and display On. |
| Enumeration times out before exposure | Tear down MSC, restore normal USB when still in device role, checked remount and reconcile. If any host access occurred, use unclean recovery. |
| Suspend or reset | Keep local access blocked. On reset retire old transfers, invalidate transport completions and wait for renewed configuration before new requests. Do not treat logical detach during personality changes as cable loss. |
| Clean eject | Follow G below, restore normal USB and enter Returning. Sync and checked remount, then reconcile via D before Local. |
| Physical detach without confirmed eject, interrupted write, failed sync or uncertain transport | Close both gates, retire transfers and enter unclean recovery per F. |
| Card removed anywhere | Invalidate media generation, stop transfers and mark unavailable. A new insertion starts fresh initialization without export. |
| Duplicate or stale event | No second teardown, remount, release or state change. |

6. Give each asynchronous step a deadline using wrap-safe elapsed tick arithmetic. Choose bounds from existing SD timeouts, measured worst cases and the shutdown budget. On timeout record the failed step, keep conflicting admission closed and request cancellation. A timer expiring does not prove DMA has stopped. If teardown cannot be proven safe, leave the card unavailable. Test a stuck worker, missing acknowledgement, duplicate completion and unplug at every step.

### F. Shutdown and unclean recovery

1. Trace manual power from `sources/Application/Views/BaseClasses/View.cpp`, low battery from the 1 Hz check in `AppWindow.cpp`, `AppWindow::PowerDown`, `AutoSaveBeforePowerDown`, `adv/gui/SerialDebugUI.cpp`, `adv/system/advSystem.cpp` and `charger.cpp`. Pass an explicit shutdown reason before calling `LooseFocus()`. Preserve early boot and critical error paths that cannot depend on a running controller.
2. In normal Local retain existing behavior. During Preparing cancel safely before ordinary shutdown. During Exported defer a voluntary shutdown and show “Eject USB disk first”. During Returning or recovery, suppress focus-loss writes and shutdown autosave until project reconciliation. Allow shutdown without writing if the user explicitly chooses it after being warned about unsaved state. Coalesce repeated requests.
3. Critical low battery or forced shutdown takes precedence. Stop new MSC requests, attempt bounded completion and sync within remaining safe power time, detach USB and power off. Skip FatFs remount, config writes and project saves. Never wait indefinitely or extend emergency power limits. If hardware cuts power directly, document that cleanup cannot be guaranteed.
4. For unconfirmed eject, a successful root open alone cannot establish consistency. Keep automatic writes disabled, show “USB disconnected. Check card before saving”, and allow read-only inspection only after DMA has stopped. Gate mutating opens, sync paths that write metadata, directory changes and startup file creation. For interrupted writes or failed sync require computer filesystem check and explicit recovery acknowledgement before restoring writes. Do not run automatic repair. For an OS that only unmounts, allow explicit confirmation that system eject completed when no device error or interrupted write was observed. Never classify idle time as eject.
5. Account for reset while exported. Before enabling raw access record an unresolved-session marker in suitable existing non-card retained storage if available, verify retention across the intended reset/power cases and clear only after safe reconciliation. Store no enable preference. If no suitable durable storage exists, document the detection gap and obtain a design decision before claiming power-loss detection. Never rely on writing a marker to a host-owned card. On boot with unresolved state inhibit saves before config/project initialization. Test reset between eject and reconciliation too.
6. Test manual and simulated low-battery requests during preparation, idle export, active write, eject and recovery. Use a fake power sink first. Assert no local write or focus-triggered save during blocked states, bounded emergency exit and no accidental MSC activation on reboot.

### G. USB personality and block implementation

1. Inspect `adv/usb/usb_utils.cpp` around `tud_task_ext`, `usb_descriptors.c`, `usb_audio_handoff.cpp`, the role manager and TinyUSB CMake sources. Capture normal descriptor bytes and endpoint assignments. Add separate constant descriptor sets and select by a USB-task-owned personality fixed before attach. Route device, configuration and string callbacks consistently. Verify endpoint allocation, class registration, VID/PID and FIFO totals against §6. Verify the normal descriptor capture is unchanged after the switch back.
2. Handle switch requests in the USB task. Quiesce audio, MIDI, CDC and remote producers before disconnect. Drain or cancel queued transfers, detach, reset class state using supported stack lifecycle calls, select descriptors, then attach and await configuration. Recheck physical role at each boundary. Prevent normal class API calls, including CDC logging, while their interfaces are absent. Restore preferences and queues on return. Test this initially with MSC reporting no medium.
3. In `adv/sdcard/sd_diskio.c` inspect mutex acquisition, `SD_wait_transfer`, post-write ready check and `SD_DMA_ioctl`. Implement serialized CTRL_SYNC using the existing bounded ready check, including media presence and prior transfer failures. Avoid taking the same mutex twice. On timeout abort the peripheral transfer, verify idle, clear pending interrupt and completion state before reuse. Check HAL error callbacks as well as success callbacks. Validate DMA-visible memory, cache-line alignment and clean/invalidate ranges for both staging and direct paths.
4. Add a thin C ABI callback layer under `adv/usb/`. Match exact declarations in the bundled header, use C linkage from C++, and implement the §8 table. Test a read-only session first against known sector hashes for LBA 0, partition start and final sector. Enable writes only after read bounds, cancellation and ownership tests pass. Use only expendable media for raw write tests.
5. For each data callback validate LUN zero, active epoch, permission, block size 512 and nonzero block count. Compute capacity and start as below after verifying argument widths. Reject invalid ranges before invoking the driver. Also validate the command's declared block range before the first write when available. Inspect the bundled class driver's command length checks and callback offset calculation. Never assume a callback contains the whole command.

```cpp
const uint64_t capacity = static_cast<uint64_t>(blockCount) * 512ULL;
const uint64_t start = static_cast<uint64_t>(lba) * 512ULL + offset;
if (start > capacity || bufferSize > capacity - start) {
  // Set illegal request / LBA out of range and fail this request.
}
```

6. Split a nonempty valid range into partial head, aligned middle and partial tail. For a partial sector read one aligned sector, copy only the requested span, and on write merge then write that sector back under exclusive access. Advance by the consumed bytes so a request wholly within one sector runs once. Batch the middle within driver limits. Stop on the first failure, report sense and flag possible partial modification. Test offsets 0, 1 and 511, a crossing at 4 GiB, last byte, one byte past capacity, maximum inputs, zero length and unchanged guard bytes.
7. If using asynchronous I/O, allow one request with worker-owned aligned storage. Copy incoming data before handing it off. Copy read data back only while the matching TinyUSB buffer remains valid. Post completion through the USB task after checking session and epoch. Inspect the vendored deferred completion path before reusing class state. A queued completion can outlive its submitter. Test BOT reset, bus reset, removal and timeout while work is queued, in DMA and awaiting completion. Never deliver an old completion to a new command.
8. On START STOP UNIT check LOEJ, START and removal lock. For a valid eject close data admission and require completed writes and successful sync **before** accepting the command. With write-through, maintain verified completion so this check stays bounded. If synchronization cannot complete in the callback budget, return an appropriate failure and arrange retry. Record pending eject only on success. In `tud_msc_scsi_complete_cb` match the command, pending success and epoch before posting return. The vendored `msc_device.c` queues the next command after this callback. Keep admission closed and defer teardown to the USB task. Clear pending success on reset or failed status. A lost status response is unconfirmed eject. Test ordinary stop, lock, failed sync, successful status and reset before status.
9. Instrument maximum USB service gap, SD mutex wait, DMA duration, ready wait, event queue depth and task headroom. Identify enabled MCU watchdogs separately from the charger watchdog in `charger.cpp`. Measure servicing deadlines under injected stalls, full-card writes and repeated switches. Verify reset causes, charging continuity and GUI progress. Move blocking work to the worker if deadlines are missed. Do not mask stalls by disabling watchdogs or feeding them from a stuck loop.

### H. UI, integration and sign-off

1. In `DeviceView` add one action and unique FourCC, update field capacity, layout, redraw, focus traversal and help. Follow an adjacent action's confirmation pattern. Render §5 states from the controller snapshot. Include specific reasons for busy, save failure, unresolved card and failed enumeration. Disable repeat activation while a request is pending. The confirmation must explain USB session interruption and saving. Do not store this action in Config.
2. Guard global shortcuts, incoming MIDI transport, remote commands, scheduled saves, focus loss, recording, firmware update and navigation at their actual dispatch points. Exercise these even with a modal open. Leave battery monitoring and recovery controls operational. Verify every existing Device field remains accessible on hardware and the portable build still compiles.
3. Run the complete §10 matrix plus C–G fault cases. For each transition log the old/new state, generation, reason, active counts and elapsed time in a bounded RAM trace. Assert zero admitted local operations and open objects before first MSC access, zero outstanding USB requests before mount and zero automatic writes before reconciliation. Check both successful and aborted sessions.
4. For timing comparisons use the same host, port, card model, file tree and comparable fill level. Record cluster sizes and distinguish cold/warm runs. Report measured results even when exFAT is slower. Investigate missing targets with host traces and record the cause or open question. Do not change correctness rules to improve timing.
5. Attach a results sheet using the columns below. Mark unrun tests explicitly. Include firmware revision, build commands, map deltas, reset causes, trace locations, failure reproduction steps and user manual changes. Keep card images, personal projects and large traces out of source control.

| Host / card / format | Scenario / repetitions | Expected / actual | Median / worst time | Read / write KB/s | Stack minimum / service gap | Hash / filesystem check | Result |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Record per run group | | | | | | | |

## References

- [Microsoft exFAT specification, allocation bitmap](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification#715-allocation-bitmap)
- [SD Association capacity and filesystem standards](https://www.sdcard.org/developers/sd-standard-overview/capacity-sd-sdhc-sdxc-sduc/)
- [FatFs application notes](https://elm-chan.org/fsw/ff/doc/appnote.html)
- [FatFs free-space API](https://elm-chan.org/fsw/ff/doc/getfree.html)
- [FatFs filesystem formatting and allocation-unit options](https://elm-chan.org/fsw/ff/doc/mkfs.html)
- [Linux VFAT mount options](https://www.kernel.org/doc/html/latest/filesystems/vfat.html)
- [Linux exFAT mount implementation](https://github.com/torvalds/linux/blob/master/fs/exfat/super.c)
- [Linux USB traffic capture](https://docs.kernel.org/usb/usbmon.html)
- [Apple cross-platform filesystem formatting](https://support.apple.com/guide/disk-utility/dskutl1010/mac)
- Vendored TinyUSB MSC callback contract: `sources/Externals/tinyusb/src/class/msc/msc_device.h`

## Working-tree verification status

- `cmake --build build-adv-debug --parallel 4` and
  `cmake --build build-adv-release --parallel 4` pass. Images are under
  `build-adv-debug/Adapters/adv/` and `build-adv-release/Adapters/adv/`.
- `ctest --test-dir build-host --output-on-failure`: 5/6 tests pass. The
  remaining `instrument_import_e2e` failure is the existing sample-import
  failure (#370), not a filesystem or USB ownership test. The review
  regression cases for bus resets and explicit project-version loading pass.
- Review follow-up: bus reset now retires the MSC session and waits for a
  fresh mount instead of rolling back enumeration; ADV-only reconciliation
  calls are guarded for portable builds. Project/config fingerprints,
  explicit-version loading, stream-cache draining, browser invalidation,
  resident/streamed sample preflight and write blocking are connected to the
  export/return lifecycle.
- The new MSC endpoint and sector buffers are placed in `.RAM_D2`; the map
  shows `_mscd_epbuf` at `0x30000000` and `mscSectorBuffer` at `0x30008320`.
- Not run on hardware: flashing, MSD enumeration/mount, read-only and write
  fault matrix, timing/watchdog measurements, and filesystem hash checks.
  An OpenOCD reset/halt attempt timed out before `load`; no new image was
  flashed, and the debugger was stopped for a physical power-cycle/reconnect.
- Release identity remains blocked: the development MSC descriptor currently
  reuses PID `0x6192`. A distinct allocated PID must be supplied; do not invent
  or take an adjacent production PID.
- The retained-session marker is not implemented. No durable-storage retention
  and recovery-acknowledgement design has been verified, so power-loss
  detection remains an explicit design gap rather than a claimed safeguard.
- The WASM build was not run because Emscripten is not installed in this
  environment.
- MSC writes default to read-only. `ADV_USB_MSC_WRITE_ENABLED=1` is reserved
  for the later controlled write test build, not normal firmware use.
