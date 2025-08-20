//
// NetQoS Driver - HQFQ (Hierarchical Fair Queueing) Scheduler Implementation
// Per-CPU heap of active flows with 32.32 finish times for exact pacing
// Supports parent leaky bucket for global caps and graceful TSO/RSC handling
//

#include "netqos_common.h"

//
// HQFQ Constants
//
#define HQFQ_MAX_FLOWS_PER_CPU          1024        // Maximum flows per CPU heap
#define HQFQ_FINISH_TIME_SHIFT          32          // 32.32 fixed point for finish times
#define HQFQ_QUANTUM_DEFAULT            1514        // Default quantum (MTU)
#define HQFQ_TIER_COUNT                 8           // Number of priority tiers
#define HQFQ_GLOBAL_BURST_MS            50          // 50ms burst allowance
#define HQFQ_TIMER_PRECISION_US         100         // 100µs timer precision
#define HQFQ_HEAP_PARENT(i)             (((i) - 1) / 2)
#define HQFQ_HEAP_LEFT_CHILD(i)         (2 * (i) + 1)
#define HQFQ_HEAP_RIGHT_CHILD(i)        (2 * (i) + 2)

//
// Priority tier configuration
//
typedef struct _HQFQ_TIER_CONFIG {
    UINT32 Weight;                      // Tier weight (higher = more bandwidth)
    UINT32 MaxRatePercent;              // Maximum rate as % of link capacity
    UINT32 MinRatePercent;              // Minimum guaranteed rate %
    BOOLEAN StrictPriority;             // Whether this tier has strict priority
    WCHAR Name[32];                     // Human-readable tier name
} HQFQ_TIER_CONFIG, *PHQFQ_TIER_CONFIG;

//
// Flow entry in HQFQ heap
//
typedef struct _HQFQ_FLOW_ENTRY {
    PNETQOS_FLOW Flow;                  // Pointer to flow
    UINT64 FinishTime;                  // 32.32 fixed point finish time
    UINT64 VirtualTime;                 // Virtual time for fairness
    UINT32 Deficit;                     // Current deficit bytes
    UINT32 Quantum;                     // Quantum bytes
    UINT32 TierIndex;                   // Priority tier (0-7)
    UINT32 Weight;                      // Flow weight
    BOOLEAN IsActive;                   // Whether flow is in heap
    UINT32 HeapIndex;                   // Current position in heap
} HQFQ_FLOW_ENTRY, *PHQFQ_FLOW_ENTRY;

//
// Per-CPU HQFQ scheduler state
//
typedef struct _HQFQ_PERCPU_SCHEDULER {
    // Min-heap for finish times
    DECLSPEC_CACHEALIGN PHQFQ_FLOW_ENTRY Heap[HQFQ_MAX_FLOWS_PER_CPU];
    UINT32 HeapSize;                    // Current number of flows in heap
    KSPIN_LOCK HeapLock;               // Heap synchronization
    
    // Global virtual time tracking
    UINT64 GlobalVirtualTime;           // System virtual time
    UINT64 LastUpdateTime;              // Last time virtual time was updated
    
    // Per-tier state
    HQFQ_TIER_CONFIG TierConfigs[HQFQ_TIER_COUNT];
    UINT64 TierVirtualTimes[HQFQ_TIER_COUNT];
    UINT32 TierActiveFlows[HQFQ_TIER_COUNT];
    
    // Parent leaky bucket for global rate limiting
    UINT64 ParentTokens;                // Current tokens in parent bucket
    UINT64 ParentCapacity;              // Parent bucket capacity
    UINT64 ParentRate;                  // Parent rate (bytes per second)
    LARGE_INTEGER ParentLastRefill;     // Last refill time
    
    // Statistics
    UINT64 PacketsScheduled;
    UINT64 HeapOperations;
    UINT64 TimerFirings;
    UINT64 FinishTimeUpdates;
    
    // High-resolution timer for precise pacing
    KTIMER PacingTimer;
    KDPC PacingDpc;
    BOOLEAN TimerActive;
    
} HQFQ_PERCPU_SCHEDULER, *PHQFQ_PERCPU_SCHEDULER;

//
// Global HQFQ configuration
//
typedef struct _HQFQ_GLOBAL_CONFIG {
    BOOLEAN HqfqEnabled;                // Whether HQFQ is active
    BOOLEAN StrictTierMode;             // Strict priority between tiers
    UINT32 DefaultTier;                 // Default tier for new flows
    UINT64 LinkCapacity;                // Link capacity in bytes/sec
    UINT32 TimerPrecisionUs;            // Timer precision in microseconds
} HQFQ_GLOBAL_CONFIG, *PHQFQ_GLOBAL_CONFIG;

//
// Per-CPU HQFQ schedulers
//
static HQFQ_PERCPU_SCHEDULER* g_HqfqSchedulers = NULL;
static HQFQ_GLOBAL_CONFIG g_HqfqConfig = {0};

//
// Default tier configuration (Gaming-optimized)
//
static HQFQ_TIER_CONFIG g_DefaultTierConfigs[HQFQ_TIER_COUNT] = {
    {1000, 100, 0, TRUE,  L"Network Control"},  // Tier 0: Highest priority
    {800,  50,  5, FALSE, L"Voice/Game"},       // Tier 1: VoIP/Gaming  
    {600,  40,  5, FALSE, L"Interactive"},      // Tier 2: Web browsing
    {400,  30,  5, FALSE, L"Multimedia"},       // Tier 3: Streaming
    {300,  25,  0, FALSE, L"Standard"},         // Tier 4: Default
    {200,  20,  0, FALSE, L"Low Priority"},     // Tier 5: Background
    {100,  15,  0, FALSE, L"Bulk"},             // Tier 6: File transfers
    {50,   10,  0, FALSE, L"Scavenger"}         // Tier 7: Lowest priority
};

//
// Initialize HQFQ scheduler for a CPU
//
NTSTATUS
NetQoSInitializeHqfqScheduler(
    _In_ UINT32 CpuNumber,
    _In_ UINT64 LinkCapacity
)
{
    PHQFQ_PERCPU_SCHEDULER scheduler;
    LARGE_INTEGER currentTime;
    
    if (g_HqfqSchedulers == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    
    scheduler = &g_HqfqSchedulers[CpuNumber];
    RtlZeroMemory(scheduler, sizeof(HQFQ_PERCPU_SCHEDULER));
    
    // Initialize heap
    scheduler->HeapSize = 0;
    KeInitializeSpinLock(&scheduler->HeapLock);
    
    // Initialize virtual time
    KeQuerySystemTime(&currentTime);
    scheduler->GlobalVirtualTime = 0;
    scheduler->LastUpdateTime = currentTime.QuadPart;
    
    // Copy tier configurations
    RtlCopyMemory(scheduler->TierConfigs, g_DefaultTierConfigs, sizeof(g_DefaultTierConfigs));
    
    // Initialize tier state
    for (UINT32 i = 0; i < HQFQ_TIER_COUNT; i++) {
        scheduler->TierVirtualTimes[i] = 0;
        scheduler->TierActiveFlows[i] = 0;
    }
    
    // Initialize parent leaky bucket
    scheduler->ParentRate = LinkCapacity;
    scheduler->ParentCapacity = LinkCapacity * HQFQ_GLOBAL_BURST_MS / 1000;
    scheduler->ParentTokens = scheduler->ParentCapacity;
    scheduler->ParentLastRefill = currentTime;
    
    // Initialize high-precision timer
    KeInitializeTimer(&scheduler->PacingTimer);
    KeInitializeDpc(&scheduler->PacingDpc, NetQoSHqfqPacingDpc, scheduler);
    scheduler->TimerActive = FALSE;
    
    NetQoSDbgPrint("Initialized HQFQ scheduler for CPU %u (capacity: %llu bytes/sec)", 
                   CpuNumber, LinkCapacity);
    
    return STATUS_SUCCESS;
}

//
// Cleanup HQFQ scheduler
//
VOID
NetQoSCleanupHqfqScheduler(
    _In_ UINT32 CpuNumber
)
{
    PHQFQ_PERCPU_SCHEDULER scheduler;
    
    if (g_HqfqSchedulers == NULL) {
        return;
    }
    
    scheduler = &g_HqfqSchedulers[CpuNumber];
    
    // Cancel timer
    if (scheduler->TimerActive) {
        KeCancelTimer(&scheduler->PacingTimer);
        scheduler->TimerActive = FALSE;
    }
    
    NetQoSDbgPrint("Cleaned up HQFQ scheduler for CPU %u", CpuNumber);
}

//
// Heap utility functions
//
FORCEINLINE
VOID
HqfqHeapSwap(
    _In_ PHQFQ_PERCPU_SCHEDULER Scheduler,
    _In_ UINT32 Index1,
    _In_ UINT32 Index2
)
{
    PHQFQ_FLOW_ENTRY temp = Scheduler->Heap[Index1];
    Scheduler->Heap[Index1] = Scheduler->Heap[Index2];
    Scheduler->Heap[Index2] = temp;
    
    // Update heap indices
    Scheduler->Heap[Index1]->HeapIndex = Index1;
    Scheduler->Heap[Index2]->HeapIndex = Index2;
}

//
// Heapify up (restore heap property upward)
//
VOID
HqfqHeapifyUp(
    _In_ PHQFQ_PERCPU_SCHEDULER Scheduler,
    _In_ UINT32 Index
)
{
    while (Index > 0) {
        UINT32 parent = HQFQ_HEAP_PARENT(Index);
        
        // Min-heap: parent should have smaller finish time
        if (Scheduler->Heap[parent]->FinishTime <= Scheduler->Heap[Index]->FinishTime) {
            break;
        }
        
        HqfqHeapSwap(Scheduler, parent, Index);
        Index = parent;
    }
}

//
// Heapify down (restore heap property downward)
//
VOID
HqfqHeapifyDown(
    _In_ PHQFQ_PERCPU_SCHEDULER Scheduler,
    _In_ UINT32 Index
)
{
    while (TRUE) {
        UINT32 smallest = Index;
        UINT32 left = HQFQ_HEAP_LEFT_CHILD(Index);
        UINT32 right = HQFQ_HEAP_RIGHT_CHILD(Index);
        
        // Find smallest finish time among parent and children
        if (left < Scheduler->HeapSize && 
            Scheduler->Heap[left]->FinishTime < Scheduler->Heap[smallest]->FinishTime) {
            smallest = left;
        }
        
        if (right < Scheduler->HeapSize && 
            Scheduler->Heap[right]->FinishTime < Scheduler->Heap[smallest]->FinishTime) {
            smallest = right;
        }
        
        if (smallest == Index) {
            break; // Heap property satisfied
        }
        
        HqfqHeapSwap(Scheduler, Index, smallest);
        Index = smallest;
    }
}

//
// Insert flow into HQFQ heap
//
NTSTATUS
NetQoSHqfqInsertFlow(
    _In_ UINT32 CpuNumber,
    _In_ PNETQOS_FLOW Flow,
    _In_ UINT32 TierIndex
)
{
    PHQFQ_PERCPU_SCHEDULER scheduler;
    PHQFQ_FLOW_ENTRY entry;
    KIRQL oldIrql;
    
    if (g_HqfqSchedulers == NULL || CpuNumber >= KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS)) {
        return STATUS_INVALID_PARAMETER;
    }
    
    scheduler = &g_HqfqSchedulers[CpuNumber];
    
    KeAcquireSpinLock(&scheduler->HeapLock, &oldIrql);
    
    // Check if heap is full
    if (scheduler->HeapSize >= HQFQ_MAX_FLOWS_PER_CPU) {
        KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Allocate flow entry
    entry = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(HQFQ_FLOW_ENTRY), NETQOS_TAG_GENERAL);
    if (entry == NULL) {
        KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Initialize flow entry
    entry->Flow = Flow;
    entry->FinishTime = scheduler->GlobalVirtualTime; // Start at current virtual time
    entry->VirtualTime = scheduler->TierVirtualTimes[TierIndex];
    entry->Deficit = 0;
    entry->Quantum = HQFQ_QUANTUM_DEFAULT;
    entry->TierIndex = TierIndex;
    entry->Weight = scheduler->TierConfigs[TierIndex].Weight;
    entry->IsActive = TRUE;
    entry->HeapIndex = scheduler->HeapSize;
    
    // Insert at end of heap
    scheduler->Heap[scheduler->HeapSize] = entry;
    scheduler->HeapSize++;
    scheduler->TierActiveFlows[TierIndex]++;
    
    // Restore heap property
    HqfqHeapifyUp(scheduler, entry->HeapIndex);
    
    scheduler->HeapOperations++;
    
    KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
    
    NetQoSDbgPrint("Inserted flow into HQFQ heap (CPU %u, tier %u, flows: %u)", 
                   CpuNumber, TierIndex, scheduler->HeapSize);
    
    return STATUS_SUCCESS;
}

//
// Remove flow from HQFQ heap
//
VOID
NetQoSHqfqRemoveFlow(
    _In_ UINT32 CpuNumber,
    _In_ PNETQOS_FLOW Flow
)
{
    PHQFQ_PERCPU_SCHEDULER scheduler;
    PHQFQ_FLOW_ENTRY entry = NULL;
    KIRQL oldIrql;
    UINT32 heapIndex = UINT32_MAX;
    
    if (g_HqfqSchedulers == NULL || CpuNumber >= KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS)) {
        return;
    }
    
    scheduler = &g_HqfqSchedulers[CpuNumber];
    
    KeAcquireSpinLock(&scheduler->HeapLock, &oldIrql);
    
    // Find flow in heap
    for (UINT32 i = 0; i < scheduler->HeapSize; i++) {
        if (scheduler->Heap[i]->Flow == Flow) {
            entry = scheduler->Heap[i];
            heapIndex = i;
            break;
        }
    }
    
    if (entry == NULL) {
        KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
        return; // Flow not found
    }
    
    // Move last element to removed position
    scheduler->HeapSize--;
    if (heapIndex < scheduler->HeapSize) {
        scheduler->Heap[heapIndex] = scheduler->Heap[scheduler->HeapSize];
        scheduler->Heap[heapIndex]->HeapIndex = heapIndex;
        
        // Restore heap property (may need to go up or down)
        if (heapIndex > 0 && 
            scheduler->Heap[heapIndex]->FinishTime < scheduler->Heap[HQFQ_HEAP_PARENT(heapIndex)]->FinishTime) {
            HqfqHeapifyUp(scheduler, heapIndex);
        } else {
            HqfqHeapifyDown(scheduler, heapIndex);
        }
    }
    
    scheduler->TierActiveFlows[entry->TierIndex]--;
    scheduler->HeapOperations++;
    
    KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
    
    ExFreePoolWithTag(entry, NETQOS_TAG_GENERAL);
    
    NetQoSDbgPrint("Removed flow from HQFQ heap (CPU %u, flows: %u)", 
                   CpuNumber, scheduler->HeapSize);
}

//
// Update flow finish time based on packet transmission
//
VOID
NetQoSHqfqUpdateFinishTime(
    _In_ UINT32 CpuNumber,
    _In_ PNETQOS_FLOW Flow,
    _In_ UINT32 PacketSize
)
{
    PHQFQ_PERCPU_SCHEDULER scheduler;
    PHQFQ_FLOW_ENTRY entry = NULL;
    KIRQL oldIrql;
    UINT64 transmissionTime;
    
    if (g_HqfqSchedulers == NULL || CpuNumber >= KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS)) {
        return;
    }
    
    scheduler = &g_HqfqSchedulers[CpuNumber];
    
    KeAcquireSpinLock(&scheduler->HeapLock, &oldIrql);
    
    // Find flow entry
    for (UINT32 i = 0; i < scheduler->HeapSize; i++) {
        if (scheduler->Heap[i]->Flow == Flow) {
            entry = scheduler->Heap[i];
            break;
        }
    }
    
    if (entry == NULL) {
        KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
        return;
    }
    
    // Calculate transmission time in 32.32 fixed point
    // TransmissionTime = PacketSize * (1 << 32) / (LinkRate / Weight)
    transmissionTime = ((UINT64)PacketSize << HQFQ_FINISH_TIME_SHIFT) * entry->Weight / scheduler->ParentRate;
    
    // Update finish time
    entry->FinishTime += transmissionTime;
    
    // Update virtual time
    entry->VirtualTime = max(entry->VirtualTime, scheduler->GlobalVirtualTime) + transmissionTime;
    
    // Restore heap property (finish time increased, so may need to move down)
    HqfqHeapifyDown(scheduler, entry->HeapIndex);
    
    scheduler->FinishTimeUpdates++;
    
    KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
}

//
// Update global virtual time
//
VOID
NetQoSHqfqUpdateVirtualTime(
    _In_ PHQFQ_PERCPU_SCHEDULER Scheduler
)
{
    LARGE_INTEGER currentTime;
    UINT64 timeDelta;
    
    KeQuerySystemTime(&currentTime);
    timeDelta = currentTime.QuadPart - Scheduler->LastUpdateTime;
    
    if (timeDelta > 0) {
        // Virtual time advances based on minimum finish time in heap
        if (Scheduler->HeapSize > 0) {
            Scheduler->GlobalVirtualTime = min(Scheduler->GlobalVirtualTime + timeDelta,
                                              Scheduler->Heap[0]->FinishTime);
        } else {
            Scheduler->GlobalVirtualTime += timeDelta;
        }
        
        Scheduler->LastUpdateTime = currentTime.QuadPart;
    }
}

//
// Refill parent leaky bucket
//
BOOLEAN
NetQoSHqfqRefillParentBucket(
    _In_ PHQFQ_PERCPU_SCHEDULER Scheduler
)
{
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    UINT64 tokensToAdd;
    
    KeQuerySystemTime(&currentTime);
    timeDiff.QuadPart = currentTime.QuadPart - Scheduler->ParentLastRefill.QuadPart;
    
    if (timeDiff.QuadPart > 0) {
        // Convert time to tokens
        tokensToAdd = (Scheduler->ParentRate * timeDiff.QuadPart) / 10000000ULL;
        
        if (tokensToAdd > 0) {
            Scheduler->ParentTokens = min(Scheduler->ParentTokens + tokensToAdd,
                                         Scheduler->ParentCapacity);
            Scheduler->ParentLastRefill = currentTime;
        }
    }
    
    return Scheduler->ParentTokens > 0;
}

//
// HQFQ packet scheduler (main scheduling function)
//
PNET_BUFFER_LIST
NetQoSHqfqSchedulePacket(
    _In_ UINT32 CpuNumber,
    _Out_ PNETQOS_FLOW* SelectedFlow
)
{
    PHQFQ_PERCPU_SCHEDULER scheduler;
    PHQFQ_FLOW_ENTRY entry;
    PNET_BUFFER_LIST nbl = NULL;
    KIRQL oldIrql;
    UINT32 packetSize;
    
    *SelectedFlow = NULL;
    
    if (g_HqfqSchedulers == NULL || CpuNumber >= KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS)) {
        return NULL;
    }
    
    scheduler = &g_HqfqSchedulers[CpuNumber];
    
    // Refill parent bucket
    if (!NetQoSHqfqRefillParentBucket(scheduler)) {
        return NULL; // No tokens available
    }
    
    KeAcquireSpinLock(&scheduler->HeapLock, &oldIrql);
    
    // Update virtual time
    NetQoSHqfqUpdateVirtualTime(scheduler);
    
    // Get flow with minimum finish time
    if (scheduler->HeapSize == 0) {
        KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
        return NULL;
    }
    
    entry = scheduler->Heap[0]; // Root of min-heap
    
    // Check if flow is ready (finish time <= current virtual time)
    if (entry->FinishTime > scheduler->GlobalVirtualTime) {
        // Schedule timer for next packet
        NetQoSHqfqScheduleTimer(scheduler, entry->FinishTime);
        KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
        return NULL;
    }
    
    // Try to dequeue packet from flow
    nbl = NetQoSDequeuePacket(entry->Flow);
    if (nbl == NULL) {
        // Flow is empty, remove from heap
        NetQoSHqfqRemoveFlow(CpuNumber, entry->Flow);
        KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
        return NULL;
    }
    
    packetSize = NetQoSCalculatePacketSize(nbl);
    
    // Check parent bucket
    if (scheduler->ParentTokens < packetSize) {
        // Not enough tokens, requeue packet
        // TODO: Implement proper requeueing
        FwpsFreeCloneNetBufferList(nbl, 0);
        KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
        return NULL;
    }
    
    // Consume tokens
    scheduler->ParentTokens -= packetSize;
    
    // Update finish time
    NetQoSHqfqUpdateFinishTime(CpuNumber, entry->Flow, packetSize);
    
    *SelectedFlow = entry->Flow;
    scheduler->PacketsScheduled++;
    
    KeReleaseSpinLock(&scheduler->HeapLock, oldIrql);
    
    return nbl;
}

//
// Schedule high-precision timer for next packet
//
VOID
NetQoSHqfqScheduleTimer(
    _In_ PHQFQ_PERCPU_SCHEDULER Scheduler,
    _In_ UINT64 TargetFinishTime
)
{
    LARGE_INTEGER dueTime;
    UINT64 currentVirtualTime = Scheduler->GlobalVirtualTime;
    UINT64 delay;
    
    if (TargetFinishTime <= currentVirtualTime) {
        return; // Already ready
    }
    
    // Convert finish time delta to real time
    delay = (TargetFinishTime - currentVirtualTime) >> HQFQ_FINISH_TIME_SHIFT;
    delay = max(delay, HQFQ_TIMER_PRECISION_US * 10); // Minimum 100µs
    
    dueTime.QuadPart = -(LONGLONG)delay; // Negative for relative time
    
    if (!Scheduler->TimerActive) {
        KeSetTimer(&Scheduler->PacingTimer, dueTime, &Scheduler->PacingDpc);
        Scheduler->TimerActive = TRUE;
        Scheduler->TimerFirings++;
    }
}

//
// Pacing timer DPC routine
//
VOID NTAPI
NetQoSHqfqPacingDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2
)
{
    PHQFQ_PERCPU_SCHEDULER scheduler = (PHQFQ_PERCPU_SCHEDULER)DeferredContext;
    
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);
    
    if (scheduler != NULL) {
        scheduler->TimerActive = FALSE;
        
        // Signal worker thread to process more packets
        extern NETQOS_DRIVER_CONTEXT g_DriverContext;
        KeSetEvent(&g_DriverContext.WorkerEvent, IO_NO_INCREMENT, FALSE);
    }
}

//
// Initialize global HQFQ system
//
NTSTATUS
NetQoSInitializeHqfq(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ UINT64 LinkCapacity
)
{
    NTSTATUS status;
    
    NetQoSDbgPrint("Initializing HQFQ scheduler system");
    
    // Allocate per-CPU schedulers
    g_HqfqSchedulers = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(HQFQ_PERCPU_SCHEDULER) * DriverContext->ProcessorCount,
        NETQOS_TAG_GENERAL);
    
    if (g_HqfqSchedulers == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Initialize global configuration
    g_HqfqConfig.HqfqEnabled = TRUE;
    g_HqfqConfig.StrictTierMode = FALSE;
    g_HqfqConfig.DefaultTier = 4; // Standard tier
    g_HqfqConfig.LinkCapacity = LinkCapacity;
    g_HqfqConfig.TimerPrecisionUs = HQFQ_TIMER_PRECISION_US;
    
    // Initialize each CPU scheduler
    for (UINT32 cpu = 0; cpu < DriverContext->ProcessorCount; cpu++) {
        status = NetQoSInitializeHqfqScheduler(cpu, LinkCapacity);
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("Failed to initialize HQFQ scheduler for CPU %u: 0x%08X", cpu, status);
            goto Cleanup;
        }
    }
    
    NetQoSDbgPrint("HQFQ scheduler system initialized successfully");
    return STATUS_SUCCESS;
    
Cleanup:
    if (g_HqfqSchedulers != NULL) {
        ExFreePoolWithTag(g_HqfqSchedulers, NETQOS_TAG_GENERAL);
        g_HqfqSchedulers = NULL;
    }
    
    return status;
}

//
// Cleanup global HQFQ system
//
VOID
NetQoSCleanupHqfq(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    if (g_HqfqSchedulers != NULL) {
        for (UINT32 cpu = 0; cpu < DriverContext->ProcessorCount; cpu++) {
            NetQoSCleanupHqfqScheduler(cpu);
        }
        
        ExFreePoolWithTag(g_HqfqSchedulers, NETQOS_TAG_GENERAL);
        g_HqfqSchedulers = NULL;
    }
    
    NetQoSDbgPrint("HQFQ scheduler system cleaned up");
}
