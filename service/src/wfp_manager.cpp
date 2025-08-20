//
// NetQoS Service - WFP Manager Implementation
// High-performance WFP session and filter management
//

#include "wfp_manager.h"
#include "common.h"

// WFP layer and sublayer GUIDs
static const GUID NETQOS_WFP_PROVIDER_GUID = 
    { 0x12345678, 0x1234, 0x5678, { 0x90, 0xab, 0xcd, 0xef, 0x12, 0x34, 0x56, 0x78 } };

static const GUID NETQOS_WFP_SUBLAYER_GUID = 
    { 0x87654321, 0x4321, 0x8765, { 0x09, 0xba, 0xdc, 0xfe, 0x21, 0x43, 0x65, 0x87 } };

static const GUID NETQOS_WFP_CALLOUT_INBOUND_V4_GUID = 
    { 0x11111111, 0x2222, 0x3333, { 0x44, 0x44, 0x55, 0x55, 0x66, 0x66, 0x77, 0x77 } };

static const GUID NETQOS_WFP_CALLOUT_OUTBOUND_V4_GUID = 
    { 0x22222222, 0x3333, 0x4444, { 0x55, 0x55, 0x66, 0x66, 0x77, 0x77, 0x88, 0x88 } };

static const GUID NETQOS_WFP_CALLOUT_INBOUND_V6_GUID = 
    { 0x33333333, 0x4444, 0x5555, { 0x66, 0x66, 0x77, 0x77, 0x88, 0x88, 0x99, 0x99 } };

static const GUID NETQOS_WFP_CALLOUT_OUTBOUND_V6_GUID = 
    { 0x44444444, 0x5555, 0x6666, { 0x77, 0x77, 0x88, 0x88, 0x99, 0x99, 0xaa, 0xaa } };

//
// Constructor
//
WfpManager::WfpManager()
    : engineHandle_(nullptr)
    , initialized_(false)
    , sessionActive_(false)
    , filterCount_(0)
    , startTime_(GetTickCount())
{
    InitializeCriticalSection(&lock_);
    memset(&sessionInfo_, 0, sizeof(sessionInfo_));
    memset(filterIds_, 0, sizeof(filterIds_));
}

//
// Destructor  
//
WfpManager::~WfpManager()
{
    Cleanup();
    DeleteCriticalSection(&lock_);
}

//
// Initialize WFP session and filters with optimized configuration
//
bool WfpManager::Initialize()
{
    EnterCriticalSection(&lock_);
    
    if (initialized_) {
        LeaveCriticalSection(&lock_);
        return true;
    }

    try {
        LOG_INFO(L"Initializing WFP Manager...");

        // Create dynamic WFP session with optimized settings
        if (!CreateWfpSession()) {
            LOG_ERROR(L"Failed to create WFP session");
            LeaveCriticalSection(&lock_);
            return false;
        }

        // Register provider for all our filters
        if (!RegisterWfpProvider()) {
            LOG_ERROR(L"Failed to register WFP provider");
            LeaveCriticalSection(&lock_);
            return false;
        }

        // Create sublayer for organizational purposes
        if (!CreateWfpSublayer()) {
            LOG_ERROR(L"Failed to create WFP sublayer");
            LeaveCriticalSection(&lock_);
            return false;
        }

        // Register all callout filters
        if (!RegisterCalloutFilters()) {
            LOG_ERROR(L"Failed to register callout filters");
            LeaveCriticalSection(&lock_);
            return false;
        }

        // Start filter monitoring thread
        if (!StartFilterMonitoring()) {
            LOG_ERROR(L"Failed to start filter monitoring");
            LeaveCriticalSection(&lock_);
            return false;
        }

        initialized_ = true;
        sessionActive_ = true;

        LOG_INFO(L"WFP Manager initialized successfully");
        LeaveCriticalSection(&lock_);
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("WFP Manager initialization failed: " + std::string(ex.what()));
        Cleanup();
        LeaveCriticalSection(&lock_);
        return false;
    }
}

//
// Create optimized WFP session
//
bool WfpManager::CreateWfpSession()
{
    FWPM_SESSION session = {0};
    
    // Configure session for high performance
    session.flags = FWPM_SESSION_FLAG_DYNAMIC;  // Dynamic session for automatic cleanup
    session.displayData.name = const_cast<wchar_t*>(L"NetQoS High-Performance Session");
    session.displayData.description = const_cast<wchar_t*>(L"NetQoS Traffic Shaping and QoS Session");
    
    // Set session timeout (0 = no timeout for service)
    session.sessionKey = NETQOS_WFP_PROVIDER_GUID;
    
    DWORD result = FwpmEngineOpen(
        nullptr,                    // Local machine
        RPC_C_AUTHN_DEFAULT,       // Default authentication
        nullptr,                   // No auth identity
        &session,                  // Session info
        &engineHandle_);           // Output handle

    if (result != ERROR_SUCCESS) {
        LOG_ERROR_A(FormatString("FwpmEngineOpen failed: 0x%08X", result));
        return false;
    }

    sessionInfo_ = session;
    LOG_DEBUG(L"WFP session created successfully");
    return true;
}

//
// Register WFP provider
//
bool WfpManager::RegisterWfpProvider()
{
    FWPM_PROVIDER provider = {0};
    
    provider.providerKey = NETQOS_WFP_PROVIDER_GUID;
    provider.displayData.name = const_cast<wchar_t*>(L"NetQoS Provider");
    provider.displayData.description = const_cast<wchar_t*>(L"NetQoS High-Performance Traffic Shaping Provider");
    provider.flags = FWPM_PROVIDER_FLAG_PERSISTENT;  // Survive reboots
    
    DWORD result = FwpmProviderAdd(engineHandle_, &provider, nullptr);
    
    if (result != ERROR_SUCCESS && result != FWP_E_ALREADY_EXISTS) {
        LOG_ERROR_A(FormatString("FwpmProviderAdd failed: 0x%08X", result));
        return false;
    }

    LOG_DEBUG(L"WFP provider registered successfully");
    return true;
}

//
// Create WFP sublayer for organization
//
bool WfpManager::CreateWfpSublayer()
{
    FWPM_SUBLAYER sublayer = {0};
    
    sublayer.subLayerKey = NETQOS_WFP_SUBLAYER_GUID;
    sublayer.displayData.name = const_cast<wchar_t*>(L"NetQoS Sublayer");
    sublayer.displayData.description = const_cast<wchar_t*>(L"NetQoS High-Performance Filtering Sublayer");
    sublayer.providerKey = &NETQOS_WFP_PROVIDER_GUID;
    sublayer.weight = 0x8000;  // High priority but not blocking system filters
    
    DWORD result = FwpmSubLayerAdd(engineHandle_, &sublayer, nullptr);
    
    if (result != ERROR_SUCCESS && result != FWP_E_ALREADY_EXISTS) {
        LOG_ERROR_A(FormatString("FwpmSubLayerAdd failed: 0x%08X", result));
        return false;
    }

    LOG_DEBUG(L"WFP sublayer created successfully");
    return true;
}

//
// Register all callout filters with optimized conditions
//
bool WfpManager::RegisterCalloutFilters()
{
    struct FilterConfig {
        const GUID* layerKey;
        const GUID* calloutKey;
        const wchar_t* name;
        const wchar_t* description;
        UINT16 ipVersion;
    };

    FilterConfig filters[] = {
        {
            &FWPM_LAYER_INBOUND_IPPACKET_V4,
            &NETQOS_WFP_CALLOUT_INBOUND_V4_GUID,
            L"NetQoS IPv4 Inbound Filter",
            L"High-performance IPv4 inbound packet classification",
            4
        },
        {
            &FWPM_LAYER_OUTBOUND_IPPACKET_V4,
            &NETQOS_WFP_CALLOUT_OUTBOUND_V4_GUID,
            L"NetQoS IPv4 Outbound Filter",
            L"High-performance IPv4 outbound packet classification",
            4
        },
        {
            &FWPM_LAYER_INBOUND_IPPACKET_V6,
            &NETQOS_WFP_CALLOUT_INBOUND_V6_GUID,
            L"NetQoS IPv6 Inbound Filter",
            L"High-performance IPv6 inbound packet classification",
            6
        },
        {
            &FWPM_LAYER_OUTBOUND_IPPACKET_V6,
            &NETQOS_WFP_CALLOUT_OUTBOUND_V6_GUID,
            L"NetQoS IPv6 Outbound Filter",
            L"High-performance IPv6 outbound packet classification",
            6
        }
    };

    for (size_t i = 0; i < _countof(filters); i++) {
        if (!CreateOptimizedFilter(filters[i])) {
            LOG_ERROR_A(FormatString("Failed to create filter %zu", i));
            return false;
        }
        filterCount_++;
    }

    LOG_INFO_A(FormatString("Registered %zu callout filters successfully", filterCount_));
    return true;
}

//
// Create optimized filter with performance conditions
//
bool WfpManager::CreateOptimizedFilter(const FilterConfig& config)
{
    FWPM_FILTER filter = {0};

    // Basic filter setup
    filter.layerKey = *config.layerKey;
    filter.displayData.name = const_cast<wchar_t*>(config.name);
    filter.displayData.description = const_cast<wchar_t*>(config.description);
    filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    filter.action.calloutKey = *config.calloutKey;
    filter.subLayerKey = NETQOS_WFP_SUBLAYER_GUID;
    filter.weight.type = FWP_UINT8;
    filter.weight.uint8 = 0x80;  // High priority
    filter.flags = FWPM_FILTER_FLAG_NONE;

    // No conditions for maximum coverage - let the callout handle filtering
    filter.filterCondition = nullptr;
    filter.numFilterConditions = 0;

    DWORD result = FwpmFilterAdd(
        engineHandle_,
        &filter,
        nullptr,
        &filterIds_[filterCount_]);

    if (result != ERROR_SUCCESS) {
        LOG_ERROR_A(FormatString("FwpmFilterAdd failed for %S: 0x%08X", config.name, result));
        return false;
    }

    LOG_DEBUG_A(FormatString("Created filter: %S (ID: %llu)", config.name, filterIds_[filterCount_]));
    return true;
}

//
// Start filter monitoring thread
//
bool WfpManager::StartFilterMonitoring()
{
    try {
        monitorThread_ = std::thread(&WfpManager::FilterMonitorWorker, this);
        LOG_DEBUG(L"Filter monitoring thread started");
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Failed to start monitoring thread: " + std::string(ex.what()));
        return false;
    }
}

//
// Filter monitoring worker thread
//
void WfpManager::FilterMonitorWorker()
{
    LOG_DEBUG(L"Filter monitoring thread started");

    while (sessionActive_) {
        try {
            // Check filter health every 30 seconds
            std::this_thread::sleep_for(std::chrono::seconds(30));

            if (!sessionActive_) break;

            // Verify all filters are still active
            if (!VerifyFilterHealth()) {
                LOG_WARNING(L"Filter health check failed, attempting recovery");
                
                // Attempt recovery
                if (!RecoverFilters()) {
                    LOG_ERROR(L"Filter recovery failed - service may need restart");
                }
            }

            // Log statistics periodically
            LogFilterStatistics();
        }
        catch (const std::exception& ex) {
            LOG_ERROR_A("Filter monitoring exception: " + std::string(ex.what()));
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }
    }

    LOG_DEBUG(L"Filter monitoring thread stopped");
}

//
// Verify filter health
//
bool WfpManager::VerifyFilterHealth() const
{
    for (UINT32 i = 0; i < filterCount_; i++) {
        FWPM_FILTER* filter = nullptr;
        
        DWORD result = FwpmFilterGetById(engineHandle_, filterIds_[i], &filter);
        
        if (result != ERROR_SUCCESS) {
            LOG_WARNING_A(FormatString("Filter ID %llu is missing: 0x%08X", filterIds_[i], result));
            if (filter) FwpmFreeMemory((void**)&filter);
            return false;
        }

        if (filter) {
            FwpmFreeMemory((void**)&filter);
        }
    }

    return true;
}

//
// Recover missing filters
//
bool WfpManager::RecoverFilters()
{
    LOG_INFO(L"Attempting to recover WFP filters...");

    // Remove existing filters first
    for (UINT32 i = 0; i < filterCount_; i++) {
        FwpmFilterDeleteById(engineHandle_, filterIds_[i]);
        filterIds_[i] = 0;
    }
    filterCount_ = 0;

    // Re-register all filters
    if (!RegisterCalloutFilters()) {
        LOG_ERROR(L"Filter recovery failed");
        return false;
    }

    LOG_INFO(L"WFP filters recovered successfully");
    return true;
}

//
// Log filter statistics
//
void WfpManager::LogFilterStatistics() const
{
    static DWORD lastLogTime = 0;
    DWORD currentTime = GetTickCount();
    
    // Log every 5 minutes
    if (currentTime - lastLogTime < 300000) {
        return;
    }
    lastLogTime = currentTime;

    LOG_INFO_A(FormatString("WFP Session Status: Active filters=%u, Session uptime=%u minutes",
        filterCount_, (currentTime - startTime_) / 60000));
}

//
// Cleanup WFP session and filters
//
void WfpManager::Cleanup()
{
    EnterCriticalSection(&lock_);

    if (!initialized_) {
        LeaveCriticalSection(&lock_);
        return;
    }

    LOG_INFO(L"Cleaning up WFP Manager...");

    // Stop monitoring
    sessionActive_ = false;
    if (monitorThread_.joinable()) {
        monitorThread_.join();
    }

    // Remove all filters
    for (UINT32 i = 0; i < filterCount_; i++) {
        if (filterIds_[i] != 0) {
            DWORD result = FwpmFilterDeleteById(engineHandle_, filterIds_[i]);
            if (result != ERROR_SUCCESS) {
                LOG_WARNING_A(FormatString("Failed to delete filter %llu: 0x%08X", filterIds_[i], result));
            }
        }
    }
    filterCount_ = 0;

    // Remove sublayer
    FwpmSubLayerDeleteByKey(engineHandle_, &NETQOS_WFP_SUBLAYER_GUID);

    // Remove provider
    FwpmProviderDeleteByKey(engineHandle_, &NETQOS_WFP_PROVIDER_GUID);

    // Close session
    if (engineHandle_) {
        FwpmEngineClose(engineHandle_);
        engineHandle_ = nullptr;
    }

    initialized_ = false;
    LOG_INFO(L"WFP Manager cleanup completed");

    LeaveCriticalSection(&lock_);
}

//
// Check if WFP is active
//
bool WfpManager::IsActive() const
{
    return initialized_ && sessionActive_ && (engineHandle_ != nullptr);
}

//
// Get filter statistics
//
WfpStatistics WfpManager::GetStatistics() const
{
    WfpStatistics stats = {0};
    
    EnterCriticalSection(const_cast<CRITICAL_SECTION*>(&lock_));
    
    stats.activeFilters = filterCount_;
    stats.sessionUptime = GetTickCount() - startTime_;
    stats.isHealthy = VerifyFilterHealth();
    
    LeaveCriticalSection(const_cast<CRITICAL_SECTION*>(&lock_));
    
    return stats;
}

//
// Refresh filters (force recreation)
//
bool WfpManager::RefreshFilters()
{
    LOG_INFO(L"Refreshing WFP filters...");
    
    EnterCriticalSection(&lock_);
    
    bool success = RecoverFilters();
    
    LeaveCriticalSection(&lock_);
    
    return success;
}