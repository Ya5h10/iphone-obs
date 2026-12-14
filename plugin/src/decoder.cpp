#include "decoder.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
}

#include <cstring>

H264Decoder::~H264Decoder()
{
	close();
}

void H264Decoder::close()
{
	if (pkt_)
		av_packet_free(&pkt_);
	if (frame_)
		av_frame_free(&frame_);
	if (ctx_)
		avcodec_free_context(&ctx_);
}

void H264Decoder::flush()
{
	if (ctx_)
		avcodec_flush_buffers(ctx_);
	if (pkt_)
		av_packet_unref(pkt_);
	if (frame_)
		av_frame_unref(frame_);
}

bool H264Decoder::open_annexb(const uint8_t *extra, int extra_size)
{
	close();
	error_.clear();

	const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
	if (!codec) {
		error_ = "H.264 decoder not found";
		return false;
	}
	ctx_ = avcodec_alloc_context3(codec);
	if (!ctx_) {
		error_ = "avcodec_alloc_context3 failed";
		return false;
	}
	ctx_->thread_count = 1;
	ctx_->thread_type = 0;
	ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
	ctx_->flags2 |= AV_CODEC_FLAG2_FAST;
	/* Baseline / no B-frames on the wire; keep the decoder from assuming delay. */
	ctx_->has_b_frames = 0;
	ctx_->delay = 0;
	if (extra && extra_size > 0) {
		ctx_->extradata = static_cast<uint8_t *>(av_mallocz((size_t)extra_size + AV_INPUT_BUFFER_PADDING_SIZE));
		if (!ctx_->extradata) {
			error_ = "extradata alloc failed";
			close();
			return false;
		}
		memcpy(ctx_->extradata, extra, (size_t)extra_size);
		ctx_->extradata_size = extra_size;
	}
	int err = avcodec_open2(ctx_, codec, nullptr);
	if (err < 0) {
		char text[128];
		av_strerror(err, text, sizeof(text));
		error_ = text;
		close();
		return false;
	}
	frame_ = av_frame_alloc();
	pkt_ = av_packet_alloc();
	if (!frame_ || !pkt_) {
		error_ = "frame alloc failed";
		close();
		return false;
	}
	return true;
}

bool H264Decoder::decode(const uint8_t *nal, int nal_size, int64_t pts_us, bool keyframe, void *user, FrameFn fn)
{
	if (!ctx_ || !pkt_ || !frame_ || !nal || nal_size <= 0 || !fn)
		return false;

	av_packet_unref(pkt_);
	if (av_new_packet(pkt_, nal_size) < 0) {
		error_ = "av_new_packet failed";
		return false;
	}
	memcpy(pkt_->data, nal, (size_t)nal_size);
	pkt_->pts = pts_us;
	pkt_->dts = pts_us;
	if (keyframe)
		pkt_->flags |= AV_PKT_FLAG_KEY;

	int ret = avcodec_send_packet(ctx_, pkt_);
	av_packet_unref(pkt_);
	if (ret < 0) {
		char text[128];
		av_strerror(ret, text, sizeof(text));
		error_ = text;
		return false;
	}

	while ((ret = avcodec_receive_frame(ctx_, frame_)) == 0) {
		int64_t ts = frame_->best_effort_timestamp;
		if (ts == AV_NOPTS_VALUE)
			ts = pts_us;
		fn(user, frame_, ts);
		av_frame_unref(frame_);
	}
	if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
		return true;
	char text[128];
	av_strerror(ret, text, sizeof(text));
	error_ = text;
	return false;
}
