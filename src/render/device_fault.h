#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include <volk.h>

namespace hailstone::render {

inline std::string_view fault_address_type(VkDeviceFaultAddressTypeEXT type) {
    switch (type) {
    case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: return "invalid read";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: return "invalid write";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: return "invalid execute";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT: return "unknown instruction pointer";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT: return "invalid instruction pointer";
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: return "faulting instruction";
    default: return "unspecified";
    }
}

// Only legal after an actual VK_ERROR_DEVICE_LOST. Ask once with fixed capacities: a long report can be
// truncated (VK_INCOMPLETE), and the driver never needs to produce a binary dump for the client.
inline std::string device_fault_summary(VkDevice device, PFN_vkGetDeviceFaultInfoEXT query) {
    std::array<VkDeviceFaultAddressInfoEXT, 8> addresses{};
    std::array<VkDeviceFaultVendorInfoEXT, 4> vendors{};
    VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    counts.addressInfoCount = static_cast<std::uint32_t>(addresses.size());
    counts.vendorInfoCount = static_cast<std::uint32_t>(vendors.size());
    VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
    info.pAddressInfos = addresses.data();
    info.pVendorInfos = vendors.data();
    const VkResult result = query(device, &counts, &info);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE)
        return std::format("query failed (VkResult {})", static_cast<int>(result));

    const auto text = [](const char (&s)[VK_MAX_DESCRIPTION_SIZE]) {
        return std::string_view(s, static_cast<std::size_t>(std::find(s, s + sizeof(s), '\0') - s));
    };
    std::string report(text(info.description));
    for (std::size_t i = 0; i < addresses.size() && i < counts.addressInfoCount; ++i) {
        const auto& a = addresses[i];
        report += std::format(" [{} at GPU address {:#x}, precision {}]", fault_address_type(a.addressType),
                              a.reportedAddress, a.addressPrecision);
    }
    for (std::size_t i = 0; i < vendors.size() && i < counts.vendorInfoCount; ++i) {
        const auto& v = vendors[i];
        report += std::format(" [{} code {:#x}, data {:#x}]", text(v.description), v.vendorFaultCode, v.vendorFaultData);
    }
    if (result == VK_INCOMPLETE) report += " (truncated)";
    return report.empty() ? "no details supplied" : report;
}

} // namespace hailstone::render
