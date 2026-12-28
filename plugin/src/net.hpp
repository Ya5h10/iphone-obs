#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
inline int socket_close(socket_t s)
{
	return closesocket(s);
}
inline int socket_errno()
{
	return WSAGetLastError();
}
inline bool socket_retry(int e)
{
	return e == WSAEINTR || e == WSAEWOULDBLOCK || e == WSAETIMEDOUT;
}
inline int socket_startup()
{
	WSADATA wsa;
	return WSAStartup(MAKEWORD(2, 2), &wsa);
}
inline void socket_cleanup()
{
	WSACleanup();
}
inline void shutdown_both(socket_t s)
{
	shutdown(s, SD_BOTH);
}
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
inline int socket_close(socket_t s)
{
	return ::close(s);
}
inline int socket_errno()
{
	return errno;
}
inline bool socket_retry(int e)
{
	return e == EINTR || e == EAGAIN || e == EWOULDBLOCK || e == ETIMEDOUT;
}
inline int socket_startup()
{
	return 0;
}
inline void socket_cleanup() {}
inline void shutdown_both(socket_t s)
{
	shutdown(s, SHUT_RDWR);
}
#endif

#include <stdint.h>
#include <string.h>

inline bool set_recv_timeout_ms(socket_t s, int ms)
{
#ifdef _WIN32
	DWORD t = (DWORD)ms;
	return setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&t, sizeof(t)) == 0;
#else
	struct timeval tv;
	tv.tv_sec = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	return setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0;
#endif
}

inline bool set_nonblock(socket_t s, bool enabled)
{
#ifdef _WIN32
	u_long mode = enabled ? 1 : 0;
	return ioctlsocket(s, FIONBIO, &mode) == 0;
#else
	int flags = fcntl(s, F_GETFL, 0);
	if (flags < 0)
		return false;
	if (enabled)
		flags |= O_NONBLOCK;
	else
		flags &= ~O_NONBLOCK;
	return fcntl(s, F_SETFL, flags) == 0;
#endif
}

inline bool set_reuse(socket_t s)
{
	int one = 1;
	if (setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one)) != 0)
		return false;
#ifdef SO_REUSEPORT
	setsockopt(s, SOL_SOCKET, SO_REUSEPORT, (const char *)&one, sizeof(one));
#endif
	return true;
}

inline socket_t connect_tcp(const char *ip, uint16_t port, int timeout_ms)
{
	socket_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == kInvalidSocket)
		return kInvalidSocket;

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
		socket_close(s);
		return kInvalidSocket;
	}
	if (!set_nonblock(s, true)) {
		socket_close(s);
		return kInvalidSocket;
	}

	int rc = ::connect(s, (struct sockaddr *)&addr, sizeof(addr));
	if (rc != 0) {
		int err = socket_errno();
#ifdef _WIN32
		bool in_progress = err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY;
#else
		bool in_progress = err == EINPROGRESS || err == EALREADY || err == EWOULDBLOCK;
#endif
		if (!in_progress) {
			socket_close(s);
			return kInvalidSocket;
		}
		fd_set wfds;
		FD_ZERO(&wfds);
		FD_SET(s, &wfds);
		struct timeval tv;
		tv.tv_sec = timeout_ms / 1000;
		tv.tv_usec = (timeout_ms % 1000) * 1000;
		int selected = select((int)s + 1, nullptr, &wfds, nullptr, &tv);
		if (selected <= 0) {
			socket_close(s);
			return kInvalidSocket;
		}
		int soerr = 0;
		socklen_t sl = sizeof(soerr);
		getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&soerr, &sl);
		if (soerr != 0) {
			socket_close(s);
			return kInvalidSocket;
		}
	}

	set_nonblock(s, false);
	set_recv_timeout_ms(s, 500);
	int one = 1;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
#ifdef TCP_QUICKACK
	/* Linux: disable delayed ACKs so the phone's TCP stack pushes the next frame sooner. */
	setsockopt(s, IPPROTO_TCP, TCP_QUICKACK, (const char *)&one, sizeof(one));
#endif
	/* Prefer lower glass-to-glass latency over deep socket buffering. */
#ifdef _WIN32
	int rcv = 256 * 1024;
#else
	int rcv = 256 * 1024;
#endif
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&rcv, sizeof(rcv));
	return s;
}
