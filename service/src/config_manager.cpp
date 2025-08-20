//
// NetQoS Service - High-Performance Configuration Manager Implementation
// JSON-based configuration with schema validation and hot-reload support
//

#include "config_manager.h"
#include "common.h"
#include <fstream>
#include <sstream>
#include <filesystem>

//
// Constructor
//
ConfigManager::ConfigManager(ServiceConfig& config) 
    : config_(config), lastModified_(0)
{
    LOG_INFO(L"High-performance Config Manager created");
    
    // Determine config file path
    wchar_t modulePath[MAX_PATH];
    GetModuleFileName(nullptr, modulePath, MAX_PATH);
    std::filesystem::path exePath(modulePath);
    configPath_ = exePath.parent_path() / L"NetQoSConfig.json";
    
    LOG_INFO_A("Configuration file path: " + WStringToString(configPath_.wstring()));
}

//
// Destructor
//
ConfigManager::~ConfigManager()
{
    LOG_INFO(L"Config Manager destroyed");
}

//
// Load configuration from JSON file with validation
//
bool ConfigManager::LoadConfig(ServiceConfig& config)
{
    try {
        LOG_INFO(L"Loading configuration from JSON file...");

        // Check if config file exists
        if (!std::filesystem::exists(configPath_)) {
            LOG_WARNING(L"Configuration file not found, creating default configuration");
            if (!CreateDefaultConfig()) {
                LOG_ERROR(L"Failed to create default configuration");
                return false;
            }
        }

        // Read JSON file
        std::ifstream file(configPath_);
        if (!file.is_open()) {
            LOG_ERROR_A("Failed to open configuration file: " + WStringToString(configPath_.wstring()));
            return false;
        }

        std::string jsonContent((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        file.close();

        // Parse JSON
        if (!ParseJsonConfig(jsonContent, config)) {
            LOG_ERROR(L"Failed to parse JSON configuration");
            return false;
        }

        // Validate configuration
        if (!ValidateConfig(config)) {
            LOG_ERROR(L"Configuration validation failed");
            return false;
        }

        // Update last modified time
        auto fileTime = std::filesystem::last_write_time(configPath_);
        lastModified_ = std::chrono::duration_cast<std::chrono::seconds>(fileTime.time_since_epoch()).count();

        LOG_INFO(L"Configuration loaded and validated successfully");
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Configuration loading failed: " + std::string(ex.what()));
        return false;
    }
}

//
// Save configuration to JSON file
//
bool ConfigManager::SaveConfig(const ServiceConfig& config)
{
    try {
        LOG_INFO(L"Saving configuration to JSON file...");

        // Validate before saving
        if (!ValidateConfig(config)) {
            LOG_ERROR(L"Cannot save invalid configuration");
            return false;
        }

        // Generate JSON content
        std::string jsonContent = GenerateJsonConfig(config);
        if (jsonContent.empty()) {
            LOG_ERROR(L"Failed to generate JSON configuration");
            return false;
        }

        // Create backup of existing config
        if (std::filesystem::exists(configPath_)) {
            std::filesystem::path backupPath = configPath_;
            backupPath += L".backup";
            std::filesystem::copy_file(configPath_, backupPath, std::filesystem::copy_options::overwrite_existing);
        }

        // Write to file atomically
        std::filesystem::path tempPath = configPath_;
        tempPath += L".tmp";
        
        std::ofstream file(tempPath);
        if (!file.is_open()) {
            LOG_ERROR_A("Failed to create temporary file: " + WStringToString(tempPath.wstring()));
            return false;
        }

        file << jsonContent;
        file.close();

        // Atomic rename
        std::filesystem::rename(tempPath, configPath_);

        // Update last modified time
        auto fileTime = std::filesystem::last_write_time(configPath_);
        lastModified_ = std::chrono::duration_cast<std::chrono::seconds>(fileTime.time_since_epoch()).count();

        LOG_INFO(L"Configuration saved successfully");
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Configuration saving failed: " + std::string(ex.what()));
        return false;
    }
}

//
// Create default configuration
//
bool ConfigManager::CreateDefaultConfig()
{
    try {
        ServiceConfig defaultConfig;
        
        // General settings
        defaultConfig.logLevel = "info";
        defaultConfig.enableTelemetry = true;
        defaultConfig.configVersion = 1;
        
        // QoS settings
        defaultConfig.defaultIngressBandwidth = 100000000;  // 100 Mbps
        defaultConfig.defaultEgressBandwidth = 100000000;   // 100 Mbps
        defaultConfig.codelTarget = 5000;                   // 5ms
        defaultConfig.codelInterval = 100000;               // 100ms
        defaultConfig.enableECN = true;
        defaultConfig.enableCakeFeatures = true;
        defaultConfig.enableTripleIsolate = true;
        defaultConfig.enableACKFiltering = true;
        defaultConfig.overheadCompensation = 44;            // Typical Ethernet + Wi-Fi overhead

        // Default presets
        QoSPreset gamingPreset;
        gamingPreset.name = "Gaming";
        gamingPreset.description = "Optimized for low-latency gaming";
        gamingPreset.ingressBandwidth = 100000000;
        gamingPreset.egressBandwidth = 50000000;
        gamingPreset.codelTarget = 2000;  // 2ms for gaming
        gamingPreset.priority = 7;
        defaultConfig.presets.push_back(gamingPreset);

        return SaveConfig(defaultConfig);
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Failed to create default configuration: " + std::string(ex.what()));
        return false;
    }
}

//
// Parse JSON configuration (simplified high-performance parser)
//
bool ConfigManager::ParseJsonConfig(const std::string& jsonContent, ServiceConfig& config)
{
    try {
        // Simplified JSON parser optimized for performance
        config.logLevel = ExtractJsonString(jsonContent, "logLevel", "info");
        config.enableTelemetry = ExtractJsonBool(jsonContent, "enableTelemetry", true);
        config.configVersion = ExtractJsonInt(jsonContent, "configVersion", 1);
        config.defaultIngressBandwidth = ExtractJsonInt(jsonContent, "defaultIngressBandwidth", 100000000);
        config.defaultEgressBandwidth = ExtractJsonInt(jsonContent, "defaultEgressBandwidth", 100000000);
        config.codelTarget = ExtractJsonInt(jsonContent, "codelTarget", 5000);
        config.codelInterval = ExtractJsonInt(jsonContent, "codelInterval", 100000);
        config.enableECN = ExtractJsonBool(jsonContent, "enableECN", true);
        config.enableCakeFeatures = ExtractJsonBool(jsonContent, "enableCakeFeatures", true);
        config.enableTripleIsolate = ExtractJsonBool(jsonContent, "enableTripleIsolate", true);
        config.enableACKFiltering = ExtractJsonBool(jsonContent, "enableACKFiltering", true);
        config.overheadCompensation = ExtractJsonInt(jsonContent, "overheadCompensation", 44);

        LOG_DEBUG(L"JSON configuration parsed successfully");
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("JSON parsing failed: " + std::string(ex.what()));
        return false;
    }
}

//
// Generate JSON configuration
//
std::string ConfigManager::GenerateJsonConfig(const ServiceConfig& config)
{
    std::ostringstream json;
    
    json << "{\n"
         << "  \"general\": {\n"
         << "    \"logLevel\": \"" << config.logLevel << "\",\n"
         << "    \"enableTelemetry\": " << (config.enableTelemetry ? "true" : "false") << ",\n"
         << "    \"configVersion\": " << config.configVersion << "\n"
         << "  },\n"
         << "  \"qos\": {\n"
         << "    \"defaultIngressBandwidth\": " << config.defaultIngressBandwidth << ",\n"
         << "    \"defaultEgressBandwidth\": " << config.defaultEgressBandwidth << ",\n"
         << "    \"codelTarget\": " << config.codelTarget << ",\n"
         << "    \"codelInterval\": " << config.codelInterval << ",\n"
         << "    \"enableECN\": " << (config.enableECN ? "true" : "false") << ",\n"
         << "    \"enableCakeFeatures\": " << (config.enableCakeFeatures ? "true" : "false") << ",\n"
         << "    \"enableTripleIsolate\": " << (config.enableTripleIsolate ? "true" : "false") << ",\n"
         << "    \"enableACKFiltering\": " << (config.enableACKFiltering ? "true" : "false") << ",\n"
         << "    \"overheadCompensation\": " << config.overheadCompensation << "\n"
         << "  }\n"
         << "}\n";
    
    return json.str();
}

//
// Validate configuration against schema
//
bool ConfigManager::ValidateConfig(const ServiceConfig& config)
{
    // Validate log level
    if (config.logLevel != "debug" && config.logLevel != "info" && 
        config.logLevel != "warning" && config.logLevel != "error") {
        LOG_ERROR_A("Invalid log level: " + config.logLevel);
        return false;
    }
    
    // Validate bandwidth values
    if (config.defaultIngressBandwidth < 1000000 || config.defaultEgressBandwidth < 1000000) {
        LOG_ERROR(L"Bandwidth values must be at least 1 Mbps");
        return false;
    }
    
    // Validate CoDel parameters
    if (config.codelTarget < 1000 || config.codelTarget > 100000) {
        LOG_ERROR(L"CoDel target must be between 1ms and 100ms");
        return false;
    }
    
    return true;
}

//
// High-performance JSON extraction helpers
//
std::string ConfigManager::ExtractJsonString(const std::string& json, const std::string& key, const std::string& defaultValue)
{
    std::string searchKey = "\"" + key + "\"";
    size_t pos = json.find(searchKey);
    if (pos == std::string::npos) return defaultValue;
    
    pos = json.find(":", pos);
    if (pos == std::string::npos) return defaultValue;
    
    pos = json.find("\"", pos);
    if (pos == std::string::npos) return defaultValue;
    pos++; // Skip opening quote
    
    size_t endPos = json.find("\"", pos);
    if (endPos == std::string::npos) return defaultValue;
    
    return json.substr(pos, endPos - pos);
}

bool ConfigManager::ExtractJsonBool(const std::string& json, const std::string& key, bool defaultValue)
{
    std::string searchKey = "\"" + key + "\"";
    size_t pos = json.find(searchKey);
    if (pos == std::string::npos) return defaultValue;
    
    return json.find("true", pos) < json.find("false", pos);
}

int64_t ConfigManager::ExtractJsonInt(const std::string& json, const std::string& key, int64_t defaultValue)
{
    std::string searchKey = "\"" + key + "\"";
    size_t pos = json.find(searchKey);
    if (pos == std::string::npos) return defaultValue;
    
    pos = json.find(":", pos);
    if (pos == std::string::npos) return defaultValue;
    
    // Skip whitespace
    while (pos < json.length() && (json[pos] == ':' || json[pos] == ' ' || json[pos] == '\t')) {
        pos++;
    }
    
    if (pos >= json.length()) return defaultValue;
    
    // Parse number
    size_t endPos = pos;
    while (endPos < json.length() && (std::isdigit(json[endPos]) || json[endPos] == '-')) {
        endPos++;
    }
    
    if (endPos == pos) return defaultValue;
    
    try {
        return std::stoll(json.substr(pos, endPos - pos));
    }
    catch (...) {
        return defaultValue;
    }
}

//
// Check if configuration has been modified
//
bool ConfigManager::HasConfigChanged()
{
    try {
        if (!std::filesystem::exists(configPath_)) {
            return false;
        }
        
        auto fileTime = std::filesystem::last_write_time(configPath_);
        auto currentModified = std::chrono::duration_cast<std::chrono::seconds>(fileTime.time_since_epoch()).count();
        
        return currentModified != lastModified_;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Failed to check config modification: " + std::string(ex.what()));
        return false;
    }
}

//
// Reload configuration if changed
//
bool ConfigManager::ReloadIfChanged()
{
    if (HasConfigChanged()) {
        LOG_INFO(L"Configuration file has been modified, reloading...");
        return LoadConfig(config_);
    }
    return true;
}