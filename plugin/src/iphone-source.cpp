#include "net.hpp"
#include "decoder.hpp"
#include "discovery.hpp"
#include "framing.h"

#include <obs-module.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

void sleep_ms(int ms, const std::atomic<bool> &stop)
{
	int left = ms;
	while (left > 0 && !stop.load()) {
		const int slice = left > 50 ? 50 : left;
		std::this_thread::sleep_for(std::chrono::milliseconds(slice));
		left -= slice;
	}
}

class IphoneSource {
public:
	explicit IphoneSource(obs_source_t *source) : source_(source)
	{
		thread_ = std::thread([this] { thread_main(); });
	}

	~IphoneSource()
	{
		stop_.store(true);
		interrupt_socket();
		if (thread_.joinable())
			thread_.join();
		obs_source_output_video(source_, nullptr);
	}

	void update(obs_data_t *settings)
	{
		const char *ip = obs_data_get_string(settings, "device");
		std::string next = ip ? ip : "";
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(mu_);
			if (next != device_ip_) {
				device_ip_ = std::move(next);
				changed = true;
			}
		}
		if (changed)
			interrupt_socket();
	}

	std::string device_ip() const
	{
		std::lock_guard<std::mutex> lock(mu_);
		return device_ip_;
	}

private:
	void interrupt_socket()
	{
		std::lock_guard<std::mutex> lock(sock_mu_);
		if (sock_ != kInvalidSocket)
			shutdown_both(sock_);
	}

	void publish_socket(socket_t s)
	{
		std::lock_guard<std::mutex> lock(sock_mu_);
		sock_ = s;
	}

	socket_t take_socket()
	{
		std::lock_guard<std::mutex> lock(sock_mu_);
		socket_t s = sock_;
		sock_ = kInvalidSocket;
		return s;
	}

	void clear_video() { obs_source_output_video(source_, nullptr); }

	static void on_decoded(void *user, const AVFrame *frame, int64_t pts_us)
	{
		static_cast<IphoneSource *>(user)->output_frame(frame, pts_us);
	}

	void output_frame(const AVFrame *frame, int64_t pts_us)
	{
		if (!frame || frame->width <= 0 || frame->height <= 0)
			return;

		enum video_format fmt;
		bool full = false;
		switch (frame->format) {
		case AV_PIX_FMT_YUV420P:
			fmt = VIDEO_FORMAT_I420;
			full = frame->color_range == AVCOL_RANGE_JPEG;
			break;
		case AV_PIX_FMT_YUVJ420P:
			fmt = VIDEO_FORMAT_I420;
			full = true;
			break;
		case AV_PIX_FMT_NV12:
			fmt = VIDEO_FORMAT_NV12;
			full = frame->color_range == AVCOL_RANGE_JPEG;
			break;
		default:
			if (unsupported_++ % 60 == 0) {
				blog(LOG_WARNING, "[iphone_obs_camera] unsupported pixel format %d", frame->format);
			}
			return;
		}

		struct obs_source_frame out;
		memset(&out, 0, sizeof(out));
		out.width = (uint32_t)frame->width;
		out.height = (uint32_t)frame->height;
		out.format = fmt;
		out.full_range = full;
		uint64_t pts = pts_us < 0 ? 0 : (uint64_t)pts_us;
		out.timestamp = pts > (UINT64_MAX / 1000ull) ? UINT64_MAX : pts * 1000ull;

		const int planes = fmt == VIDEO_FORMAT_NV12 ? 2 : 3;
		for (int i = 0; i < planes; i++) {
			if (!frame->data[i] || frame->linesize[i] <= 0)
				return;
			out.data[i] = frame->data[i];
			out.linesize[i] = (uint32_t)frame->linesize[i];
		}

		enum video_colorspace cs = VIDEO_CS_709;
		if (frame->colorspace == AVCOL_SPC_SMPTE170M || frame->colorspace == AVCOL_SPC_BT470BG)
			cs = VIDEO_CS_601;
		else if (frame->height < 720 && frame->colorspace == AVCOL_SPC_UNSPECIFIED)
			cs = VIDEO_CS_601;
		enum video_range_type range = full ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL;
		video_format_get_parameters(cs, range, out.color_matrix, out.color_range_min, out.color_range_max);
		obs_source_output_video(source_, &out);
	}

	bool on_hello(const struct iobs_hello &hello)
	{
		std::vector<uint8_t> annex;
		if (hello.extradata && hello.extradata_len > 0) {
			if (iobs_extradata_is_annexb(hello.extradata, hello.extradata_len)) {
				annex.assign(hello.extradata, hello.extradata + hello.extradata_len);
			} else {
				std::vector<uint8_t> buf((size_t)hello.extradata_len + 256);
				size_t out_len = 0;
				if (iobs_avcc_to_annexb(hello.extradata, hello.extradata_len, buf.data(), buf.size(),
							&out_len) == 0) {
					buf.resize(out_len);
					annex.swap(buf);
				} else {
					blog(LOG_WARNING,
					     "[iphone_obs_camera] hello extradata is not annex-B or an AVCDecoderConfigurationRecord");
				}
			}
		}
		if (!decoder_.open_annexb(annex.empty() ? nullptr : annex.data(), (int)annex.size())) {
			blog(LOG_ERROR, "[iphone_obs_camera] H.264 decoder open failed: %s", decoder_.last_error().c_str());
			return true;
		}
		blog(LOG_INFO, "[iphone_obs_camera] hello %ux%u @ %u, annex-B parameter sets %zu bytes", hello.width,
		     hello.height, hello.fps, annex.size());
		return true;
	}

	void on_video(const struct iobs_video &video)
	{
		if (!decoder_.is_open()) {
			if ((video.flags & IOBS_FLAG_KEYFRAME) == 0)
				return;
			if (!decoder_.open_annexb(nullptr, 0)) {
				blog(LOG_ERROR, "[iphone_obs_camera] H.264 decoder open failed: %s",
				     decoder_.last_error().c_str());
				return;
			}
		}
		const bool key = (video.flags & IOBS_FLAG_KEYFRAME) != 0;
		if (!decoder_.decode(video.nal, (int)video.nal_len, (int64_t)video.pts_us, key, this, &IphoneSource::on_decoded)) {
			if (decode_errors_++ % 60 == 0) {
				blog(LOG_WARNING, "[iphone_obs_camera] decode failed: %s", decoder_.last_error().c_str());
			}
		}
	}

	bool handle_payload(const uint8_t *payload, uint32_t len)
	{
		struct iobs_message msg;
		if (iobs_parse_payload(payload, len, &msg) != 0) {
			blog(LOG_WARNING, "[iphone_obs_camera] dropping malformed payload (%u bytes)", len);
			return true;
		}
		switch (msg.type) {
		case IOBS_TYPE_HELLO:
			catching_up_ = false;
			return on_hello(msg.hello);
		case IOBS_TYPE_VIDEO:
			on_video(msg.video);
			return true;
		case IOBS_TYPE_BYE:
			blog(LOG_INFO, "[iphone_obs_camera] phone said bye");
			return false;
		default:
			return true;
		}
	}

	static bool payload_is_key_video(const uint8_t *payload, uint32_t len)
	{
		struct iobs_message msg;
		if (iobs_parse_payload(payload, len, &msg) != 0)
			return false;
		return msg.type == IOBS_TYPE_VIDEO && (msg.video.flags & IOBS_FLAG_KEYFRAME) != 0;
	}

	static bool payload_is_hello(const uint8_t *payload, uint32_t len)
	{
		return len > 0 && payload[0] == IOBS_TYPE_HELLO;
	}

	void compact_buffer(std::vector<uint8_t> &acc, size_t &off)
	{
		if (off == 0)
			return;
		if (off >= acc.size()) {
			acc.clear();
			off = 0;
			return;
		}
		acc.erase(acc.begin(), acc.begin() + (std::ptrdiff_t)off);
		off = 0;
	}

	/* When TCP gets ahead of the decoder, drop late P-frames and resume on the next IDR. */
	bool catch_up_if_needed(std::vector<uint8_t> &acc, size_t &off)
	{
		constexpr size_t kBacklogBytes = 256 * 1024;
		const size_t pending = acc.size() - off;
		if (!catching_up_ && pending < kBacklogBytes)
			return true;

		if (!catching_up_) {
			catching_up_ = true;
			decoder_.flush();
			blog(LOG_INFO, "[iphone_obs_camera] TCP backlog %zu bytes; skipping to next keyframe", pending);
		}

		while (acc.size() - off >= 4) {
			uint32_t len = iobs_read_u32(acc.data() + off);
			if (len == 0 || len > IOBS_MAX_PAYLOAD)
				return false;
			size_t total = 4u + (size_t)len;
			if (acc.size() - off < total)
				break;

			const uint8_t *payload = acc.data() + off + 4;
			const bool keep = payload_is_hello(payload, len) || payload_is_key_video(payload, len);
			if (!keep) {
				/* Drop late non-key video (and unknown) frames. */
				off += total;
				continue;
			}
			/* Copy before compact: handle_payload reads the payload bytes. */
			std::vector<uint8_t> kept(payload, payload + len);
			off += total;
			catching_up_ = false;
			compact_buffer(acc, off);
			return handle_payload(kept.data(), (uint32_t)kept.size());
		}
		compact_buffer(acc, off);
		return true;
	}

	void read_loop(socket_t s, const std::string &ip, uint16_t port)
	{
		std::vector<uint8_t> acc;
		acc.reserve(256 * 1024);
		size_t off = 0;
		catching_up_ = false;
		uint8_t tmp[16 * 1024];
		while (!stop_.load()) {
			if (device_ip() != ip)
				return;
			auto phone = Discovery::instance().find(ip);
			if (phone && phone->tcp_port != port)
				return;

			if (!catch_up_if_needed(acc, off))
				return;

			if (acc.size() - off >= 4) {
				uint32_t len = iobs_read_u32(acc.data() + off);
				if (len == 0 || len > IOBS_MAX_PAYLOAD) {
					blog(LOG_WARNING, "[iphone_obs_camera] illegal frame length %u", len);
					return;
				}
				size_t total = 4u + (size_t)len;
				if (acc.size() - off >= total) {
					if (!handle_payload(acc.data() + off + 4, len))
						return;
					off += total;
					if (off > 64 * 1024)
						compact_buffer(acc, off);
					continue;
				}
			}

			int n = recv(s, (char *)tmp, sizeof(tmp), 0);
			if (n > 0) {
#ifdef TCP_QUICKACK
				int one = 1;
				setsockopt(s, IPPROTO_TCP, TCP_QUICKACK, (const char *)&one, sizeof(one));
#endif
				if (off > 0 && off + (size_t)n > acc.capacity() / 2)
					compact_buffer(acc, off);
				acc.insert(acc.end(), tmp, tmp + n);
				continue;
			}
			if (n == 0)
				return;
			if (socket_retry(socket_errno()))
				continue;
			return;
		}
	}

	void thread_main()
	{
		while (!stop_.load()) {
			std::string ip = device_ip();
			if (ip.empty()) {
				sleep_ms(150, stop_);
				continue;
			}
			auto phone = Discovery::instance().find(ip);
			if (!phone) {
				sleep_ms(150, stop_);
				continue;
			}
			socket_t s = connect_tcp(phone->ip.c_str(), phone->tcp_port, 2000);
			if (s == kInvalidSocket) {
				sleep_ms(250, stop_);
				continue;
			}
			publish_socket(s);
			blog(LOG_INFO, "[iphone_obs_camera] connected to %s:%u", phone->ip.c_str(), phone->tcp_port);
			decoder_.close();
			catching_up_ = false;
			read_loop(s, phone->ip, phone->tcp_port);
			socket_t owned = take_socket();
			if (owned != kInvalidSocket)
				socket_close(owned);
			decoder_.close();
			clear_video();
			blog(LOG_INFO, "[iphone_obs_camera] disconnected from %s", ip.c_str());
			/* Short pause so a port-change reconnect is not delayed by an artificial sleep. */
			sleep_ms(50, stop_);
		}
	}

	obs_source_t *source_;
	mutable std::mutex mu_;
	std::mutex sock_mu_;
	std::string device_ip_;
	std::atomic<bool> stop_{false};
	std::thread thread_;
	socket_t sock_ = kInvalidSocket;
	H264Decoder decoder_;
	bool catching_up_ = false;
	int decode_errors_ = 0;
	int unsupported_ = 0;
};

void fill_device_list(obs_property_t *list, IphoneSource *src)
{
	obs_property_list_clear(list);
	obs_property_list_add_string(list, obs_module_text("None"), "");
	const auto phones = Discovery::instance().phones();
	const std::string current = src ? src->device_ip() : std::string();
	bool saw_current = current.empty();
	for (const auto &phone : phones) {
		if (phone.ip == current)
			saw_current = true;
		std::string label = phone.name.empty() ? phone.ip : phone.name;
		label += " (";
		label += phone.ip;
		label += ":";
		label += std::to_string(phone.tcp_port);
		label += ") ";
		label += std::to_string(phone.width);
		label += "x";
		label += std::to_string(phone.height);
		label += "@";
		label += std::to_string(phone.fps);
		obs_property_list_add_string(list, label.c_str(), phone.ip.c_str());
	}
	if (!saw_current) {
		std::string label = current + " (offline)";
		obs_property_list_add_string(list, label.c_str(), current.c_str());
	}
}

bool on_refresh(obs_properties_t *props, obs_property_t *property, void *data)
{
	(void)property;
	obs_property_t *list = obs_properties_get(props, "device");
	if (!list)
		return false;
	fill_device_list(list, static_cast<IphoneSource *>(data));
	return true;
}

const char *iphone_get_name(void *type_data)
{
	(void)type_data;
	return obs_module_text("IphoneCamera");
}

void *iphone_create(obs_data_t *settings, obs_source_t *source)
{
	obs_source_set_async_unbuffered(source, true);
	try {
		auto *src = new IphoneSource(source);
		src->update(settings);
		return src;
	} catch (const std::exception &ex) {
		blog(LOG_ERROR, "[iphone_obs_camera] create failed: %s", ex.what());
		return nullptr;
	}
}

void iphone_destroy(void *data)
{
	delete static_cast<IphoneSource *>(data);
}

void iphone_update(void *data, obs_data_t *settings)
{
	static_cast<IphoneSource *>(data)->update(settings);
}

void iphone_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "device", "");
}

obs_properties_t *iphone_properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *list = obs_properties_add_list(props, "device", obs_module_text("Phone"), OBS_COMBO_TYPE_LIST,
						       OBS_COMBO_FORMAT_STRING);
	fill_device_list(list, static_cast<IphoneSource *>(data));
	obs_properties_add_button(props, "refresh", obs_module_text("Refresh"), on_refresh);
	return props;
}

} /* namespace */

void register_iphone_source(void)
{
	struct obs_source_info info = {};
	info.id = "iphone_obs_camera";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.get_name = iphone_get_name;
	info.create = iphone_create;
	info.destroy = iphone_destroy;
	info.update = iphone_update;
	info.get_defaults = iphone_defaults;
	info.get_properties = iphone_properties;
	info.icon_type = OBS_ICON_TYPE_CAMERA;
	obs_register_source(&info);
}
