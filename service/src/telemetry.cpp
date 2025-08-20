//
// NetQoS Service - High-Performance Telemetry Implementation
// ETW-based telemetry and performance monitoring
//

#include "telemetry.h"
#include "common.h"
#include <evntprov.h>
#include <psapi.h>

// ETW Provider GUID for NetQoS
static const GUID NETQOS_ETW_PROVIDER_GUID = 
    { 0xA1B2C3D4, 0xE5F6, 0x7890, { 0xAB, 0xCD, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC } };

//
// Constructor
//
TelemetryManager::TelemetryManager() 
    : running_(false), paused_(false), etwHandle_(nullptr), initialized_(false)
    , perfCounterActive_(false), eventCount_(0), lastFlushTime_(GetTickCount64())
    , sharedMemoryHandle_(nullptr), sharedStats_(nullptr)
    , lastPacketCount_(0), lastByteCount_(0)
{
    InitializeCriticalSection(&lock_);
    memset(&performanceCounters_, 0, sizeof(performanceCounters_));
}

//
// Destructor
//
TelemetryManager::~TelemetryManager()
{
    Stop();
    DeleteCriticalSection(&lock_);
}

//
// Start telemetry system
//
bool TelemetryManager::Start()
{
    EnterCriticalSection(&lock_);
    
    if (running_) {
        LeaveCriticalSection(&lock_);
        return true;
    }

    try {
        LOG_INFO(L"Starting high-performance telemetry system...");

        // Register ETW provider
        ULONG result = EventRegister(&NETQOS_ETW_PROVIDER_GUID, nullptr, nullptr, &etwHandle_);
        if (result != ERROR_SUCCESS) {
            LOG_ERROR_A(FormatString("EventRegister failed: 0x%08X", result));
            LeaveCriticalSection(&lock_);
            return false;
        }

        // Initialize performance counters
        memset(&performanceCounters_, 0, sizeof(performanceCounters_));
        performanceCounters_.serviceStartTime = GetTickCount64();
        
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        performanceCounters_.timerFrequency = frequency.QuadPart;

        // Initialize shared memory for real-time stats
        sharedMemoryHandle_ = CreateFileMapping(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(NetQoSSharedStats), L"NetQoSSharedStats");
        if (sharedMemoryHandle_) {
            sharedStats_ = static_cast<NetQoSSharedStats*>(MapViewOfFile(sharedMemoryHandle_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NetQoSSharedStats)));
            if (sharedStats_) {
                memset(sharedStats_, 0, sizeof(NetQoSSharedStats));
                sharedStats_->version = NETQOS_SHARED_STATS_VERSION;
                sharedStats_->updateTime = GetTickCount64();
            }
        }

        // Start performance monitoring thread
        perfCounterActive_ = true;
        perfCounterThread_ = std::thread(&TelemetryManager::PerformanceMonitorWorker, this);

        running_ = true;
        initialized_ = true;
        
        RecordServiceState("started", "Telemetry system initialized successfully");
        
        LOG_INFO(L"Telemetry system started successfully");
        LeaveCriticalSection(&lock_);
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Telemetry initialization failed: " + std::string(ex.what()));
        LeaveCriticalSection(&lock_);
        return false;
    }
}

//
// Stop telemetry system
//
void TelemetryManager::Stop()
{
    EnterCriticalSection(&lock_);

    if (!running_) {
        LeaveCriticalSection(&lock_);
        return;
    }

    LOG_INFO(L"Stopping telemetry system...");

    // Stop performance monitoring
    perfCounterActive_ = false;
    if (perfCounterThread_.joinable()) {
        perfCounterThread_.join();
    }

    // Record final state
    if (etwHandle_) {
        RecordServiceState("stopping", "Telemetry system shutdown initiated");
    }

    // Cleanup shared memory
    if (sharedStats_) {
        UnmapViewOfFile(sharedStats_);
        sharedStats_ = nullptr;
    }
    
    if (sharedMemoryHandle_) {
        CloseHandle(sharedMemoryHandle_);
        sharedMemoryHandle_ = nullptr;
    }

    // Unregister ETW provider
    if (etwHandle_) {
        EventUnregister(etwHandle_);
        etwHandle_ = nullptr;
    }

    running_ = false;
    initialized_ = false;
    LOG_INFO(L"Telemetry system stopped");

    LeaveCriticalSection(&lock_);
}

void TelemetryManager::Pause() { paused_ = true; }
void TelemetryManager::Resume() { paused_ = false; }

//
// Update telemetry (called periodically)
//
void TelemetryManager::Update()
{
    if (!running_ || paused_ || !initialized_) return;

    try {
        // Update shared memory statistics
        if (sharedStats_) {
            EnterCriticalSection(&lock_);
            sharedStats_->packetsProcessed = performanceCounters_.totalPacketsProcessed;
            sharedStats_->packetsDropped = performanceCounters_.totalPacketsDropped;
            sharedStats_->bytesProcessed = performanceCounters_.totalBytesProcessed;
            sharedStats_->packetsPerSecond = performanceCounters_.packetsPerSecond;
            sharedStats_->bytesPerSecond = performanceCounters_.bytesPerSecond;
            sharedStats_->cpuUsagePercent = performanceCounters_.cpuUsagePercent;
            sharedStats_->memoryUsageMB = performanceCounters_.memoryUsageMB;
            sharedStats_->activeFlows = performanceCounters_.activeFlows;
            sharedStats_->averageLatencyUs = performanceCounters_.averageLatencyMicroseconds;
            sharedStats_->updateTime = GetTickCount64();
            LeaveCriticalSection(&lock_);
        }
        
        // Flush pending events periodically
        ULONGLONG currentTime = GetTickCount64();
        if (currentTime - lastFlushTime_ >= 30000) {
            if (etwHandle_) {
                EventWriteString(etwHandle_, WINEVENT_LEVEL_INFO, 0, L"ETW flush");
            }
            lastFlushTime_ = currentTime;
        }
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Telemetry update failed: " + std::string(ex.what()));
    }
}

//
// Performance monitoring worker thread
//
void TelemetryManager::PerformanceMonitorWorker()
{
    LOG_DEBUG(L"Performance monitoring worker started");
    DWORD lastUpdateTime = GetTickCount();
    
    while (perfCounterActive_) {
        try {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            if (!perfCounterActive_) break;

            DWORD currentTime = GetTickCount();
            DWORD deltaTime = currentTime - lastUpdateTime;
            lastUpdateTime = currentTime;

            // Calculate performance rates
            EnterCriticalSection(&lock_);
            if (deltaTime > 0) {
                double deltaSeconds = deltaTime / 1000.0;
                performanceCounters_.packetsPerSecond = static_cast<UINT32>((performanceCounters_.totalPacketsProcessed - lastPacketCount_) / deltaSeconds);
                lastPacketCount_ = performanceCounters_.totalPacketsProcessed;
                performanceCounters_.bytesPerSecond = static_cast<UINT64>((performanceCounters_.totalBytesProcessed - lastByteCount_) / deltaSeconds);
                lastByteCount_ = performanceCounters_.totalBytesProcessed;
                
                // Calculate CPU and memory usage
                PROCESS_MEMORY_COUNTERS_EX pmc = {0};
                pmc.cb = sizeof(pmc);
                if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
                    performanceCounters_.memoryUsageMB = static_cast<UINT32>(pmc.WorkingSetSize / (1024 * 1024));
                }
            }
            LeaveCriticalSection(&lock_);
        }
        catch (const std::exception& ex) {
            LOG_ERROR_A("Performance monitoring exception: " + std::string(ex.what()));
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }
    }
    LOG_DEBUG(L"Performance monitoring worker stopped");
}

//
// Record packet processing event
//
void TelemetryManager::RecordPacketProcessed(UINT32 packetSize, UINT32 flowId, UINT32 latencyUs, bool dropped)
{
    if (!running_ || paused_ || !initialized_) return;

    EnterCriticalSection(&lock_);
    performanceCounters_.totalPacketsProcessed++;
    performanceCounters_.totalBytesProcessed += packetSize;
    if (dropped) performanceCounters_.totalPacketsDropped++;
    
    // Update latency average (exponential moving average)
    if (latencyUs > 0) {
        if (performanceCounters_.averageLatencyMicroseconds == 0) {
            performanceCounters_.averageLatencyMicroseconds = latencyUs;
        } else {
            performanceCounters_.averageLatencyMicroseconds = static_cast<UINT32>(0.9 * performanceCounters_.averageLatencyMicroseconds + 0.1 * latencyUs);
        }
    }
    LeaveCriticalSection(&lock_);

    // Record ETW event
    if (etwHandle_) {
        EVENT_DESCRIPTOR eventDesc = {0};
        eventDesc.Id = 1; // EVENT_PACKET_PROCESSED
        eventDesc.Level = WINEVENT_LEVEL_VERBOSE;
        
        EVENT_DATA_DESCRIPTOR dataDesc[4];
        EventDataDescCreate(&dataDesc[0], &packetSize, sizeof(packetSize));
        EventDataDescCreate(&dataDesc[1], &flowId, sizeof(flowId));
        EventDataDescCreate(&dataDesc[2], &latencyUs, sizeof(latencyUs));
        EventDataDescCreate(&dataDesc[3], &dropped, sizeof(dropped));
        
        EventWrite(etwHandle_, &eventDesc, 4, dataDesc);
        InterlockedIncrement64(&eventCount_);
    }
}

//
// Record flow lifecycle events
//
void TelemetryManager::RecordFlowEvent(UINT32 flowId, const std::string& event, const std::string& details)
{
    if (!running_ || paused_ || !initialized_ || !etwHandle_) return;

    EVENT_DESCRIPTOR eventDesc = {0};
    eventDesc.Id = (event == "created") ? 2 : 3; // EVENT_FLOW_CREATED or EVENT_FLOW_DELETED
    eventDesc.Level = WINEVENT_LEVEL_INFO;
    
    EVENT_DATA_DESCRIPTOR dataDesc[3];
    ULONGLONG timestamp = GetTickCount64();
    
    EventDataDescCreate(&dataDesc[0], &timestamp, sizeof(timestamp));
    EventDataDescCreate(&dataDesc[1], &flowId, sizeof(flowId));
    EventDataDescCreate(&dataDesc[2], details.c_str(), static_cast<ULONG>((details.length() + 1) * sizeof(char)));
    
    EventWrite(etwHandle_, &eventDesc, 3, dataDesc);
    InterlockedIncrement64(&eventCount_);

    // Update active flow count
    if (event == "created") {
        InterlockedIncrement(&performanceCounters_.activeFlows);
    } else if (event == "deleted") {
        InterlockedDecrement(&performanceCounters_.activeFlows);
    }
}

//
// Record bandwidth measurement
//
void TelemetryManager::RecordBandwidthMeasurement(UINT64 downloadBps, UINT64 uploadBps, UINT32 latencyMs, const std::string& method)
{
    if (!running_ || paused_ || !initialized_ || !etwHandle_) return;

    EVENT_DESCRIPTOR eventDesc = {0};
    eventDesc.Id = 4; // EVENT_BANDWIDTH_MEASURED
    eventDesc.Level = WINEVENT_LEVEL_INFO;
    
    EVENT_DATA_DESCRIPTOR dataDesc[5];
    ULONGLONG timestamp = GetTickCount64();
    
    EventDataDescCreate(&dataDesc[0], &timestamp, sizeof(timestamp));
    EventDataDescCreate(&dataDesc[1], &downloadBps, sizeof(downloadBps));
    EventDataDescCreate(&dataDesc[2], &uploadBps, sizeof(uploadBps));
    EventDataDescCreate(&dataDesc[3], &latencyMs, sizeof(latencyMs));
    EventDataDescCreate(&dataDesc[4], method.c_str(), static_cast<ULONG>((method.length() + 1) * sizeof(char)));
    
    EventWrite(etwHandle_, &eventDesc, 5, dataDesc);
    InterlockedIncrement64(&eventCount_);
}

//
// Record service state change
//
void TelemetryManager::RecordServiceState(const std::string& state, const std::string& details)
{
    if (!etwHandle_) return;

    EVENT_DESCRIPTOR eventDesc = {0};
    eventDesc.Id = 10; // EVENT_SERVICE_STATE
    eventDesc.Level = WINEVENT_LEVEL_INFO;

    EVENT_DATA_DESCRIPTOR dataDesc[3];
    ULONGLONG timestamp = GetTickCount64();
    
    EventDataDescCreate(&dataDesc[0], &timestamp, sizeof(timestamp));
    EventDataDescCreate(&dataDesc[1], state.c_str(), static_cast<ULONG>((state.length() + 1) * sizeof(char)));
    EventDataDescCreate(&dataDesc[2], details.c_str(), static_cast<ULONG>((details.length() + 1) * sizeof(char)));

    EventWrite(etwHandle_, &eventDesc, 3, dataDesc);
    InterlockedIncrement64(&eventCount_);
}

//
// Get performance statistics
//
PerformanceCounters TelemetryManager::GetPerformanceCounters() const
{
    EnterCriticalSection(const_cast<CRITICAL_SECTION*>(&lock_));
    PerformanceCounters counters = performanceCounters_;
    LeaveCriticalSection(const_cast<CRITICAL_SECTION*>(&lock_));
    return counters;
}

//
// Get event count and running status
//
UINT64 TelemetryManager::GetEventCount() const { return eventCount_; }
bool TelemetryManager::IsRunning() const { return running_; }
