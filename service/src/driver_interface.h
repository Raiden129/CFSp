//
// NetQoS Service - Driver Interface
// Communication with the kernel driver via IOCTLs
//

#pragma once

#include "common.h"

class DriverInterface {
public:
    DriverInterface();
    ~DriverInterface();
    
    // Connection management
    bool Connect();
    void Disconnect();
    bool IsConnected() const { return deviceHandle_.IsValid(); }
    
    // Configuration commands
    bool SetBandwidth(const NETQOS_BANDWIDTH_CONFIG& config);
    bool SetPreset(const NETQOS_PRESET_CONFIG& preset);
    bool SetDscpPolicy(uint8_t dscpValue);
    bool EnableCakeFeatures(bool tripleIsolate, bool ackFilter, bool overheadCompensation, uint32_t overheadBytes);
    
    // Information queries
    bool GetGlobalStats(NETQOS_GLOBAL_STATS& stats);
    bool GetFlowList(std::vector<NETQOS_FLOW_INFO>& flows, uint32_t maxFlows = MAX_FLOWS_IN_RESPONSE);
    bool GetFlowStats(const NETQOS_FLOW_KEY& flowKey, NETQOS_FLOW_STATS& stats);
    
    // Health monitoring
    bool TestConnection();
    uint32_t GetDriverVersion();
    
private:
    // Internal IOCTL communication
    bool SendIoctl(DWORD ioctlCode, void* inputBuffer, DWORD inputSize, void* outputBuffer, DWORD outputSize, DWORD* bytesReturned = nullptr);
    
    // Handle to driver device
    FileHandle deviceHandle_;
    
    // Connection state
    std::atomic<bool> isConnected_;
    mutable std::mutex connectionMutex_;
    
    // Error tracking
    std::atomic<uint32_t> consecutiveErrors_;
    std::chrono::steady_clock::time_point lastErrorTime_;
    
    // Constants
    static constexpr uint32_t MAX_RETRY_ATTEMPTS = 3;
    static constexpr uint32_t RETRY_DELAY_MS = 100;
    static constexpr uint32_t MAX_CONSECUTIVE_ERRORS = 5;
};
