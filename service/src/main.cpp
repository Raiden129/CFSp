//
// NetQoS Service - Main entry point
// LocalSystem service for driver management and API
//

#include "common.h"
#include "service.h"

//
// Global service instance
//
std::unique_ptr<NetQoSService> g_serviceInstance;

//
// Service control handler
//
VOID WINAPI ServiceCtrlHandler(DWORD dwCtrl)
{
    if (g_serviceInstance) {
        g_serviceInstance->HandleControlRequest(dwCtrl);
    }
}

//
// Service main function
//
VOID WINAPI ServiceMain(DWORD dwArgc, LPTSTR* lpszArgv)
{
    try {
        g_serviceInstance = std::make_unique<NetQoSService>();
        g_serviceInstance->Run(ServiceCtrlHandler);
    }
    catch (const ServiceException& ex) {
        LOG_ERROR_A("Service exception: " + std::string(ex.what()));
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Unhandled exception: " + std::string(ex.what()));
    }
}

//
// Install service
//
bool InstallService()
{
    try {
        ServiceHandle scm(OpenSCManager(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE));
        if (!scm.IsValid()) {
            throw ServiceException("Failed to open Service Control Manager");
        }
        
        wchar_t servicePath[MAX_PATH];
        if (!GetModuleFileName(nullptr, servicePath, MAX_PATH)) {
            throw ServiceException("Failed to get module file name");
        }
        
        ServiceHandle service(CreateService(
            scm.Get(),
            SERVICE_NAME,
            SERVICE_DISPLAY_NAME,
            SERVICE_ALL_ACCESS,
            SERVICE_WIN32_OWN_PROCESS,
            SERVICE_AUTO_START,
            SERVICE_ERROR_NORMAL,
            servicePath,
            nullptr,
            nullptr,
            nullptr,
            L"LocalSystem",  // Run as LocalSystem
            nullptr));
        
        if (!service.IsValid()) {
            DWORD error = GetLastError();
            if (error == ERROR_SERVICE_EXISTS) {
                std::wcout << L"Service already exists\n";
                return true;
            }
            throw ServiceException("Failed to create service");
        }
        
        // Set service description
        SERVICE_DESCRIPTION desc;
        desc.lpDescription = const_cast<LPWSTR>(SERVICE_DESCRIPTION);
        ChangeServiceConfig2(service.Get(), SERVICE_CONFIG_DESCRIPTION, &desc);
        
        std::wcout << L"Service installed successfully\n";
        return true;
    }
    catch (const ServiceException& ex) {
        std::wcerr << L"Failed to install service: " << StringToWString(ex.what()) << L"\n";
        return false;
    }
}

//
// Uninstall service
//
bool UninstallService()
{
    try {
        ServiceHandle scm(OpenSCManager(nullptr, nullptr, SC_MANAGER_CONNECT));
        if (!scm.IsValid()) {
            throw ServiceException("Failed to open Service Control Manager");
        }
        
        ServiceHandle service(OpenService(scm.Get(), SERVICE_NAME, SERVICE_STOP | DELETE));
        if (!service.IsValid()) {
            DWORD error = GetLastError();
            if (error == ERROR_SERVICE_DOES_NOT_EXIST) {
                std::wcout << L"Service does not exist\n";
                return true;
            }
            throw ServiceException("Failed to open service");
        }
        
        // Stop service if running
        SERVICE_STATUS status;
        if (ControlService(service.Get(), SERVICE_CONTROL_STOP, &status)) {
            std::wcout << L"Stopping service...\n";
            
            // Wait for service to stop
            while (QueryServiceStatus(service.Get(), &status) && status.dwCurrentState != SERVICE_STOPPED) {
                Sleep(100);
            }
        }
        
        if (!DeleteService(service.Get())) {
            throw ServiceException("Failed to delete service");
        }
        
        std::wcout << L"Service uninstalled successfully\n";
        return true;
    }
    catch (const ServiceException& ex) {
        std::wcerr << L"Failed to uninstall service: " << StringToWString(ex.what()) << L"\n";
        return false;
    }
}

//
// Start service
//
bool StartNetQoSService()
{
    try {
        ServiceHandle scm(OpenSCManager(nullptr, nullptr, SC_MANAGER_CONNECT));
        if (!scm.IsValid()) {
            throw ServiceException("Failed to open Service Control Manager");
        }
        
        ServiceHandle service(OpenService(scm.Get(), SERVICE_NAME, SERVICE_START));
        if (!service.IsValid()) {
            throw ServiceException("Failed to open service");
        }
        
        if (!StartService(service.Get(), 0, nullptr)) {
            DWORD error = GetLastError();
            if (error == ERROR_SERVICE_ALREADY_RUNNING) {
                std::wcout << L"Service is already running\n";
                return true;
            }
            throw ServiceException("Failed to start service");
        }
        
        std::wcout << L"Service started successfully\n";
        return true;
    }
    catch (const ServiceException& ex) {
        std::wcerr << L"Failed to start service: " << StringToWString(ex.what()) << L"\n";
        return false;
    }
}

//
// Stop service
//
bool StopNetQoSService()
{
    try {
        ServiceHandle scm(OpenSCManager(nullptr, nullptr, SC_MANAGER_CONNECT));
        if (!scm.IsValid()) {
            throw ServiceException("Failed to open Service Control Manager");
        }
        
        ServiceHandle service(OpenService(scm.Get(), SERVICE_NAME, SERVICE_STOP));
        if (!service.IsValid()) {
            throw ServiceException("Failed to open service");
        }
        
        SERVICE_STATUS status;
        if (!ControlService(service.Get(), SERVICE_CONTROL_STOP, &status)) {
            DWORD error = GetLastError();
            if (error == ERROR_SERVICE_NOT_ACTIVE) {
                std::wcout << L"Service is not running\n";
                return true;
            }
            throw ServiceException("Failed to stop service");
        }
        
        std::wcout << L"Service stopped successfully\n";
        return true;
    }
    catch (const ServiceException& ex) {
        std::wcerr << L"Failed to stop service: " << StringToWString(ex.what()) << L"\n";
        return false;
    }
}

//
// Run as console application (for debugging)
//
void RunAsConsole()
{
    std::wcout << L"Running NetQoS Service in console mode...\n";
    std::wcout << L"Press Ctrl+C to stop\n\n";
    
    try {
        g_serviceInstance = std::make_unique<NetQoSService>();
        g_serviceInstance->RunAsConsole();
    }
    catch (const ServiceException& ex) {
        std::wcerr << L"Service error: " << StringToWString(ex.what()) << L"\n";
    }
    catch (const std::exception& ex) {
        std::wcerr << L"Unhandled exception: " << StringToWString(ex.what()) << L"\n";
    }
}

//
// Show usage information
//
void ShowUsage()
{
    std::wcout << L"NetQoS Service - Advanced Network Traffic Shaping\n";
    std::wcout << L"Usage: NetQoSService.exe [command]\n\n";
    std::wcout << L"Commands:\n";
    std::wcout << L"  install    Install the service\n";
    std::wcout << L"  uninstall  Uninstall the service\n";
    std::wcout << L"  start      Start the service\n";
    std::wcout << L"  stop       Stop the service\n";
    std::wcout << L"  console    Run in console mode (for debugging)\n";
    std::wcout << L"  help       Show this help message\n\n";
    std::wcout << L"If no command is specified, the service will be started normally.\n";
}

//
// Main entry point
//
int wmain(int argc, wchar_t* argv[])
{
    // Initialize Winsock
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::wcerr << L"Failed to initialize Winsock\n";
        return 1;
    }
    
    // Process command line arguments
    if (argc > 1) {
        std::wstring command = argv[1];
        
        if (command == L"install") {
            bool success = InstallService();
            WSACleanup();
            return success ? 0 : 1;
        }
        else if (command == L"uninstall") {
            bool success = UninstallService();
            WSACleanup();
            return success ? 0 : 1;
        }
        else if (command == L"start") {
            bool success = StartNetQoSService();
            WSACleanup();
            return success ? 0 : 1;
        }
        else if (command == L"stop") {
            bool success = StopNetQoSService();
            WSACleanup();
            return success ? 0 : 1;
        }
        else if (command == L"console") {
            RunAsConsole();
            WSACleanup();
            return 0;
        }
        else if (command == L"help" || command == L"-h" || command == L"--help") {
            ShowUsage();
            WSACleanup();
            return 0;
        }
        else {
            std::wcerr << L"Unknown command: " << command << L"\n\n";
            ShowUsage();
            WSACleanup();
            return 1;
        }
    }
    
    // Start service normally
    SERVICE_TABLE_ENTRY serviceTable[] = {
        { const_cast<LPWSTR>(SERVICE_NAME), ServiceMain },
        { nullptr, nullptr }
    };
    
    if (!StartServiceCtrlDispatcher(serviceTable)) {
        DWORD error = GetLastError();
        if (error == ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {
            // Not running as service, run in console mode
            std::wcout << L"Not running as service, switching to console mode...\n";
            RunAsConsole();
        } else {
            std::wcerr << L"Failed to start service control dispatcher. Error: " << error << L"\n";
            WSACleanup();
            return 1;
        }
    }
    
    WSACleanup();
    return 0;
}
