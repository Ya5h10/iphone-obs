#include "discovery.hpp"

#include "framing.h"

#include <obs-module.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr std::chrono::milliseconds kBeaconStale{3000};
}

Discovery &Discovery::instance()
{
	static Discovery discovery;
	return discovery;
}

bool Discovery::fresh_locked(const PhoneInfo &phone, std::chrono::steady_clock::time_point now) const
{
	return now - phone.last_seen <= kBeaconStale;
}

void Discovery::start()
{
	if (started_)
		return;
	stop_.store(false);
	started_ = true;
	thread_ = std::thread([this] { thread_main(); });
}

void Discovery::stop()
{
	if (!started_)
		return;
	stop_.store(true);
	{
		std::lock_guard<std::mutex> lock(sock_mu_);
		if (sock_ != kInvalidSocket)
			shutdown_both(sock_);
	}
	if (thread_.joinable())
		thread_.join();
	started_ = false;
}

std::vector<PhoneInfo> Discovery::phones()
{
	std::lock_guard<std::mutex> lock(mu_);
	const auto now = std::chrono::steady_clock::now();
	std::vector<PhoneInfo> out;
	for (auto it = phones_.begin(); it != phones_.end();) {
		if (!fresh_locked(it->second, now)) {
			it = phones_.erase(it);
			continue;
		}
		out.push_back(it->second);
		++it;
	}
	std::sort(out.begin(), out.end(), [](const PhoneInfo &a, const PhoneInfo &b) {
		if (a.name == b.name)
			return a.ip < b.ip;
		return a.name < b.name;
	});
	return out;
}

std::optional<PhoneInfo> Discovery::find(const std::string &ip)
{
	std::lock_guard<std::mutex> lock(mu_);
	const auto now = std::chrono::steady_clock::now();
	for (const auto &entry : phones_) {
		if (entry.first == ip && fresh_locked(entry.second, now))
			return entry.second;
	}
	return std::nullopt;
}

void Discovery::thread_main()
{
	socket_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == kInvalidSocket) {
		blog(LOG_ERROR, "[iphone_obs_camera] UDP socket failed (%d)", socket_errno());
		return;
	}
	set_reuse(s);
	set_recv_timeout_ms(s, 500);

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(IOBS_BEACON_PORT);
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
		blog(LOG_ERROR, "[iphone_obs_camera] bind UDP %d failed (%d)", IOBS_BEACON_PORT, socket_errno());
		socket_close(s);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(sock_mu_);
		sock_ = s;
	}
	blog(LOG_INFO, "[iphone_obs_camera] listening for beacons on UDP %d", IOBS_BEACON_PORT);

	uint8_t buf[512];
	while (!stop_.load()) {
		struct sockaddr_in from;
		memset(&from, 0, sizeof(from));
		socklen_t from_len = sizeof(from);
		int n = recvfrom(s, (char *)buf, sizeof(buf), 0, (struct sockaddr *)&from, &from_len);
		if (n < 0) {
			if (socket_retry(socket_errno()))
				continue;
			if (!stop_.load())
				blog(LOG_ERROR, "[iphone_obs_camera] beacon recv failed (%d)", socket_errno());
			break;
		}
		if (n == 0)
			continue;

		struct iobs_beacon beacon;
		if (iobs_parse_beacon(buf, (size_t)n, &beacon) != 0)
			continue;
		if (beacon.tcp_port == 0 || beacon.width == 0 || beacon.height == 0 || beacon.fps == 0)
			continue;

		char ip[64];
		if (!inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip)))
			continue;

		PhoneInfo info;
		info.ip = ip;
		info.tcp_port = beacon.tcp_port;
		info.width = beacon.width;
		info.height = beacon.height;
		info.fps = beacon.fps;
		if (beacon.name && beacon.name_len)
			info.name.assign(reinterpret_cast<const char *>(beacon.name), beacon.name_len);
		info.name.erase(std::find(info.name.begin(), info.name.end(), '\0'), info.name.end());
		info.last_seen = std::chrono::steady_clock::now();

		std::lock_guard<std::mutex> lock(mu_);
		bool found = false;
		for (auto &entry : phones_) {
			if (entry.first != info.ip)
				continue;
			const bool port_changed = entry.second.tcp_port != info.tcp_port;
			const bool was_stale = !fresh_locked(entry.second, info.last_seen);
			if (port_changed || was_stale) {
				blog(LOG_INFO, "[iphone_obs_camera] phone %s (%s) port %u %ux%u@%u",
				     info.name.c_str(), info.ip.c_str(), info.tcp_port, info.width, info.height,
				     info.fps);
			}
			entry.second = info;
			found = true;
			break;
		}
		if (!found) {
			blog(LOG_INFO, "[iphone_obs_camera] phone %s (%s) port %u %ux%u@%u", info.name.c_str(),
			     info.ip.c_str(), info.tcp_port, info.width, info.height, info.fps);
			phones_.emplace_back(info.ip, info);
		}
	}

	socket_t owned = kInvalidSocket;
	{
		std::lock_guard<std::mutex> lock(sock_mu_);
		owned = sock_;
		sock_ = kInvalidSocket;
	}
	if (owned != kInvalidSocket)
		socket_close(owned);
}
