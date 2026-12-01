# Framing notes

The byte layout lives in one C implementation, `framing.h` / `framing.c`. The OBS plugin compiles `framing.c` and parses every TCP payload and UDP beacon with it. The iOS app writes the same layout from `ios/IphoneOBS/WireProtocol.swift`. `PROTOCOL.md` is the field spec.

Messages are packed by hand. A C struct would insert padding between the type byte and the following `u64`, so none of the code casts a struct onto the socket buffer.

## Constants

| Name | Value |
| --- | --- |
| Beacon port | 47821 |
| Version | 1 |
| Hello / video / bye | 1 / 2 / 3 |
| Keyframe flag | bit 0 (`0x1`) |
| Max TCP payload | 8 MiB |
| Hello header before extradata | 11 bytes |
| Video header before the access unit | 17 bytes |
| Beacon header before the name | 14 bytes |

`iobs_take_frame` returns 1 when a full frame is buffered, 0 when more bytes are required, and -1 when the length is 0 or above 8 MiB.

`iobs_avcc_to_annexb` reads SPS and PPS sets out of an AVCDecoderConfigurationRecord and prefixes each NAL with `00 00 00 01`. That keeps FFmpeg in annex-B mode while hello extradata stays the ISO record.

## Round trip

`protocol/test_roundtrip.py` packs a hello (1920×1080@30 plus a sample AVCDecoderConfigurationRecord) and one keyframe video message (`pts_us = 1000000`, flag bit 0 set), parses them back, then compiles and runs `test_roundtrip.c` (the binary is written under the system temp directory) and requires the C bytes to match. It also checks a bye, a beacon named `Cam` on TCP port 5000, and the annex-B conversion of that record.

```bash
python3 protocol/test_roundtrip.py
```
