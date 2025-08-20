//
// NetQoS Service - High-Performance gRPC Server
// Provides remote management API with JSON over HTTP/2 transport
//

#pragma once

#include "common.h"
#include <thread>
#include <mutex>
#include <memory>

class DriverInterface;
class PolicyManager;
class NetQoSServiceImpl;

class GrpcServer {
public:
    GrpcServer(DriverInterface& driverInterface, PolicyManager& policyManager, uint16_t port);
    ~GrpcServer();
    
    // Server lifecycle
    bool Start();
    void Stop();
    
    // Status monitoring
    bool IsRunning() const;
    size_t GetActiveConnections() const;
    
private:
    // Server implementation
    void ServerWorker();
    void HandleClient(SOCKET clientSocket);
    
    // Request processing
    std::string ProcessRequest(const std::string& request);
    std::string ExtractRequestBody(const std::string& request);
    std::string FormatHttpResponse(const std::string& jsonResponse);
    
    // Member variables
    DriverInterface& driverInterface_;
    PolicyManager& policyManager_;
    uint16_t port_;
    bool running_;
    
    // Networking
    SOCKET serverSocket_;
    std::thread serverThread_;
    
    // Client management
    mutable std::mutex clientsMutex_;
    std::vector<SOCKET> activeClients_;
    
    // Service implementation
    std::unique_ptr<NetQoSServiceImpl> serviceImpl_;
};
