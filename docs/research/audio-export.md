# Native project-rate mixdown

The macOS arm64 project service shipped with Cubase Pro 16.0.5.174 sets a fixed
44,100 Hz in its ExportMix handler. In the thin projectplugin binary the call
at 0x2c8c passes double bits 0x40e5888000000000 and mode 2. The sample_rate
string is used by the response serializer. Sending a rate in JSON cannot
select another clock on this build.

The service creates SKIAudioExport via IHostClasses. Its IAudioExport interface
has two methods after FUnknown. Slot 3 copies a 76-byte file type, a double
sample rate and a 32-bit sample format ID. The selector at 0x100962898
matches the ID at offset 24 in the sample format table built at 0x1001e61a8.
The service uses 2 (int16). We request 5 (float32), distinct from 4 (int32),
and reject any direct WAV that does not contain 32-bit IEEE float samples. Slot 4 renders an IPath and an output channel
with start and duration in seconds (call at 0x2e28). The callee reads the
file type back from IPath, so both calls need the same WAV descriptor.
The mixdown engine exposes IMixdown3 on PAudioMixdownHost alongside IMixdown2,
IMixdown and ITriggerDefaultMixdown. The service does not call those interfaces
directly. Using IAudioExport keeps engine setup and teardown in Cubase.

ProjectApi::nativeExport uses the host main thread, the active project's rate,
a single unambiguous output, and a fresh FNPath inside a reserved cache directory.
The three new method fingerprints are generated with tools/abi/macos/gen_abi_fingerprints.py.
If any method cannot be resolved, export stops. No dialog command is dispatched.
The host WAV header must agree with the project rate before any delivery
processing. A native WAV from export_mix is moved unchanged. Delivery can still
sum shared vocal prints or apply requested gain at that same rate.

The same native export path is now used on Windows when the project rate is known;
its dependencies are resolved individually at runtime. Windows paths are normalized
before constructing the host IPath and compared after the host reads them back.
Cubase 16.0.10.208 x64 was checked live at 48,000 Hz / float32 without resampling.
So was the Arm64EC build of the same version.
If the project rate is unavailable, project-rate export fails explicitly. Only calls
that do not require a project-rate match can use the legacy project service.
