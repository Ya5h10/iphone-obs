# IOBS wire protocol

Video only. There is no audio message and no audio track. Multi-byte integers are little-endian and packed with no padding. Do not overlay a C struct on these bytes.

The byte vectors in `protocol/test_roundtrip.py` and `protocol/test_roundtrip.c` are normative for a hello, one video access unit, a bye, a discovery beacon, and the AVCDecoderConfigurationRecord to annex-B conversion. Both sides must produce the same hex.

## Discovery beacon

The phone sends this UDP datagram about once a second to `255.255.255.255` port **47821**. The iOS app also sends the same datagram to each IPv4 interface broadcast address so a network that drops the limited broadcast can still be discovered. Receivers bind `0.0.0.0:47821`.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | Magic `IOBS` (`49 4F 42 53`) |
| 4 | 1 | Version `1`. Other versions are ignored. |
| 5 | 2 | TCP port, little-endian |
| 7 | 2 | Width, little-endian. Locked to 1920. |
| 9 | 2 | Height, little-endian. Locked to 1080. |
| 11 | 2 | Frames per second, little-endian. Locked to 30. |
| 13 | 1 | Name length in bytes, 0–255 |
| 14 | N | UTF-8 device name, exactly `name_len` bytes |

The packet length is `14 + name_len`. A beacon with `tcp_port`, width, height, or fps of 0 is ignored. The OBS plugin drops a phone that has not beaconed for 3 seconds.

## TCP session

The phone is the server and listens on an ephemeral port (the beacon's `tcp_port`). OBS connects. Several clients may be connected; each receives the same bytes.

Each frame is:

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 4 | `payload_length`, little-endian, not including these 4 bytes |
| 4 | `payload_length` | Payload. First byte is the message type. |

`payload_length` must be from 1 through 8 MiB (8388608). Zero and anything larger abort the read.

### Type 1, hello

Sent once the encoder has SPS and PPS, before video for that client. Sent again if the parameter sets change.

| Payload offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Type `1` |
| 1 | 2 | Width |
| 3 | 2 | Height |
| 5 | 2 | Frames per second |
| 7 | 4 | `extradata_len` |
| 11 | `extradata_len` | Extradata |

`payload_length` is `11 + extradata_len`.

**Extradata is an AVCDecoderConfigurationRecord** (ISO/IEC 14496-15), not annex-B. The iOS app builds it from the encoder SPS and PPS. Fields inside that record are big-endian, which is the ISO layout, even though the TCP envelope around it is little-endian:

| Record offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | `configurationVersion` = 1 |
| 1 | 1 | `AVCProfileIndication` (SPS byte 1) |
| 2 | 1 | `profile_compatibility` (SPS byte 2) |
| 3 | 1 | `AVCLevelIndication` (SPS byte 3) |
| 4 | 1 | `0xFF` (reserved `111111` plus `lengthSizeMinusOne` = 3) |
| 5 | 1 | `0xE0 \| numSPS` (one SPS, so `0xE1`) |
| 6 | 2 | SPS length, big-endian |
| 8 | N | SPS NAL, no start code |
| 8+N | 1 | Number of PPS NALs |
| 9+N | 2 | PPS length, big-endian |
| 11+N | M | PPS NAL, no start code |

The plugin does **not** hand this record to FFmpeg as AVCC extradata. That would switch the decoder into length-prefixed mode and reject the annex-B video below. It parses the record, rebuilds annex-B parameter sets (`00 00 00 01` + NAL for each SPS and PPS), and uses those as annex-B extradata. If `extradata` already begins with a start code (`00 00 01` or `00 00 00 01`), it is used as annex-B directly. Optional bytes after the PPS in a full AVCDecoderConfigurationRecord are ignored.

### Type 2, video

One access unit.

| Payload offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | Type `2` |
| 1 | 8 | Presentation timestamp, microseconds, little-endian |
| 9 | 4 | Flags. Bit 0 is set for a keyframe. Other bits are 0. |
| 13 | 4 | `nal_len`, byte length of the access unit |
| 17 | `nal_len` | Access unit, annex-B, including start codes. `nal_len` must be greater than 0. |

`payload_length` is `17 + nal_len`.

A keyframe access unit is `00 00 00 01` + SPS + `00 00 00 01` + PPS + the encoder NALs converted from AVCC length prefixes to `00 00 00 01` start codes. A non-keyframe is only the converted slice NALs. There are no B-frames. The timestamp origin is the capture clock, not necessarily zero.

The plugin turns `pts_us * 1000` into the OBS frame timestamp in nanoseconds and outputs `VIDEO_FORMAT_I420` or `VIDEO_FORMAT_NV12`.

### Type 3, bye

Payload is the single byte `3`. `payload_length` is 1. The phone sends this when streaming stops, then closes the socket. The source clears its frame and reconnects when a fresh beacon is seen.

## Encoder contract

- 1920×1080, 30 fps, back camera
- H.264 Baseline, CAVLC, `AllowFrameReordering` false
- Real-time, average bitrate 6 Mbps, keyframe interval 30 frames and 1 second
- Prefer `MaxFrameDelayCount` 0 when the encoder accepts it (no look-ahead hold)
- Annex-B on the video messages; AVCDecoderConfigurationRecord on hello

## Latency contract (both sides)

- TCP: `TCP_NODELAY` on the phone listener and on the OBS client. No Nagle delay on either end.
- Phone: at most one in-flight TCP send per OBS client. If a client is still draining a previous access unit, later units are dropped and that client waits for the next keyframe.
- OBS: async unbuffered source. If the TCP receive buffer grows past ~256 KiB of unread framed data, the plugin flushes the decoder and skips to the next keyframe (or hello) instead of decoding the backlog.
- Presentation timestamps are capture-clock microseconds; the plugin uses `pts_us * 1000` nanoseconds for OBS. There are no B-frames, so decode order matches display order.
