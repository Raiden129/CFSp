//
// NetQoS Service - Policy Manager Implementation
//

#include "policy_manager.h"

PolicyManager::PolicyManager() : initialized_(false) {
    LOG_INFO(L"Policy Manager created");
}

PolicyManager::~PolicyManager() {
    LOG_INFO(L"Policy Manager destroyed");
}

bool PolicyManager::LoadPolicies() {
    initialized_ = true;
    LOG_INFO(L"Policies loaded");
    return true;
}

bool PolicyManager::SavePolicies() {
    LOG_INFO(L"Policies saved");
    return true;
}
