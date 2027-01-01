#pragma once
// Stand-in for the game runtime's logger, so the server can reuse runtime/src/netplay/net_socket.cpp.
#include <cstdio>
#define RT_TAG_NET "net"
#define RT_LOGF(tag, ...) std::printf(__VA_ARGS__)
