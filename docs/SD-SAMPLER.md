# SD Sampler qualification build

Configure an Advance Release build with
`-DENABLE_SD_SAMPLER_TEST_SELECTION=ON -DRELEASE_DEBUG_SYMBOLS=ON`.
In that build, select **SD SAMPLER** on the Instrument screen and choose
**Select WAV** to open the browser. Use the browser's Import action to assign
the selected WAV. Audio is converted with the project import settings and
stored in the project's `stream-samples` directory. The browser can also
assign existing files in that directory. Use the instrument audition shortcut
to play the sample at its configured root note.

The instrument supports One Shot, Loop, and Ping Pong. Set Start above Loop
End for reverse playback. In a reverse loop, put Loop Start above Loop End.
The waveform samples the file in bounded buckets while the transport is idle.
Its markers show the configured bounds and the active playback position.

Supported instrument commands include arpeggio, pitch slide, legato, fine
tune, volume, pan, retrigger, filter cutoff and resonance, low-pass filter,
and crush. Playback and loop offsets leave SD Sampler playback unchanged.
The same phrase can still use those offsets on a resident Sampler.

Keep a standalone export's `.pti` and matching `.wav` companion together.
A project with an unavailable asset retains its filename and settings.
Use **Select WAV** to relink it. The browser build preserves the type and
asset reference and displays that playback requires Advance.

Use the [streaming performance capture procedure](MSAMPLER-PERF.md) with the
matching Release ELF. Record `sdSamplerColdStarts` separately from steady
playback. Check `pageMisses`, `interpolationMisses`,
`sdSamplerReadFailures`, and `audioUnderruns` over each workload. The
[temporary eight-channel DWT capture](perf/sd-sampler-dwt-qualification.md)
passed the voice CPU allocation but recorded page and interpolation misses, so
sample continuity and pitch/card limits still need hardware qualification.
