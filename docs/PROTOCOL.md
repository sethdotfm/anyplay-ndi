# Protocol, version 1.1

DISCLOSURE: This was written by an LLM.

AnyPlay starts the helper. Commands go to its stdin and events come from its stdout. Each message is one line of JSON in UTF-8 with a `type`, at most 64 KiB long. Stderr is the log. The base is protocol 1.0 of AnyPlay's ADR 0013 (`docs/adr/0013-decklink-helper-program.md`, NDI section). Version 1.1 adds what is marked **1.1** and changes nothing else, so a 1.0 client can talk to it.

A receiver ignores fields and types that it does not know. Another major version ends the helper with an `error`. The end of stdin, or a closed stdout, also ends the helper.

## Messages

| Message | From | Fields | Meaning |
| --- | --- | --- | --- |
| `hello` | both | `version` {`major`, `minor`}, `helper` or `app`, `runtime` (helper only) | The helper sends it first. `runtime` is false when the NDI runtime is not installed |
| `list_sources` | AnyPlay | none | The first one takes about 1.5 s, for discovery |
| `sources` | helper | `sources[]`: `name`, `url` (optional) | The sources that are known now |
| `open_source` | AnyPlay | `name`, `bandwidth` (`highest`, `lowest`) | Replaces the open source |
| `opened` | helper | `shm` {`name`, `size`}, `format` | Sent at the first picture, not before |
| `format` | helper | `format`, `shm` **1.1** | The source changed. Pictures now go to the new `shm` |
| `timecode` | helper | `ticks` | Once for each picture, after its slot is complete. 100 ns ticks. 9223372036854775807: the sender set none |
| `status` | helper | `state` (`idle`, `running`, `no_signal`), `dropped` | On each change, and once a second while running |
| `error` | helper | `code`, `reason` | `reason` is plain words for the operator |
| `close` | AnyPlay | none | Answered with `status` `idle`. The helper stays up |
| `bye` | AnyPlay | none | The helper exits |

`format` has `codec` (always `full` now), `width`, `height`, `fps_num`, `fps_den`, `progressive`, `audio_channels`, `sample_rate` and `bandwidth`. Channels and sample rate are 0 while the source has sent no audio. The first picture waits up to 0.5 s for audio, so a normal source opens once, with its channels.

| Error code | When |
| --- | --- |
| `no_driver` | The NDI runtime is not installed |
| `no_device` | The source did not open |
| `bad_mode` | The picture is larger than 16384 on one side |
| `io` | The shared memory could not be made. The source is closed |
| `internal` | A command was too long, or the major versions differ |

## Loss and return

The state is `no_signal` as soon as the source goes offline, and after 2 s without a picture in every other case. A source that is not on the network is not an error: `open_source` gives `no_signal` after 2 s, and `opened` when the source appears.

When pictures return, the helper goes on by itself. With the same format the memory stays the same and `status` `running` comes. With another format, `format` with a new `shm` comes first.

## Shared memory

The helper makes the area and AnyPlay maps it for reading and writing. On macOS the name is for `shm_open`; on Windows it is for `OpenFileMapping`. All numbers are little-endian.

One area holds one format. Each `opened` and each `format` message names a new area, and the helper then takes the old name away. A mapping that AnyPlay has stays valid until AnyPlay removes it. If a name is already gone, a newer `format` or `status` message is on its way.

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `[u8;4]` | `APDL` |
| 4 | u32 | Layout version, 1 |
| 8 | u32 | Slot count |
| 12 | u32 | Bytes for the picture in a slot |
| 16 | u32 | Bytes for the audio in a slot. This is room, not the length |
| 20 | u32 | Audio channels |
| 24 | u64 | Write count: slots that the helper completed |
| 32 | u64 | Read count: slots that AnyPlay took. AnyPlay writes it |
| 40 | u64 | Dropped: slots that the helper overwrote before AnyPlay took them, in this area |
| 48 | u64 | **1.1** Offset of the slot records |
| 56 | u32 | **1.1** Bytes for each slot record, now 64 |
| 60 | u32 | 0 |

Slot `n % slots` starts at `64 + (n % slots) * (picture bytes + audio bytes)`: first the picture, then the audio.

- **Picture:** 8-bit B, G, R, A, rows packed, top line first. Alpha is 255 when the source has none. An interlaced picture holds both fields, with the upper field in lines 0, 2, 4 and so on.
- **Audio:** interleaved signed 32-bit samples, as many as came since the last picture. The number changes from slot to slot. The NDI reference level (a sine of ±1.0) is at -20 dBFS, as SMPTE sets it, and louder samples clip at full scale.

**1.1** Each slot has a record at `records + (n % slots) * record bytes`:

| Offset | Type | Field |
| --- | --- | --- |
| 0 | u64 | `n + 1` when the slot holds picture `n`. 0 while the helper writes it |
| 8 | i64 | NDI timecode, as in `timecode` |
| 16 | u32 | Audio samples in the slot, for each channel |
| 20 | u32 | Flags: 1 interlaced, 2 the source has alpha, 4 the signal or the audio broke before this slot |
| 24 | | 0, reserved |

To read slot `n`:

1. If the read count is not below the write count, there is nothing new.
2. `n` is the read count. If that is more than `slots` behind the write count, `n` is the write count minus 1.
3. Load the record's first field with acquire order. It must be `n + 1`.
4. Copy the picture and the audio.
5. After an acquire fence, load the field again. If it changed, the helper overwrote the slot: throw the copy away.
6. Set the read count to `n + 1`.

The helper never waits for AnyPlay.

## After a kill

On macOS the name and its memory outlive a helper that was killed. Each helper keeps its names in `$TMPDIR/anyplay-ndi-<pid>.shm`, and the next helper to start removes those of dead processes. A client avoids the wait: send `bye` and give the helper a moment to exit before the kill.
