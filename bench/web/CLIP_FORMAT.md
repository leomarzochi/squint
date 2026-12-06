# `.seclip` clip format (version 1)

Raw luminance clips for the browser replay harness (`replay.html`), the demo's record mode and the
open-source comparators. It is deliberately trivial: a JSON header followed by uncompressed Y8 frames.

Reader/writer: `js/src/clip.ts` (`ClipWriter`, `decodeSeclip`, `decodeY4m`, `decodeClip`).
Node writer: `bench/web/scripts/gen-synthetic-clips.mjs`.

## Layout
| Offset | Size | Content |
|---|---|---|
| 0 | 8 | ASCII magic `SECLIP01` |
| 8 | 4 | `N`, uint32 little-endian: header length in bytes |
| 12 | N | Header, UTF-8 JSON, right-padded with spaces (0x20) so that `12 + N` is a multiple of 8 |
| 12+N | `frameCount × width × height` | Frames: Y8, row stride = `width`, concatenated in capture order |

Frame `i` starts at byte `12 + N + i × width × height`. Every frame has the same size: a recorder must
stop (or start a new clip) if the resolution changes. A truncated file is valid. Readers use
`floor((fileSize − 12 − N) / (width × height))` frames.

## Header fields
| Field | Type | Required | Meaning |
|---|---|---|---|
| `format` | `"seclip"` | yes | |
| `version` | `1` | yes | Bumped on incompatible changes |
| `width`, `height` | int | yes | Frame size in pixels |
| `pixelFormat` | `"Y8"` | yes | 8-bit luma, BT.601-ish (`Y = (77R + 150G + 29B) >> 8` when converted from RGB) |
| `frameCount` | int | yes | Number of frames |
| `fps` | number | yes | Nominal rate, `(frameCount − 1) × 1000 / lastTimestamp`. Informational |
| `timestampsMs` | number[] | yes | Capture time of each frame in ms, relative to frame 0 (= 0). **Replay timing uses this** |
| `createdAt` | ISO string | yes | |
| `source` | string | yes | `demo-record`, `synthetic:<generator>`, `y4m:<name>`, … |
| `tags` | string[] | yes | Condition tags (docs/07), e.g. `dim`, `glare`, `motion`, `small`, `screen`, `curved`, `far` |
| `expected` | `{symbology: "qr"\|"code128", text}[]` | no | Ground truth. Without it, any read counts as "read" |
| `notes` | string | no | Free text (lux, distance, label material) |
| `device` | object | no | Recorder info: `userAgent`, `platform`, `hardwareConcurrency`, `deviceMemory`, `screen`, `cameraLabel`, `cameraSettings` (MediaTrackSettings), `backend`, `variant`, `tier`, `frameSource` |

Unknown fields must be preserved or ignored by readers.

## Notes
- Demo recordings hold the frames **the worker processed** (the 1-in-flight backpressure applies), with
  their real arrival timestamps. Replay therefore reproduces the recorded cadence. Tick "record only" in
  the demo to skip decoding and get close to the camera rate.
- Size: 1280×720 is 0.92 MB per frame, so about 28 MB per second at 30 fps. The demo caps clip length
  (default 6 s). Compress for storage (zstd/gzip work well on the files). The harness reads them raw.
- `.y4m` (YUV4MPEG2) is also accepted by the replay. Only the Y plane is used, for `C420*`, `C422`,
  `C444` and `Cmono`. Timestamps come from `F<num>:<den>`.
