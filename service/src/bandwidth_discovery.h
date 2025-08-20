//
// NetQoS Service - Bandwidth Discovery
// Automatic bandwidth detection using various methods
//

#pragma once

#include "common.h"

struct BandwidthResult {
    bool success = false;
    uint64_t downloadBandwidth = 0;  // bits per second
    uint64_t uploadBandwidth = 0;    // bits per second
    uint32_t latency = 0;            // milliseconds
    std::string method;              // discovery method used
};

class BandwidthDiscovery {
public:
    explicit BandwidthDiscovery(const ServiceConfig& config);
    ~BandwidthDiscovery();
    
    // Bandwidth discovery
    BandwidthResult DiscoverBandwidth();
    
    // Individual test methods
    BandwidthResult TestWithCloudflare();
    BandwidthResult TestWithIPerf();
    BandwidthResult TestWithAdapterSpeed();
    
private:
    const ServiceConfig& config_;
    
    // HTTP-based speed test
    BandwidthResult HttpSpeedTest(const std::string& url);
    
    // Internal test functions
    struct TestResult;
    TestResult PerformDownloadTest(HINTERNET hConnect, const wchar_t* urlPath, bool isHttps);
    TestResult PerformUploadTest(HINTERNET hConnect, const wchar_t* urlPath, bool isHttps);
    
    // Network adapter inspection
    uint64_t GetMaxAdapterSpeed();
};
