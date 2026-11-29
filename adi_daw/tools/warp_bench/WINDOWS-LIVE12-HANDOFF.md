# Ableton Live 12 comparison on Windows

The accessible task host is Linux x86-64. Its command, launcher, process and install-directory checks returned no Ableton Live instance. Run this handoff on a Windows workstation with an authorized Live 12 installation that exposes all three modes. Capture the exact build and edition from About Live. The prior project audit used Live 12.4. New Live exports, Windows CPU readings, and hardware roundtrip readings are unavailable on the task host. [Ableton system requirements](https://help.ableton.com/hc/en-us/articles/115001663530-Live-Minimum-System-Requirements)

## Inputs and files

Work outside the repository. Keep the supplied manifest.json and three exact source WAVs. The sources are 48 kHz 24-bit PCM, 384,000 frames, four bars of 4/4 at 120 BPM. Drums and mix are stereo and bass is mono. Every export is stereo. The manifest identifies every source hash and labelled attack. Import the supplied mix.wav as its own source. Give each track its source name.

Export 54 combinations of three modes, six cases and three source tracks. Use the following directory layout.

~~~text
sources/{drums,bass,mix}.wav
live/{re-pitch,beats,complex-pro}/{unity,slow-05,fast-05,slow-30,fast-30,ramp}/{drums,bass,mix}.wav
~~~

| Case ID | Song Tempo in Live | Expected nearest frames at 48 kHz |
| --- | --- | ---: |
| unity | 120 BPM | 384000 |
| slow-05 | 114 BPM | 404211 |
| fast-05 | 126 BPM | 365714 |
| slow-30 | 84 BPM | 548571 |
| fast-30 | 156 BPM | 295385 |
| ramp | 84 BPM at 1.1.1 to 156 BPM at 5.1.1 | 396185 |

All rows span Arrangement **1.1.1 through the exclusive 5.1.1 edge**, 16 quarter beats. The ramp is straight in musical beat coordinates. Record each WAV's actual frame count and preserve its original bytes for unaligned analysis. The manifest gives the nearest frame for every beat. The companion clock reference gives both nearest and mathematical-ceiling endpoint counts.

## Set up the Arrangement

1. In a new 4/4 Set at 120 BPM, set **Settings → Audio** to 48,000 Hz and record the interface and driver. Switch to Arrangement. Turn off Link, EXT, external tempo following and metronome. Use **Back to Arrangement** if Session playback has overridden a track.
2. Import on separate audio tracks at 1.1.1 from fresh source copies with no .asd sidecars. In **Settings → Record, Warp & Launch**, set **Loop/Warp Short Samples** to **Unwarped One Shot** and turn off **Auto-Warp Long Samples** for the import. Keep the source hashes fixed.
3. In each clip, turn **Warp** on. At the first source sample use **Set 1.1.1 Here** and **Warp From Here (Straight)**, then verify the first marker's **Seg. BPM** is 120. Verify the right source boundary, frame 384,000 at 8.000 seconds, maps to clip 5.1.1. Keep the source grid straight with no interior Warp Markers. Set clip Start 1.1.1 and End 5.1.1. Record the two source-to-beat endpoint coordinates and save the Set.
4. Use **Follow** on the Arrangement clip's **Lead/Follow** switch. Turn off clip Loop, Arrangement Loop, Reverse and RAM. Use 0 dB clip, track and Main gain, centered pan, no groove, no clip envelopes, no devices and no sends. Keep Pitch at 0 semitones and 0 cents where active. Inspect both edges and clear any authored or automatic Arrangement fade handles.
5. Change the song clock and mode from this template. Constant cases use the Control Bar tempo with no Song Tempo automation. For the ramp, open **Main → Mixer → Song Tempo** in Arrangement Automation Mode. Set breakpoints at **1.1.1 = 84.00** and **5.1.1 = 156.00** via **Edit Value**. Keep a single straight segment and check the midpoint is 120 BPM at **3.1.1**. Re-enable Automation if its override light is on. Capture the endpoints and the segment.

[Live Warp and Lead/Follow](https://www.ableton.com/en/live-manual/12/audio-clips-tempo-and-warping/) · [Tempo automation and exact breakpoint values](https://www.ableton.com/en/live-manual/12/automation/) · [Live Clip View](https://www.ableton.com/en/live-manual/12/clip-view/)

## Mode settings and ADI parity

| Live mode and output ID | Live settings and evidence | ADI behavior |
| --- | --- | --- |
| **Re-Pitch**, re-pitch | Choose Re-Pitch. Independent Transposition is inactive. Record the chosen mode and 120 source grid. | Prepared audio uses the pinned libsamplerate 0.2.2 sinc-best converter. Arrangement streaming builds its band-limited sampler from that converter. Pitch follows speed in both nominal cases. |
| **Beats**, beats | For every canonical export use **Preserve = Transients**, **Transient Loop Mode = Loop Forward**, **Transient Envelope = 100**, and zero Pitch. The manual names the three loop choices **Loop Off**, **Loop Forward**, and **Loop Back-and-Forth**. At 100 the envelope adds no decay. Read the fresh factory settings separately before setting the comparison values. | The saved ADI Arrangement path uses its native slicer, automatic ADI transient detection, **Forward**, and envelope 1, equivalent to 100 on the 0–100 control. Live and ADI make independent transient detections. |
| **Complex Pro**, complex-pro | Choose Complex Pro, set Pitch to 0 semitones and 0 cents, and record fresh **Formants** and **Envelope**. Retain both defaults. The manual gives **128** as the Envelope default, specifies that **100%** preserves formants and states that Formants has no effect at zero transposition. Confirm the fresh Formants readout. | ADI uses pinned Rubber Band 4.0.0 R3 with formant preservation, unity formant scale at zero transpose and zero extra formant shift. It has no Live Envelope equivalent. Record whether the actual ADI export used prepared or streaming audio. |

Before changing the Beats controls, capture a **fresh factory-default receipt** with the exact build, fresh import, **Preserve**, **Transient Loop Mode** and **Transient Envelope**. The prior Live 12.4 result N8 M6-13 observed **Loop Back-and-Forth**. Save that receipt under **live-receipts/factory-default/**. Put any optional factory-default audio comparison in that same folder instead of the primary matrix. Capture the three explicit Beats settings again for the canonical cases. Treat audible parity as a measured waveform and listening result. [Live mode descriptions](https://www.ableton.com/en/live-manual/12/audio-clips-tempo-and-warping/) · [Prior Live 12.4 M6-13 audit](https://github.com/arieladi/Adi/blob/bc323b1cd760aa49e983bf648b97279d14be7e84/adi_daw/collab/window/live-clip-view-audit-2026-11-16.md#4-where-measurement-manual-and-our-rows-disagree) · [ADI Warp documentation](https://github.com/arieladi/Adi/blob/bc323b1cd760aa49e983bf648b97279d14be7e84/adi_daw/docs/ENGINE-WARP.md) · [ADI plan defaults](https://github.com/arieladi/Adi/blob/bc323b1cd760aa49e983bf648b97279d14be7e84/adi_daw/src/adi/audio/warp.hpp#L23) · [Pinned dependencies](https://github.com/arieladi/Adi/blob/bc323b1cd760aa49e983bf648b97279d14be7e84/adi_daw/tools/fetch_external.sh) · [Rubber Band R3 API](https://breakfastquay.com/rubberband/code-doc/classRubberBand_1_1RubberBandStretcher.html)

## Export and check

1. Select Arrangement time from 1.1.1 to 5.1.1 and open **File → Export Audio/Video**. Confirm **Render Start = 1.1.1** and **Render Length = four bars**. Choose the named individual track, or choose **Selected Tracks Only** with exactly the three source tracks selected.
2. Set **Sample Rate = 48000**, **Encode PCM = On**, **File Type = WAV**, **Bit Depth = 32**. Turn off **Normalize**, **Convert to Mono**, **Render as Loop**, **Include Return and Main Effects** if enabled, **Create Analysis File**, **Encode MP3**, and video. Use **No Dither** if selectable. Dither is unavailable at 32 bits.
3. Write each WAV to its canonical mode/case/source path. If Live appends track names, move the outputs to their matching canonical paths and record the filename mapping. Save the Set or screenshots of the mode, tempo and export controls.
4. Confirm actual 32-bit IEEE float encoding, stereo, 48 kHz, frame count and SHA-256. For example, run **ffprobe -v error -select_streams a:0 -show_entries stream=codec_name,sample_rate,channels,time_base,duration_ts -of json FILE** and **Get-FileHash -Algorithm SHA256 FILE**. The expected codec is **pcm_f32le**. At **time_base = 1/48000**, **duration_ts** is the frame count. Keep any nonconforming result and its setup receipt so the discrepancy can be diagnosed.

[Live export controls](https://www.ableton.com/en/live-manual/12/managing-files-and-sets/#exporting-audio-and-video) · [Live audio fact sheet](https://www.ableton.com/en/live-manual/12/audio-fact-sheet/)

## Windows playback CPU

Compare Live and ADI playback on the same Windows machine, interface, ASIO driver, 48 kHz rate and device buffer. Use 256 frames where both engines accept it. Otherwise use and record a common supported value. Record CPU model and logical processor count, Windows build, interface, driver version, configured rate, actual buffer frames, Live's reported input and output latency, and any dropouts. Use an isolated one-source Set for each interval.

Warm the case with one playback pass. Capture a stopped baseline and three four-second playback windows starting about one second after 1.1.1. Verify the captured window remained within the four bars. Record the playhead interval and whether first-start behavior was measured separately. Capture **Average** and **Current** Live meter readings on matching passes and label which is which. Live's meter describes audio-buffer processing time relative to its deadline. Windows process CPU measures scheduled process time across cores. Record both. Capture any offline render wall time separately. [Live's CPU Meter](https://help.ableton.com/hc/en-us/articles/360019151379-Live-s-CPU-Meter)

Find the exact Live PID in Task Manager or Get-Process. Substitute its PID and a case label, then start the block during the intended playback interval. Save each returned JSON object with the case metadata. For ADI rerun the same process sampling on its PID under identical playback conditions.

~~~powershell
$livePid = 12345
$label = 'beats/slow-05/drums/warm-1'
$logical = [Environment]::ProcessorCount
$clock = [Diagnostics.Stopwatch]::StartNew()
$before = Get-Process -Id $livePid -ErrorAction Stop
$identity = $before.StartTime
$cpuBefore = $before.TotalProcessorTime.TotalSeconds
$t0 = $clock.Elapsed.TotalSeconds
$utc = [DateTimeOffset]::UtcNow.ToString('o')
Start-Sleep -Milliseconds 4000
$after = Get-Process -Id $livePid -ErrorAction Stop
if ($after.StartTime -ne $identity) { throw 'Process changed during measurement' }
$cpuAfter = $after.TotalProcessorTime.TotalSeconds
$elapsed = $clock.Elapsed.TotalSeconds - $t0
$cpuSeconds = $cpuAfter - $cpuBefore
[pscustomobject]@{
    label = $label
    start_utc = $utc
    process_id = $livePid
    logical_processors = $logical
    window_seconds = $elapsed
    process_cpu_seconds = $cpuSeconds
    percent_of_one_logical_cpu = 100 * $cpuSeconds / $elapsed
    percent_of_logical_capacity = 100 * $cpuSeconds / ($elapsed * $logical)
} | ConvertTo-Json
~~~

[Microsoft Get-Process](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.management/get-process?view=powershell-5.1) · [Process TotalProcessorTime](https://learn.microsoft.com/en-us/dotnet/api/system.diagnostics.process.totalprocessortime)

## Measured hardware roundtrip

Patch a physical line output to a line input. Use an ASIO roundtrip utility such as RTL Utility with the same interface, driver, ports, 48 kHz and actual buffer used for the playback tests. Close other ASIO clients if the driver requires exclusive access. Choose the hardware channels and verify the returned signal before collecting at least three runs. Record the measured roundtrip in samples and milliseconds, the range across runs, tool version, actual buffer, interface ports, and separately the driver's reported input and output components.

Set the hardware-roundtrip status to **unavailable** when that cable, access or measurement is unavailable. Driver-reported latency, a compensated Live recording and export onset times remain distinct records. [RTL Utility and physical loopback](https://oblique-audio.com/rtl-utility.php) · [Ableton Driver Error Compensation](https://help.ableton.com/hc/en-us/articles/115000234830-Driver-Error-Compensation-FAQ)

## Unaligned realtime arrival

Make a separate capture for realtime timing. Route the warped target to one output and an unwarped sync cue on the same Arrangement clock to a second independent output. Capture both simultaneously using one 48 kHz recorder clock, with the same client audio buffer as the playback run. Use a separate recorder or an uncompensated raw loopback utility. Live applies driver-latency compensation to its own Monitor Off recordings. Record both channels on the same raw capture stream. Keep Live's playback **Delay Compensation** state fixed and record it, along with actual ports, interface and clock. Apply the same measurement setup to ADI.

First send the same unwarped cue to both outputs and capture the arrival difference as the path-skew control. Use fixed sample rate, channels, routing and level throughout. For the Warp pass, place short unwarped reference clicks on agreed interior musical beats such as 2.1.1, 3.1.1 and 4.1.1. Match them to the corresponding primary attacks in the source manifest. The interior cues avoid edge declicking. Document any separate start-of-clip test and its edge conditions.

Record the reference arrival frame, target arrival frame, chosen onset window and detection rule for each event. Preserve the original simultaneous capture WAV. Report the raw target-minus-reference frame difference and the difference after subtracting the measured path skew. Mark an ambiguous onset or missing loopback equipment as unresolved. This measures relative realtime audible arrival under the recorded compensation, including any differences in transient shape. The driver's reported latency is a separate datum.

Keep the canonical exports at their original frame zero. Take any export onset or duration reading before analysis alignment. Store a derived alignment shift in the scoring receipt and leave WAV bytes intact. [Prior Live 11 edge-declick observation](https://github.com/arieladi/Adi/blob/bc323b1cd760aa49e983bf648b97279d14be7e84/adi_daw/collab/mac/live-probe/README.md)

## Return the receipts

Keep the manifest and all Live WAVs. Keep Sets, settings and export screenshots, file hashes, measured frame counts, CPU JSON, meter observations and any raw loopback WAVs under **live-receipts/**. For each case preserve the exact Live build and edition, Windows build, source hash, mode parameters, tempo coordinates, export flags and missing evidence. Keep benchmark audio outside the repository.

ADI's existing tools/warp_bench executable scores onset and tempo-analysis candidates. Its older Live acceptance generator supplies mono fixtures at different target tempos. The old macOS device-render harness drives Live 11.2. This comparison uses the supplied source kit and the 54 stereo output paths above. [Existing analysis and Live acceptance tooling](https://github.com/arieladi/Adi/blob/bc323b1cd760aa49e983bf648b97279d14be7e84/adi_daw/tools/warp_bench/README.md) · [Legacy macOS device harness](https://github.com/arieladi/Adi/blob/bc323b1cd760aa49e983bf648b97279d14be7e84/adi_daw/collab/mac/live-probe/README.md)
