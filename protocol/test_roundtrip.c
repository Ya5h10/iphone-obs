#include "framing.h"

#include <stdio.h>
#include <string.h>

static const uint8_t k_extra[] = {0x01, 0x42, 0x00, 0x1e, 0xff, 0xe1, 0x00, 0x08, 0x67, 0x42, 0x00, 0x1e,
				  0x8d, 0x8d, 0x40, 0x50, 0x01, 0x00, 0x04, 0x68, 0xce, 0x38, 0x80};

static const uint8_t k_nal[] = {0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x00};

static const uint8_t k_annexb[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1e, 0x8d, 0x8d,
				   0x40, 0x50, 0x00, 0x00, 0x00, 0x01, 0x68, 0xce, 0x38, 0x80};

static int fail(const char *msg)
{
	fprintf(stderr, "fail: %s\n", msg);
	return 1;
}

static void print_hex(const char *label, const uint8_t *data, size_t len)
{
	size_t i;
	fputs(label, stdout);
	fputc(' ', stdout);
	for (i = 0; i < len; i++)
		printf("%02x", data[i]);
	fputc('\n', stdout);
}

static int expect_msg(const uint8_t *frame, size_t frame_len, uint8_t type)
{
	const uint8_t *payload = NULL;
	uint32_t payload_len = 0;
	size_t taken = 0;
	struct iobs_message msg;
	int rc = iobs_take_frame(frame, frame_len, &payload, &payload_len, &taken);
	if (rc != 1 || taken != frame_len)
		return fail("take_frame");
	if (iobs_parse_payload(payload, payload_len, &msg) != 0)
		return fail("parse");
	if (msg.type != type)
		return fail("type");
	return 0;
}

int main(void)
{
	uint8_t hello[512];
	uint8_t video[512];
	uint8_t bye[16];
	uint8_t beacon[64];
	uint8_t annex[128];
	uint8_t blob[1200];
	uint8_t acc[1200];
	size_t hello_len = 0, video_len = 0, bye_len = 0, beacon_len = 0, annex_len = 0;
	size_t acc_len = 0;
	size_t i;
	int messages = 0;
	struct iobs_message msg;
	struct iobs_beacon bcn;
	const uint8_t *payload;
	uint32_t payload_len;
	size_t taken;

	if (iobs_pack_hello(hello, sizeof hello, 1920, 1080, 30, k_extra, (uint32_t)sizeof k_extra, &hello_len) != 0)
		return fail("pack hello");
	if (expect_msg(hello, hello_len, IOBS_TYPE_HELLO) != 0)
		return 1;
	iobs_take_frame(hello, hello_len, &payload, &payload_len, &taken);
	iobs_parse_payload(payload, payload_len, &msg);
	if (msg.hello.width != 1920 || msg.hello.height != 1080 || msg.hello.fps != 30)
		return fail("hello fields");
	if (msg.hello.extradata_len != sizeof k_extra || memcmp(msg.hello.extradata, k_extra, sizeof k_extra) != 0)
		return fail("hello extradata");

	if (iobs_pack_video(video, sizeof video, 1000000ull, IOBS_FLAG_KEYFRAME, k_nal, (uint32_t)sizeof k_nal,
			    &video_len) != 0)
		return fail("pack video");
	if (expect_msg(video, video_len, IOBS_TYPE_VIDEO) != 0)
		return 1;
	iobs_take_frame(video, video_len, &payload, &payload_len, &taken);
	iobs_parse_payload(payload, payload_len, &msg);
	if (msg.video.pts_us != 1000000ull || msg.video.flags != IOBS_FLAG_KEYFRAME)
		return fail("video fields");
	if (msg.video.nal_len != sizeof k_nal || memcmp(msg.video.nal, k_nal, sizeof k_nal) != 0)
		return fail("video nal");

	if (iobs_pack_bye(bye, sizeof bye, &bye_len) != 0)
		return fail("pack bye");
	if (expect_msg(bye, bye_len, IOBS_TYPE_BYE) != 0)
		return 1;

	if (hello_len + video_len + bye_len > sizeof blob)
		return fail("blob");
	memcpy(blob, hello, hello_len);
	memcpy(blob + hello_len, video, video_len);
	memcpy(blob + hello_len + video_len, bye, bye_len);

	for (i = 0; i < hello_len + video_len + bye_len; i++) {
		acc[acc_len++] = blob[i];
		for (;;) {
			int rc = iobs_take_frame(acc, acc_len, &payload, &payload_len, &taken);
			if (rc == 0)
				break;
			if (rc != 1)
				return fail("stream take");
			if (iobs_parse_payload(payload, payload_len, &msg) != 0)
				return fail("stream parse");
			messages++;
			memmove(acc, acc + taken, acc_len - taken);
			acc_len -= taken;
		}
	}
	if (messages != 3 || acc_len != 0)
		return fail("stream count");

	if (iobs_pack_beacon(beacon, sizeof beacon, 5000, 1920, 1080, 30, (const uint8_t *)"Cam", 3, &beacon_len) !=
	    0)
		return fail("pack beacon");
	if (iobs_parse_beacon(beacon, beacon_len, &bcn) != 0)
		return fail("parse beacon");
	if (bcn.tcp_port != 5000 || bcn.width != 1920 || bcn.height != 1080 || bcn.fps != 30 || bcn.name_len != 3 ||
	    memcmp(bcn.name, "Cam", 3) != 0)
		return fail("beacon fields");

	if (iobs_avcc_to_annexb(k_extra, sizeof k_extra, annex, sizeof annex, &annex_len) != 0)
		return fail("avcc convert");
	if (annex_len != sizeof k_annexb || memcmp(annex, k_annexb, sizeof k_annexb) != 0)
		return fail("annexb bytes");
	if (!iobs_extradata_is_annexb(k_annexb, sizeof k_annexb))
		return fail("annexb detect");
	if (iobs_extradata_is_annexb(k_extra, sizeof k_extra))
		return fail("avcc detected as annexb");

	{
		uint8_t bad[4] = {0xff, 0xff, 0xff, 0x7f};
		int rc = iobs_take_frame(bad, 4, &payload, &payload_len, &taken);
		if (rc != -1)
			return fail("oversize length");
	}

	print_hex("HELLO", hello, hello_len);
	print_hex("VIDEO", video, video_len);
	print_hex("BYE", bye, bye_len);
	print_hex("BEACON", beacon, beacon_len);
	print_hex("ANNEXB", annex, annex_len);
	return 0;
}
