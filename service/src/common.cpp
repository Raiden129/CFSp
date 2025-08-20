//
// NetQoS Service - Common utilities implementation
//

#include "common.h"

// Logger static members
std::mutex Logger::logMutex_;
std::wstring Logger::logFilePath_ = LOG_FILE_PATH;
bool Logger::debugEnabled_ = false;

//
// Logger implementation
//
void Logger::Log(LogLevel level, const std::wstring& message) {
    std::lock_guard<std::mutex> lock(logMutex_);
    
    if (level == LogLevel::Debug && !debugEnabled_) {
        return;
    }
    
    auto now = std::chrono::system_clock::now();
    auto time_t = std::chrono::system_clock::to_time_t(now);
    
    std::wstringstream ss;
    ss << std::put_time(std::localtime(&time_t), L"%Y-%m-%d %H:%M:%S ");
    
    switch (level) {
    case LogLevel::Debug:   ss << L"[DEBUG] "; break;
    case LogLevel::Info:    ss << L"[INFO]  "; break;
    case LogLevel::Warning: ss << L"[WARN]  "; break;
    case LogLevel::Error:   ss << L"[ERROR] "; break;
    }
    
    ss << message << L"\n";
    
    // Output to console
    std::wcout << ss.str();
    
    // Output to file
    try {
        std::wofstream file(logFilePath_, std::ios::app);
        if (file.is_open()) {
            file << ss.str();
        }
    } catch (...) {
        // Ignore file logging errors
    }
}

void Logger::LogA(LogLevel level, const std::string& message) {
    Log(level, StringToWString(message));
}

void Logger::SetLogFile(const std::wstring& path) {
    std::lock_guard<std::mutex> lock(logMutex_);
    logFilePath_ = path;
}

void Logger::SetDebugEnabled(bool enabled) {
    debugEnabled_ = enabled;
}

//
// String conversion utilities
//
std::wstring StringToWString(const std::string& str) {
    if (str.empty()) return std::wstring();
    
    int size = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);
    std::wstring wstr(size - 1, 0);
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, &wstr[0], size);
    return wstr;
}

std::string WStringToString(const std::wstring& wstr) {
    if (wstr.empty()) return std::string();
    
    int size = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string str(size - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, &str[0], size, nullptr, nullptr);
    return str;
}

std::string FormatString(const char* format, ...) {
    va_list args;
    va_start(args, format);
    
    int size = _vscprintf(format, args) + 1;
    std::string result(size, '\0');
    vsnprintf_s(&result[0], size, _TRUNCATE, format, args);
    
    va_end(args);
    return result;
}

std::wstring FormatStringW(const wchar_t* format, ...) {
    va_list args;
    va_start(args, format);
    
    int size = _vscwprintf(format, args) + 1;
    std::wstring result(size, L'\0');
    vswprintf_s(&result[0], size, format, args);
    
    va_end(args);
    return result;
}

//
// Network utility functions
//
std::vector<std::wstring> GetNetworkAdapters() {
    std::vector<std::wstring> adapters;
    
    ULONG bufferSize = 0;
    GetAdaptersInfo(nullptr, &bufferSize);
    
    if (bufferSize > 0) {
        std::vector<uint8_t> buffer(bufferSize);
        PIP_ADAPTER_INFO adapterInfo = reinterpret_cast<PIP_ADAPTER_INFO>(buffer.data());
        
        if (GetAdaptersInfo(adapterInfo, &bufferSize) == NO_ERROR) {
            PIP_ADAPTER_INFO adapter = adapterInfo;
            while (adapter) {
                adapters.push_back(StringToWString(adapter->Description));
                adapter = adapter->Next;
            }
        }
    }
    
    return adapters;
}

uint64_t GetAdapterSpeed(const std::wstring& adapterName) {
    // This would implement adapter speed lookup
    // For now, return a default value
    return 1000000000; // 1 Gbps
}

bool IsAdapterConnected(const std::wstring& adapterName) {
    // This would implement adapter connectivity check
    // For now, return true
    return true;
}

//
// Registry utilities
//
bool SetRegistryValue(HKEY hKey, const std::wstring& subKey, const std::wstring& valueName, DWORD value) {
    HKEY key;
    LONG result = RegOpenKeyEx(hKey, subKey.c_str(), 0, KEY_SET_VALUE, &key);
    if (result != ERROR_SUCCESS) {
        return false;
    }
    
    result = RegSetValueEx(key, valueName.c_str(), 0, REG_DWORD, 
                          reinterpret_cast<const BYTE*>(&value), sizeof(value));
    
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

bool GetRegistryValue(HKEY hKey, const std::wstring& subKey, const std::wstring& valueName, DWORD& value) {
    HKEY key;
    LONG result = RegOpenKeyEx(hKey, subKey.c_str(), 0, KEY_QUERY_VALUE, &key);
    if (result != ERROR_SUCCESS) {
        return false;
    }
    
    DWORD type;
    DWORD size = sizeof(value);
    result = RegQueryValueEx(key, valueName.c_str(), nullptr, &type, 
                            reinterpret_cast<BYTE*>(&value), &size);
    
    RegCloseKey(key);
    return result == ERROR_SUCCESS && type == REG_DWORD;
}

bool SetRegistryString(HKEY hKey, const std::wstring& subKey, const std::wstring& valueName, const std::wstring& value) {
    HKEY key;
    LONG result = RegOpenKeyEx(hKey, subKey.c_str(), 0, KEY_SET_VALUE, &key);
    if (result != ERROR_SUCCESS) {
        return false;
    }
    
    result = RegSetValueEx(key, valueName.c_str(), 0, REG_SZ, 
                          reinterpret_cast<const BYTE*>(value.c_str()), 
                          static_cast<DWORD>((value.length() + 1) * sizeof(wchar_t)));
    
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

bool GetRegistryString(HKEY hKey, const std::wstring& subKey, const std::wstring& valueName, std::wstring& value) {
    HKEY key;
    LONG result = RegOpenKeyEx(hKey, subKey.c_str(), 0, KEY_QUERY_VALUE, &key);
    if (result != ERROR_SUCCESS) {
        return false;
    }
    
    DWORD type;
    DWORD size = 0;
    result = RegQueryValueEx(key, valueName.c_str(), nullptr, &type, nullptr, &size);
    
    if (result == ERROR_SUCCESS && type == REG_SZ && size > 0) {
        std::vector<wchar_t> buffer(size / sizeof(wchar_t));
        result = RegQueryValueEx(key, valueName.c_str(), nullptr, &type, 
                                reinterpret_cast<BYTE*>(buffer.data()), &size);
        
        if (result == ERROR_SUCCESS) {
            value = buffer.data();
        }
    }
    
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

//
// Time utilities
//
uint64_t GetCurrentTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string FormatTimestamp(uint64_t timeMs) {
    auto time_point = std::chrono::system_clock::from_time_t(timeMs / 1000);
    auto time_t = std::chrono::system_clock::to_time_t(time_point);
    
    std::stringstream ss;
    ss << std::put_time(std::localtime(&time_t), "%Y-%m-%d %H:%M:%S");
    return ss.str();
}

std::wstring FormatTimestampW(uint64_t timeMs) {
    return StringToWString(FormatTimestamp(timeMs));
}
