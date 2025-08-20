//
// NetQoS Service - Bandwidth Discovery Implementation
// Automatic bandwidth detection using various methods
//

#include "bandwidth_discovery.h"

//
// Constructor
//
BandwidthDiscovery::BandwidthDiscovery(const ServiceConfig& config)
    : config_(config)
{
    LOG_INFO(L"Bandwidth discovery initialized");
}

//
// Destructor
//
BandwidthDiscovery::~BandwidthDiscovery()
{
    LOG_INFO(L"Bandwidth discovery destroyed");
}

//
// Main bandwidth discovery method
//
BandwidthResult BandwidthDiscovery::DiscoverBandwidth()
{
    LOG_INFO(L"Starting bandwidth discovery...");
    
    // Try adapter speed first (fastest method)
    auto result = TestWithAdapterSpeed();
    if (result.success) {
        LOG_INFO(FormatStringW(L"Bandwidth discovered via adapter: %llu Mbps",
            result.downloadBandwidth / (1024 * 1024)));
        return result;
    }
    
    // Try Cloudflare speed test
    result = TestWithCloudflare();
    if (result.success) {
        LOG_INFO(FormatStringW(L"Bandwidth discovered via Cloudflare: %llu Mbps down, %llu Mbps up",
            result.downloadBandwidth / (1024 * 1024),
            result.uploadBandwidth / (1024 * 1024)));
        return result;
    }
    
    // Fallback to default values
    LOG_WARNING(L"Bandwidth discovery failed, using defaults");
    result.success = false;
    result.downloadBandwidth = config_.defaultIngressBandwidth;
    result.uploadBandwidth = config_.defaultEgressBandwidth;
    result.method = "default";
    
    return result;
}

//
// Test with Cloudflare speed test
//
BandwidthResult BandwidthDiscovery::TestWithCloudflare()
{
    BandwidthResult result;
    result.method = "cloudflare";
    
    try {
        LOG_INFO(L"Testing bandwidth with Cloudflare speed test...");
        
        // Use Cloudflare's speed test infrastructure
        std::vector<std::string> testUrls = {
            "https://speed.cloudflare.com/__down?bytes=25000000",  // 25MB download
            "https://speed.cloudflare.com/__down?bytes=10000000",  // 10MB download
            "https://speed.cloudflare.com/__down?bytes=5000000"    // 5MB download
        };
        
        uint64_t bestDownloadBandwidth = 0;
        uint32_t bestLatency = UINT32_MAX;
        bool anySuccess = false;
        
        // Try multiple test sizes to get best measurement
        for (const auto& url : testUrls) {
            auto testResult = HttpSpeedTest(url);
            if (testResult.success) {
                anySuccess = true;
                
                if (testResult.downloadBandwidth > bestDownloadBandwidth) {
                    bestDownloadBandwidth = testResult.downloadBandwidth;
                }
                
                if (testResult.latency < bestLatency) {
                    bestLatency = testResult.latency;
                }
                
                LOG_DEBUG_A(FormatString("Cloudflare test result: %llu Mbps, %u ms latency",
                    testResult.downloadBandwidth / (1024 * 1024), testResult.latency));
            } else {
                LOG_WARNING_A("Cloudflare test failed for URL: " + url);
            }
        }
        
        if (anySuccess) {
            result.success = true;
            result.downloadBandwidth = bestDownloadBandwidth;
            result.uploadBandwidth = bestDownloadBandwidth / 10; // Conservative upload estimate
            result.latency = bestLatency;
            
            LOG_INFO_A(FormatString("Cloudflare speed test completed: %llu Mbps down, %llu Mbps up, %u ms latency",
                result.downloadBandwidth / (1024 * 1024),
                result.uploadBandwidth / (1024 * 1024),
                result.latency));
        } else {
            LOG_ERROR(L"All Cloudflare speed tests failed");
            result.success = false;
        }
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Cloudflare speed test exception: " + std::string(ex.what()));
        result.success = false;
    }
    
    return result;
}

//
// Test with iPerf
//
BandwidthResult BandwidthDiscovery::TestWithIPerf()
{
    BandwidthResult result;
    result.method = "iperf";
    result.success = false;  // Not implemented
    
    LOG_WARNING(L"iPerf speed test not implemented");
    return result;
}

//
// Test with adapter speed inspection
//
BandwidthResult BandwidthDiscovery::TestWithAdapterSpeed()
{
    BandwidthResult result;
    result.method = "adapter";
    
    try {
        LOG_INFO(L"Checking network adapter speeds...");
        
        uint64_t maxSpeed = GetMaxAdapterSpeed();
        if (maxSpeed > 0) {
            result.success = true;
            result.downloadBandwidth = maxSpeed;
            result.uploadBandwidth = maxSpeed;  // Assume symmetric
            result.latency = 1;  // Local adapter, minimal latency
            
            LOG_INFO(FormatStringW(L"Found adapter with speed: %llu Mbps",
                maxSpeed / (1024 * 1024)));
        } else {
            LOG_WARNING(L"No suitable network adapters found");
            result.success = false;
        }
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Adapter speed test failed: " + std::string(ex.what()));
        result.success = false;
    }
    
    return result;
}

//
// Get maximum adapter speed
//
uint64_t BandwidthDiscovery::GetMaxAdapterSpeed()
{
    uint64_t maxSpeed = 0;
    
    // Get adapter list
    ULONG bufferSize = 0;
    DWORD result = GetAdaptersInfo(nullptr, &bufferSize);
    
    if (result != ERROR_BUFFER_OVERFLOW) {
        return 0;
    }
    
    std::vector<uint8_t> buffer(bufferSize);
    PIP_ADAPTER_INFO adapterInfo = reinterpret_cast<PIP_ADAPTER_INFO>(buffer.data());
    
    result = GetAdaptersInfo(adapterInfo, &bufferSize);
    if (result != NO_ERROR) {
        return 0;
    }
    
    // Iterate through adapters
    PIP_ADAPTER_INFO adapter = adapterInfo;
    while (adapter) {
        // Skip loopback and non-ethernet adapters
        if (adapter->Type == MIB_IF_TYPE_ETHERNET ||
            adapter->Type == IF_TYPE_IEEE80211) {
            
            // Get detailed adapter information
            MIB_IFROW ifRow;
            ZeroMemory(&ifRow, sizeof(ifRow));
            ifRow.dwIndex = adapter->Index;
            
            if (GetIfEntry(&ifRow) == NO_ERROR) {
                // Convert from bytes/sec to bits/sec
                uint64_t speed = static_cast<uint64_t>(ifRow.dwSpeed) * 8;
                
                if (speed > maxSpeed && speed < UINT64_MAX) {
                    maxSpeed = speed;
                    
                    LOG_DEBUG(FormatStringW(L"Found adapter '%S' with speed %llu Mbps",
                        adapter->Description, speed / (1024 * 1024)));
                }
            }
        }
        
        adapter = adapter->Next;
    }
    
    return maxSpeed;
}

//
// HTTP-based speed test using WinHTTP
//
BandwidthResult BandwidthDiscovery::HttpSpeedTest(const std::string& url)
{
    BandwidthResult result;
    result.method = "http";
    result.success = false;
    
    HINTERNET hSession = nullptr;
    HINTERNET hConnect = nullptr;
    HINTERNET hRequest = nullptr;
    
    try {
        LOG_INFO_A("Starting HTTP speed test with URL: " + url);
        
        // Parse URL
        std::wstring wurl = StringToWString(url);
        URL_COMPONENTS urlComponents = {0};
        urlComponents.dwStructSize = sizeof(urlComponents);
        
        wchar_t hostName[256] = {0};
        wchar_t urlPath[1024] = {0};
        
        urlComponents.lpszHostName = hostName;
        urlComponents.dwHostNameLength = _countof(hostName);
        urlComponents.lpszUrlPath = urlPath;
        urlComponents.dwUrlPathLength = _countof(urlPath);
        
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &urlComponents)) {
            LOG_ERROR_A("Failed to parse URL: " + url);
            return result;
        }
        
        // Initialize WinHTTP session
        hSession = WinHttpOpen(
            L"NetQoS Bandwidth Discovery/1.0",
            WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
        
        if (!hSession) {
            LOG_ERROR_A("Failed to create WinHTTP session");
            return result;
        }
        
        // Set timeouts for speed testing
        WinHttpSetTimeouts(hSession, 5000, 5000, 10000, 30000);
        
        // Connect to server
        hConnect = WinHttpConnect(hSession, hostName, urlComponents.nPort, 0);
        if (!hConnect) {
            LOG_ERROR_A("Failed to connect to server");
            return result;
        }
        
        // Perform download test
        auto downloadResult = PerformDownloadTest(hConnect, urlPath, urlComponents.nScheme == INTERNET_SCHEME_HTTPS);
        if (downloadResult.success) {
            result.downloadBandwidth = downloadResult.bandwidth;
            result.latency = downloadResult.latency;
            result.success = true;
            
            LOG_INFO_A(FormatString("Download test completed: %llu Mbps, %u ms latency",
                result.downloadBandwidth / (1024 * 1024), result.latency));
        }
        
        // Perform upload test (if server supports it)
        auto uploadResult = PerformUploadTest(hConnect, urlPath, urlComponents.nScheme == INTERNET_SCHEME_HTTPS);
        if (uploadResult.success) {
            result.uploadBandwidth = uploadResult.bandwidth;
            
            LOG_INFO_A(FormatString("Upload test completed: %llu Mbps",
                result.uploadBandwidth / (1024 * 1024)));
        } else {
            // Assume symmetric if upload fails
            result.uploadBandwidth = result.downloadBandwidth / 10; // Conservative estimate
        }
        
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("HTTP speed test exception: " + std::string(ex.what()));
        result.success = false;
    }
    
    // Cleanup
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    if (hSession) WinHttpCloseHandle(hSession);
    
    return result;
}

//
// Perform download bandwidth test
//
struct TestResult {
    bool success = false;
    uint64_t bandwidth = 0;  // bits per second
    uint32_t latency = 0;    // milliseconds
};

TestResult BandwidthDiscovery::PerformDownloadTest(HINTERNET hConnect, const wchar_t* urlPath, bool isHttps)
{
    TestResult result;
    HINTERNET hRequest = nullptr;
    
    try {
        // Create request for download test
        hRequest = WinHttpOpenRequest(
            hConnect,
            L"GET",
            urlPath,
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            isHttps ? WINHTTP_FLAG_SECURE : 0);
        
        if (!hRequest) {
            return result;
        }
        
        // Start timing
        auto startTime = std::chrono::high_resolution_clock::now();
        
        // Send request
        if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            return result;
        }
        
        // Receive response
        if (!WinHttpReceiveResponse(hRequest, nullptr)) {
            return result;
        }
        
        // Check response status
        DWORD statusCode = 0;
        DWORD statusCodeSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusCodeSize, WINHTTP_NO_HEADER_INDEX);
        
        if (statusCode != 200) {
            LOG_WARNING_A(FormatString("HTTP response status: %lu", statusCode));
        }
        
        // Measure latency (time to first byte)
        auto responseTime = std::chrono::high_resolution_clock::now();
        result.latency = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(responseTime - startTime).count());
        
        // Download data and measure bandwidth
        uint64_t totalBytes = 0;
        const DWORD bufferSize = 64 * 1024; // 64KB buffer
        std::vector<char> buffer(bufferSize);
        
        DWORD bytesRead = 0;
        while (WinHttpReadData(hRequest, buffer.data(), bufferSize, &bytesRead) && bytesRead > 0) {
            totalBytes += bytesRead;
            
            // Limit download size to prevent excessive data usage
            if (totalBytes > 10 * 1024 * 1024) { // 10MB limit
                break;
            }
        }
        
        // Calculate bandwidth
        auto endTime = std::chrono::high_resolution_clock::now();
        auto durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - responseTime).count();
        
        if (durationMs > 0 && totalBytes > 0) {
            // Convert to bits per second
            result.bandwidth = (totalBytes * 8 * 1000) / durationMs;
            result.success = true;
            
            LOG_DEBUG_A(FormatString("Downloaded %llu bytes in %lld ms", totalBytes, durationMs));
        }
        
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Download test exception: " + std::string(ex.what()));
    }
    
    if (hRequest) {
        WinHttpCloseHandle(hRequest);
    }
    
    return result;
}

//
// Perform upload bandwidth test
//
TestResult BandwidthDiscovery::PerformUploadTest(HINTERNET hConnect, const wchar_t* urlPath, bool isHttps)
{
    TestResult result;
    HINTERNET hRequest = nullptr;
    
    try {
        // Create request for upload test
        hRequest = WinHttpOpenRequest(
            hConnect,
            L"POST",
            urlPath,
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            isHttps ? WINHTTP_FLAG_SECURE : 0);
        
        if (!hRequest) {
            return result;
        }
        
        // Prepare test data (random data for upload)
        const DWORD uploadSize = 1024 * 1024; // 1MB test data
        std::vector<char> uploadData(uploadSize);
        
        // Fill with pseudo-random data
        for (DWORD i = 0; i < uploadSize; i++) {
            uploadData[i] = static_cast<char>(i & 0xFF);
        }
        
        // Set content headers
        std::wstring contentType = L"Content-Type: application/octet-stream\r\n";
        
        // Start timing
        auto startTime = std::chrono::high_resolution_clock::now();
        
        // Send request with data
        if (!WinHttpSendRequest(hRequest, contentType.c_str(), -1,
            uploadData.data(), uploadSize, uploadSize, 0)) {
            return result;
        }
        
        // Receive response
        if (!WinHttpReceiveResponse(hRequest, nullptr)) {
            return result;
        }
        
        // Calculate upload bandwidth
        auto endTime = std::chrono::high_resolution_clock::now();
        auto durationMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();
        
        if (durationMs > 0) {
            // Convert to bits per second
            result.bandwidth = (uploadSize * 8 * 1000) / durationMs;
            result.success = true;
            
            LOG_DEBUG_A(FormatString("Uploaded %lu bytes in %lld ms", uploadSize, durationMs));
        }
        
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Upload test exception: " + std::string(ex.what()));
    }
    
    if (hRequest) {
        WinHttpCloseHandle(hRequest);
    }
    
    return result;
}
