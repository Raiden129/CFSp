//
// NetQoS Service - High-Performance Telemetry Manager
// ETW-based performance monitoring and metrics collection
//

#pragma once

#include "common.h"
#include <thread>

// Version for shared memory compatibility
#define NETQOS_SHARED_STATS_VERSION 1

//
// Performance counters structure
//
struct PerformanceCounters {
    UINT64 serviceStartTime;
    UINT64 timerFrequency;
    UINT64 totalPacketsProcessed;
    UINT64 totalPacketsDropped;
    UINT64 totalBytesProcessed;
    UINT32 packetsPerSecond;
    UINT64 bytesPerSecond;
    UINT32 cpuUsagePercent;
    UINT32 memoryUsageMB;
    UINT32 averageLatencyMicroseconds;
    UINT32 activeFlows;
};

//
// Shared memory statistics for real-time monitoring
//
struct NetQoSSharedStats {
    UINT32 version;
    UINT64 updateTime;
    UINT64 packetsProcessed;
    UINT64 packetsDropped;
    UINT64 bytesProcessed;
    UINT32 packetsPerSecond;
    UINT64 bytesPerSecond;
    UINT32 cpuUsagePercent;
    UINT32 memoryUsageMB;
    UINT32 activeFlows;
    UINT32 averageLatencyUs;
    UINT8 reserved[256];  // Future expansion
};

class TelemetryManager {
public:
    TelemetryManager();
    ~TelemetryManager();
    
    // Core functionality
    bool Start();
    void Stop();
    void Pause();
    void Resume();
    void Update();
    
    // Event recording
    void RecordPacketProcessed(UINT32 packetSize, UINT32 flowId, UINT32 latencyUs, bool dropped);
    void RecordFlowEvent(UINT32 flowId, const std::string& event, const std::string& details);
    void RecordBandwidthMeasurement(UINT64 downloadBps, UINT64 uploadBps, UINT32 latencyMs, const std::string& method);
    void RecordServiceState(const std::string& state, const std::string& details);
    
    // Statistics
    PerformanceCounters GetPerformanceCounters() const;
    UINT64 GetEventCount() const;
    bool IsRunning() const;
    
private:
    // ETW initialization
    bool InitializeEtwProvider();
    bool InitializePerformanceCounters();
    bool InitializeSharedMemory();
    
    // Performance monitoring
    bool StartPerformanceMonitoring();
    void PerformanceMonitorWorker();
    void UpdatePerformanceMetrics(DWORD deltaTimeMs);
    UINT32 CalculateCpuUsage();
    UINT32 CalculateMemoryUsage();
    void UpdateSharedMemoryStats();
    
    // Event recording
    void RecordPerformanceCounters();
    void FlushPendingEvents();
    
    // Member variables
    bool running_;
    bool paused_;
    bool initialized_;
    
    // ETW provider
    REGHANDLE etwHandle_;
    UINT64 eventCount_;
    UINT64 lastFlushTime_;
    
    // Performance monitoring
    std::thread perfCounterThread_;
    bool perfCounterActive_;
    PerformanceCounters performanceCounters_;
    UINT64 lastPacketCount_;
    UINT64 lastByteCount_;
    
    // Shared memory for real-time stats
    HANDLE sharedMemoryHandle_;
    NetQoSSharedStats* sharedStats_;
    
    // Thread synchronization
    mutable CRITICAL_SECTION lock_;
};
