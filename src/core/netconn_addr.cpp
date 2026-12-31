#include "core/netconn_addr.h"

#include "core/nt.h"

namespace tw {

IpAddr IpAddr::from(std::span<const u8, 16> field, bool v6) {
    static constexpr u8 kV4Mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    IpAddr a;
    if (v6 && !std::equal(std::begin(kV4Mapped), std::end(kV4Mapped), field.begin())) {
        a.v6 = true;
        std::copy(field.begin(), field.end(), a.bytes.begin());
    } else {
        const auto four = field.begin() + (v6 ? std::size(kV4Mapped) : 0);
        std::copy(four, four + 4, a.bytes.begin());
    }
    return a;
}

bool IpAddr::unspecified() const {
    return std::all_of(bytes.begin(), bytes.end(), [](u8 b) { return b == 0; });
}

std::wstring ipText(const IpAddr& address) {
    // ntdll formats both families, so no network library is needed for text.
    wchar_t text[64] = L"";   // the longest IPv6 text has 45 characters
    if (address.v6)
        nt::RtlIpv6AddressToStringW(address.bytes.data(), text);
    else
        nt::RtlIpv4AddressToStringW(address.bytes.data(), text);
    return text;
}

}   // namespace tw
