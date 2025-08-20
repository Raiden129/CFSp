//
// NetQoS Service - Main service class
// LocalSystem service implementation
//

#pragma once

#include "common.h"
#include "driver_interface.h"
#include "bandwidth_discovery.h"
#include "wfp_manager.h"
#include "policy_manager.h"
#include "grpc_server.h"
#include "named_pipe_server.h"
#include "telemetry.h"
#include "config_manager.h"

class NetQoSService {
public:
    NetQoSService();
    ~NetQoSService();
    
    // Service lifecycle
    void Run(LPHANDLER_FUNCTION controlHandler);
    void RunAsConsole();
    void Stop();
    
    // Service control
    void HandleControlRequest(DWORD controlCode);
    
    // Configuration
    bool LoadConfiguration();
    bool SaveConfiguration();
    
    // Status
    bool IsRunning() const { return isRunning_.load(); }
    const ServiceConfig& GetConfig() const { return config_; }
    
private:
    // Initialization
    bool Initialize();
    void Cleanup();
    
    // Service status management
    void SetServiceStatus(DWORD currentState, DWORD exitCode = NO_ERROR, DWORD waitHint = 0);
    void ReportServiceStatus(DWORD currentState, DWORD exitCode = NO_ERROR, DWORD waitHint = 0);
    
    // Main service loop
    void ServiceWorkerThread();
    void ConsoleWorkerThread();
    
    // Event handlers
    bool OnStart();
    void OnStop();
    void OnPause();
    void OnContinue();
    void OnShutdown();
    
    // Service components
    std::unique_ptr<DriverInterface> driverInterface_;
    std::unique_ptr<BandwidthDiscovery> bandwidthDiscovery_;
    std::unique_ptr<WfpManager> wfpManager_;
    std::unique_ptr<PolicyManager> policyManager_;
    std::unique_ptr<GrpcServer> grpcServer_;
    std::unique_ptr<NamedPipeServer> namedPipeServer_;
    std::unique_ptr<TelemetryManager> telemetryManager_;
    std::unique_ptr<ConfigManager> configManager_;
    
    // Service state
    SERVICE_STATUS_HANDLE serviceStatusHandle_;
    SERVICE_STATUS serviceStatus_;
    std::atomic<bool> isRunning_;
    std::atomic<bool> isPaused_;
    std::atomic<bool> stopRequested_;
    
    // Configuration
    ServiceConfig config_;
    
    // Threading
    std::unique_ptr<std::thread> workerThread_;
    std::mutex stateMutex_;
    
    // Event for shutdown coordination
    HANDLE shutdownEvent_;
    
    // Performance monitoring
    std::chrono::steady_clock::time_point startTime_;
    std::atomic<uint64_t> totalPacketsProcessed_;
    std::atomic<uint64_t> totalBytesProcessed_;
    
    // Error tracking
    std::atomic<uint32_t> consecutiveErrors_;
    std::chrono::steady_clock::time_point lastErrorTime_;
    
    // Constants
    static constexpr DWORD WORKER_THREAD_SLEEP_MS = 100;
    static constexpr DWORD MAX_CONSECUTIVE_ERRORS = 10;
    static constexpr DWORD ERROR_RESET_INTERVAL_MS = 60000; // 1 minute
};
