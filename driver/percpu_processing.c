//
// NetQoS Driver - Per-CPU Processing and RSS-based Flow Sharding
// High-performance packet processing with CPU affinity and lock-free operations
//

#include "netqos_common.h"

//
// Constants for per-CPU processing
//
#define PERCPU_RING_SIZE                4096        // Power of 2 for fast modulo
#define PERCPU_FLOW_CLEANUP_INTERVAL    5000000     // 5 seconds in 100ns units
#define PERCPU_QUANTUM_RESET_INTERVAL   1000000     // 1 second in 100ns units
#define RSS_HASH_MULTIPLIER             0x9E3779B9  // Golden ratio for hash distribution

//
// Initialize per-CPU data structures
//
NTSTATUS
NetQoSInitializePerCpuData(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NTSTATUS status;
    
    NetQoSDbgPrint("Initializing per-CPU data for %lu processors", 
                   DriverContext->ProcessorCount);
    
    for (ULONG cpu = 0; cpu < DriverContext->ProcessorCount; cpu++) {
        PNETQOS_PERCPU_DATA perCpuData = &DriverContext->PerCpuData[cpu];
        
        // Initialize CPU number and RSS hash base
        perCpuData->CpuNumber = cpu;
        perCpuData->RssHash = cpu * RSS_HASH_MULTIPLIER;
        
        // Initialize lock-free rings
        status = NetQoSInitializeLockFreeRing(&perCpuData->IngressRing, PERCPU_RING_SIZE);
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("Failed to initialize ingress ring for CPU %lu: 0x%08X", cpu, status);
            goto Cleanup;
        }
        
        status = NetQoSInitializeLockFreeRing(&perCpuData->EgressRing, PERCPU_RING_SIZE);
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("Failed to initialize egress ring for CPU %lu: 0x%08X", cpu, status);
            NetQoSCleanupLockFreeRing(&perCpuData->IngressRing);
            goto Cleanup;
        }
        
        // Initialize per-CPU flow table
        KeInitializeSpinLock(&perCpuData->FlowTable.Lock);
        InitializeListHead(&perCpuData->FlowTable.ActiveFlows);
        InitializeListHead(&perCpuData->FlowTable.IdleFlows);
        perCpuData->FlowTable.ActiveFlowCount = 0;
        perCpuData->FlowTable.TotalFlowCount = 0;
        KeQuerySystemTime(&perCpuData->FlowTable.LastCleanup);
        
        // Initialize DRR state
        perCpuData->LastServedFlow = 0;
        KeQuerySystemTime(&perCpuData->QuantumResetTime);
        
        // Clear statistics
        perCpuData->PacketsProcessed = 0;
        perCpuData->PacketsDropped = 0;
        perCpuData->BytesProcessed = 0;
        perCpuData->CyclesSpent = 0;
        perCpuData->FastPathHits = 0;
        perCpuData->SlowPathHits = 0;
        perCpuData->CacheHits = 0;
        perCpuData->CacheMisses = 0;
        perCpuData->LockContentions = 0;
        
        perCpuData->BatchCount = 0;
        
        NetQoSDbgPrint("Initialized per-CPU data for CPU %lu", cpu);
    }
    
    return STATUS_SUCCESS;
    
Cleanup:
    // Clean up any initialized CPUs
    for (ULONG i = 0; i < cpu; i++) {
        PNETQOS_PERCPU_DATA perCpuData = &DriverContext->PerCpuData[i];
        NetQoSCleanupLockFreeRing(&perCpuData->IngressRing);
        NetQoSCleanupLockFreeRing(&perCpuData->EgressRing);
    }
    
    return status;
}

//
// Cleanup per-CPU data structures
//
VOID
NetQoSCleanupPerCpuData(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NetQoSDbgPrint("Cleaning up per-CPU data");
    
    for (ULONG cpu = 0; cpu < DriverContext->ProcessorCount; cpu++) {
        PNETQOS_PERCPU_DATA perCpuData = &DriverContext->PerCpuData[cpu];
        
        // Clean up rings
        NetQoSCleanupLockFreeRing(&perCpuData->IngressRing);
        NetQoSCleanupLockFreeRing(&perCpuData->EgressRing);
        
        // Clean up per-CPU flows
        NetQoSCleanupPerCpuFlows(perCpuData);
    }
}

//
// Get CPU number for flow based on RSS hash
//
FORCEINLINE
UINT32
NetQoSGetFlowCpu(
    _In_ PNETQOS_FLOW_KEY FlowKey,
    _In_ UINT32 ProcessorCount
)
{
    // Use the existing flow hash for CPU selection
    UINT32 hash = NetQoSHashFlowKey(FlowKey);
    return hash % ProcessorCount;
}

//
// Add flow to per-CPU flow table
//
NTSTATUS
NetQoSAddFlowToPerCpu(
    _In_ PNETQOS_PERCPU_DATA PerCpuData,
    _In_ PNETQOS_FLOW Flow
)
{
    KIRQL oldIrql;
    LARGE_INTEGER currentTime;
    
    KeQuerySystemTime(&currentTime);
    KeAcquireSpinLock(&PerCpuData->FlowTable.Lock, &oldIrql);
    
    // Add to active flows list initially
    InsertTailList(&PerCpuData->FlowTable.ActiveFlows, &Flow->PerCpuListEntry);
    PerCpuData->FlowTable.ActiveFlowCount++;
    PerCpuData->FlowTable.TotalFlowCount++;
    Flow->AssignedCpu = PerCpuData->CpuNumber;
    Flow->LastCpuActivity = currentTime;
    
    KeReleaseSpinLock(&PerCpuData->FlowTable.Lock, oldIrql);
    
    NetQoSDbgPrint("Added flow to CPU %u (active: %u, total: %u)", 
                   PerCpuData->CpuNumber, 
                   PerCpuData->FlowTable.ActiveFlowCount,
                   PerCpuData->FlowTable.TotalFlowCount);
    
    return STATUS_SUCCESS;
}

//
// Remove flow from per-CPU flow table
//
VOID
NetQoSRemoveFlowFromPerCpu(
    _In_ PNETQOS_PERCPU_DATA PerCpuData,
    _In_ PNETQOS_FLOW Flow
)
{
    KIRQL oldIrql;
    
    KeAcquireSpinLock(&PerCpuData->FlowTable.Lock, &oldIrql);
    
    RemoveEntryList(&Flow->PerCpuListEntry);
    
    if (Flow->IsActive) {
        PerCpuData->FlowTable.ActiveFlowCount--;
    }
    PerCpuData->FlowTable.TotalFlowCount--;
    
    KeReleaseSpinLock(&PerCpuData->FlowTable.Lock, oldIrql);
    
    NetQoSDbgPrint("Removed flow from CPU %u (active: %u, total: %u)", 
                   PerCpuData->CpuNumber, 
                   PerCpuData->FlowTable.ActiveFlowCount,
                   PerCpuData->FlowTable.TotalFlowCount);
}

//
// Move flow between active and idle lists
//
VOID
NetQoSUpdateFlowActivity(
    _In_ PNETQOS_PERCPU_DATA PerCpuData,
    _In_ PNETQOS_FLOW Flow,
    _In_ BOOLEAN IsActive
)
{
    KIRQL oldIrql;
    LARGE_INTEGER currentTime;
    
    if (Flow->IsActive == IsActive) {
        return; // No change needed
    }
    
    KeQuerySystemTime(&currentTime);
    KeAcquireSpinLock(&PerCpuData->FlowTable.Lock, &oldIrql);
    
    // Remove from current list
    RemoveEntryList(&Flow->PerCpuListEntry);
    
    if (IsActive) {
        // Move to active list
        InsertTailList(&PerCpuData->FlowTable.ActiveFlows, &Flow->PerCpuListEntry);
        if (!Flow->IsActive) {
            PerCpuData->FlowTable.ActiveFlowCount++;
        }
        Flow->IsActive = TRUE;
        Flow->LastCpuActivity = currentTime;
    } else {
        // Move to idle list
        InsertTailList(&PerCpuData->FlowTable.IdleFlows, &Flow->PerCpuListEntry);
        if (Flow->IsActive) {
            PerCpuData->FlowTable.ActiveFlowCount--;
        }
        Flow->IsActive = FALSE;
    }
    
    KeReleaseSpinLock(&PerCpuData->FlowTable.Lock, oldIrql);
}

//
// Per-CPU DRR scheduler
//
PNET_BUFFER_LIST
NetQoSPerCpuDrrScheduler(
    _In_ PNETQOS_PERCPU_DATA PerCpuData,
    _Out_ PNETQOS_FLOW* SelectedFlow
)
{
    KIRQL oldIrql;
    PLIST_ENTRY entry;
    PNETQOS_FLOW flow;
    PNET_BUFFER_LIST nbl = NULL;
    UINT32 flowsChecked = 0;
    UINT32 maxFlowsToCheck;
    LARGE_INTEGER currentTime;
    
    *SelectedFlow = NULL;
    
    KeQuerySystemTime(&currentTime);
    KeAcquireSpinLock(&PerCpuData->FlowTable.Lock, &oldIrql);
    
    maxFlowsToCheck = min(PerCpuData->FlowTable.ActiveFlowCount, NETQOS_BATCH_SIZE * 2);
    
    if (maxFlowsToCheck == 0) {
        KeReleaseSpinLock(&PerCpuData->FlowTable.Lock, oldIrql);
        return NULL;
    }
    
    // Check if it's time to reset all quantum deficits
    LARGE_INTEGER timeDiff;
    timeDiff.QuadPart = currentTime.QuadPart - PerCpuData->QuantumResetTime.QuadPart;
    if (timeDiff.QuadPart > PERCPU_QUANTUM_RESET_INTERVAL) {
        // Reset all flow deficits to prevent starvation
        entry = PerCpuData->FlowTable.ActiveFlows.Flink;
        while (entry != &PerCpuData->FlowTable.ActiveFlows) {
            flow = CONTAINING_RECORD(entry, NETQOS_FLOW, PerCpuListEntry);
            flow->Deficit = 0;
            entry = entry->Flink;
        }
        PerCpuData->QuantumResetTime = currentTime;
        NetQoSDbgPrint("Reset quantum deficits for CPU %u", PerCpuData->CpuNumber);
    }
    
    // Round-robin through active flows starting from last position
    entry = PerCpuData->FlowTable.ActiveFlows.Flink;
    
    // Skip to last served position
    for (UINT32 i = 0; i < PerCpuData->LastServedFlow && 
         entry != &PerCpuData->FlowTable.ActiveFlows; i++) {
        entry = entry->Flink;
    }
    
    // Find a flow with packets that can be served
    while (flowsChecked < maxFlowsToCheck && 
           entry != &PerCpuData->FlowTable.ActiveFlows) {
        
        flow = CONTAINING_RECORD(entry, NETQOS_FLOW, PerCpuListEntry);
        flowsChecked++;
        
        // Skip empty flows
        if (IsListEmpty(&flow->PacketQueue)) {
            // Move to idle list if no packets
            PLIST_ENTRY nextEntry = entry->Flink;
            RemoveEntryList(entry);
            InsertTailList(&PerCpuData->FlowTable.IdleFlows, entry);
            PerCpuData->FlowTable.ActiveFlowCount--;
            flow->IsActive = FALSE;
            entry = nextEntry;
            continue;
        }
        
        // DRR scheduling: check deficit
        if (flow->Deficit <= 0) {
            flow->Deficit += flow->Quantum;
        }
        
        if (flow->Deficit > 0) {
            // Try to dequeue a packet
            nbl = NetQoSDequeuePacket(flow);
            if (nbl != NULL) {
                UINT32 packetSize = NetQoSCalculatePacketSize(nbl);
                flow->Deficit -= packetSize;
                flow->LastCpuActivity = currentTime;
                
                *SelectedFlow = flow;
                PerCpuData->LastServedFlow = (PerCpuData->LastServedFlow + flowsChecked) % 
                                           max(1, PerCpuData->FlowTable.ActiveFlowCount);
                break;
            }
        }
        
        entry = entry->Flink;
        
        // Wrap around to beginning if we reach the end
        if (entry == &PerCpuData->FlowTable.ActiveFlows && flowsChecked < maxFlowsToCheck) {
            entry = PerCpuData->FlowTable.ActiveFlows.Flink;
            PerCpuData->LastServedFlow = 0;
        }
    }
    
    KeReleaseSpinLock(&PerCpuData->FlowTable.Lock, oldIrql);
    
    return nbl;
}

//
// Process packets on current CPU
//
UINT32
NetQoSProcessPerCpuPackets(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ BOOLEAN IsIngress,
    _In_ UINT32 MaxPackets
)
{
    UINT32 currentCpu = KeGetCurrentProcessorNumber();
    PNETQOS_PERCPU_DATA perCpuData = &DriverContext->PerCpuData[currentCpu];
    PNETQOS_LOCKFREE_RING ring = IsIngress ? &perCpuData->IngressRing : &perCpuData->EgressRing;
    UINT32 packetsProcessed = 0;
    UINT64 startCycles = NetQoSGetCycles();
    
    // Bulk dequeue packets from ring
    PNETQOS_PACKET packets[NETQOS_BATCH_SIZE];
    UINT32 packetCount = NetQoSRingBulkDequeue(ring, packets, 
                                               min(MaxPackets, NETQOS_BATCH_SIZE));
    
    if (packetCount == 0) {
        return 0;
    }
    
    // Process each packet
    for (UINT32 i = 0; i < packetCount; i++) {
        PNETQOS_PACKET packet = packets[i];
        if (packet == NULL) continue;
        
        // Apply bandwidth shaping and forward
        PNETQOS_TOKEN_BUCKET bucket = IsIngress ? 
            &DriverContext->IngressBucket : 
            &DriverContext->EgressBucket;
        
        if (NetQoSConsumeTokens(bucket, packet->PacketSize)) {
            // Forward the packet
            if (IsIngress) {
                // For ingress, just apply ECN if needed and continue
                if (bucket->Tokens < (bucket->Capacity / 4)) {
                    NetQoSMarkPacketECN(packet->NetBufferList);
                }
            } else {
                // For egress, inject back into network stack
                FwpsInjectNetworkSendAsync(
                    DriverContext->InjectionHandle,
                    NULL,
                    0,
                    UNSPECIFIED_COMPARTMENT_ID,
                    packet->NetBufferList,
                    NetQoSInjectComplete,
                    NULL);
            }
            
            perCpuData->PacketsProcessed++;
            perCpuData->BytesProcessed += packet->PacketSize;
            packetsProcessed++;
        } else {
            // Drop packet due to bandwidth limit
            if (packet->NetBufferList) {
                FwpsFreeCloneNetBufferList(packet->NetBufferList, 0);
            }
            perCpuData->PacketsDropped++;
        }
        
        // Free packet descriptor
        ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
    }
    
    // Update performance statistics
    UINT64 endCycles = NetQoSGetCycles();
    perCpuData->CyclesSpent += (endCycles - startCycles);
    
    return packetsProcessed;
}

//
// Clean up idle flows on this CPU
//
VOID
NetQoSCleanupPerCpuFlows(
    _In_ PNETQOS_PERCPU_DATA PerCpuData
)
{
    KIRQL oldIrql;
    PLIST_ENTRY entry, nextEntry;
    PNETQOS_FLOW flow;
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    UINT32 flowsRemoved = 0;
    
    KeQuerySystemTime(&currentTime);
    
    // Check if it's time for cleanup
    timeDiff.QuadPart = currentTime.QuadPart - PerCpuData->FlowTable.LastCleanup.QuadPart;
    if (timeDiff.QuadPart < PERCPU_FLOW_CLEANUP_INTERVAL) {
        return;
    }
    
    KeAcquireSpinLock(&PerCpuData->FlowTable.Lock, &oldIrql);
    
    // Clean up idle flows
    entry = PerCpuData->FlowTable.IdleFlows.Flink;
    while (entry != &PerCpuData->FlowTable.IdleFlows) {
        flow = CONTAINING_RECORD(entry, NETQOS_FLOW, PerCpuListEntry);
        nextEntry = entry->Flink;
        
        timeDiff.QuadPart = currentTime.QuadPart - flow->LastCpuActivity.QuadPart;
        
        // Remove flows that have been idle for too long
        if (timeDiff.QuadPart > (NETQOS_FLOW_TIMEOUT_SEC * 10000000LL) &&
            IsListEmpty(&flow->PacketQueue) &&
            flow->RefCount <= 1) {
            
            RemoveEntryList(entry);
            PerCpuData->FlowTable.TotalFlowCount--;
            
            // Clean up flow resources
            while (!IsListEmpty(&flow->PacketQueue)) {
                PLIST_ENTRY packetEntry = RemoveHeadList(&flow->PacketQueue);
                PNETQOS_PACKET packet = CONTAINING_RECORD(packetEntry, NETQOS_PACKET, ListEntry);
                
                if (packet->NetBufferList) {
                    FwpsFreeCloneNetBufferList(packet->NetBufferList, 0);
                }
                ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
            }
            
            ExFreePoolWithTag(flow, NETQOS_TAG_FLOW);
            flowsRemoved++;
        }
        
        entry = nextEntry;
    }
    
    PerCpuData->FlowTable.LastCleanup = currentTime;
    
    KeReleaseSpinLock(&PerCpuData->FlowTable.Lock, oldIrql);
    
    if (flowsRemoved > 0) {
        NetQoSDbgPrint("Cleaned up %u idle flows from CPU %u", 
                       flowsRemoved, PerCpuData->CpuNumber);
    }
}

//
// Get per-CPU statistics
//
VOID
NetQoSGetPerCpuStats(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ UINT32 CpuNumber,
    _Out_ PNETQOS_PERCPU_STATS Stats
)
{
    if (CpuNumber >= DriverContext->ProcessorCount) {
        RtlZeroMemory(Stats, sizeof(NETQOS_PERCPU_STATS));
        return;
    }
    
    PNETQOS_PERCPU_DATA perCpuData = &DriverContext->PerCpuData[CpuNumber];
    
    Stats->CpuNumber = CpuNumber;
    Stats->PacketsProcessed = perCpuData->PacketsProcessed;
    Stats->PacketsDropped = perCpuData->PacketsDropped;
    Stats->BytesProcessed = perCpuData->BytesProcessed;
    Stats->FastPathHits = perCpuData->FastPathHits;
    Stats->SlowPathHits = perCpuData->SlowPathHits;
    Stats->CacheHits = perCpuData->CacheHits;
    Stats->CacheMisses = perCpuData->CacheMisses;
    Stats->LockContentions = perCpuData->LockContentions;
    Stats->ActiveFlows = perCpuData->FlowTable.ActiveFlowCount;
    Stats->TotalFlows = perCpuData->FlowTable.TotalFlowCount;
    Stats->IngressRingCount = NetQoSRingCount(&perCpuData->IngressRing);
    Stats->EgressRingCount = NetQoSRingCount(&perCpuData->EgressRing);
    
    // Calculate average processing time in microseconds
    if (perCpuData->PacketsProcessed > 0) {
        Stats->AvgProcessingTimeUs = NetQoSCyclesToMicroseconds(
            perCpuData->CyclesSpent / perCpuData->PacketsProcessed);
    } else {
        Stats->AvgProcessingTimeUs = 0;
    }
}
