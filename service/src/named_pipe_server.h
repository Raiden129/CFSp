//
// NetQoS Service - Named Pipe Server
// Named pipe API for local communication
//

#pragma once

#include "common.h"

class DriverInterface;
class PolicyManager;

class NamedPipeServer {
public:
    NamedPipeServer(DriverInterface& driverInterface, PolicyManager& policyManager);
    ~NamedPipeServer();
    
    bool Start();
    void Stop();
    
private:
    DriverInterface& driverInterface_;
    PolicyManager& policyManager_;
    bool running_;
    std::unique_ptr<std::thread> serverThread_;
    
    void ServerWorkerThread();
};
