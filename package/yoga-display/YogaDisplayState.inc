// SPDX-License-Identifier: MIT
// One strong definition per object, owned by YogaDisplay.cpp. Shared by
// the board attach code and the separately compiled NativeLegacyDisplay.
namespace yoga::dpu::panel {
uint32_t choice{};
Beam first{};
}
namespace yoga::dpu::dp3::monitor {
uint32_t state{};
Service service{};
uint64_t displayId{},serial{};
History history{};
}
namespace yoga::scanout {
uint32_t counters[Count]{};
LatchTiming timing{};
template<> Ring<dpu::hamoa::Provider> Channel<dpu::hamoa::Provider>::ring{};
template<> uint32_t Channel<dpu::hamoa::Provider>::busy{};
template<> uint64_t Channel<dpu::hamoa::Provider>::serial{};
template<> uint64_t Channel<dpu::hamoa::Provider>::registered{};
template<> bool Channel<dpu::hamoa::Provider>::awaiting{};
}
