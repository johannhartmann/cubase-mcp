// SPDX-License-Identifier: Apache-2.0
#pragma once
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <process.h>
using Socket = SOCKET;
constexpr Socket invalidSocket = INVALID_SOCKET;
using ssize_t = SSIZE_T;
constexpr int SHUT_RDWR = SD_BOTH;
inline bool startSockets ()
{
	struct Runtime
	{
		WSADATA data {};
		bool ok = WSAStartup (MAKEWORD (2, 2), &data) == 0;
		~Runtime () { if (ok) WSACleanup (); }
	};
	static Runtime runtime;
	return runtime.ok;
}
inline void closeSocket (Socket fd) { closesocket (fd); }
inline void socketTimeout (Socket fd, int opt, DWORD seconds)
{
	DWORD ms = seconds * 1000;
	setsockopt (fd, SOL_SOCKET, opt, reinterpret_cast<const char*> (&ms), sizeof ms);
}
inline bool socketWouldBlock () { return WSAGetLastError () == WSAEWOULDBLOCK; }
inline int pollSockets (WSAPOLLFD* p, ULONG n, int ms) { return WSAPoll (p, n, ms); }
constexpr int peekFlags = MSG_PEEK;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#include <poll.h>
#include <cerrno>
using Socket = int;
constexpr Socket invalidSocket = -1;
inline void closeSocket (Socket fd) { close (fd); }
inline bool socketWouldBlock () { return errno == EAGAIN || errno == EWOULDBLOCK; }
inline int pollSockets (pollfd* p, nfds_t n, int ms) { return poll (p, n, ms); }
constexpr int peekFlags = MSG_PEEK | MSG_DONTWAIT;
#endif
