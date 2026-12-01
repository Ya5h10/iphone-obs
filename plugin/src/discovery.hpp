#pragma once

#include "net.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct PhoneInfo {
	std::string ip;
	uint16_t tcp_port = 0;
	uint16_t width = 0;
	uint16_t height = 0;
	uint16_t fps = 0;
	std::string name;
	std::chrono::steady_clock::time_point last_seen{};
};

class Discovery {
public:
	static Discovery &instance();

	void start();
	void stop();
	std::vector<PhoneInfo> phones();
	std::optional<PhoneInfo> find(const std::string &ip);

private:
	Discovery() = default;
	void thread_main();
	bool fresh_locked(const PhoneInfo &phone, std::chrono::steady_clock::time_point now) const;

	std::mutex mu_;
	std::mutex sock_mu_;
	std::vector<std::pair<std::string, PhoneInfo>> phones_;
	std::thread thread_;
	std::atomic<bool> stop_{false};
	socket_t sock_ = kInvalidSocket;
	bool started_ = false;
};
