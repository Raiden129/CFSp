//
// NetQoS Service - High-Performance Configuration Manager
// JSON-based configuration with schema validation and hot-reload support
//

#pragma once

#include "common.h"
#include <filesystem>

class ConfigManager {
public:
    explicit ConfigManager(ServiceConfig& config);
    ~ConfigManager();
    
    // Core functionality
    bool LoadConfig(ServiceConfig& config);
    bool SaveConfig(const ServiceConfig& config);
    
    // Hot-reload support
    bool HasConfigChanged();
    bool ReloadIfChanged();
    
private:
    // Configuration management
    bool CreateDefaultConfig();
    bool ParseJsonConfig(const std::string& jsonContent, ServiceConfig& config);
    std::string GenerateJsonConfig(const ServiceConfig& config);
    bool ValidateConfig(const ServiceConfig& config);
    
    // High-performance JSON parsing helpers
    std::string ExtractJsonString(const std::string& json, const std::string& key, const std::string& defaultValue);
    bool ExtractJsonBool(const std::string& json, const std::string& key, bool defaultValue);
    int64_t ExtractJsonInt(const std::string& json, const std::string& key, int64_t defaultValue);
    
    // Member variables
    ServiceConfig& config_;
    std::filesystem::path configPath_;
    int64_t lastModified_;
};
