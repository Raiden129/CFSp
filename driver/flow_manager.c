//
// NetQoS Driver - Flow Management and 8-way Set-Associative Hashing
// Implements 5-tuple flow classification with Cake-style hashing
//

#include "netqos_common.h"

//
// Hash function constants (using SipHash-like approach)
//
#define NETQOS_HASH_ROTL(x, b) (UINT32)(((x) << (b)) | ((x) >> (32 - (b))))
#define NETQOS_HASH_U32TO8_LE(p, v) \
    (p)[0] = (UINT8)((v)); \
    (p)[1] = (UINT8)((v) >> 8); \
    (p)[2] = (UINT8)((v) >> 16); \
    (p)[3] = (UINT8)((v) >> 24);

//
// Hash salt for flow key hashing (initialized at driver start)
//
static UINT32 g_HashSalt[4] = {0x12345678, 0x9ABCDEF0, 0xFEDCBA98, 0x76543210};

//
// Calculate hash for flow key using optimized algorithm
//
UINT32
NetQoSHashFlowKey(
    _In_ PNETQOS_FLOW_KEY FlowKey
)
{
    UINT32 hash = 0;
    UINT32 a, b, c, d;

    //
    // Initialize hash state with salt
    //
    a = g_HashSalt[0];
    b = g_HashSalt[1];
    c = g_HashSalt[2];
    d = g_HashSalt[3];

    //
    // Hash IP addresses
    //
    if (FlowKey->IpVersion == 4) {
        a ^= FlowKey->Address.IPv4.SrcIPv4;
        b ^= FlowKey->Address.IPv4.DstIPv4;
    } else {
        // IPv6 - hash each 32-bit chunk
        PUINT32 src = (PUINT32)FlowKey->Address.IPv6.SrcIPv6;
        PUINT32 dst = (PUINT32)FlowKey->Address.IPv6.DstIPv6;
        
        a ^= src[0] ^ src[1] ^ src[2] ^ src[3];
        b ^= dst[0] ^ dst[1] ^ dst[2] ^ dst[3];
    }

    //
    // Hash ports and protocol
    //
    c ^= ((UINT32)FlowKey->SrcPort << 16) | FlowKey->DstPort;
    d ^= ((UINT32)FlowKey->Protocol << 24) | FlowKey->IpVersion;

    //
    // Simple mixing function (inspired by SipHash rounds)
    //
    for (int i = 0; i < 4; i++) {
        a += b; c += d;
        b = NETQOS_HASH_ROTL(b, 13) ^ a;
        d = NETQOS_HASH_ROTL(d, 16) ^ c;
        a = NETQOS_HASH_ROTL(a, 5);
        c = NETQOS_HASH_ROTL(c, 10);
        a += d; c += b;
        d = NETQOS_HASH_ROTL(d, 21) ^ a;
        b = NETQOS_HASH_ROTL(b, 17) ^ c;
        a = NETQOS_HASH_ROTL(a, 25);
        c = NETQOS_HASH_ROTL(c, 8);
    }

    hash = a ^ b ^ c ^ d;

    //
    // Ensure we get a good distribution across buckets
    //
    hash = (hash ^ (hash >> 16)) * 0x45d9f3b;
    hash = (hash ^ (hash >> 16)) * 0x45d9f3b;
    hash = hash ^ (hash >> 16);

    return hash;
}

//
// Compare two flow keys for equality
//
BOOLEAN
NetQoSCompareFlowKeys(
    _In_ PNETQOS_FLOW_KEY Key1,
    _In_ PNETQOS_FLOW_KEY Key2
)
{
    if (Key1->IpVersion != Key2->IpVersion ||
        Key1->Protocol != Key2->Protocol ||
        Key1->SrcPort != Key2->SrcPort ||
        Key1->DstPort != Key2->DstPort) {
        return FALSE;
    }

    if (Key1->IpVersion == 4) {
        return (Key1->Address.IPv4.SrcIPv4 == Key2->Address.IPv4.SrcIPv4 &&
                Key1->Address.IPv4.DstIPv4 == Key2->Address.IPv4.DstIPv4);
    } else {
        return (RtlCompareMemory(Key1->Address.IPv6.SrcIPv6, Key2->Address.IPv6.SrcIPv6, 16) == 16 &&
                RtlCompareMemory(Key1->Address.IPv6.DstIPv6, Key2->Address.IPv6.DstIPv6, 16) == 16);
    }
}

//
// Find flow in a specific hash bucket/way
//
PNETQOS_FLOW
NetQoSFindFlowInBucket(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ UINT32 Bucket,
    _In_ UINT32 Way,
    _In_ PNETQOS_FLOW_KEY FlowKey
)
{
    ULONG index = Bucket * NETQOS_HASH_WAYS + Way;
    PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;

    while (entry != &DriverContext->FlowHashTable[index]) {
        PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
        
        if (NetQoSCompareFlowKeys(&flow->Key, FlowKey)) {
            // Update last activity time for LRU
            KeQuerySystemTime(&flow->LastActivity);
            return flow;
        }
        
        entry = entry->Flink;
    }

    return NULL;
}

//
// Find the least recently used flow in a bucket
//
PNETQOS_FLOW
NetQoSFindLruFlowInBucket(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ UINT32 Bucket
)
{
    PNETQOS_FLOW lruFlow = NULL;
    LARGE_INTEGER oldestTime;
    oldestTime.QuadPart = MAXLONGLONG;

    for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
        ULONG index = Bucket * NETQOS_HASH_WAYS + way;
        PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;

        while (entry != &DriverContext->FlowHashTable[index]) {
            PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
            
            if (flow->LastActivity.QuadPart < oldestTime.QuadPart) {
                oldestTime = flow->LastActivity;
                lruFlow = flow;
            }
            
            entry = entry->Flink;
        }
    }

    return lruFlow;
}

//
// Create a new flow
//
PNETQOS_FLOW
NetQoSCreateFlow(
    _In_ PNETQOS_FLOW_KEY FlowKey
)
{
    PNETQOS_FLOW flow = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(NETQOS_FLOW),
        NETQOS_TAG_FLOW);

    if (flow == NULL) {
        return NULL;
    }

    RtlZeroMemory(flow, sizeof(NETQOS_FLOW));

    //
    // Initialize flow
    //
    RtlCopyMemory(&flow->Key, FlowKey, sizeof(NETQOS_FLOW_KEY));
    InitializeListHead(&flow->PacketQueue);
    flow->QueueLimit = NETQOS_DEFAULT_QUEUE_LIMIT;
    flow->Quantum = NETQOS_DRR_QUANTUM;
    flow->Priority = 2;  // Default priority
    flow->RefCount = 1;

    //
    // Initialize COBALT state
    //
    extern NETQOS_DRIVER_CONTEXT g_DriverContext;
    NetQoSInitializeCobaltState(
        &flow->CobaltState,
        g_DriverContext.Config.CodelTarget,
        g_DriverContext.Config.CodelInterval);

    //
    // Initialize CAKE isolation if enabled
    //
    NetQoSInitializeCakeIsolation(flow, FlowKey);
    
    //
    // Initialize offload-aware fairness state
    //
    NetQoSInitializeOffloadState(&flow->OffloadState);
    
    //
    // Initialize dual queue (L4S) state
    //
    NetQoSInitializeDualQueue(&flow->DualQueue);
    NetQoSInitializeL4sProbeState(&flow->L4sProbeState);
    
    //
    // Initialize HQFQ scheduler state
    //
    flow->HqfqEntry = NULL;
    flow->UseHqfqScheduler = FALSE; // Start with DRR, can upgrade to HQFQ
    
    //
    // Set timestamps
    //
    KeQuerySystemTime(&flow->LastActivity);
    flow->CreationTime = flow->LastActivity;
    
    //
    // Assign flow to CPU for per-CPU processing
    //
    extern NETQOS_DRIVER_CONTEXT g_DriverContext;
    flow->AssignedCpu = NetQoSGetFlowCpu(FlowKey, g_DriverContext.ProcessorCount);
    flow->IsActive = TRUE; // Start as active
    flow->LastCpuActivity = flow->LastActivity;

    NetQoSDbgPrint("Created flow: Proto=%d, SrcPort=%d, DstPort=%d",
                   FlowKey->Protocol, FlowKey->SrcPort, FlowKey->DstPort);

    //
    // Log flow creation event
    //
    NetQoSEtwLogFlowCreated(flow);

    return flow;
}

//
// Remove flow from hash table and clean up
//
VOID
NetQoSRemoveFlow(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ PNETQOS_FLOW Flow
)
{
    //
    // Remove from hash table
    //
    RemoveEntryList(&Flow->ListEntry);

    //
    // Clean up queued packets
    //
    while (!IsListEmpty(&Flow->PacketQueue)) {
        PLIST_ENTRY entry = RemoveHeadList(&Flow->PacketQueue);
        PNETQOS_PACKET packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
        
        if (packet->NetBufferList != NULL) {
            FwpsFreeCloneNetBufferList(packet->NetBufferList, 0);
        }
        
        ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
    }

    //
    // Update global statistics
    //
    InterlockedDecrement((PLONG)&DriverContext->GlobalStats.ActiveFlows);

    NetQoSDbgPrint("Removed flow: Proto=%d, SrcPort=%d, DstPort=%d",
                   Flow->Key.Protocol, Flow->Key.SrcPort, Flow->Key.DstPort);

    //
    // Log flow deletion event with final statistics
    //
    NetQoSEtwLogFlowDeleted(Flow, &Flow->Stats);

    ExFreePoolWithTag(Flow, NETQOS_TAG_FLOW);
}

//
// Find or create flow (main entry point)
//
PNETQOS_FLOW
NetQoSFindOrCreateFlow(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ PNETQOS_FLOW_KEY FlowKey
)
{
    UINT32 hash = NetQoSHashFlowKey(FlowKey);
    UINT32 bucket = NETQOS_HASH_BUCKET(hash);
    KIRQL oldIrql;
    PNETQOS_FLOW flow = NULL;
    BOOLEAN created = FALSE;

    //
    // Acquire bucket lock
    //
    KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

    //
    // Look for existing flow in all ways of this bucket
    //
    for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
        flow = NetQoSFindFlowInBucket(DriverContext, bucket, way, FlowKey);
        if (flow != NULL) {
            // Found existing flow
            InterlockedIncrement(&flow->RefCount);
            goto Exit;
        }
    }

    //
    // Flow not found, try to create new one
    //
    flow = NetQoSCreateFlow(FlowKey);
    if (flow == NULL) {
        NetQoSDbgPrint("Failed to allocate memory for new flow");
        goto Exit;
    }

    //
    // Find an empty slot or evict LRU flow
    //
    UINT32 targetWay = NETQOS_HASH_WAY(hash);
    ULONG targetIndex = bucket * NETQOS_HASH_WAYS + targetWay;

    //
    // Check if target slot is empty
    //
    if (IsListEmpty(&DriverContext->FlowHashTable[targetIndex])) {
        // Slot is empty, use it
        InsertTailList(&DriverContext->FlowHashTable[targetIndex], &flow->ListEntry);
        created = TRUE;
    } else {
        //
        // Slot is occupied, try other ways in this bucket
        //
        BOOLEAN inserted = FALSE;
        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            if (IsListEmpty(&DriverContext->FlowHashTable[index])) {
                InsertTailList(&DriverContext->FlowHashTable[index], &flow->ListEntry);
                inserted = TRUE;
                created = TRUE;
                break;
            }
        }

        if (!inserted) {
            //
            // All ways are occupied, need to evict LRU flow
            //
            PNETQOS_FLOW lruFlow = NetQoSFindLruFlowInBucket(DriverContext, bucket);
            if (lruFlow != NULL) {
                // Check if LRU flow is idle (no packets queued and old)
                LARGE_INTEGER currentTime;
                KeQuerySystemTime(&currentTime);
                LARGE_INTEGER timeDiff;
                timeDiff.QuadPart = currentTime.QuadPart - lruFlow->LastActivity.QuadPart;
                
                // Convert to seconds (100ns units)
                if (timeDiff.QuadPart > (NETQOS_FLOW_TIMEOUT_SEC * 10000000LL) &&
                    IsListEmpty(&lruFlow->PacketQueue)) {
                    
                    NetQoSDbgPrint("Evicting LRU flow from bucket %u", bucket);
                    NetQoSRemoveFlow(DriverContext, lruFlow);
                    
                    // Insert new flow in the freed slot
                    InsertTailList(&DriverContext->FlowHashTable[targetIndex], &flow->ListEntry);
                    created = TRUE;
                } else {
                    // Cannot evict active flow, fail to create new one
                    NetQoSDbgPrint("Cannot evict active flow, bucket %u is full", bucket);
                    ExFreePoolWithTag(flow, NETQOS_TAG_FLOW);
                    flow = NULL;
                }
            }
        }
    }

    if (created) {
        InterlockedIncrement((PLONG)&DriverContext->GlobalStats.ActiveFlows);
        InterlockedIncrement((PLONG)&DriverContext->GlobalStats.TotalFlows);
        NetQoSDbgPrint("Created new flow in bucket %u", bucket);
    }

Exit:
    KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    return flow;
}

//
// Release reference to flow
//
VOID
NetQoSReleaseFlow(
    _In_ PNETQOS_FLOW Flow
)
{
    LONG refCount = InterlockedDecrement(&Flow->RefCount);
    
    if (refCount == 0) {
        // Flow reference count reached zero, but don't free immediately
        // Let the periodic cleanup or LRU eviction handle it
        NetQoSDbgPrint("Flow reference count reached zero");
    }
}

//
// Periodic flow cleanup (called from worker thread)
//
VOID
NetQoSCleanupIdleFlows(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    LARGE_INTEGER currentTime;
    KeQuerySystemTime(&currentTime);

    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS; bucket++) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;

            while (entry != &DriverContext->FlowHashTable[index]) {
                PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
                PLIST_ENTRY nextEntry = entry->Flink;

                LARGE_INTEGER timeDiff;
                timeDiff.QuadPart = currentTime.QuadPart - flow->LastActivity.QuadPart;

                // Remove flows that are idle for too long
                if (timeDiff.QuadPart > (NETQOS_FLOW_TIMEOUT_SEC * 10000000LL) &&
                    IsListEmpty(&flow->PacketQueue) &&
                    flow->RefCount <= 1) {
                    
                    NetQoSDbgPrint("Cleaning up idle flow from bucket %u", bucket);
                    NetQoSRemoveFlow(DriverContext, flow);
                }

                entry = nextEntry;
            }
        }

        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    }
}

//
// Get flow statistics for a specific flow
//
NTSTATUS
NetQoSGetFlowStats(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ PNETQOS_FLOW_KEY FlowKey,
    _Out_ PNETQOS_FLOW_STATS Stats
)
{
    UINT32 hash = NetQoSHashFlowKey(FlowKey);
    UINT32 bucket = NETQOS_HASH_BUCKET(hash);
    KIRQL oldIrql;
    PNETQOS_FLOW flow = NULL;
    NTSTATUS status = STATUS_NOT_FOUND;

    KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

    for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
        flow = NetQoSFindFlowInBucket(DriverContext, bucket, way, FlowKey);
        if (flow != NULL) {
            RtlCopyMemory(Stats, &flow->Stats, sizeof(NETQOS_FLOW_STATS));
            status = STATUS_SUCCESS;
            break;
        }
    }

    KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    return status;
}

//
// Initialize CAKE isolation state
//
VOID
NetQoSInitializeCakeIsolation(
    _In_ PNETQOS_FLOW Flow,
    _In_ PNETQOS_FLOW_KEY FlowKey
)
{
    PNETQOS_CAKE_ISOLATION isolation = &Flow->CakeIsolation;
    
    RtlZeroMemory(isolation, sizeof(NETQOS_CAKE_ISOLATION));
    
    // Calculate host hashes for isolation
    if (FlowKey->IpVersion == 4) {
        isolation->SrcHostHash = NetQoSHashHost(&FlowKey->Address.IPv4.SrcIPv4, 4);
        isolation->DstHostHash = NetQoSHashHost(&FlowKey->Address.IPv4.DstIPv4, 4);
    } else {
        isolation->SrcHostHash = NetQoSHashHost(FlowKey->Address.IPv6.SrcIPv6, 16);
        isolation->DstHostHash = NetQoSHashHost(FlowKey->Address.IPv6.DstIPv6, 16);
    }
    
    // Calculate host-pair hash
    isolation->HostPairHash = isolation->SrcHostHash ^ isolation->DstHostHash;
    
    // Initialize weights (start with equal weight)
    isolation->FlowWeight = 1;
    isolation->HostWeight = 1;
    isolation->HostPairWeight = 1;
}

//
// Hash host address for CAKE isolation
//
UINT32
NetQoSHashHost(
    _In_reads_bytes_(Length) PUCHAR Address,
    _In_ UINT32 Length
)
{
    UINT32 hash = 0x9E3779B9; // Golden ratio constant
    
    for (UINT32 i = 0; i < Length; i++) {
        hash ^= Address[i];
        hash *= 0x9E3779B9;
        hash ^= hash >> 13;
    }
    
    return hash;
}

//
// Update CAKE isolation statistics
//
VOID
NetQoSUpdateCakeIsolation(
    _In_ PNETQOS_FLOW Flow,
    _In_ UINT32 PacketSize
)
{
    PNETQOS_CAKE_ISOLATION isolation = &Flow->CakeIsolation;
    LARGE_INTEGER currentTime;
    
    KeQuerySystemTime(&currentTime);
    
    // Update flow tin
    isolation->FlowTin.BytesSent += PacketSize;
    isolation->FlowTin.PacketsSent++;
    isolation->FlowTin.LastActivity = currentTime;
    
    // Update host tins
    isolation->SrcHostTin.BytesSent += PacketSize;
    isolation->SrcHostTin.PacketsSent++;
    isolation->SrcHostTin.LastActivity = currentTime;
    
    isolation->DstHostTin.BytesSent += PacketSize;
    isolation->DstHostTin.PacketsSent++;
    isolation->DstHostTin.LastActivity = currentTime;
    
    // Update host-pair tin
    isolation->HostPairTin.BytesSent += PacketSize;
    isolation->HostPairTin.PacketsSent++;
    isolation->HostPairTin.LastActivity = currentTime;
}

//
// Calculate CAKE isolation weight
//
UINT32
NetQoSCalculateCakeWeight(
    _In_ PNETQOS_FLOW Flow
)
{
    PNETQOS_CAKE_ISOLATION isolation = &Flow->CakeIsolation;
    
    // Simple weighted scheduling based on isolation levels
    // Lower usage gets higher weight for fairness
    
    UINT32 flowWeight = isolation->FlowWeight;
    UINT32 hostWeight = isolation->HostWeight;
    UINT32 hostPairWeight = isolation->HostPairWeight;
    
    // Adjust weights based on recent activity
    // This is a simplified version - production would use more sophisticated algorithms
    
    if (isolation->FlowTin.BytesSent > 1024 * 1024) { // 1MB threshold
        flowWeight /= 2;
    }
    
    if (isolation->SrcHostTin.BytesSent > 10 * 1024 * 1024) { // 10MB threshold
        hostWeight /= 2;
    }
    
    if (isolation->HostPairTin.BytesSent > 100 * 1024 * 1024) { // 100MB threshold
        hostPairWeight /= 2;
    }
    
    // Minimum weight of 1
    UINT32 totalWeight = max(1, flowWeight * hostWeight * hostPairWeight);
    
    return totalWeight;
}

//
// Initialize hash table salt with random values
//
VOID
NetQoSInitializeHashSalt(
    VOID
)
{
    LARGE_INTEGER systemTime;
    KeQuerySystemTime(&systemTime);

    // Use system time as a source of entropy
    g_HashSalt[0] ^= (UINT32)(systemTime.QuadPart & 0xFFFFFFFF);
    g_HashSalt[1] ^= (UINT32)((systemTime.QuadPart >> 32) & 0xFFFFFFFF);
    g_HashSalt[2] ^= (UINT32)(systemTime.LowPart * 0x9E3779B9);
    g_HashSalt[3] ^= (UINT32)(systemTime.HighPart * 0x9E3779B9);

    NetQoSDbgPrint("Initialized hash salt: %08X %08X %08X %08X",
                   g_HashSalt[0], g_HashSalt[1], g_HashSalt[2], g_HashSalt[3]);
}
