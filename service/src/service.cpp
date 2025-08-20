//
// NetQoS Service - Main service implementation
// LocalSystem service for driver management and API
//

#include "service.h"

//
// Constructor
//
NetQoSService::NetQoSService()
    : serviceStatusHandle_(nullptr)
    , isRunning_(false)
    , isPaused_(false)
    , stopRequested_(false)
    , shutdownEvent_(nullptr)
    , totalPacketsProcessed_(0)
    , totalBytesProcessed_(0)
    , consecutiveErrors_(0)
{
    // Initialize service status
    ZeroMemory(&serviceStatus_, sizeof(serviceStatus_));
    serviceStatus_.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    serviceStatus_.dwCurrentState = SERVICE_START_PENDING;
    serviceStatus_.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PAUSE_CONTINUE | SERVICE_ACCEPT_SHUTDOWN;
    
    // Create shutdown event
    shutdownEvent_ = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    if (!shutdownEvent_) {
        throw ServiceException("Failed to create shutdown event");
    }
    
    // Record start time
    startTime_ = std::chrono::steady_clock::now();
    
    LOG_INFO(L"NetQoS Service created");
}

//
// Destructor
//
NetQoSService::~NetQoSService()
{
    Cleanup();
    
    if (shutdownEvent_) {
        CloseHandle(shutdownEvent_);
    }
    
    LOG_INFO(L"NetQoS Service destroyed");
}

//
// Run as Windows service
//
void NetQoSService::Run(LPHANDLER_FUNCTION controlHandler)
{
    // Register control handler
    serviceStatusHandle_ = RegisterServiceCtrlHandler(SERVICE_NAME, controlHandler);
    if (!serviceStatusHandle_) {
        throw ServiceException("Failed to register service control handler");
    }
    
    // Report initial status
    ReportServiceStatus(SERVICE_START_PENDING, NO_ERROR, 3000);
    
    try {
        // Initialize service
        if (!Initialize()) {
            ReportServiceStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR);
            return;
        }
        
        // Start service
        if (!OnStart()) {
            ReportServiceStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR);
            return;
        }
        
        isRunning_ = true;
        ReportServiceStatus(SERVICE_RUNNING);
        
        // Start worker thread
        workerThread_ = std::make_unique<std::thread>(&NetQoSService::ServiceWorkerThread, this);
        
        // Wait for shutdown
        WaitForSingleObject(shutdownEvent_, INFINITE);
        
        // Stop service
        OnStop();
        
        // Wait for worker thread to finish
        if (workerThread_ && workerThread_->joinable()) {
            workerThread_->join();
        }
        
        ReportServiceStatus(SERVICE_STOPPED);
    }
    catch (const ServiceException& ex) {
        LOG_ERROR_A("Service exception: " + std::string(ex.what()));
        ReportServiceStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR);
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Unhandled exception: " + std::string(ex.what()));
        ReportServiceStatus(SERVICE_STOPPED, ERROR_SERVICE_SPECIFIC_ERROR);
    }
}

//
// Run in console mode
//
void NetQoSService::RunAsConsole()
{
    try {
        // Initialize service
        if (!Initialize()) {
            throw ServiceException("Failed to initialize service");
        }
        
        // Start service
        if (!OnStart()) {
            throw ServiceException("Failed to start service");
        }
        
        isRunning_ = true;
        LOG_INFO(L"Service started in console mode");
        
        // Start worker thread
        workerThread_ = std::make_unique<std::thread>(&NetQoSService::ConsoleWorkerThread, this);
        
        // Wait for Ctrl+C or shutdown
        while (!stopRequested_) {
            Sleep(1000);
        }
        
        // Stop service
        OnStop();
        
        // Wait for worker thread to finish
        if (workerThread_ && workerThread_->joinable()) {
            workerThread_->join();
        }
        
        LOG_INFO(L"Service stopped");
    }
    catch (const ServiceException& ex) {
        LOG_ERROR_A("Service exception: " + std::string(ex.what()));
        throw;
    }
}

//
// Stop the service
//
void NetQoSService::Stop()
{
    stopRequested_ = true;
    SetEvent(shutdownEvent_);
}

//
// Handle service control requests
//
void NetQoSService::HandleControlRequest(DWORD controlCode)
{
    switch (controlCode) {
    case SERVICE_CONTROL_STOP:
        ReportServiceStatus(SERVICE_STOP_PENDING);
        OnStop();
        break;
        
    case SERVICE_CONTROL_PAUSE:
        ReportServiceStatus(SERVICE_PAUSE_PENDING);
        OnPause();
        ReportServiceStatus(SERVICE_PAUSED);
        break;
        
    case SERVICE_CONTROL_CONTINUE:
        ReportServiceStatus(SERVICE_CONTINUE_PENDING);
        OnContinue();
        ReportServiceStatus(SERVICE_RUNNING);
        break;
        
    case SERVICE_CONTROL_SHUTDOWN:
        OnShutdown();
        break;
        
    case SERVICE_CONTROL_INTERROGATE:
        // Just report current status
        ReportServiceStatus(serviceStatus_.dwCurrentState);
        break;
        
    default:
        break;
    }
}

//
// Initialize service components
//
bool NetQoSService::Initialize()
{
    try {
        LOG_INFO(L"Initializing NetQoS Service...");
        
        // Load configuration
        if (!LoadConfiguration()) {
            LOG_WARNING(L"Failed to load configuration, using defaults");
        }
        
        // Initialize logger
        Logger::SetLogFile(config_.logFilePath);
        Logger::SetDebugEnabled(config_.enableDebugLogging);
        
        // Create components
        driverInterface_ = std::make_unique<DriverInterface>();
        bandwidthDiscovery_ = std::make_unique<BandwidthDiscovery>(config_);
        wfpManager_ = std::make_unique<WfpManager>();
        policyManager_ = std::make_unique<PolicyManager>();
        telemetryManager_ = std::make_unique<TelemetryManager>();
        configManager_ = std::make_unique<ConfigManager>(config_);
        
        // Initialize API servers
        if (config_.enableNamedPipeApi) {
            namedPipeServer_ = std::make_unique<NamedPipeServer>(*driverInterface_, *policyManager_);
        }
        
        if (config_.enableGrpcApi) {
            grpcServer_ = std::make_unique<GrpcServer>(*driverInterface_, *policyManager_, config_.grpcPort);
        }
        
        LOG_INFO(L"Service components initialized successfully");
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Failed to initialize service: " + std::string(ex.what()));
        return false;
    }
}

//
// Cleanup service components
//
void NetQoSService::Cleanup()
{
    LOG_INFO(L"Cleaning up NetQoS Service...");
    
    // Stop components in reverse order
    grpcServer_.reset();
    namedPipeServer_.reset();
    configManager_.reset();
    telemetryManager_.reset();
    policyManager_.reset();
    wfpManager_.reset();
    bandwidthDiscovery_.reset();
    driverInterface_.reset();
    
    LOG_INFO(L"Service cleanup completed");
}

//
// Service start handler
//
bool NetQoSService::OnStart()
{
    try {
        LOG_INFO(L"Starting NetQoS Service...");
        
        // Connect to driver
        if (!driverInterface_->Connect()) {
            LOG_ERROR(L"Failed to connect to NetQoS driver");
            return false;
        }
        
        // Initialize WFP session
        if (!wfpManager_->Initialize()) {
            LOG_ERROR(L"Failed to initialize WFP session");
            return false;
        }
        
        // Discover bandwidth if enabled
        if (config_.enableBandwidthDiscovery) {
            LOG_INFO(L"Starting bandwidth discovery...");
            auto discoveryResult = bandwidthDiscovery_->DiscoverBandwidth();
            
            if (discoveryResult.success) {
                config_.defaultIngressBandwidth = discoveryResult.downloadBandwidth;
                config_.defaultEgressBandwidth = discoveryResult.uploadBandwidth;
                
                LOG_INFO(FormatStringW(L"Discovered bandwidth: %llu Mbps down, %llu Mbps up",
                    discoveryResult.downloadBandwidth / (1024 * 1024),
                    discoveryResult.uploadBandwidth / (1024 * 1024)));
            } else {
                LOG_WARNING(L"Bandwidth discovery failed, using configured defaults");
            }
        }
        
        // Configure driver with initial settings
        NETQOS_BANDWIDTH_CONFIG bandwidthConfig;
        bandwidthConfig.IngressBandwidth = config_.defaultIngressBandwidth;
        bandwidthConfig.EgressBandwidth = config_.defaultEgressBandwidth;
        
        if (!driverInterface_->SetBandwidth(bandwidthConfig)) {
            LOG_ERROR(L"Failed to set initial bandwidth configuration");
            return false;
        }
        
        // Start API servers
        if (namedPipeServer_ && !namedPipeServer_->Start()) {
            LOG_ERROR(L"Failed to start Named Pipe server");
            return false;
        }
        
        if (grpcServer_ && !grpcServer_->Start()) {
            LOG_ERROR(L"Failed to start gRPC server");
            return false;
        }
        
        // Start telemetry
        if (!telemetryManager_->Start()) {
            LOG_WARNING(L"Failed to start telemetry manager");
        }
        
        LOG_INFO(L"NetQoS Service started successfully");
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Failed to start service: " + std::string(ex.what()));
        return false;
    }
}

//
// Service stop handler
//
void NetQoSService::OnStop()
{
    LOG_INFO(L"Stopping NetQoS Service...");
    
    isRunning_ = false;
    stopRequested_ = true;
    
    // Stop components
    if (telemetryManager_) {
        telemetryManager_->Stop();
    }
    
    if (grpcServer_) {
        grpcServer_->Stop();
    }
    
    if (namedPipeServer_) {
        namedPipeServer_->Stop();
    }
    
    if (wfpManager_) {
        wfpManager_->Cleanup();
    }
    
    if (driverInterface_) {
        driverInterface_->Disconnect();
    }
    
    // Save configuration
    SaveConfiguration();
    
    SetEvent(shutdownEvent_);
    
    LOG_INFO(L"NetQoS Service stopped");
}

//
// Service pause handler
//
void NetQoSService::OnPause()
{
    LOG_INFO(L"Pausing NetQoS Service...");
    
    isPaused_ = true;
    
    // Pause components
    if (telemetryManager_) {
        telemetryManager_->Pause();
    }
    
    LOG_INFO(L"NetQoS Service paused");
}

//
// Service continue handler
//
void NetQoSService::OnContinue()
{
    LOG_INFO(L"Resuming NetQoS Service...");
    
    isPaused_ = false;
    
    // Resume components
    if (telemetryManager_) {
        telemetryManager_->Resume();
    }
    
    LOG_INFO(L"NetQoS Service resumed");
}

//
// Service shutdown handler
//
void NetQoSService::OnShutdown()
{
    LOG_INFO(L"NetQoS Service shutdown requested");
    OnStop();
}

//
// Worker thread for service mode
//
void NetQoSService::ServiceWorkerThread()
{
    LOG_INFO(L"Service worker thread started");
    
    while (isRunning_ && !stopRequested_) {
        try {
            if (!isPaused_) {
                // Perform periodic tasks
                
                // Update telemetry
                if (telemetryManager_) {
                    telemetryManager_->Update();
                }
                
                // Check driver health
                if (driverInterface_ && !driverInterface_->IsConnected()) {
                    LOG_WARNING(L"Driver connection lost, attempting to reconnect...");
                    if (driverInterface_->Connect()) {
                        LOG_INFO(L"Driver reconnected successfully");
                        consecutiveErrors_ = 0;
                    } else {
                        consecutiveErrors_++;
                        if (consecutiveErrors_ >= MAX_CONSECUTIVE_ERRORS) {
                            LOG_ERROR(L"Too many consecutive driver connection failures, stopping service");
                            Stop();
                            break;
                        }
                    }
                }
                
                // Periodic configuration save
                static auto lastConfigSave = std::chrono::steady_clock::now();
                auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastConfigSave).count() >= CONFIG_SAVE_INTERVAL_MS) {
                    SaveConfiguration();
                    lastConfigSave = now;
                }
            }
            
            Sleep(WORKER_THREAD_SLEEP_MS);
        }
        catch (const std::exception& ex) {
            LOG_ERROR_A("Worker thread exception: " + std::string(ex.what()));
            consecutiveErrors_++;
            
            if (consecutiveErrors_ >= MAX_CONSECUTIVE_ERRORS) {
                LOG_ERROR(L"Too many consecutive worker thread errors, stopping service");
                Stop();
                break;
            }
            
            Sleep(1000); // Longer sleep on error
        }
    }
    
    LOG_INFO(L"Service worker thread stopped");
}

//
// Worker thread for console mode
//
void NetQoSService::ConsoleWorkerThread()
{
    LOG_INFO(L"Console worker thread started");
    
    while (isRunning_ && !stopRequested_) {
        try {
            // Same logic as service mode but with console output
            ServiceWorkerThread();
            break;
        }
        catch (const std::exception& ex) {
            std::wcerr << L"Worker thread error: " << StringToWString(ex.what()) << L"\n";
            Sleep(1000);
        }
    }
    
    LOG_INFO(L"Console worker thread stopped");
}

//
// Set service status (internal)
//
void NetQoSService::SetServiceStatus(DWORD currentState, DWORD exitCode, DWORD waitHint)
{
    static DWORD checkPoint = 1;
    
    serviceStatus_.dwCurrentState = currentState;
    serviceStatus_.dwWin32ExitCode = exitCode;
    serviceStatus_.dwWaitHint = waitHint;
    
    if (currentState == SERVICE_START_PENDING) {
        serviceStatus_.dwControlsAccepted = 0;
    } else {
        serviceStatus_.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PAUSE_CONTINUE | SERVICE_ACCEPT_SHUTDOWN;
    }
    
    if (currentState == SERVICE_RUNNING || currentState == SERVICE_STOPPED) {
        serviceStatus_.dwCheckPoint = 0;
    } else {
        serviceStatus_.dwCheckPoint = checkPoint++;
    }
}

//
// Report service status to SCM
//
void NetQoSService::ReportServiceStatus(DWORD currentState, DWORD exitCode, DWORD waitHint)
{
    SetServiceStatus(currentState, exitCode, waitHint);
    
    if (serviceStatusHandle_) {
        ::SetServiceStatus(serviceStatusHandle_, &serviceStatus_);
    }
}

//
// Load configuration from file
//
bool NetQoSService::LoadConfiguration()
{
    try {
        if (configManager_) {
            return configManager_->LoadConfig(config_);
        }
        return false;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Failed to load configuration: " + std::string(ex.what()));
        return false;
    }
}

//
// Save configuration to file
//
bool NetQoSService::SaveConfiguration()
{
    try {
        if (configManager_) {
            return configManager_->SaveConfig(config_);
        }
        return false;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Failed to save configuration: " + std::string(ex.what()));
        return false;
    }
}
