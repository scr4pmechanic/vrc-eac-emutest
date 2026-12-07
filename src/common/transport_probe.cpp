#include "transport_probe.h"

#include <cstring>
#include <mutex>

#include <plog/Log.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

namespace {
	std::once_flag startup_flag;
	bool startup_ok = false;

	void ensure_winsock() {
		std::call_once(startup_flag, [] {
			WSADATA data{};
			startup_ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
		});
	}

	bool ready(const SOCKET socket, const bool for_read, const int timeout_ms) {
		fd_set set{};
		FD_ZERO(&set);
		FD_SET(socket, &set);

		timeval timeout{};
		timeout.tv_sec = timeout_ms / 1000;
		timeout.tv_usec = (timeout_ms % 1000) * 1000;

		const int result = select(0, for_read ? &set : nullptr, for_read ? nullptr : &set, nullptr, &timeout);
		return result > 0;
	}

	SOCKET dial(const std::string& host, const int port, const int timeout_ms) {
		addrinfo hints{};
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_protocol = IPPROTO_TCP;

		const auto service = std::to_string(port);
		addrinfo* results = nullptr;
		if (getaddrinfo(host.c_str(), service.c_str(), &hints, &results) != 0) {
			return INVALID_SOCKET;
		}

		SOCKET socket = INVALID_SOCKET;
		for (auto* entry = results; entry != nullptr && socket == INVALID_SOCKET; entry = entry->ai_next) {
			socket = ::socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
			if (socket == INVALID_SOCKET) {
				continue;
			}

			u_long nonblocking = 1;
			ioctlsocket(socket, FIONBIO, &nonblocking);

			if (::connect(socket, entry->ai_addr, static_cast<int>(entry->ai_addrlen)) != 0) {
				// Writability after a pending connect means it finished, successfully or
				// not; SO_ERROR carries the verdict.
				int error = 0;
				int length = sizeof(error);
				const bool finished = WSAGetLastError() == WSAEWOULDBLOCK && ready(socket, false, timeout_ms)
					&& getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) == 0;

				if (!finished || error != 0) {
					closesocket(socket);
					socket = INVALID_SOCKET;
				}
			}
		}

		freeaddrinfo(results);
		return socket;
	}
}

transport::kind transport::probe(const std::string& host, const int port, const int timeout_ms) {
	ensure_winsock();
	if (!startup_ok || host.empty() || port <= 0) {
		return kind::unknown;
	}

	const SOCKET socket = dial(host, port, timeout_ms);
	if (socket == INVALID_SOCKET) {
		PLOGD.printf("Transport probe could not reach %s:%d", host.c_str(), port);
		return kind::unknown;
	}

	const std::string request = "GET / HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
	if (send(socket, request.data(), static_cast<int>(request.size()), 0) <= 0) {
		closesocket(socket);
		return kind::unknown;
	}

	// TLS is the default, not the exception. A plaintext listener always answers a
	// well-formed request with "HTTP/"; a TLS one answers with an alert (0x15) or just
	// closes, and the close is what used to read as "unknown" because the alert was not
	// flushed first. Only a real HTTP status line counts as plaintext.
	kind result = kind::tls;
	if (ready(socket, true, timeout_ms)) {
		unsigned char first[5] = {};
		const int received = recv(socket, reinterpret_cast<char*>(first), sizeof(first), 0);
		if (received >= 5 && std::memcmp(first, "HTTP/", 5) == 0) {
			result = kind::plaintext;
		}
	}

	closesocket(socket);
	return result;
}