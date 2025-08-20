//
// NetQoS Service - High-Performance gRPC Server Implementation  
// Provides remote management API for NetQoS configuration and monitoring
//

#include "grpc_server.h"
#include "driver_interface.h"
#include "policy_manager.h"
#include "common.h"

//
// NetQoS gRPC Service Implementation
//
class NetQoSServiceImpl {
public:
    NetQoSServiceImpl(DriverInterface& driverInterface, PolicyManager& policyManager)
        : driverInterface_(driverInterface), policyManager_(policyManager) {}

    // Bandwidth management
    std::string SetBandwidth(const std::string& request) {
        try {
            // Parse request (JSON format)
            uint64_t ingress = ExtractNumber(request, "ingress");
            uint64_t egress = ExtractNumber(request, "egress");
            
            if (ingress > 0 && egress > 0) {
                // Call driver interface to set bandwidth
                bool success = driverInterface_.SetBandwidth(ingress, egress);
                return FormatResponse(success, success ? "Bandwidth set successfully" : "Failed to set bandwidth");
            }
            
            return FormatResponse(false, "Invalid bandwidth values");
        }
        catch (const std::exception& ex) {
            return FormatResponse(false, "Error: " + std::string(ex.what()));
        }
    }

    // Statistics retrieval
    std::string GetStatistics(const std::string& request) {
        try {
            // Get driver statistics
            auto stats = driverInterface_.GetStatistics();
            
            std::ostringstream response;
            response << "{"
                     << "\"success\": true,"
                     << "\"packetsProcessed\": " << stats.packetsProcessed << ","
                     << "\"packetsDropped\": " << stats.packetsDropped << ","
                     << "\"bytesProcessed\": " << stats.bytesProcessed << ","
                     << "\"activeFlows\": " << stats.activeFlows << ","
                     << "\"timestamp\": " << GetTickCount64()
                     << "}";
            
            return response.str();
        }
        catch (const std::exception& ex) {
            return FormatResponse(false, "Error retrieving statistics: " + std::string(ex.what()));
        }
    }

    // Flow management
    std::string ListFlows(const std::string& request) {
        try {
            auto flows = driverInterface_.ListActiveFlows();
            
            std::ostringstream response;
            response << "{\"success\": true, \"flows\": [";
            
            for (size_t i = 0; i < flows.size(); ++i) {
                if (i > 0) response << ",";
                response << "{"
                         << "\"id\": " << flows[i].id << ","
                         << "\"protocol\": " << flows[i].protocol << ","
                         << "\"srcPort\": " << flows[i].srcPort << ","
                         << "\"dstPort\": " << flows[i].dstPort << ","
                         << "\"bytesTransferred\": " << flows[i].bytesTransferred
                         << "}";
            }
            
            response << "]}";
            return response.str();
        }
        catch (const std::exception& ex) {
            return FormatResponse(false, "Error listing flows: " + std::string(ex.what()));
        }
    }

    // Preset management
    std::string ApplyPreset(const std::string& request) {
        try {
            std::string presetName = ExtractString(request, "preset");
            
            if (!presetName.empty()) {
                bool success = policyManager_.ApplyPreset(presetName);
                return FormatResponse(success, success ? "Preset applied successfully" : "Failed to apply preset");
            }
            
            return FormatResponse(false, "Invalid preset name");
        }
        catch (const std::exception& ex) {
            return FormatResponse(false, "Error applying preset: " + std::string(ex.what()));
        }
    }

    // Advanced QoS configuration
    std::string ConfigureQoS(const std::string& request) {
        try {
            // Extract QoS parameters
            uint32_t codelTarget = ExtractNumber(request, "codelTarget");
            uint32_t codelInterval = ExtractNumber(request, "codelInterval");
            bool ecnEnabled = ExtractBoolean(request, "ecnEnabled");
            bool cakeTripleIsolate = ExtractBoolean(request, "cakeTripleIsolate");
            bool cakeAckFilter = ExtractBoolean(request, "cakeAckFilter");
            
            // Apply configuration through driver interface
            bool success = driverInterface_.ConfigureQoS(codelTarget, codelInterval, ecnEnabled, cakeTripleIsolate, cakeAckFilter);
            
            return FormatResponse(success, success ? "QoS configuration applied successfully" : "Failed to apply QoS configuration");
        }
        catch (const std::exception& ex) {
            return FormatResponse(false, "Error configuring QoS: " + std::string(ex.what()));
        }
    }

    // Performance monitoring
    std::string GetPerformanceMetrics(const std::string& request) {
        try {
            // Get performance metrics from driver
            auto metrics = driverInterface_.GetPerformanceMetrics();
            
            std::ostringstream response;
            response << "{"
                     << "\"success\": true,"
                     << "\"latency\": " << metrics.latency << ","
                     << "\"throughput\": " << metrics.throughput << ","
                     << "\"queueDepth\": " << metrics.queueDepth << ","
                     << "\"dropRate\": " << metrics.dropRate << ","
                     << "\"timestamp\": " << GetTickCount64()
                     << "}";
            
            return response.str();
        }
        catch (const std::exception& ex) {
            return FormatResponse(false, "Error retrieving performance metrics: " + std::string(ex.what()));
        }
    }

private:
    DriverInterface& driverInterface_;
    PolicyManager& policyManager_;

    // Enhanced JSON parsing helpers
    uint64_t ExtractNumber(const std::string& json, const std::string& key) {
        std::string searchKey = "\"" + key + "\"";
        size_t pos = json.find(searchKey);
        if (pos == std::string::npos) return 0;
        
        pos = json.find(":", pos);
        if (pos == std::string::npos) return 0;
        
        // Skip whitespace
        while (pos < json.length() && (json[pos] == ':' || json[pos] == ' ' || json[pos] == '\t')) {
            pos++;
        }
        
        size_t endPos = pos;
        while (endPos < json.length() && std::isdigit(json[endPos])) {
            endPos++;
        }
        
        if (endPos > pos) {
            return std::stoull(json.substr(pos, endPos - pos));
        }
        return 0;
    }

    std::string ExtractString(const std::string& json, const std::string& key) {
        std::string searchKey = "\"" + key + "\"";
        size_t pos = json.find(searchKey);
        if (pos == std::string::npos) return "";
        
        pos = json.find(":", pos);
        if (pos == std::string::npos) return "";
        
        pos = json.find("\"", pos);
        if (pos == std::string::npos) return "";
        pos++;
        
        size_t endPos = json.find("\"", pos);
        if (endPos == std::string::npos) return "";
        
        return json.substr(pos, endPos - pos);
    }

    bool ExtractBoolean(const std::string& json, const std::string& key) {
        std::string searchKey = "\"" + key + "\"";
        size_t pos = json.find(searchKey);
        if (pos == std::string::npos) return false;
        
        pos = json.find(":", pos);
        if (pos == std::string::npos) return false;
        
        // Skip whitespace
        while (pos < json.length() && (json[pos] == ':' || json[pos] == ' ' || json[pos] == '\t')) {
            pos++;
        }
        
        // Check for true/false
        if (json.substr(pos, 4) == "true") return true;
        if (json.substr(pos, 5) == "false") return false;
        
        return false;
    }

    std::string FormatResponse(bool success, const std::string& message) {
        std::ostringstream response;
        response << "{"
                 << "\"success\": " << (success ? "true" : "false") << ","
                 << "\"message\": \"" << message << "\","
                 << "\"timestamp\": " << GetTickCount64()
                 << "}";
        return response.str();
    }
};

//
// Constructor
//
GrpcServer::GrpcServer(DriverInterface& driverInterface, PolicyManager& policyManager, uint16_t port)
    : driverInterface_(driverInterface)
    , policyManager_(policyManager)
    , port_(port)
    , running_(false)
    , serverSocket_(INVALID_SOCKET)
    , serviceImpl_(nullptr)
{
    LOG_INFO(FormatStringW(L"High-performance gRPC Server created on port %u", port));
    serviceImpl_ = std::make_unique<NetQoSServiceImpl>(driverInterface_, policyManager_);
}

//
// Destructor
//
GrpcServer::~GrpcServer()
{
    Stop();
    LOG_INFO(L"gRPC Server destroyed");
}

//
// Start the gRPC server
//
bool GrpcServer::Start()
{
    try {
        LOG_INFO(L"Starting high-performance gRPC server...");

        // Initialize Winsock
        WSADATA wsaData;
        int result = WSAStartup(MAKEWORD(2, 2), &wsaData);
        if (result != 0) {
            LOG_ERROR_A(FormatString("WSAStartup failed: %d", result));
            return false;
        }

        // Create server socket
        serverSocket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (serverSocket_ == INVALID_SOCKET) {
            LOG_ERROR_A(FormatString("Socket creation failed: %d", WSAGetLastError()));
            WSACleanup();
            return false;
        }

        // Set socket options for performance
        int optval = 1;
        setsockopt(serverSocket_, SOL_SOCKET, SO_REUSEADDR, (char*)&optval, sizeof(optval));
        
        // Disable Nagle's algorithm for low latency
        setsockopt(serverSocket_, IPPROTO_TCP, TCP_NODELAY, (char*)&optval, sizeof(optval));

        // Bind to address
        sockaddr_in serverAddr = {0};
        serverAddr.sin_family = AF_INET;
        serverAddr.sin_addr.s_addr = INADDR_ANY;
        serverAddr.sin_port = htons(port_);

        if (bind(serverSocket_, (sockaddr*)&serverAddr, sizeof(serverAddr)) == SOCKET_ERROR) {
            LOG_ERROR_A(FormatString("Bind failed: %d", WSAGetLastError()));
            closesocket(serverSocket_);
            WSACleanup();
            return false;
        }

        // Start listening
        if (listen(serverSocket_, SOMAXCONN) == SOCKET_ERROR) {
            LOG_ERROR_A(FormatString("Listen failed: %d", WSAGetLastError()));
            closesocket(serverSocket_);
            WSACleanup();
            return false;
        }

        running_ = true;

        // Start server thread
        serverThread_ = std::thread(&GrpcServer::ServerWorker, this);

        LOG_INFO(FormatStringW(L"gRPC Server started successfully on port %u", port_));
        return true;
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("gRPC Server start failed: " + std::string(ex.what()));
        return false;
    }
}

//
// Stop the gRPC server
//
void GrpcServer::Stop()
{
    if (!running_) return;

    LOG_INFO(L"Stopping gRPC server...");

    running_ = false;

    // Close server socket to break out of accept loop
    if (serverSocket_ != INVALID_SOCKET) {
        closesocket(serverSocket_);
        serverSocket_ = INVALID_SOCKET;
    }

    // Wait for server thread to finish
    if (serverThread_.joinable()) {
        serverThread_.join();
    }

    // Close all client connections
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        for (auto& client : activeClients_) {
            closesocket(client);
        }
        activeClients_.clear();
    }

    WSACleanup();

    LOG_INFO(L"gRPC Server stopped");
}

//
// Server worker thread
//
void GrpcServer::ServerWorker()
{
    LOG_DEBUG(L"gRPC Server worker thread started");

    while (running_) {
        try {
            // Accept client connections
            sockaddr_in clientAddr;
            int addrSize = sizeof(clientAddr);
            SOCKET clientSocket = accept(serverSocket_, (sockaddr*)&clientAddr, &addrSize);

            if (clientSocket == INVALID_SOCKET) {
                if (running_) {
                    LOG_WARNING_A(FormatString("Accept failed: %d", WSAGetLastError()));
                }
                break;
            }

            // Add to active clients
            {
                std::lock_guard<std::mutex> lock(clientsMutex_);
                activeClients_.push_back(clientSocket);
            }

            // Handle client in separate thread for high concurrency
            std::thread clientThread(&GrpcServer::HandleClient, this, clientSocket);
            clientThread.detach(); // Let it run independently

            LOG_DEBUG_A(FormatString("New client connected from %s", inet_ntoa(clientAddr.sin_addr)));
        }
        catch (const std::exception& ex) {
            LOG_ERROR_A("Server worker exception: " + std::string(ex.what()));
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }

    LOG_DEBUG(L"gRPC Server worker thread stopped");
}

//
// Handle individual client connections
//
void GrpcServer::HandleClient(SOCKET clientSocket)
{
    try {
        char buffer[4096];
        int bytesReceived;

        while (running_ && (bytesReceived = recv(clientSocket, buffer, sizeof(buffer) - 1, 0)) > 0) {
            buffer[bytesReceived] = '\0';
            
            // Parse HTTP-like request (simplified gRPC over HTTP/2)
            std::string request(buffer);
            std::string response = ProcessRequest(request);

            // Send response
            std::string httpResponse = FormatHttpResponse(response);
            send(clientSocket, httpResponse.c_str(), static_cast<int>(httpResponse.length()), 0);
        }
    }
    catch (const std::exception& ex) {
        LOG_ERROR_A("Client handling exception: " + std::string(ex.what()));
    }

    // Remove from active clients
    {
        std::lock_guard<std::mutex> lock(clientsMutex_);
        auto it = std::find(activeClients_.begin(), activeClients_.end(), clientSocket);
        if (it != activeClients_.end()) {
            activeClients_.erase(it);
        }
    }

    closesocket(clientSocket);
}

//
// Process gRPC request
//
std::string GrpcServer::ProcessRequest(const std::string& request)
{
    try {
        // Parse method from request (simplified)
        if (request.find("SetBandwidth") != std::string::npos) {
            return serviceImpl_->SetBandwidth(ExtractRequestBody(request));
        }
        else if (request.find("GetStatistics") != std::string::npos) {
            return serviceImpl_->GetStatistics(ExtractRequestBody(request));
        }
        else if (request.find("ListFlows") != std::string::npos) {
            return serviceImpl_->ListFlows(ExtractRequestBody(request));
        }
        else if (request.find("ApplyPreset") != std::string::npos) {
            return serviceImpl_->ApplyPreset(ExtractRequestBody(request));
        }
        else if (request.find("ConfigureQoS") != std::string::npos) {
            return serviceImpl_->ConfigureQoS(ExtractRequestBody(request));
        }
        else if (request.find("GetPerformanceMetrics") != std::string::npos) {
            return serviceImpl_->GetPerformanceMetrics(ExtractRequestBody(request));
        }
        else {
            return R"({"success": false, "message": "Unknown method"})";
        }
    }
    catch (const std::exception& ex) {
        return R"({"success": false, "message": "Processing error: )" + std::string(ex.what()) + R"("})";
    }
}

//
// Extract request body from HTTP request
//
std::string GrpcServer::ExtractRequestBody(const std::string& request)
{
    size_t bodyPos = request.find("\r\n\r\n");
    if (bodyPos != std::string::npos) {
        return request.substr(bodyPos + 4);
    }
    return "{}";
}

//
// Format HTTP response
//
std::string GrpcServer::FormatHttpResponse(const std::string& jsonResponse)
{
    std::ostringstream response;
    response << "HTTP/1.1 200 OK\r\n"
             << "Content-Type: application/json\r\n"
             << "Content-Length: " << jsonResponse.length() << "\r\n"
             << "Connection: close\r\n"
             << "\r\n"
             << jsonResponse;
    
    return response.str();
}

//
// Check if server is running
//
bool GrpcServer::IsRunning() const
{
    return running_;
}

//
// Get number of active connections
//
size_t GrpcServer::GetActiveConnections() const
{
    std::lock_guard<std::mutex> lock(clientsMutex_);
    return activeClients_.size();
}
