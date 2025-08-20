//
// NetQoS Service - Policy Manager
// Application and flow policy management
//

#pragma once

#include "common.h"

class PolicyManager {
public:
    PolicyManager();
    ~PolicyManager();
    
    bool LoadPolicies();
    bool SavePolicies();
    
private:
    bool initialized_;
};
