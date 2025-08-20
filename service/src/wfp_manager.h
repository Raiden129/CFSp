//
// NetQoS Service - WFP Manager
// High-performance Windows Filtering Platform session management
//

#pragma once

#include "common.h"
#include <thread>

//
// WFP Statistics structure
//
struct WfpStatistics {
    UINT32 activeFilters;
    DWORD sessionUptime;
    bool isHealthy;
    UINT64 packetsProcessed;
    UINT64 packetsDropped;
    UINT64 bytesProcessed;
};

//
// Filter configuration for optimized creation
//
struct FilterConfig {
    const GUID* layerKey;
    const GUID* calloutKey;
    const wchar_t* name;
    const wchar_t* description;
    UINT16 ipVersion;
};

class WfpManager {
public:
    WfpManager();
    ~WfpManager();
    
    // Core functionality
    bool Initialize();
    void Cleanup();
    bool IsActive() const;
    
    // Filter management
    bool RefreshFilters();
    WfpStatistics GetStatistics() const;
    
private:
    // WFP session management
    bool CreateWfpSession();
    bool RegisterWfpProvider();
    bool CreateWfpSublayer();
    bool RegisterCalloutFilters();
    bool CreateOptimizedFilter(const FilterConfig& config);
    
    // Filter monitoring
    bool StartFilterMonitoring();
    void FilterMonitorWorker();
    bool VerifyFilterHealth() const;
    bool RecoverFilters();
    void LogFilterStatistics() const;
    
    // Member variables
    HANDLE engineHandle_;
    bool initialized_;
    bool sessionActive_;
    UINT32 filterCount_;
    DWORD startTime_;
    
    // Filter tracking
    static const UINT32 MAX_FILTERS = 8;
    UINT64 filterIds_[MAX_FILTERS];
    
    // Session info
    FWPM_SESSION sessionInfo_;
    
    // Threading
    std::thread monitorThread_;
    mutable CRITICAL_SECTION lock_;
};
