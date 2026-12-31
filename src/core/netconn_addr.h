// An IP address as the network tables carry it, and its text.
#pragma once

#include "core/common.h"

#include <span>

namespace tw {

struct IpAddr {
    std::array<u8, 16> bytes{};   // network order; an IPv4 address uses the first four, the rest is zero
    bool v6 = false;

    // From a field of a table, which always has room for 16 bytes. ::ffff:a.b.c.d, the way a socket that
    // serves both families shows an IPv4 peer, becomes the IPv4 address it stands for.
    static IpAddr from(std::span<const u8, 16> field, bool v6);

    bool operator==(const IpAddr&) const = default;
    bool unspecified() const;   // 0.0.0.0 or ::
};

std::wstring ipText(const IpAddr& address);   // "192.168.1.5", "fe80::1"

}   // namespace tw
