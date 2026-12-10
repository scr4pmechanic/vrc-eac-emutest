#include "common/net/transport_probe.h"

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

	// Plaintext HTTP is sent at a TLS listener on purpose: the handshake then fails and the
	// alert identifies the service. A partial send still carries enough of the request, so
	// the loop only fails when nothing went out.
	const std::string request = "GET / HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
	size_t sent = 0;
	// dial() leaves the socket non-blocking (it needed that to time out the connect), so a
	// momentarily full send buffer fails immediately with EWOULDBLOCK instead of blocking;
	// wait for writability the same way the recv loop below waits for readability.
	while (sent < request.size() && ready(socket, false, timeout_ms)) {
		const int result = send(socket, request.data() + sent,
			static_cast<int>(request.size() - sent), 0);
		if (result <= 0) {
			break;
		}
		sent += static_cast<size_t>(result);
	}

	if (sent == 0) {
		closesocket(socket);
		return kind::unknown;
	}

	// Default to TLS; treat TLS alerts or EOF closes as TLS and only "HTTP/" as plaintext.
	// An alert can arrive split, so the prefix is accumulated rather than read once.
	kind result = kind::tls;
	unsigned char first[5] = {};
	size_t received = 0;
	while (received < sizeof(first) && ready(socket, true, timeout_ms)) {
		const int chunk = recv(socket, reinterpret_cast<char*>(first) + received,
			static_cast<int>(sizeof(first) - received), 0);
		if (chunk <= 0) {
			break;
		}
		received += static_cast<size_t>(chunk);
	}

	if (received >= sizeof(first) && std::memcmp(first, "HTTP/", sizeof(first)) == 0) {
		result = kind::plaintext;
	}

	closesocket(socket);
	return result;
}