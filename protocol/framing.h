#ifndef IOBS_FRAMING_H
#define IOBS_FRAMING_H

/*
 * Shared little-endian framing for IphoneOBS.
 * Field layout is normative in ../PROTOCOL.md. Do not cast C structs onto
 * the wire: the layout is packed and unaligned.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IOBS_BEACON_PORT 47821
#define IOBS_VERSION 1

#define IOBS_TYPE_HELLO 1
#define IOBS_TYPE_VIDEO 2
#define IOBS_TYPE_BYE 3

#define IOBS_FLAG_KEYFRAME 0x1u

#define IOBS_MAX_PAYLOAD (8u * 1024u * 1024u)
#define IOBS_MAX_NAME 255

#define IOBS_HELLO_HEADER 11u
#define IOBS_VIDEO_HEADER 17u
#define IOBS_BYE_SIZE 1u
#define IOBS_BEACON_HEADER 14u

struct iobs_hello {
	uint16_t width;
	uint16_t height;
	uint16_t fps;
	const uint8_t *extradata;
	uint32_t extradata_len;
};

struct iobs_video {
	uint64_t pts_us;
	uint32_t flags;
	const uint8_t *nal;
	uint32_t nal_len;
};

struct iobs_message {
	uint8_t type;
	struct iobs_hello hello;
	struct iobs_video video;
};

struct iobs_beacon {
	uint8_t version;
	uint16_t tcp_port;
	uint16_t width;
	uint16_t height;
	uint16_t fps;
	const uint8_t *name;
	uint8_t name_len;
};

uint16_t iobs_read_u16(const uint8_t *p);
uint32_t iobs_read_u32(const uint8_t *p);
uint64_t iobs_read_u64(const uint8_t *p);
void iobs_write_u16(uint8_t *p, uint16_t v);
void iobs_write_u32(uint8_t *p, uint32_t v);
void iobs_write_u64(uint8_t *p, uint64_t v);

int iobs_parse_payload(const uint8_t *payload, uint32_t length, struct iobs_message *out);

int iobs_pack_hello(uint8_t *dst, size_t dst_cap, uint16_t width, uint16_t height, uint16_t fps,
		    const uint8_t *extradata, uint32_t extradata_len, size_t *out_len);

int iobs_pack_video(uint8_t *dst, size_t dst_cap, uint64_t pts_us, uint32_t flags, const uint8_t *nal,
		    uint32_t nal_len, size_t *out_len);

int iobs_pack_bye(uint8_t *dst, size_t dst_cap, size_t *out_len);

int iobs_parse_beacon(const uint8_t *packet, size_t length, struct iobs_beacon *out);

int iobs_pack_beacon(uint8_t *dst, size_t dst_cap, uint16_t tcp_port, uint16_t width, uint16_t height,
		     uint16_t fps, const uint8_t *name, uint8_t name_len, size_t *out_len);

/* 1 = one full frame is buffered, 0 = need more bytes, -1 = illegal length. */
int iobs_take_frame(const uint8_t *data, size_t length, const uint8_t **payload, uint32_t *payload_len,
		    size_t *frame_size);

int iobs_extradata_is_annexb(const uint8_t *data, size_t len);

/* Convert an AVCDecoderConfigurationRecord into annex-B SPS/PPS (start code 00 00 00 01). */
int iobs_avcc_to_annexb(const uint8_t *avcc, size_t len, uint8_t *dst, size_t dst_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
