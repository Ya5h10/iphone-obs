#include "framing.h"

#include <string.h>

uint16_t iobs_read_u16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

uint32_t iobs_read_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint64_t iobs_read_u64(const uint8_t *p)
{
	return (uint64_t)iobs_read_u32(p) | ((uint64_t)iobs_read_u32(p + 4) << 32);
}

void iobs_write_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

void iobs_write_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

void iobs_write_u64(uint8_t *p, uint64_t v)
{
	iobs_write_u32(p, (uint32_t)v);
	iobs_write_u32(p + 4, (uint32_t)(v >> 32));
}

static int fits(size_t cap, size_t need)
{
	return need <= cap;
}

int iobs_parse_payload(const uint8_t *payload, uint32_t length, struct iobs_message *out)
{
	uint32_t extra_len;
	uint32_t nal_len;

	if (!payload || !out || length == 0)
		return -1;
	memset(out, 0, sizeof(*out));
	out->type = payload[0];

	if (out->type == IOBS_TYPE_HELLO) {
		if (length < IOBS_HELLO_HEADER)
			return -1;
		out->hello.width = iobs_read_u16(payload + 1);
		out->hello.height = iobs_read_u16(payload + 3);
		out->hello.fps = iobs_read_u16(payload + 5);
		extra_len = iobs_read_u32(payload + 7);
		if ((uint64_t)IOBS_HELLO_HEADER + extra_len != (uint64_t)length)
			return -1;
		out->hello.extradata_len = extra_len;
		out->hello.extradata = extra_len ? payload + IOBS_HELLO_HEADER : NULL;
		return 0;
	}

	if (out->type == IOBS_TYPE_VIDEO) {
		if (length < IOBS_VIDEO_HEADER)
			return -1;
		out->video.pts_us = iobs_read_u64(payload + 1);
		out->video.flags = iobs_read_u32(payload + 9);
		nal_len = iobs_read_u32(payload + 13);
		if (nal_len == 0)
			return -1;
		if ((uint64_t)IOBS_VIDEO_HEADER + nal_len != (uint64_t)length)
			return -1;
		out->video.nal_len = nal_len;
		out->video.nal = payload + IOBS_VIDEO_HEADER;
		return 0;
	}

	if (out->type == IOBS_TYPE_BYE)
		return length == IOBS_BYE_SIZE ? 0 : -1;

	return -1;
}

int iobs_pack_hello(uint8_t *dst, size_t dst_cap, uint16_t width, uint16_t height, uint16_t fps,
		    const uint8_t *extradata, uint32_t extradata_len, size_t *out_len)
{
	uint32_t payload_len;
	size_t total;

	if (!dst || !out_len)
		return -1;
	if (extradata_len && !extradata)
		return -1;
	payload_len = IOBS_HELLO_HEADER + extradata_len;
	if (payload_len > IOBS_MAX_PAYLOAD)
		return -1;
	total = 4u + (size_t)payload_len;
	if (!fits(dst_cap, total))
		return -1;
	iobs_write_u32(dst, payload_len);
	dst[4] = IOBS_TYPE_HELLO;
	iobs_write_u16(dst + 5, width);
	iobs_write_u16(dst + 7, height);
	iobs_write_u16(dst + 9, fps);
	iobs_write_u32(dst + 11, extradata_len);
	if (extradata_len)
		memcpy(dst + 15, extradata, extradata_len);
	*out_len = total;
	return 0;
}

int iobs_pack_video(uint8_t *dst, size_t dst_cap, uint64_t pts_us, uint32_t flags, const uint8_t *nal,
		    uint32_t nal_len, size_t *out_len)
{
	uint32_t payload_len;
	size_t total;

	if (!dst || !out_len || !nal || nal_len == 0)
		return -1;
	payload_len = IOBS_VIDEO_HEADER + nal_len;
	if (payload_len > IOBS_MAX_PAYLOAD)
		return -1;
	total = 4u + (size_t)payload_len;
	if (!fits(dst_cap, total))
		return -1;
	iobs_write_u32(dst, payload_len);
	dst[4] = IOBS_TYPE_VIDEO;
	iobs_write_u64(dst + 5, pts_us);
	iobs_write_u32(dst + 13, flags);
	iobs_write_u32(dst + 17, nal_len);
	memcpy(dst + 21, nal, nal_len);
	*out_len = total;
	return 0;
}

int iobs_pack_bye(uint8_t *dst, size_t dst_cap, size_t *out_len)
{
	if (!dst || !out_len || dst_cap < 5)
		return -1;
	iobs_write_u32(dst, IOBS_BYE_SIZE);
	dst[4] = IOBS_TYPE_BYE;
	*out_len = 5;
	return 0;
}

int iobs_parse_beacon(const uint8_t *packet, size_t length, struct iobs_beacon *out)
{
	uint8_t name_len;

	if (!packet || !out || length < IOBS_BEACON_HEADER)
		return -1;
	if (packet[0] != 'I' || packet[1] != 'O' || packet[2] != 'B' || packet[3] != 'S')
		return -1;
	if (packet[4] != IOBS_VERSION)
		return -1;
	name_len = packet[13];
	if (length != (size_t)IOBS_BEACON_HEADER + name_len)
		return -1;
	memset(out, 0, sizeof(*out));
	out->version = packet[4];
	out->tcp_port = iobs_read_u16(packet + 5);
	out->width = iobs_read_u16(packet + 7);
	out->height = iobs_read_u16(packet + 9);
	out->fps = iobs_read_u16(packet + 11);
	out->name_len = name_len;
	out->name = name_len ? packet + IOBS_BEACON_HEADER : NULL;
	return 0;
}

int iobs_pack_beacon(uint8_t *dst, size_t dst_cap, uint16_t tcp_port, uint16_t width, uint16_t height,
		     uint16_t fps, const uint8_t *name, uint8_t name_len, size_t *out_len)
{
	size_t total;

	if (!dst || !out_len)
		return -1;
	if (name_len && !name)
		return -1;
	total = (size_t)IOBS_BEACON_HEADER + name_len;
	if (!fits(dst_cap, total))
		return -1;
	dst[0] = 'I';
	dst[1] = 'O';
	dst[2] = 'B';
	dst[3] = 'S';
	dst[4] = IOBS_VERSION;
	iobs_write_u16(dst + 5, tcp_port);
	iobs_write_u16(dst + 7, width);
	iobs_write_u16(dst + 9, height);
	iobs_write_u16(dst + 11, fps);
	dst[13] = name_len;
	if (name_len)
		memcpy(dst + IOBS_BEACON_HEADER, name, name_len);
	*out_len = total;
	return 0;
}

int iobs_take_frame(const uint8_t *data, size_t length, const uint8_t **payload, uint32_t *payload_len,
		    size_t *frame_size)
{
	uint32_t n;

	if (!data || !payload || !payload_len || !frame_size)
		return -1;
	if (length < 4)
		return 0;
	n = iobs_read_u32(data);
	if (n == 0 || n > IOBS_MAX_PAYLOAD)
		return -1;
	if (length < 4u + (size_t)n)
		return 0;
	*payload = data + 4;
	*payload_len = n;
	*frame_size = 4u + (size_t)n;
	return 1;
}

int iobs_extradata_is_annexb(const uint8_t *data, size_t len)
{
	if (!data)
		return 0;
	if (len >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1)
		return 1;
	if (len >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1)
		return 1;
	return 0;
}

static int read_be16(const uint8_t *p)
{
	return ((int)p[0] << 8) | (int)p[1];
}

static int append_nal(uint8_t *dst, size_t cap, size_t *written, const uint8_t *nal, size_t nal_len)
{
	if (nal_len == 0)
		return -1;
	if (*written + 4u + nal_len > cap)
		return -1;
	dst[*written + 0] = 0;
	dst[*written + 1] = 0;
	dst[*written + 2] = 0;
	dst[*written + 3] = 1;
	memcpy(dst + *written + 4, nal, nal_len);
	*written += 4u + nal_len;
	return 0;
}

static int copy_sets(const uint8_t *avcc, size_t len, size_t *off, int count, uint8_t *dst, size_t dst_cap,
		     size_t *written)
{
	int i;

	for (i = 0; i < count; i++) {
		int n;
		if (*off + 2 > len)
			return -1;
		n = read_be16(avcc + *off);
		*off += 2;
		if (n <= 0 || *off + (size_t)n > len)
			return -1;
		if (append_nal(dst, dst_cap, written, avcc + *off, (size_t)n) != 0)
			return -1;
		*off += (size_t)n;
	}
	return 0;
}

int iobs_avcc_to_annexb(const uint8_t *avcc, size_t len, uint8_t *dst, size_t dst_cap, size_t *out_len)
{
	size_t off;
	size_t written = 0;
	int num_sps;
	int num_pps;

	if (!avcc || !dst || !out_len || len < 7 || avcc[0] != 1)
		return -1;
	if (iobs_extradata_is_annexb(avcc, len))
		return -1;
	off = 5;
	num_sps = avcc[off] & 0x1f;
	off++;
	if (num_sps <= 0)
		return -1;
	if (copy_sets(avcc, len, &off, num_sps, dst, dst_cap, &written) != 0)
		return -1;
	if (off >= len)
		return -1;
	num_pps = avcc[off];
	off++;
	if (num_pps <= 0)
		return -1;
	if (copy_sets(avcc, len, &off, num_pps, dst, dst_cap, &written) != 0)
		return -1;
	/* Optional AVCDecoderConfigurationRecord fields after the PPS are ignored. */
	*out_len = written;
	return 0;
}
