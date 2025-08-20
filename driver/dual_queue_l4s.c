//
// NetQoS Driver - Dual Queue (DualPI2) Implementation for L4S Readiness
// Classic queue (COBALT) alongside L4S queue (DualPI2) for ECT(1) traffic
// Auto-probe mechanism for safe L4S flow routing
//

#include "netqos_common.h"

//
// DualPI2 Constants (from IETF draft)
//
#define DUALPI2_TARGET_DELAY_US         15000       // 15ms target (L4S optimized)
#define DUALPI2_TUPDATE_US              16000       // 16ms update interval  
#define DUALPI2_ALPHA                   10          // Smoothing factor for PI controller
#define DUALPI2_BETA                    100         // Smoothing factor for PI controller
#define DUALPI2_K                       200         // Coupling factor between queues
#define DUALPI2_MAXP                    0.1         // Maximum drop probability (10%)
#define DUALPI2_QUEUE_THRESHOLD         10000       // Queue threshold in bytes

//
// L4S Auto-Probe Constants
//
#define L4S_PROBE_DURATION_MS          1000        // 1 second probe period
#define L4S_PROBE_PACKETS              10          // Minimum packets for valid probe
#define L4S_CE_RESPONSE_THRESHOLD      0.8         // 80% CE response required
#define L4S_RTT_REDUCTION_THRESHOLD    0.9         // 10% RTT reduction required
#define L4S_WHITELIST_TIMEOUT_SEC      300         // 5 minutes whitelist timeout

//
// Dual queue structure
//
typedef struct _NETQOS_DUAL_QUEUE {
    // Classic queue (COBALT for existing traffic)
    LIST_ENTRY ClassicQueue;
    UINT32 ClassicQueueLength;
    UINT32 ClassicQueueBytes;
    NETQOS_COBALT_STATE ClassicCobalt;
    
    // L4S queue (DualPI2 for ECT(1) traffic)  
    LIST_ENTRY L4sQueue;
    UINT32 L4sQueueLength;
    UINT32 L4sQueueBytes;
    
    // DualPI2 state
    DOUBLE L4sDropProb;                // Current L4S drop probability
    DOUBLE ClassicDropProb;            // Current Classic drop probability  
    LARGE_INTEGER LastUpdate;          // Last PI update time
    UINT64 L4sMarkedBytes;             // Bytes marked in L4S queue
    UINT64 ClassicMarkedBytes;         // Bytes marked in Classic queue
    
    // Coupling between queues
    DOUBLE CouplingFactor;             // K parameter
    UINT32 TotalQueueBytes;            // Combined queue size
    
    // Statistics
    UINT64 L4sPacketsEnqueued;
    UINT64 L4sPacketsDropped;
    UINT64 L4sPacketsMarked;
    UINT64 ClassicPacketsEnqueued;
    UINT64 ClassicPacketsDropped;
    UINT64 ClassicPacketsMarked;
    
} NETQOS_DUAL_QUEUE, *PNETQOS_DUAL_QUEUE;

//
// L4S Auto-Probe state for a flow
//
typedef struct _NETQOS_L4S_PROBE_STATE {
    BOOLEAN ProbeActive;               // Whether probe is in progress
    LARGE_INTEGER ProbeStartTime;      // When probe started
    UINT32 ProbePacketsSent;           // Packets sent during probe
    UINT32 CeMarkingObserved;          // CE marks observed
    UINT32 InitialRtt;                 // RTT before probe (microseconds)
    UINT32 ProbeRtt;                   // RTT during probe
    BOOLEAN ResponsiveCongestionControl; // Detected responsive CC
    BOOLEAN L4sCompatible;             // Flow is L4S compatible
    LARGE_INTEGER WhitelistExpiry;     // When to re-probe
} NETQOS_L4S_PROBE_STATE, *PNETQOS_L4S_PROBE_STATE;

//
// Global L4S configuration
//
typedef struct _NETQOS_L4S_CONFIG {
    BOOLEAN DualQueueEnabled;          // Whether dual queue is active
    BOOLEAN AutoProbeEnabled;          // Whether auto-probe is enabled
    BOOLEAN L4sWhitelistEnabled;       // Whether to use L4S whitelist
    UINT32 ProbePacketCount;           // Packets to send during probe
    DOUBLE CeResponseThreshold;        // Required CE response rate
    DOUBLE RttReductionThreshold;      // Required RTT improvement
    
    // Known L4S endpoints (simplified whitelist)
    UINT32 L4sEndpointCount;
    UINT32 L4sEndpoints[256];          // IPv4 addresses of known L4S servers
    
} NETQOS_L4S_CONFIG, *PNETQOS_L4S_CONFIG;

static NETQOS_L4S_CONFIG g_L4sConfig = {
    .DualQueueEnabled = TRUE,
    .AutoProbeEnabled = TRUE,
    .L4sWhitelistEnabled = FALSE,
    .ProbePacketCount = L4S_PROBE_PACKETS,
    .CeResponseThreshold = L4S_CE_RESPONSE_THRESHOLD,
    .RttReductionThreshold = L4S_RTT_REDUCTION_THRESHOLD,
    .L4sEndpointCount = 0
};

//
// Initialize dual queue for a flow
//
VOID
NetQoSInitializeDualQueue(
    _Out_ PNETQOS_DUAL_QUEUE DualQueue
)
{
    RtlZeroMemory(DualQueue, sizeof(NETQOS_DUAL_QUEUE));
    
    // Initialize classic queue
    InitializeListHead(&DualQueue->ClassicQueue);
    NetQoSInitializeCobaltState(&DualQueue->ClassicCobalt, 
                               COBALT_TARGET_DEFAULT_US, 
                               COBALT_INTERVAL_DEFAULT_US);
    
    // Initialize L4S queue
    InitializeListHead(&DualQueue->L4sQueue);
    
    // Initialize DualPI2 state
    DualQueue->L4sDropProb = 0.0;
    DualQueue->ClassicDropProb = 0.0;
    DualQueue->CouplingFactor = DUALPI2_K / 1000.0; // Convert to fraction
    
    KeQuerySystemTime(&DualQueue->LastUpdate);
    
    NetQoSDbgPrint("Initialized dual queue (Classic + L4S)");
}

//
// Initialize L4S probe state for a flow
//
VOID
NetQoSInitializeL4sProbeState(
    _Out_ PNETQOS_L4S_PROBE_STATE ProbeState
)
{
    RtlZeroMemory(ProbeState, sizeof(NETQOS_L4S_PROBE_STATE));
    ProbeState->ProbeActive = FALSE;
    ProbeState->L4sCompatible = FALSE;
    ProbeState->ResponsiveCongestionControl = FALSE;
}

//
// Check if packet has ECT(1) marking (L4S capable)
//
BOOLEAN
NetQoSIsEct1Packet(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    PNET_BUFFER netBuffer;
    PUCHAR ipHeader;
    UINT8 ecnBits;
    
    netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return FALSE;
    }
    
    ipHeader = NdisGetDataBuffer(netBuffer, 20, NULL, 1, 0);
    if (ipHeader == NULL) {
        return FALSE;
    }
    
    // Check IP version
    UINT8 version = (ipHeader[0] >> 4) & 0x0F;
    
    if (version == 4) {
        // IPv4: ECN is in ToS field (byte 1, bits 0-1)
        ecnBits = ipHeader[1] & 0x03;
    } else if (version == 6) {
        // IPv6: ECN is in Traffic Class field
        UINT8 trafficClass = ((ipHeader[0] & 0x0F) << 4) | ((ipHeader[1] & 0xF0) >> 4);
        ecnBits = trafficClass & 0x03;
    } else {
        return FALSE;
    }
    
    // ECT(1) = 01 in binary
    return (ecnBits == 0x01);
}

//
// Set ECT(1) marking on packet for L4S probe
//
NTSTATUS
NetQoSSetEct1Marking(
    _Inout_ PNET_BUFFER_LIST NetBufferList
)
{
    PNET_BUFFER netBuffer;
    PUCHAR ipHeader;
    
    netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    ipHeader = NdisGetDataBuffer(netBuffer, 20, NULL, 1, 0);
    if (ipHeader == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Check IP version
    UINT8 version = (ipHeader[0] >> 4) & 0x0F;
    
    if (version == 4) {
        // IPv4: Set ECN bits to ECT(1) = 01
        ipHeader[1] = (ipHeader[1] & 0xFC) | 0x01;
        
        // Recalculate checksum
        NetQoSRecalculateIPv4Checksum(ipHeader);
        
    } else if (version == 6) {
        // IPv6: Set ECN bits in Traffic Class
        UINT8 trafficClass = ((ipHeader[0] & 0x0F) << 4) | ((ipHeader[1] & 0xF0) >> 4);
        trafficClass = (trafficClass & 0xFC) | 0x01;
        
        // Update IPv6 header
        ipHeader[0] = (ipHeader[0] & 0xF0) | ((trafficClass & 0xF0) >> 4);
        ipHeader[1] = (ipHeader[1] & 0x0F) | ((trafficClass & 0x0F) << 4);
        
    } else {
        return STATUS_NOT_SUPPORTED;
    }
    
    return STATUS_SUCCESS;
}

//
// Check if endpoint is in L4S whitelist
//
BOOLEAN
NetQoSIsL4sWhitelistedEndpoint(
    _In_ PNETQOS_FLOW_KEY FlowKey
)
{
    if (!g_L4sConfig.L4sWhitelistEnabled || FlowKey->IpVersion != 4) {
        return FALSE;
    }
    
    UINT32 dstIp = FlowKey->Address.IPv4.DstIPv4;
    
    for (UINT32 i = 0; i < g_L4sConfig.L4sEndpointCount; i++) {
        if (g_L4sConfig.L4sEndpoints[i] == dstIp) {
            return TRUE;
        }
    }
    
    return FALSE;
}

//
// Start L4S auto-probe for a flow
//
VOID
NetQoSStartL4sProbe(
    _Inout_ PNETQOS_L4S_PROBE_STATE ProbeState,
    _In_ UINT32 CurrentRtt
)
{
    if (ProbeState->ProbeActive) {
        return; // Probe already in progress
    }
    
    KeQuerySystemTime(&ProbeState->ProbeStartTime);
    ProbeState->ProbeActive = TRUE;
    ProbeState->ProbePacketsSent = 0;
    ProbeState->CeMarkingObserved = 0;
    ProbeState->InitialRtt = CurrentRtt;
    ProbeState->ProbeRtt = 0;
    
    NetQoSDbgPrint("Started L4S auto-probe (initial RTT: %u µs)", CurrentRtt);
}

//
// Update L4S probe with packet transmission
//
VOID
NetQoSUpdateL4sProbe(
    _Inout_ PNETQOS_L4S_PROBE_STATE ProbeState,
    _In_ BOOLEAN CeMarkingReceived,
    _In_ UINT32 CurrentRtt
)
{
    if (!ProbeState->ProbeActive) {
        return;
    }
    
    ProbeState->ProbePacketsSent++;
    if (CeMarkingReceived) {
        ProbeState->CeMarkingObserved++;
    }
    
    // Update RTT measurement during probe
    if (CurrentRtt > 0) {
        ProbeState->ProbeRtt = CurrentRtt;
    }
    
    // Check if probe is complete
    LARGE_INTEGER currentTime;
    KeQuerySystemTime(&currentTime);
    
    LARGE_INTEGER probeDuration;
    probeDuration.QuadPart = currentTime.QuadPart - ProbeState->ProbeStartTime.QuadPart;
    
    if (probeDuration.QuadPart >= (L4S_PROBE_DURATION_MS * 10000LL) || 
        ProbeState->ProbePacketsSent >= g_L4sConfig.ProbePacketCount) {
        
        NetQoSCompleteL4sProbe(ProbeState);
    }
}

//
// Complete L4S auto-probe and determine compatibility
//
VOID
NetQoSCompleteL4sProbe(
    _Inout_ PNETQOS_L4S_PROBE_STATE ProbeState
)
{
    DOUBLE ceResponseRate = 0.0;
    DOUBLE rttImprovement = 0.0;
    
    if (!ProbeState->ProbeActive || ProbeState->ProbePacketsSent == 0) {
        return;
    }
    
    // Calculate CE response rate
    ceResponseRate = (DOUBLE)ProbeState->CeMarkingObserved / ProbeState->ProbePacketsSent;
    
    // Calculate RTT improvement
    if (ProbeState->InitialRtt > 0 && ProbeState->ProbeRtt > 0) {
        rttImprovement = (DOUBLE)ProbeState->ProbeRtt / ProbeState->InitialRtt;
    }
    
    // Determine if congestion control is responsive
    ProbeState->ResponsiveCongestionControl = 
        (ceResponseRate >= g_L4sConfig.CeResponseThreshold) &&
        (rttImprovement <= g_L4sConfig.RttReductionThreshold);
    
    // Determine L4S compatibility
    ProbeState->L4sCompatible = ProbeState->ResponsiveCongestionControl;
    
    // Set whitelist expiry
    LARGE_INTEGER currentTime;
    KeQuerySystemTime(&currentTime);
    ProbeState->WhitelistExpiry.QuadPart = currentTime.QuadPart + (L4S_WHITELIST_TIMEOUT_SEC * 10000000LL);
    
    ProbeState->ProbeActive = FALSE;
    
    NetQoSDbgPrint("L4S probe completed: compatible=%d, CE_rate=%.2f%%, RTT_ratio=%.2f",
                   ProbeState->L4sCompatible, ceResponseRate * 100.0, rttImprovement);
    
    // Log probe result
    NetQoSEtwLogL4sProbeResult(ProbeState);
}

//
// Determine which queue to use for packet
//
NETQOS_QUEUE_SELECTION
NetQoSDetermineQueueForPacket(
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ PNETQOS_FLOW Flow,
    _Inout_ PNETQOS_L4S_PROBE_STATE ProbeState
)
{
    LARGE_INTEGER currentTime;
    
    if (!g_L4sConfig.DualQueueEnabled) {
        return NETQOS_QUEUE_CLASSIC;
    }
    
    // Check if packet already has ECT(1) marking
    if (NetQoSIsEct1Packet(NetBufferList)) {
        return NETQOS_QUEUE_L4S;
    }
    
    // Check whitelist
    if (NetQoSIsL4sWhitelistedEndpoint(&Flow->Key)) {
        return NETQOS_QUEUE_L4S;
    }
    
    // Check probe state
    KeQuerySystemTime(&currentTime);
    
    if (ProbeState->L4sCompatible && 
        currentTime.QuadPart < ProbeState->WhitelistExpiry.QuadPart) {
        // Flow is known to be L4S compatible
        return NETQOS_QUEUE_L4S;
    }
    
    // Auto-probe logic
    if (g_L4sConfig.AutoProbeEnabled && !ProbeState->ProbeActive) {
        // Check if we should start a new probe
        if (!ProbeState->L4sCompatible || 
            currentTime.QuadPart >= ProbeState->WhitelistExpiry.QuadPart) {
            
            // Start auto-probe
            NetQoSStartL4sProbe(ProbeState, 0); // RTT measurement would come from flow stats
            
            // Mark this packet for L4S probe
            NetQoSSetEct1Marking(NetBufferList);
            return NETQOS_QUEUE_L4S;
        }
    }
    
    // Default to classic queue
    return NETQOS_QUEUE_CLASSIC;
}

//
// Update DualPI2 drop probabilities
//
VOID
NetQoSUpdateDualPi2(
    _Inout_ PNETQOS_DUAL_QUEUE DualQueue
)
{
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    DOUBLE queueDelay;
    DOUBLE l4sOccupancy, classicOccupancy;
    DOUBLE alpha = DUALPI2_ALPHA / 1000.0;
    DOUBLE beta = DUALPI2_BETA / 1000.0;
    
    KeQuerySystemTime(&currentTime);
    timeDiff.QuadPart = currentTime.QuadPart - DualQueue->LastUpdate.QuadPart;
    
    // Update every TUPDATE interval
    if (timeDiff.QuadPart < (DUALPI2_TUPDATE_US * 10LL)) {
        return;
    }
    
    // Calculate queue occupancies
    l4sOccupancy = (DOUBLE)DualQueue->L4sQueueBytes;
    classicOccupancy = (DOUBLE)DualQueue->ClassicQueueBytes;
    DualQueue->TotalQueueBytes = DualQueue->L4sQueueBytes + DualQueue->ClassicQueueBytes;
    
    // Estimate queue delay (simplified)
    queueDelay = (DOUBLE)DualQueue->TotalQueueBytes / (1000000.0 / 8.0); // Assume 1Mbps for simplicity
    
    // PI controller for L4S queue
    DOUBLE l4sError = queueDelay - (DUALPI2_TARGET_DELAY_US / 1000000.0);
    DualQueue->L4sDropProb += alpha * l4sError + beta * l4sOccupancy;
    
    // Coupling term
    DOUBLE coupling = DualQueue->CouplingFactor * (classicOccupancy - l4sOccupancy);
    DualQueue->L4sDropProb += coupling;
    
    // Classic queue drop probability (based on L4S + coupling)
    DualQueue->ClassicDropProb = DualQueue->L4sDropProb * DualQueue->L4sDropProb;
    
    // Clamp probabilities
    DualQueue->L4sDropProb = max(0.0, min(DualQueue->L4sDropProb, DUALPI2_MAXP));
    DualQueue->ClassicDropProb = max(0.0, min(DualQueue->ClassicDropProb, DUALPI2_MAXP));
    
    DualQueue->LastUpdate = currentTime;
    
    NetQoSDbgPrint("DualPI2 update: L4S_prob=%.4f, Classic_prob=%.4f, delay=%.2fms",
                   DualQueue->L4sDropProb, DualQueue->ClassicDropProb, queueDelay * 1000.0);
}

//
// Enqueue packet to appropriate queue
//
NTSTATUS
NetQoSEnqueueToDualQueue(
    _Inout_ PNETQOS_DUAL_QUEUE DualQueue,
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ NETQOS_QUEUE_SELECTION QueueChoice
)
{
    PNETQOS_PACKET packet;
    UINT32 packetSize;
    BOOLEAN shouldDrop = FALSE;
    
    packetSize = NetQoSCalculatePacketSize(NetBufferList);
    
    // Update DualPI2 controller
    NetQoSUpdateDualPi2(DualQueue);
    
    // Check for probabilistic dropping
    UINT32 random = RtlRandomEx(&g_RandomSeed) % 10000; // 0-9999
    
    if (QueueChoice == NETQOS_QUEUE_L4S) {
        // L4S queue
        UINT32 dropThreshold = (UINT32)(DualQueue->L4sDropProb * 10000);
        shouldDrop = (random < dropThreshold);
        
        if (!shouldDrop && DualQueue->L4sQueueBytes < DUALPI2_QUEUE_THRESHOLD) {
            // Enqueue to L4S queue
            packet = NetQoSCreatePacketDescriptor(NetBufferList, packetSize);
            if (packet != NULL) {
                InsertTailList(&DualQueue->L4sQueue, &packet->ListEntry);
                DualQueue->L4sQueueLength++;
                DualQueue->L4sQueueBytes += packetSize;
                DualQueue->L4sPacketsEnqueued++;
                return STATUS_SUCCESS;
            }
        } else {
            // Drop or mark with CE
            if (NetQoSMarkPacketECN(NetBufferList) == STATUS_SUCCESS) {
                DualQueue->L4sPacketsMarked++;
                DualQueue->L4sMarkedBytes += packetSize;
                // Still enqueue the marked packet
                packet = NetQoSCreatePacketDescriptor(NetBufferList, packetSize);
                if (packet != NULL) {
                    InsertTailList(&DualQueue->L4sQueue, &packet->ListEntry);
                    DualQueue->L4sQueueLength++;
                    DualQueue->L4sQueueBytes += packetSize;
                    DualQueue->L4sPacketsEnqueued++;
                    return STATUS_SUCCESS;
                }
            } else {
                DualQueue->L4sPacketsDropped++;
                return STATUS_INSUFFICIENT_RESOURCES;
            }
        }
    } else {
        // Classic queue - use COBALT
        BOOLEAN cobaltDrop = NetQoSCobaltShouldDrop(NULL, (LARGE_INTEGER){0}, FALSE); // Simplified
        
        if (!cobaltDrop && DualQueue->ClassicQueueBytes < DUALPI2_QUEUE_THRESHOLD) {
            packet = NetQoSCreatePacketDescriptor(NetBufferList, packetSize);
            if (packet != NULL) {
                InsertTailList(&DualQueue->ClassicQueue, &packet->ListEntry);
                DualQueue->ClassicQueueLength++;
                DualQueue->ClassicQueueBytes += packetSize;
                DualQueue->ClassicPacketsEnqueued++;
                return STATUS_SUCCESS;
            }
        } else {
            DualQueue->ClassicPacketsDropped++;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    
    return STATUS_INSUFFICIENT_RESOURCES;
}

//
// Dequeue packet from dual queue (round-robin between queues)
//
PNET_BUFFER_LIST
NetQoSDequeueFromDualQueue(
    _Inout_ PNETQOS_DUAL_QUEUE DualQueue,
    _Out_ PNETQOS_QUEUE_SELECTION* QueueUsed
)
{
    PLIST_ENTRY entry;
    PNETQOS_PACKET packet;
    PNET_BUFFER_LIST nbl;
    static BOOLEAN preferL4s = TRUE; // Simple round-robin
    
    *QueueUsed = NETQOS_QUEUE_CLASSIC;
    
    // Try L4S queue first (if preferred)
    if (preferL4s && !IsListEmpty(&DualQueue->L4sQueue)) {
        entry = RemoveHeadList(&DualQueue->L4sQueue);
        packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
        
        DualQueue->L4sQueueLength--;
        DualQueue->L4sQueueBytes -= packet->PacketSize;
        
        nbl = packet->NetBufferList;
        ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
        
        *QueueUsed = NETQOS_QUEUE_L4S;
        preferL4s = FALSE; // Alternate next time
        return nbl;
    }
    
    // Try Classic queue
    if (!IsListEmpty(&DualQueue->ClassicQueue)) {
        entry = RemoveHeadList(&DualQueue->ClassicQueue);
        packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
        
        DualQueue->ClassicQueueLength--;
        DualQueue->ClassicQueueBytes -= packet->PacketSize;
        
        nbl = packet->NetBufferList;
        ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
        
        *QueueUsed = NETQOS_QUEUE_CLASSIC;
        preferL4s = TRUE; // Try L4S next time
        return nbl;
    }
    
    // Try L4S queue as fallback
    if (!IsListEmpty(&DualQueue->L4sQueue)) {
        entry = RemoveHeadList(&DualQueue->L4sQueue);
        packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
        
        DualQueue->L4sQueueLength--;
        DualQueue->L4sQueueBytes -= packet->PacketSize;
        
        nbl = packet->NetBufferList;
        ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
        
        *QueueUsed = NETQOS_QUEUE_L4S;
        return nbl;
    }
    
    return NULL; // Both queues empty
}

//
// Configure L4S dual queue settings
//
NTSTATUS
NetQoSConfigureL4sDualQueue(
    _In_ BOOLEAN EnableDualQueue,
    _In_ BOOLEAN EnableAutoProbe,
    _In_ DOUBLE CeResponseThreshold,
    _In_ DOUBLE RttReductionThreshold
)
{
    g_L4sConfig.DualQueueEnabled = EnableDualQueue;
    g_L4sConfig.AutoProbeEnabled = EnableAutoProbe;
    g_L4sConfig.CeResponseThreshold = CeResponseThreshold;
    g_L4sConfig.RttReductionThreshold = RttReductionThreshold;
    
    NetQoSDbgPrint("L4S dual queue configured: enabled=%d, auto_probe=%d, CE_threshold=%.2f, RTT_threshold=%.2f",
                   EnableDualQueue, EnableAutoProbe, CeResponseThreshold, RttReductionThreshold);
    
    return STATUS_SUCCESS;
}

//
// Add endpoint to L4S whitelist
//
NTSTATUS
NetQoSAddL4sWhitelistEndpoint(
    _In_ UINT32 IpAddress
)
{
    if (g_L4sConfig.L4sEndpointCount >= ARRAYSIZE(g_L4sConfig.L4sEndpoints)) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    g_L4sConfig.L4sEndpoints[g_L4sConfig.L4sEndpointCount++] = IpAddress;
    
    NetQoSDbgPrint("Added L4S whitelist endpoint: %u.%u.%u.%u",
                   (IpAddress >> 24) & 0xFF, (IpAddress >> 16) & 0xFF,
                   (IpAddress >> 8) & 0xFF, IpAddress & 0xFF);
    
    return STATUS_SUCCESS;
}

//
// Helper function to create packet descriptor
//
PNETQOS_PACKET
NetQoSCreatePacketDescriptor(
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ UINT32 PacketSize
)
{
    PNETQOS_PACKET packet = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(NETQOS_PACKET),
        NETQOS_TAG_PACKET);
    
    if (packet != NULL) {
        packet->NetBufferList = NetBufferList;
        packet->PacketSize = PacketSize;
        KeQuerySystemTime(&packet->EnqueueTime);
        packet->Priority = NetQoSExtractDscpPriority(NetBufferList);
    }
    
    return packet;
}
