#pragma once

#include <cstdint>
#include <string>

struct AVFrame;

class H264Decoder {
public:
	using FrameFn = void (*)(void *user, const AVFrame *frame, int64_t pts_us);

	H264Decoder() = default;
	~H264Decoder();

	H264Decoder(const H264Decoder &) = delete;
	H264Decoder &operator=(const H264Decoder &) = delete;

	bool open_annexb(const uint8_t *extra, int extra_size);
	void close();
	void flush();
	bool is_open() const { return ctx_ != nullptr; }
	bool decode(const uint8_t *nal, int nal_size, int64_t pts_us, bool keyframe, void *user, FrameFn fn);
	const std::string &last_error() const { return error_; }

private:
	struct AVCodecContext *ctx_ = nullptr;
	AVFrame *frame_ = nullptr;
	struct AVPacket *pkt_ = nullptr;
	std::string error_;
};
