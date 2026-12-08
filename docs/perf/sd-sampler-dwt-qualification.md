# SD Sampler DWT qualification

Captured on the Advance board with all eight SD Sampler channels rendering for
30.17 seconds. The Release firmware was built with `ENABLE_PROFILING=OFF` to
avoid periodic text reports on the audio task; the DWT-backed RAM counters remain
active independently of that option. The matching raw snapshots and summary are
in [sd-sampler-dwt-qualification.json](sd-sampler-dwt-qualification.json).

The per-channel timing instrumentation was added temporarily for this capture
and has been removed from product source. This report and its raw data are the
retained measurement evidence; the current capture script does not emit these
sampler-specific fields.

The existing voice allocation reserves 50% of total CPU time for all eight
instrument channels, or 6.25% per channel. `voiceRenderByChannel` measures each
complete channel render path. `samplerRenderByChannel` measures the SD Sampler
source path within it.

| DWT measurement | Observed | Budget | Result |
| --- | ---: | ---: | --- |
| SD Sampler sources, all channels | 13.97% | 50.00% | Pass |
| Complete voice render, all channels | 16.07% | 50.00% | Pass |
| Busiest channel complete render | 2.65% | 6.25% | Pass |
| Maximum single channel-render call | 0.622 ms | — | — |
| Audio preparation mean / maximum | 4.36 / 5.70 ms | 18.18 ms average buffer interval | Pass |
| Audio DMA underruns | 0 | 0 | Pass |

All eight channels recorded 1,660 complete voice render calls and 1,660 sampler
source render calls. No SD read failures, SD errors, timeouts, or queue
overflows occurred.

The capture did record 34 unavailable-page events and 17 interpolation misses.
These do not change the CPU budget result, but they mean this workload was not a
clean sample-continuity qualification. The counters do not attribute the cause;
high-pitch page demand or request timing needs separate investigation.

The timing scopes use DWT cycle counts over wall-clock capture time. They include
interrupt/preemption time and should be read as conservative elapsed shares, not
exclusive CPU measurements. The two debugger snapshots briefly halt the target.
