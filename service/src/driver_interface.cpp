//
// NetQoS Service - Driver Interface Implementation
// Communication with the kernel driver via IOCTLs
//

#include "driver_interface.h"

//
// Constructor
//
DriverInterface::DriverInterface()
    : isConnected_(false)
    , consecutiveErrors_(0)
{
    LOG_INFO(L"Driver interface created");
}

//
// Destructor
//
DriverInterface::~DriverInterface()
{
    Disconnect();
    LOG_INFO(L"Driver interface destroyed");
}

//
// Connect to the driver
//
bool DriverInterface::Connect()
{
    std::lock_guard<std::mutex> lock(connectionMutex_);
    
    if (isConnected_) {
        return true;
    }
    
    LOG_INFO(L"Connecting to NetQoS driver...");
    
    // Open device handle
    HANDLE handle = CreateFile(
        DRIVER_DEVICE_NAME,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    
    if (handle == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        LOG_ERROR(FormatStringW(L"Failed to open driver device: error %lu", error));
        return false;
    }
    
    deviceHandle_ = FileHandle(handle);
    
    // Test the connection
    if (!TestConnection()) {
        LOG_ERROR(L"Driver connection test failed");
        deviceHandle_.Close();
        return false;
    }
    
    isConnected_ = true;
    consecutiveErrors_ = 0;
    
    LOG_INFO(L"Successfully connected to NetQoS driver");
    return true;
}

//
// Disconnect from the driver
//
void DriverInterface::Disconnect()
{
    std::lock_guard<std::mutex> lock(connectionMutex_);
    
    if (!isConnected_) {
        return;
    }
    
    LOG_INFO(L"Disconnecting from NetQoS driver...");
    
    deviceHandle_.Close();
    isConnected_ = false;
    
    LOG_INFO(L"Disconnected from NetQoS driver");
}

//
// Set bandwidth configuration
//
bool DriverInterface::SetBandwidth(const NETQOS_BANDWIDTH_CONFIG& config)
{
    if (!isConnected_) {
        LOG_ERROR(L"Not connected to driver");
        return false;
    }
    
    LOG_INFO(FormatStringW(L"Setting bandwidth: ingress=%llu bps, egress=%llu bps",
        config.IngressBandwidth, config.EgressBandwidth));
    
    bool result = SendIoctl(
        IOCTL_NETQOS_SET_BANDWIDTH,
        const_cast<NETQOS_BANDWIDTH_CONFIG*>(&config),
        sizeof(config),
        nullptr,
        0);
    
    if (result) {
        LOG_INFO(L"Bandwidth configuration updated successfully");
    } else {
        LOG_ERROR(L"Failed to set bandwidth configuration");
    }
    
    return result;
}

//
// Set preset configuration
//
bool DriverInterface::SetPreset(const NETQOS_PRESET_CONFIG& preset)
{
    if (!isConnected_) {
        LOG_ERROR(L"Not connected to driver");
        return false;
    }
    
    LOG_INFO(FormatStringW(L"Setting preset %lu: ingress=%llu bps, egress=%llu bps, priority=%lu",
        preset.PresetId, preset.IngressBandwidth, preset.EgressBandwidth, preset.Priority));
    
    bool result = SendIoctl(
        IOCTL_NETQOS_SET_PRESET,
        const_cast<NETQOS_PRESET_CONFIG*>(&preset),
        sizeof(preset),
        nullptr,
        0);
    
    if (result) {
        LOG_INFO(L"Preset configuration updated successfully");
    } else {
        LOG_ERROR(L"Failed to set preset configuration");
    }
    
    return result;
}

//
// Set DSCP policy
//
bool DriverInterface::SetDscpPolicy(uint8_t dscpValue)
{
    if (!isConnected_) {
        LOG_ERROR(L"Not connected to driver");
        return false;
    }
    
    LOG_INFO(FormatStringW(L"Setting DSCP policy: %u", dscpValue));
    
    bool result = SendIoctl(
        IOCTL_NETQOS_SET_DSCP_POLICY,
        &dscpValue,
        sizeof(dscpValue),
        nullptr,
        0);
    
    if (result) {
        LOG_INFO(L"DSCP policy updated successfully");
    } else {
        LOG_ERROR(L"Failed to set DSCP policy");
    }
    
    return result;
}

//
// Enable Cake features
//
bool DriverInterface::EnableCakeFeatures(bool tripleIsolate, bool ackFilter, bool overheadCompensation, uint32_t overheadBytes)
{
    if (!isConnected_) {
        LOG_ERROR(L"Not connected to driver");
        return false;
    }
    
    struct CakeFeaturesConfig {
        BOOLEAN TripleIsolate;
        BOOLEAN AckFilter;
        BOOLEAN OverheadCompensation;
        UINT32 OverheadBytes;
    } config;
    
    config.TripleIsolate = tripleIsolate ? TRUE : FALSE;
    config.AckFilter = ackFilter ? TRUE : FALSE;
    config.OverheadCompensation = overheadCompensation ? TRUE : FALSE;
    config.OverheadBytes = overheadBytes;
    
    LOG_INFO(FormatStringW(L"Enabling Cake features: triple_isolate=%s, ack_filter=%s, overhead=%lu bytes",
        tripleIsolate ? L"true" : L"false",
        ackFilter ? L"true" : L"false",
        overheadBytes));
    
    bool result = SendIoctl(
        IOCTL_NETQOS_ENABLE_CAKE_FEATURES,
        &config,
        sizeof(config),
        nullptr,
        0);
    
    if (result) {
        LOG_INFO(L"Cake features configuration updated successfully");
    } else {
        LOG_ERROR(L"Failed to enable Cake features");
    }
    
    return result;
}

//
// Get global statistics
//
bool DriverInterface::GetGlobalStats(NETQOS_GLOBAL_STATS& stats)
{
    if (!isConnected_) {
        LOG_ERROR(L"Not connected to driver");
        return false;
    }
    
    DWORD bytesReturned = 0;
    bool result = SendIoctl(
        IOCTL_NETQOS_GET_STATS,
        nullptr,
        0,
        &stats,
        sizeof(stats),
        &bytesReturned);
    
    if (result && bytesReturned == sizeof(stats)) {
        LOG_DEBUG(FormatStringW(L"Retrieved global stats: %llu packets processed, %lu active flows",
            stats.TotalPacketsProcessed, stats.ActiveFlows));
        return true;
    } else {
        LOG_ERROR(L"Failed to get global statistics");
        return false;
    }
}

//
// Get flow list
//
bool DriverInterface::GetFlowList(std::vector<NETQOS_FLOW_INFO>& flows, uint32_t maxFlows)
{
    if (!isConnected_) {
        LOG_ERROR(L"Not connected to driver");
        return false;
    }
    
    // Allocate buffer for flow information
    size_t bufferSize = maxFlows * sizeof(NETQOS_FLOW_INFO);
    std::vector<uint8_t> buffer(bufferSize);
    
    DWORD bytesReturned = 0;
    bool result = SendIoctl(
        IOCTL_NETQOS_LIST_FLOWS,
        nullptr,
        0,
        buffer.data(),
        static_cast<DWORD>(bufferSize),
        &bytesReturned);
    
    if (result) {
        uint32_t flowCount = bytesReturned / sizeof(NETQOS_FLOW_INFO);
        flows.clear();
        flows.reserve(flowCount);
        
        NETQOS_FLOW_INFO* flowArray = reinterpret_cast<NETQOS_FLOW_INFO*>(buffer.data());
        for (uint32_t i = 0; i < flowCount; i++) {
            flows.push_back(flowArray[i]);
        }
        
        LOG_DEBUG(FormatStringW(L"Retrieved %lu flows", flowCount));
        return true;
    } else {
        LOG_ERROR(L"Failed to get flow list");
        return false;
    }
}

//
// Get flow statistics
//
bool DriverInterface::GetFlowStats(const NETQOS_FLOW_KEY& flowKey, NETQOS_FLOW_STATS& stats)
{
    if (!isConnected_) {
        LOG_ERROR(L"Not connected to driver");
        return false;
    }
    
    // This would require a new IOCTL in the driver
    // For now, return false as it's not implemented
    return false;
}

//
// Test driver connection
//
bool DriverInterface::TestConnection()
{
    if (!deviceHandle_.IsValid()) {
        return false;
    }
    
    // Try to get global stats as a connection test
    NETQOS_GLOBAL_STATS stats;
    DWORD bytesReturned = 0;
    
    bool result = SendIoctl(
        IOCTL_NETQOS_GET_STATS,
        nullptr,
        0,
        &stats,
        sizeof(stats),
        &bytesReturned);
    
    return result;
}

//
// Get driver version
//
uint32_t DriverInterface::GetDriverVersion()
{
    // This would require a new IOCTL in the driver
    // For now, return a dummy version
    return 0x01000000; // 1.0.0.0
}

//
// Send IOCTL to driver
//
bool DriverInterface::SendIoctl(DWORD ioctlCode, void* inputBuffer, DWORD inputSize, void* outputBuffer, DWORD outputSize, DWORD* bytesReturned)
{
    if (!deviceHandle_.IsValid()) {
        LOG_ERROR(L"Invalid device handle");
        return false;
    }
    
    DWORD localBytesReturned = 0;
    if (!bytesReturned) {
        bytesReturned = &localBytesReturned;
    }
    
    for (uint32_t attempt = 0; attempt < MAX_RETRY_ATTEMPTS; attempt++) {
        BOOL success = DeviceIoControl(
            deviceHandle_.Get(),
            ioctlCode,
            inputBuffer,
            inputSize,
            outputBuffer,
            outputSize,
            bytesReturned,
            nullptr);
        
        if (success) {
            consecutiveErrors_ = 0;
            return true;
        }
        
        DWORD error = GetLastError();
        LOG_WARNING(FormatStringW(L"IOCTL 0x%08X failed (attempt %lu/%lu): error %lu",
            ioctlCode, attempt + 1, MAX_RETRY_ATTEMPTS, error));
        
        if (attempt < MAX_RETRY_ATTEMPTS - 1) {
            Sleep(RETRY_DELAY_MS);
        }
    }
    
    consecutiveErrors_++;
    lastErrorTime_ = std::chrono::steady_clock::now();
    
    LOG_ERROR(FormatStringW(L"IOCTL 0x%08X failed after %lu attempts", ioctlCode, MAX_RETRY_ATTEMPTS));
    
    // If too many consecutive errors, mark as disconnected
    if (consecutiveErrors_ >= MAX_CONSECUTIVE_ERRORS) {
        LOG_ERROR(L"Too many consecutive IOCTL errors, marking driver as disconnected");
        isConnected_ = false;
    }
    
    return false;
}
