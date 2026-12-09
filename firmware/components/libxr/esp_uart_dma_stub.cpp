// SPDX-License-Identifier: Apache-2.0

// The console uses the ESP32UART FIFO backend. libxr's optional GDMA backend is
// excluded by its CMake because it has not been updated for the ESP-IDF 6 GDMA
// mount-configuration fields. These definitions satisfy the symbols referenced
// by the shared ESP32UART implementation; enable_dma=false means none are called.

#include "esp_uart.hpp"

#if SOC_GDMA_SUPPORTED && SOC_UHCI_SUPPORTED

namespace LibXR
{

ErrorCode ESP32UART::InitDmaBackend() { return ErrorCode::NOT_SUPPORT; }
bool ESP32UART::StartDmaTx() { return false; }
void ESP32UART::HandleDmaRxDone(gdma_event_data_t*, bool) {}
void ESP32UART::HandleDmaRxError(bool) {}
void ESP32UART::StopDmaRx(bool) {}
void ESP32UART::ResetDmaRxDescriptors(bool) {}
void ESP32UART::StartDmaRx(bool) {}
void ESP32UART::HandleDmaTxError(bool) {}

}  // namespace LibXR

#endif
