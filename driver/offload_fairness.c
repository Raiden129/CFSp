//
// NetQoS Driver - Offload-Aware Fairness Implementation
// Virtual segmentation of LSO packets for fair scheduling and accounting
// Only segments in software when shaper is active and flow is elephant
//

#include "netqos_common.h"

//
// Offload fairness constants
//
#define OFFLOAD_ELEPHANT_THRESHOLD      (1024 * 1024)   // 1MB per second to be elephant
#define OFFLOAD_VIRTUAL_SEGMENT_SIZE    1514            // Virtual MSS for fairness
#define OFFLOAD_MAX_SEGMENTS_PER_LSO    64              // Maximum segments per LSO packet
#define OFFLOAD_CHECKPOINT_INTERVAL     1000000         // 1 second in 100ns units

//
// LSO packet descriptor for virtual segmentation
//
typedef struct _NETQOS_LSO_DESCRIPTOR {
    PNET_BUFFER_LIST OriginalNbl;      // Original LSO packet
    UINT32 PayloadLength;              // Total payload size
    UINT32 VirtualSegments;            // Number of virtual segments
    UINT32 SegmentSize;                // Size per segment
    UINT32 ProcessedSegments;          // Segments already processed
    BOOLEAN IsElephantFlow;            // Whether this flow is elephant
    BOOLEAN ShaperActive;              // Whether shaper is limiting this flow
} NETQOS_LSO_DESCRIPTOR, *PNETQOS_LSO_DESCRIPTOR;

//
// Per-flow offload state tracking
//
typedef struct _NETQOS_OFFLOAD_STATE {
    // Throughput tracking for elephant detection
    UINT64 BytesSentLastSecond;
    LARGE_INTEGER LastThroughputCheck;
    BOOLEAN IsElephantFlow;
    
    // Offload capability tracking
    BOOLEAN TsoEnabled;
    BOOLEAN RscEnabled;
    BOOLEAN ChecksumOffloadEnabled;
    
    // Virtual segmentation state
    UINT32 VirtualDeficit;             // Deficit in virtual segments
    UINT32 VirtualQuantum;             // Quantum in virtual segments
    
    // Fairness statistics
    UINT64 TotalVirtualSegments;
    UINT64 ActualPacketsSent;
    UINT64 BytesSentWithOffload;
    UINT64 BytesSentWithoutOffload;
    
} NETQOS_OFFLOAD_STATE, *PNETQOS_OFFLOAD_STATE;

//
// Global offload configuration
//
typedef struct _NETQOS_OFFLOAD_CONFIG {
    BOOLEAN OffloadAwareFairnessEnabled;
    BOOLEAN ForceSegmentationForElephants;
    BOOLEAN PreserveOffloadsForMice;
    UINT32 ElephantThreshold;
    UINT32 VirtualSegmentSize;
} NETQOS_OFFLOAD_CONFIG, *PNETQOS_OFFLOAD_CONFIG;

static NETQOS_OFFLOAD_CONFIG g_OffloadConfig = {
    .OffloadAwareFairnessEnabled = TRUE,
    .ForceSegmentationForElephants = FALSE,  // Start conservative
    .PreserveOffloadsForMice = TRUE,
    .ElephantThreshold = OFFLOAD_ELEPHANT_THRESHOLD,
    .VirtualSegmentSize = OFFLOAD_VIRTUAL_SEGMENT_SIZE
};

//
// Initialize offload state for a flow
//
VOID
NetQoSInitializeOffloadState(
    _Out_ PNETQOS_OFFLOAD_STATE OffloadState
)
{
    RtlZeroMemory(OffloadState, sizeof(NETQOS_OFFLOAD_STATE));
    
    OffloadState->TsoEnabled = TRUE;        // Assume enabled until detected otherwise
    OffloadState->RscEnabled = TRUE;
    OffloadState->ChecksumOffloadEnabled = TRUE;
    OffloadState->IsElephantFlow = FALSE;
    OffloadState->VirtualQuantum = g_OffloadConfig.VirtualSegmentSize;
    
    KeQuerySystemTime(&OffloadState->LastThroughputCheck);
    
    NetQoSDbgPrint("Initialized offload state for flow");
}

//
// Detect if packet is LSO (Large Send Offload)
//
BOOLEAN
NetQoSIsLsoPacket(
    _In_ PNET_BUFFER_LIST NetBufferList,
    _Out_opt_ PUINT32 PayloadLength,
    _Out_opt_ PUINT32 Mss
)
{
    PNDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO lsoInfo;
    
    // Check for LSO v1
    lsoInfo = (PNDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO)
        &NET_BUFFER_LIST_INFO(NetBufferList, TcpLargeSendNetBufferListInfo);
    
    if (lsoInfo->Value != 0 && lsoInfo->LsoV1Transmit.MSS > 0) {
        if (PayloadLength) {
            *PayloadLength = lsoInfo->LsoV1Transmit.TcpPayload;
        }
        if (Mss) {
            *Mss = lsoInfo->LsoV1Transmit.MSS;
        }
        return TRUE;
    }
    
    // Check for LSO v2
    PNDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO lsoV2Info;
    lsoV2Info = (PNDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO)
        &NET_BUFFER_LIST_INFO(NetBufferList, TcpLargeSendNetBufferListInfo);
    
    if (lsoV2Info->Value != 0 && lsoV2Info->LsoV2Transmit.MSS > 0) {
        if (PayloadLength) {
            *PayloadLength = lsoV2Info->LsoV2Transmit.TcpPayload;
        }
        if (Mss) {
            *Mss = lsoV2Info->LsoV2Transmit.MSS;
        }
        return TRUE;
    }
    
    return FALSE;
}

//
// Detect if packet is RSC (Receive Side Coalescing)
//
BOOLEAN
NetQoSIsRscPacket(
    _In_ PNET_BUFFER_LIST NetBufferList,
    _Out_opt_ PUINT32 CoalescedSegments
)
{
    PNDIS_RSC_NBL_INFO rscInfo;
    
    rscInfo = (PNDIS_RSC_NBL_INFO)
        &NET_BUFFER_LIST_INFO(NetBufferList, TcpRecvSegCoalesceInfo);
    
    if (rscInfo->Value != 0 && rscInfo->CoalescedSegCount > 1) {
        if (CoalescedSegments) {
            *CoalescedSegments = rscInfo->CoalescedSegCount;
        }
        return TRUE;
    }
    
    return FALSE;
}

//
// Update flow throughput tracking for elephant detection
//
VOID
NetQoSUpdateFlowThroughput(
    _Inout_ PNETQOS_OFFLOAD_STATE OffloadState,
    _In_ UINT32 PacketSize
)
{
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    
    KeQuerySystemTime(&currentTime);
    timeDiff.QuadPart = currentTime.QuadPart - OffloadState->LastThroughputCheck.QuadPart;
    
    // Update every second
    if (timeDiff.QuadPart >= OFFLOAD_CHECKPOINT_INTERVAL) {
        // Check if flow qualifies as elephant
        BOOLEAN wasElephant = OffloadState->IsElephantFlow;
        OffloadState->IsElephantFlow = 
            (OffloadState->BytesSentLastSecond >= g_OffloadConfig.ElephantThreshold);
        
        if (OffloadState->IsElephantFlow != wasElephant) {
            NetQoSDbgPrint("Flow elephant status changed: %s (throughput: %llu bytes/s)",
                           OffloadState->IsElephantFlow ? "elephant" : "mouse",
                           OffloadState->BytesSentLastSecond);
        }
        
        // Reset counters
        OffloadState->BytesSentLastSecond = PacketSize;
        OffloadState->LastThroughputCheck = currentTime;
    } else {
        OffloadState->BytesSentLastSecond += PacketSize;
    }
}

//
// Create virtual LSO descriptor for fair scheduling
//
NTSTATUS
NetQoSCreateLsoDescriptor(
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ BOOLEAN IsElephantFlow,
    _In_ BOOLEAN ShaperActive,
    _Out_ PNETQOS_LSO_DESCRIPTOR* LsoDescriptor
)
{
    PNETQOS_LSO_DESCRIPTOR descriptor;
    UINT32 payloadLength = 0;
    UINT32 mss = 0;
    
    if (!NetQoSIsLsoPacket(NetBufferList, &payloadLength, &mss)) {
        *LsoDescriptor = NULL;
        return STATUS_NOT_APPLICABLE;
    }
    
    descriptor = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(NETQOS_LSO_DESCRIPTOR),
        NETQOS_TAG_GENERAL);
    
    if (descriptor == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    descriptor->OriginalNbl = NetBufferList;
    descriptor->PayloadLength = payloadLength;
    descriptor->SegmentSize = mss > 0 ? mss : g_OffloadConfig.VirtualSegmentSize;
    descriptor->VirtualSegments = (payloadLength + descriptor->SegmentSize - 1) / descriptor->SegmentSize;
    descriptor->ProcessedSegments = 0;
    descriptor->IsElephantFlow = IsElephantFlow;
    descriptor->ShaperActive = ShaperActive;
    
    // Cap the number of virtual segments
    if (descriptor->VirtualSegments > OFFLOAD_MAX_SEGMENTS_PER_LSO) {
        descriptor->VirtualSegments = OFFLOAD_MAX_SEGMENTS_PER_LSO;
        descriptor->SegmentSize = payloadLength / descriptor->VirtualSegments;
    }
    
    *LsoDescriptor = descriptor;
    
    NetQoSDbgPrint("Created LSO descriptor: %u bytes -> %u virtual segments (%u bytes each)",
                   payloadLength, descriptor->VirtualSegments, descriptor->SegmentSize);
    
    return STATUS_SUCCESS;
}

//
// Process virtual segments from LSO packet for fair scheduling
//
UINT32
NetQoSProcessVirtualSegments(
    _Inout_ PNETQOS_LSO_DESCRIPTOR LsoDescriptor,
    _Inout_ PNETQOS_OFFLOAD_STATE OffloadState,
    _In_ UINT32 AvailableDeficit
)
{
    UINT32 segmentsToProcess;
    UINT32 deficitUsed = 0;
    
    if (LsoDescriptor->ProcessedSegments >= LsoDescriptor->VirtualSegments) {
        return 0; // All segments processed
    }
    
    // Calculate how many segments we can process with available deficit
    UINT32 remainingSegments = LsoDescriptor->VirtualSegments - LsoDescriptor->ProcessedSegments;
    segmentsToProcess = min(remainingSegments, AvailableDeficit / LsoDescriptor->SegmentSize);
    
    if (segmentsToProcess == 0) {
        return 0; // Not enough deficit
    }
    
    // "Process" the virtual segments
    LsoDescriptor->ProcessedSegments += segmentsToProcess;
    deficitUsed = segmentsToProcess * LsoDescriptor->SegmentSize;
    
    // Update statistics
    OffloadState->TotalVirtualSegments += segmentsToProcess;
    
    NetQoSDbgPrint("Processed %u virtual segments (%u bytes deficit used)",
                   segmentsToProcess, deficitUsed);
    
    return deficitUsed;
}

//
// Determine if packet should be software segmented
//
BOOLEAN
NetQoSShouldSegmentPacket(
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ PNETQOS_FLOW Flow,
    _In_ BOOLEAN ShaperActive
)
{
    PNETQOS_OFFLOAD_STATE offloadState = &Flow->OffloadState;
    UINT32 payloadLength = 0;
    
    // Only consider LSO packets
    if (!NetQoSIsLsoPacket(NetBufferList, &payloadLength, NULL)) {
        return FALSE;
    }
    
    // Never segment if offload-aware fairness is disabled
    if (!g_OffloadConfig.OffloadAwareFairnessEnabled) {
        return FALSE;
    }
    
    // Preserve offloads for mouse flows if configured
    if (g_OffloadConfig.PreserveOffloadsForMice && !offloadState->IsElephantFlow) {
        return FALSE;
    }
    
    // Only segment elephants when shaper is active and forcing segmentation
    if (g_OffloadConfig.ForceSegmentationForElephants && 
        offloadState->IsElephantFlow && 
        ShaperActive) {
        return TRUE;
    }
    
    return FALSE;
}

//
// Perform software segmentation of LSO packet
//
NTSTATUS
NetQoSSegmentLsoPacket(
    _In_ PNET_BUFFER_LIST OriginalNbl,
    _In_ UINT32 MaxSegmentSize,
    _Out_ PNET_BUFFER_LIST* SegmentedNbls,
    _Out_ PUINT32 SegmentCount
)
{
    NTSTATUS status = STATUS_SUCCESS;
    PNET_BUFFER originalNetBuffer;
    PUCHAR originalData;
    UINT32 originalDataLength;
    UINT32 headerLength;
    UINT32 payloadLength;
    UINT32 segments = 0;
    PNET_BUFFER_LIST currentNbl = NULL;
    PNET_BUFFER_LIST firstNbl = NULL;
    PNET_BUFFER_LIST lastNbl = NULL;
    
    *SegmentedNbls = NULL;
    *SegmentCount = 0;
    
    originalNetBuffer = NET_BUFFER_LIST_FIRST_NB(OriginalNbl);
    if (originalNetBuffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    originalDataLength = NET_BUFFER_DATA_LENGTH(originalNetBuffer);
    
    // Get the original data
    originalData = NdisGetDataBuffer(originalNetBuffer, originalDataLength, NULL, 1, 0);
    if (originalData == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Parse headers to find payload start
    // This is simplified - production would need full TCP/IP parsing
    headerLength = 54; // Assume Ethernet + IP + TCP headers (simplified)
    if (headerLength >= originalDataLength) {
        return STATUS_INVALID_PARAMETER;
    }
    
    payloadLength = originalDataLength - headerLength;
    
    // Create segments
    UINT32 offset = 0;
    while (offset < payloadLength) {
        UINT32 segmentPayloadSize = min(MaxSegmentSize, payloadLength - offset);
        UINT32 segmentTotalSize = headerLength + segmentPayloadSize;
        
        // Allocate new NBL for this segment
        status = FwpsAllocateNetBufferAndNetBufferList(
            g_NetBufferListPool,
            0,
            0,
            NULL,
            0,
            segmentTotalSize,
            &currentNbl,
            NULL);
        
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("Failed to allocate NBL for segment: 0x%08X", status);
            goto Cleanup;
        }
        
        // Copy header + segment payload
        PNET_BUFFER segmentNetBuffer = NET_BUFFER_LIST_FIRST_NB(currentNbl);
        PUCHAR segmentData = NdisGetDataBuffer(segmentNetBuffer, segmentTotalSize, NULL, 1, 0);
        
        if (segmentData == NULL) {
            FwpsFreeNetBufferList(currentNbl);
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto Cleanup;
        }
        
        // Copy header
        RtlCopyMemory(segmentData, originalData, headerLength);
        
        // Copy payload segment
        RtlCopyMemory(segmentData + headerLength, 
                     originalData + headerLength + offset, 
                     segmentPayloadSize);
        
        // Update TCP sequence numbers (simplified)
        // Production would need proper TCP header manipulation
        
        // Chain the NBLs
        if (firstNbl == NULL) {
            firstNbl = currentNbl;
            lastNbl = currentNbl;
        } else {
            NET_BUFFER_LIST_NEXT_NBL(lastNbl) = currentNbl;
            lastNbl = currentNbl;
        }
        
        segments++;
        offset += segmentPayloadSize;
    }
    
    *SegmentedNbls = firstNbl;
    *SegmentCount = segments;
    
    NetQoSDbgPrint("Segmented LSO packet: %u bytes -> %u segments", 
                   originalDataLength, segments);
    
    return STATUS_SUCCESS;
    
Cleanup:
    // Free any allocated NBLs on failure
    while (firstNbl != NULL) {
        PNET_BUFFER_LIST nextNbl = NET_BUFFER_LIST_NEXT_NBL(firstNbl);
        FwpsFreeNetBufferList(firstNbl);
        firstNbl = nextNbl;
    }
    
    return status;
}

//
// Apply offload-aware fairness to packet
//
NETQOS_OFFLOAD_ACTION
NetQoSApplyOffloadFairness(
    _In_ PNET_BUFFER_LIST NetBufferList,
    _Inout_ PNETQOS_FLOW Flow,
    _In_ BOOLEAN ShaperActive,
    _Out_opt_ PNET_BUFFER_LIST* ProcessedNbl,
    _Out_ PUINT32 VirtualDeficitUsed
)
{
    PNETQOS_OFFLOAD_STATE offloadState = &Flow->OffloadState;
    UINT32 packetSize = NetQoSCalculatePacketSize(NetBufferList);
    NETQOS_OFFLOAD_ACTION action = NETQOS_OFFLOAD_FORWARD_ORIGINAL;
    
    *VirtualDeficitUsed = 0;
    if (ProcessedNbl) {
        *ProcessedNbl = NULL;
    }
    
    // Update throughput tracking
    NetQoSUpdateFlowThroughput(offloadState, packetSize);
    
    // Handle LSO packets with virtual segmentation
    PNETQOS_LSO_DESCRIPTOR lsoDescriptor = NULL;
    NTSTATUS status = NetQoSCreateLsoDescriptor(NetBufferList, 
                                               offloadState->IsElephantFlow,
                                               ShaperActive,
                                               &lsoDescriptor);
    
    if (NT_SUCCESS(status) && lsoDescriptor != NULL) {
        // This is an LSO packet - apply virtual segmentation for fairness
        
        if (NetQoSShouldSegmentPacket(NetBufferList, Flow, ShaperActive)) {
            // Software segmentation required
            PNET_BUFFER_LIST segmentedNbls = NULL;
            UINT32 segmentCount = 0;
            
            status = NetQoSSegmentLsoPacket(NetBufferList, 
                                          g_OffloadConfig.VirtualSegmentSize,
                                          &segmentedNbls,
                                          &segmentCount);
            
            if (NT_SUCCESS(status)) {
                if (ProcessedNbl) {
                    *ProcessedNbl = segmentedNbls;
                }
                *VirtualDeficitUsed = segmentCount * g_OffloadConfig.VirtualSegmentSize;
                action = NETQOS_OFFLOAD_FORWARD_SEGMENTED;
                offloadState->BytesSentWithoutOffload += packetSize;
                
                NetQoSDbgPrint("Segmented elephant flow LSO packet into %u segments", segmentCount);
            } else {
                // Segmentation failed, fall back to virtual processing
                *VirtualDeficitUsed = NetQoSProcessVirtualSegments(lsoDescriptor, 
                                                                 offloadState,
                                                                 Flow->Deficit);
                action = NETQOS_OFFLOAD_FORWARD_ORIGINAL;
                offloadState->BytesSentWithOffload += packetSize;
            }
        } else {
            // Virtual segmentation only (preserve offload)
            *VirtualDeficitUsed = NetQoSProcessVirtualSegments(lsoDescriptor,
                                                             offloadState, 
                                                             Flow->Deficit);
            action = NETQOS_OFFLOAD_FORWARD_ORIGINAL;
            offloadState->BytesSentWithOffload += packetSize;
        }
        
        ExFreePoolWithTag(lsoDescriptor, NETQOS_TAG_GENERAL);
    } else {
        // Regular packet - normal processing
        *VirtualDeficitUsed = packetSize;
        action = NETQOS_OFFLOAD_FORWARD_ORIGINAL;
        
        // Track whether this used offload
        if (NET_BUFFER_LIST_INFO(NetBufferList, TcpLargeSendNetBufferListInfo) != 0 ||
            NET_BUFFER_LIST_INFO(NetBufferList, TcpRecvSegCoalesceInfo) != 0) {
            offloadState->BytesSentWithOffload += packetSize;
        } else {
            offloadState->BytesSentWithoutOffload += packetSize;
        }
    }
    
    return action;
}

//
// Get offload statistics for monitoring
//
VOID
NetQoSGetOffloadStats(
    _In_ PNETQOS_FLOW Flow,
    _Out_ PNETQOS_OFFLOAD_STATS Stats
)
{
    PNETQOS_OFFLOAD_STATE offloadState = &Flow->OffloadState;
    
    Stats->IsElephantFlow = offloadState->IsElephantFlow;
    Stats->TsoEnabled = offloadState->TsoEnabled;
    Stats->RscEnabled = offloadState->RscEnabled;
    Stats->ChecksumOffloadEnabled = offloadState->ChecksumOffloadEnabled;
    Stats->TotalVirtualSegments = offloadState->TotalVirtualSegments;
    Stats->ActualPacketsSent = offloadState->ActualPacketsSent;
    Stats->BytesSentWithOffload = offloadState->BytesSentWithOffload;
    Stats->BytesSentWithoutOffload = offloadState->BytesSentWithoutOffload;
    Stats->BytesSentLastSecond = offloadState->BytesSentLastSecond;
    Stats->VirtualDeficit = offloadState->VirtualDeficit;
    Stats->VirtualQuantum = offloadState->VirtualQuantum;
}

//
// Configure offload fairness settings
//
NTSTATUS
NetQoSConfigureOffloadFairness(
    _In_ BOOLEAN EnableOffloadAwareFairness,
    _In_ BOOLEAN ForceSegmentationForElephants,
    _In_ BOOLEAN PreserveOffloadsForMice,
    _In_ UINT32 ElephantThreshold
)
{
    g_OffloadConfig.OffloadAwareFairnessEnabled = EnableOffloadAwareFairness;
    g_OffloadConfig.ForceSegmentationForElephants = ForceSegmentationForElephants;
    g_OffloadConfig.PreserveOffloadsForMice = PreserveOffloadsForMice;
    g_OffloadConfig.ElephantThreshold = ElephantThreshold;
    
    NetQoSDbgPrint("Updated offload fairness config: enabled=%d, force_segment=%d, preserve_mice=%d, threshold=%u",
                   EnableOffloadAwareFairness, ForceSegmentationForElephants, 
                   PreserveOffloadsForMice, ElephantThreshold);
    
    return STATUS_SUCCESS;
}
