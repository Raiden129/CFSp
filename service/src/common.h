//
// NetQoS Service - Common definitions and includes
// LocalSystem service for driver management and API
//

#pragma once

#include <windows.h>
#include <winsvc.h>
#include <iostream>
#include <memory>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <chrono>
#include <atomic>
#include <unordered_map>
#include <fstream>
#include <sstream>
#include <iomanip>

// Network includes
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <wininet.h>
#include <winhttp.h>

// WFP includes
#include <fwpmu.h>
#include <fwpmtypes.h>

//
// Service configuration
//
#define SERVICE_NAME                L"NetQoSService"
#define SERVICE_DISPLAY_NAME        L"NetQoS Traffic Shaping Service"
#define SERVICE_DESCRIPTION         L"Advanced network traffic shaping with FQ-CoDel and bandwidth management"

//
// Driver communication
//
#define DRIVER_DEVICE_NAME          L"\\\\.\\NetQoSDriver"
#define NAMED_PIPE_NAME             L"\\\\.\\pipe\\NetQoSService"
#define GRPC_SERVER_PORT            50051

//
// Configuration file paths
//
#define CONFIG_FILE_PATH            L"C:\\ProgramData\\NetQoS\\config.json"
#define LOG_FILE_PATH               L"C:\\ProgramData\\NetQoS\\service.log"

//
// Performance and limits
//
#define MAX_BANDWIDTH_DISCOVERY_TIME_MS  5000    // 5 seconds max for bandwidth discovery
#define TELEMETRY_UPDATE_INTERVAL_MS     1000    // 1 second telemetry updates
#define CONFIG_SAVE_INTERVAL_MS          30000   // 30 seconds config save interval
#define MAX_FLOWS_IN_RESPONSE           1000     // Limit flow list responses

//
// IOCTL codes (must match driver)
//
#define IOCTL_NETQOS_SET_BANDWIDTH \
    CTL_CODE(FILE_DEVICE_NETWORK, 0x8001, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_NETQOS_GET_STATS \
    CTL_CODE(FILE_DEVICE_NETWORK, 0x8002, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_NETQOS_SET_PRESET \
    CTL_CODE(FILE_DEVICE_NETWORK, 0x8003, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_NETQOS_LIST_FLOWS \
    CTL_CODE(FILE_DEVICE_NETWORK, 0x8004, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_NETQOS_SET_DSCP_POLICY \
    CTL_CODE(FILE_DEVICE_NETWORK, 0x8005, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_NETQOS_ENABLE_CAKE_FEATURES \
    CTL_CODE(FILE_DEVICE_NETWORK, 0x8006, METHOD_BUFFERED, FILE_ANY_ACCESS)

//
// Data structures (must match driver)
//
typedef struct _NETQOS_FLOW_KEY {
    union {
        struct {
            UINT32 SrcIPv4;
            UINT32 DstIPv4;
            UINT32 Reserved1;
            UINT32 Reserved2;
        } IPv4;
        struct {
            UINT8 SrcIPv6[16];
            UINT8 DstIPv6[16];
        } IPv6;
    } Address;
    UINT16 SrcPort;
    UINT16 DstPort;
    UINT8 Protocol;
    UINT8 IpVersion;
    UINT16 Reserved;
} NETQOS_FLOW_KEY;

typedef struct _NETQOS_FLOW_STATS {
    UINT64 PacketsEnqueued;
    UINT64 PacketsDequeued;
    UINT64 PacketsDropped;
    UINT64 BytesEnqueued;
    UINT64 BytesDequeued;
    UINT64 BytesDropped;
    UINT32 CurrentQueueDepth;
    UINT32 MaxQueueDepth;
    LARGE_INTEGER LastActivity;
    LARGE_INTEGER SojournTime;
} NETQOS_FLOW_STATS;

typedef struct _NETQOS_GLOBAL_STATS {
    UINT64 TotalPacketsProcessed;
    UINT64 TotalPacketsDropped;
    UINT64 TotalBytesProcessed;
    UINT64 TotalBytesDropped;
    UINT32 ActiveFlows;
    UINT32 TotalFlows;
    LARGE_INTEGER UptimeStart;
} NETQOS_GLOBAL_STATS;

typedef struct _NETQOS_BANDWIDTH_CONFIG {
    UINT64 IngressBandwidth;
    UINT64 EgressBandwidth;
} NETQOS_BANDWIDTH_CONFIG;

typedef struct _NETQOS_PRESET_CONFIG {
    UINT32 PresetId;
    UINT64 IngressBandwidth;
    UINT64 EgressBandwidth;
    UINT32 Priority;
    BOOLEAN LowLatency;
} NETQOS_PRESET_CONFIG;

typedef struct _NETQOS_FLOW_INFO {
    NETQOS_FLOW_KEY Key;
    NETQOS_FLOW_STATS Stats;
    UINT8 Priority;
    UINT32 QueueDepth;
} NETQOS_FLOW_INFO;

//
// Service configuration structure
//
struct ServiceConfig {
    // Bandwidth settings
    uint64_t defaultIngressBandwidth = 100 * 1024 * 1024;  // 100 Mbps
    uint64_t defaultEgressBandwidth = 100 * 1024 * 1024;   // 100 Mbps
    
    // Discovery settings
    bool enableBandwidthDiscovery = true;
    std::string discoveryServer = "speed.cloudflare.com";
    
    // API settings
    bool enableGrpcApi = true;
    bool enableNamedPipeApi = true;
    uint16_t grpcPort = GRPC_SERVER_PORT;
    
    // Feature flags
    bool enableEcn = true;
    bool enableCakeFeatures = false;
    bool enableTripleIsolate = false;
    bool enableAckFilter = false;
    
    // Logging
    bool enableDebugLogging = false;
    std::wstring logFilePath = LOG_FILE_PATH;
};

//
// Logging utilities
//
enum class LogLevel {
    Debug,
    Info,
    Warning,
    Error
};

class Logger {
public:
    static void Log(LogLevel level, const std::wstring& message);
    static void LogA(LogLevel level, const std::string& message);
    static void SetLogFile(const std::wstring& path);
    static void SetDebugEnabled(bool enabled);
    
private:
    static std::mutex logMutex_;
    static std::wstring logFilePath_;
    static bool debugEnabled_;
};

//
// Utility macros
//
#define LOG_INFO(msg) Logger::Log(LogLevel::Info, msg)
#define LOG_WARNING(msg) Logger::Log(LogLevel::Warning, msg)
#define LOG_ERROR(msg) Logger::Log(LogLevel::Error, msg)
#define LOG_DEBUG(msg) if (Logger::SetDebugEnabled) Logger::Log(LogLevel::Debug, msg)

#define LOG_INFO_A(msg) Logger::LogA(LogLevel::Info, msg)
#define LOG_WARNING_A(msg) Logger::LogA(LogLevel::Warning, msg)
#define LOG_ERROR_A(msg) Logger::LogA(LogLevel::Error, msg)
#define LOG_DEBUG_A(msg) if (Logger::SetDebugEnabled) Logger::LogA(LogLevel::Debug, msg)

//
// String conversion utilities
//
std::wstring StringToWString(const std::string& str);
std::string WStringToString(const std::wstring& wstr);
std::string FormatString(const char* format, ...);
std::wstring FormatStringW(const wchar_t* format, ...);

//
// RAII handle wrapper
//
template<typename T, T InvalidValue>
class HandleWrapper {
public:
    HandleWrapper() : handle_(InvalidValue) {}
    explicit HandleWrapper(T handle) : handle_(handle) {}
    
    ~HandleWrapper() {
        Close();
    }
    
    HandleWrapper(const HandleWrapper&) = delete;
    HandleWrapper& operator=(const HandleWrapper&) = delete;
    
    HandleWrapper(HandleWrapper&& other) noexcept : handle_(other.handle_) {
        other.handle_ = InvalidValue;
    }
    
    HandleWrapper& operator=(HandleWrapper&& other) noexcept {
        if (this != &other) {
            Close();
            handle_ = other.handle_;
            other.handle_ = InvalidValue;
        }
        return *this;
    }
    
    T Get() const { return handle_; }
    T* GetAddressOf() { Close(); return &handle_; }
    
    bool IsValid() const { return handle_ != InvalidValue; }
    
    void Close() {
        if (IsValid()) {
            CloseHandle(handle_);
            handle_ = InvalidValue;
        }
    }
    
    T Release() {
        T temp = handle_;
        handle_ = InvalidValue;
        return temp;
    }
    
private:
    T handle_;
};

using FileHandle = HandleWrapper<HANDLE, INVALID_HANDLE_VALUE>;
using ServiceHandle = HandleWrapper<SC_HANDLE, nullptr>;

//
// Error handling utilities
//
class ServiceException : public std::exception {
public:
    ServiceException(const std::string& message, DWORD errorCode = GetLastError())
        : message_(message), errorCode_(errorCode) {
        
        char* errorText = nullptr;
        FormatMessageA(
            FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr,
            errorCode_,
            MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
            (LPSTR)&errorText,
            0,
            nullptr);
        
        if (errorText) {
            fullMessage_ = message_ + " (Error " + std::to_string(errorCode_) + ": " + errorText + ")";
            LocalFree(errorText);
        } else {
            fullMessage_ = message_ + " (Error " + std::to_string(errorCode_) + ")";
        }
    }
    
    const char* what() const noexcept override {
        return fullMessage_.c_str();
    }
    
    DWORD GetErrorCode() const { return errorCode_; }
    
private:
    std::string message_;
    std::string fullMessage_;
    DWORD errorCode_;
};

//
// Network utility functions
//
std::vector<std::wstring> GetNetworkAdapters();
uint64_t GetAdapterSpeed(const std::wstring& adapterName);
bool IsAdapterConnected(const std::wstring& adapterName);

//
// Registry utilities
//
bool SetRegistryValue(HKEY hKey, const std::wstring& subKey, const std::wstring& valueName, DWORD value);
bool GetRegistryValue(HKEY hKey, const std::wstring& subKey, const std::wstring& valueName, DWORD& value);
bool SetRegistryString(HKEY hKey, const std::wstring& subKey, const std::wstring& valueName, const std::wstring& value);
bool GetRegistryString(HKEY hKey, const std::wstring& subKey, const std::wstring& valueName, std::wstring& value);

//
// Time utilities
//
uint64_t GetCurrentTimeMs();
std::string FormatTimestamp(uint64_t timeMs);
std::wstring FormatTimestampW(uint64_t timeMs);
