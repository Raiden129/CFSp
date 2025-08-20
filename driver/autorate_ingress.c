//
// NetQoS Driver - Autorate Ingress Implementation
// CAKE-style autorate with faster convergence using active probes + passive signals
// Blend packet-pair probes, CoDel marks, RTT inflation, and CE ratio for rate adaptation
//

#include "netqos_common.h"

//
// Autorate constants
//
#define AUTORATE_DEFAULT_RATE_MBPS      100         // 100 Mbps default
#define AUTORATE_MIN_RATE_MBPS          1           // 1 Mbps minimum
#define AUTORATE_MAX_RATE_MBPS          10000       // 10 Gbps maximum  
#define AUTORATE_STEP_PERCENT           3           // ±3% adjustment steps
#define AUTORATE_HYSTERESIS_PERCENT     5           // 5% hysteresis to prevent oscillation
#define AUTORATE_UPDATE_INTERVAL_MS     1000        // 1 second update interval
#define AUTORATE_PROBE_INTERVAL_MS      5000        // 5 second probe interval
#define AUTORATE_RTT_HISTORY_SIZE       32          // RTT sample history
#define AUTORATE_CONGESTION_THRESHOLD   0.02        // 2% congestion threshold

//
// Probe types for bandwidth discovery
//
typedef enum _AUTORATE_PROBE_TYPE {
    AUTORATE_PROBE_PACKET_PAIR = 0,     // Packet-pair dispersion
    AUTORATE_PROBE_RATE_INCREASE = 1,   // Rate increase probe
    AUTORATE_PROBE_RATE_DECREASE = 2,   // Rate decrease probe
    AUTORATE_PROBE_PATHLOAD = 3         // PathLoad-style probing
} AUTORATE_PROBE_TYPE;

//
// Congestion signal types
//
typedef enum _AUTORATE_SIGNAL_TYPE {
    AUTORATE_SIGNAL_RTT_INFLATION = 0,  // RTT increase detected
    AUTORATE_SIGNAL_CE_MARKING = 1,     // ECN CE marks received
    AUTORATE_SIGNAL_PACKET_LOSS = 2,    // Packet loss detected
    AUTORATE_SIGNAL_QUEUE_BUILDUP = 3,  // Queue length increase
    AUTORATE_SIGNAL_CODEL_DROP = 4      // CoDel drops observed
} AUTORATE_SIGNAL_TYPE;

//
// Autorate state
//
typedef struct _NETQOS_AUTORATE_STATE {
    // Current estimated bandwidth
    UINT64 CurrentRateBps;              // Current rate in bytes per second
    UINT64 BaselineRateBps;             // Baseline rate (no congestion)
    UINT64 ProbeRateBps;                // Rate during active probing
    
    // Rate adaptation state
    LARGE_INTEGER LastUpdate;           // Last rate update time
    LARGE_INTEGER LastProbe;            // Last active probe time
    BOOLEAN RateIncreasing;             // Direction of rate changes
    UINT32 ConsecutiveIncreases;        // Consecutive rate increases
    UINT32 ConsecutiveDecreases;        // Consecutive rate decreases
    
    // RTT measurement and tracking
    UINT32 RttSamples[AUTORATE_RTT_HISTORY_SIZE];
    UINT32 RttSampleIndex;              // Circular buffer index
    UINT32 RttSampleCount;              // Number of valid samples
    UINT32 BaselineRtt;                 // Baseline RTT (minimum observed)
    UINT32 CurrentRtt;                  // Current RTT estimate
    DOUBLE RttInflationRatio;           // Current RTT / Baseline RTT
    
    // Congestion indicators
    DOUBLE CongestionScore;             // Overall congestion score (0.0-1.0)
    UINT32 CeMarksReceived;             // CE marks in last interval
    UINT32 PacketsReceived;             // Total packets in last interval
    UINT32 PacketLossCount;             // Packet loss in last interval
    UINT32 CodelDropCount;              // CoDel drops in last interval
    
    // Active probing state
    AUTORATE_PROBE_TYPE CurrentProbeType;
    BOOLEAN ProbeActive;                // Whether probe is in progress
    UINT32 ProbePacketsSent;           // Packets sent during probe
    LARGE_INTEGER ProbeStartTime;       // When current probe started
    UINT64 ProbeTargetRate;            // Target rate for probe
    
    // Packet-pair probe state
    LARGE_INTEGER PairPacket1Time;      // First packet timestamp
    LARGE_INTEGER PairPacket2Time;      // Second packet timestamp
    UINT32 PairPacket1Size;            // First packet size
    UINT32 PairPacket2Size;            // Second packet size
    BOOLEAN PairProbeValid;            // Whether pair measurement is valid
    
    // Adaptation parameters
    DOUBLE LearningRate;                // Rate adaptation learning rate
    DOUBLE CongestionSensitivity;       // Sensitivity to congestion signals
    UINT32 AdaptationMode;              // Conservative/Aggressive/Balanced
    
    // Statistics
    UINT64 TotalRateUpdates;
    UINT64 TotalProbesSent;
    UINT64 SuccessfulProbes;
    UINT64 CongestionEvents;
    
} NETQOS_AUTORATE_STATE, *PNETQOS_AUTORATE_STATE;

//
// Per-interface autorate context
//
typedef struct _NETQOS_AUTORATE_CONTEXT {
    NETQOS_AUTORATE_STATE State;
    KSPIN_LOCK StateLock;               // Protect state updates
    BOOLEAN AutorateEnabled;            // Whether autorate is enabled
    BOOLEAN ProbeEnabled;               // Whether active probing is enabled
    NET_IFINDEX InterfaceIndex;         // Interface being monitored
    
    // Configuration
    UINT64 ManualRateOverride;          // Manual rate override (0 = auto)
    UINT32 UpdateIntervalMs;            // Update interval
    UINT32 ProbeIntervalMs;             // Probe interval
    DOUBLE StepPercent;                 // Rate adjustment step size
    DOUBLE HysteresisPercent;           // Hysteresis threshold
    
} NETQOS_AUTORATE_CONTEXT, *PNETQOS_AUTORATE_CONTEXT;

//
// Global autorate contexts (per interface)
//
#define AUTORATE_MAX_INTERFACES 16
static NETQOS_AUTORATE_CONTEXT g_AutorateContexts[AUTORATE_MAX_INTERFACES];
static UINT32 g_AutorateContextCount = 0;
static KSPIN_LOCK g_AutorateGlobalLock;

//
// Initialize autorate system
//
NTSTATUS
NetQoSInitializeAutorate(
    VOID
)
{
    NetQoSDbgPrint("Initializing autorate ingress system");
    
    RtlZeroMemory(g_AutorateContexts, sizeof(g_AutorateContexts));
    g_AutorateContextCount = 0;
    KeInitializeSpinLock(&g_AutorateGlobalLock);
    
    return STATUS_SUCCESS;
}

//
// Cleanup autorate system
//
VOID
NetQoSCleanupAutorate(
    VOID
)
{
    NetQoSDbgPrint("Cleaning up autorate ingress system");
    
    // Cleanup is implicit since contexts are statically allocated
}

//
// Add interface for autorate monitoring
//
NTSTATUS
NetQoSAddAutorateInterface(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ UINT64 InitialRateBps
)
{
    PNETQOS_AUTORATE_CONTEXT context;
    KIRQL oldIrql;
    
    KeAcquireSpinLock(&g_AutorateGlobalLock, &oldIrql);
    
    if (g_AutorateContextCount >= AUTORATE_MAX_INTERFACES) {
        KeReleaseSpinLock(&g_AutorateGlobalLock, oldIrql);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    context = &g_AutorateContexts[g_AutorateContextCount++];
    RtlZeroMemory(context, sizeof(NETQOS_AUTORATE_CONTEXT));
    
    // Initialize context
    context->InterfaceIndex = InterfaceIndex;
    context->AutorateEnabled = TRUE;
    context->ProbeEnabled = TRUE;
    KeInitializeSpinLock(&context->StateLock);
    
    // Initialize state
    context->State.CurrentRateBps = InitialRateBps;
    context->State.BaselineRateBps = InitialRateBps;
    context->State.ProbeRateBps = InitialRateBps;
    context->State.LearningRate = 0.1;
    context->State.CongestionSensitivity = 1.0;
    context->State.AdaptationMode = 1; // Balanced
    
    KeQuerySystemTime(&context->State.LastUpdate);
    KeQuerySystemTime(&context->State.LastProbe);
    
    // Initialize configuration
    context->UpdateIntervalMs = AUTORATE_UPDATE_INTERVAL_MS;
    context->ProbeIntervalMs = AUTORATE_PROBE_INTERVAL_MS;
    context->StepPercent = AUTORATE_STEP_PERCENT / 100.0;
    context->HysteresisPercent = AUTORATE_HYSTERESIS_PERCENT / 100.0;
    
    KeReleaseSpinLock(&g_AutorateGlobalLock, oldIrql);
    
    NetQoSDbgPrint("Added autorate interface %u (initial rate: %llu bps)", 
                   InterfaceIndex, InitialRateBps);
    
    return STATUS_SUCCESS;
}

//
// Find autorate context for interface
//
PNETQOS_AUTORATE_CONTEXT
NetQoSFindAutorateContext(
    _In_ NET_IFINDEX InterfaceIndex
)
{
    for (UINT32 i = 0; i < g_AutorateContextCount; i++) {
        if (g_AutorateContexts[i].InterfaceIndex == InterfaceIndex) {
            return &g_AutorateContexts[i];
        }
    }
    return NULL;
}

//
// Update RTT sample history
//
VOID
NetQoSUpdateRttSample(
    _Inout_ PNETQOS_AUTORATE_STATE State,
    _In_ UINT32 RttMicroseconds
)
{
    if (RttMicroseconds == 0) {
        return;
    }
    
    // Add to circular buffer
    State->RttSamples[State->RttSampleIndex] = RttMicroseconds;
    State->RttSampleIndex = (State->RttSampleIndex + 1) % AUTORATE_RTT_HISTORY_SIZE;
    
    if (State->RttSampleCount < AUTORATE_RTT_HISTORY_SIZE) {
        State->RttSampleCount++;
    }
    
    // Update baseline RTT (minimum observed)
    if (State->BaselineRtt == 0 || RttMicroseconds < State->BaselineRtt) {
        State->BaselineRtt = RttMicroseconds;
    }
    
    // Calculate current RTT estimate (median of recent samples)
    UINT32 samples[AUTORATE_RTT_HISTORY_SIZE];
    UINT32 count = min(State->RttSampleCount, 8); // Use last 8 samples
    
    for (UINT32 i = 0; i < count; i++) {
        UINT32 idx = (State->RttSampleIndex - 1 - i + AUTORATE_RTT_HISTORY_SIZE) % AUTORATE_RTT_HISTORY_SIZE;
        samples[i] = State->RttSamples[idx];
    }
    
    // Simple bubble sort for median
    for (UINT32 i = 0; i < count - 1; i++) {
        for (UINT32 j = 0; j < count - 1 - i; j++) {
            if (samples[j] > samples[j + 1]) {
                UINT32 temp = samples[j];
                samples[j] = samples[j + 1];
                samples[j + 1] = temp;
            }
        }
    }
    
    State->CurrentRtt = (count > 0) ? samples[count / 2] : RttMicroseconds;
    
    // Calculate RTT inflation ratio
    if (State->BaselineRtt > 0) {
        State->RttInflationRatio = (DOUBLE)State->CurrentRtt / State->BaselineRtt;
    } else {
        State->RttInflationRatio = 1.0;
    }
}

//
// Calculate congestion score based on multiple signals
//
DOUBLE
NetQoSCalculateCongestionScore(
    _In_ PNETQOS_AUTORATE_STATE State
)
{
    DOUBLE score = 0.0;
    
    // RTT inflation signal (weight: 0.4)
    if (State->RttInflationRatio > 1.0) {
        DOUBLE rttScore = min(1.0, (State->RttInflationRatio - 1.0) * 2.0);
        score += rttScore * 0.4;
    }
    
    // CE marking signal (weight: 0.3)
    if (State->PacketsReceived > 0) {
        DOUBLE ceScore = (DOUBLE)State->CeMarksReceived / State->PacketsReceived;
        score += min(1.0, ceScore * 10.0) * 0.3;
    }
    
    // Packet loss signal (weight: 0.2)
    if (State->PacketsReceived > 0) {
        DOUBLE lossScore = (DOUBLE)State->PacketLossCount / State->PacketsReceived;
        score += min(1.0, lossScore * 20.0) * 0.2;
    }
    
    // CoDel drops signal (weight: 0.1)
    if (State->PacketsReceived > 0) {
        DOUBLE codelScore = (DOUBLE)State->CodelDropCount / State->PacketsReceived;
        score += min(1.0, codelScore * 5.0) * 0.1;
    }
    
    return min(1.0, score);
}

//
// Start active probe
//
VOID
NetQoSStartAutorateProbe(
    _Inout_ PNETQOS_AUTORATE_STATE State,
    _In_ AUTORATE_PROBE_TYPE ProbeType
)
{
    if (State->ProbeActive) {
        return; // Probe already active
    }
    
    KeQuerySystemTime(&State->ProbeStartTime);
    State->ProbeActive = TRUE;
    State->CurrentProbeType = ProbeType;
    State->ProbePacketsSent = 0;
    
    switch (ProbeType) {
        case AUTORATE_PROBE_PACKET_PAIR:
            State->PairProbeValid = FALSE;
            break;
            
        case AUTORATE_PROBE_RATE_INCREASE:
            State->ProbeTargetRate = State->CurrentRateBps * 1.1; // +10% probe
            break;
            
        case AUTORATE_PROBE_RATE_DECREASE:
            State->ProbeTargetRate = State->CurrentRateBps * 0.9; // -10% probe
            break;
            
        case AUTORATE_PROBE_PATHLOAD:
            State->ProbeTargetRate = State->CurrentRateBps * 1.05; // +5% probe
            break;
    }
    
    State->TotalProbesSent++;
    
    NetQoSDbgPrint("Started autorate probe type %d (target rate: %llu bps)", 
                   ProbeType, State->ProbeTargetRate);
}

//
// Process packet-pair probe
//
VOID
NetQoSProcessPacketPairProbe(
    _Inout_ PNETQOS_AUTORATE_STATE State,
    _In_ UINT32 PacketSize,
    _In_ LARGE_INTEGER Timestamp
)
{
    if (State->CurrentProbeType != AUTORATE_PROBE_PACKET_PAIR) {
        return;
    }
    
    if (State->PairPacket1Time.QuadPart == 0) {
        // First packet of pair
        State->PairPacket1Time = Timestamp;
        State->PairPacket1Size = PacketSize;
    } else {
        // Second packet of pair
        State->PairPacket2Time = Timestamp;
        State->PairPacket2Size = PacketSize;
        
        // Calculate dispersion
        LARGE_INTEGER dispersion;
        dispersion.QuadPart = State->PairPacket2Time.QuadPart - State->PairPacket1Time.QuadPart;
        
        if (dispersion.QuadPart > 0) {
            // Estimate bandwidth: TotalBytes / Dispersion
            UINT32 totalBytes = State->PairPacket1Size + State->PairPacket2Size;
            UINT64 estimatedBw = (totalBytes * 10000000ULL) / dispersion.QuadPart; // bytes/sec
            
            // Update rate estimate
            State->ProbeRateBps = estimatedBw;
            State->PairProbeValid = TRUE;
            
            NetQoSDbgPrint("Packet-pair probe: %u bytes in %lld µs = %llu bps",
                          totalBytes, dispersion.QuadPart / 10, estimatedBw);
        }
        
        // Complete probe
        State->ProbeActive = FALSE;
    }
}

//
// Update ingress rate based on congestion signals
//
VOID
NetQoSUpdateIngressRate(
    _Inout_ PNETQOS_AUTORATE_CONTEXT Context
)
{
    PNETQOS_AUTORATE_STATE state = &Context->State;
    KIRQL oldIrql;
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    
    KeAcquireSpinLock(&Context->StateLock, &oldIrql);
    
    KeQuerySystemTime(&currentTime);
    timeDiff.QuadPart = currentTime.QuadPart - state->LastUpdate.QuadPart;
    
    // Check if it's time to update
    if (timeDiff.QuadPart < (Context->UpdateIntervalMs * 10000LL)) {
        KeReleaseSpinLock(&Context->StateLock, oldIrql);
        return;
    }
    
    // Calculate congestion score
    state->CongestionScore = NetQoSCalculateCongestionScore(state);
    
    // Determine rate adjustment
    UINT64 newRate = state->CurrentRateBps;
    DOUBLE adjustmentFactor = 1.0;
    
    if (state->CongestionScore > AUTORATE_CONGESTION_THRESHOLD) {
        // Decrease rate due to congestion
        adjustmentFactor = 1.0 - (Context->StepPercent * state->CongestionSensitivity);
        state->RateIncreasing = FALSE;
        state->ConsecutiveDecreases++;
        state->ConsecutiveIncreases = 0;
        state->CongestionEvents++;
        
    } else if (state->CongestionScore < AUTORATE_CONGESTION_THRESHOLD * 0.5) {
        // Increase rate tentatively
        adjustmentFactor = 1.0 + (Context->StepPercent * state->LearningRate);
        state->RateIncreasing = TRUE;
        state->ConsecutiveIncreases++;
        state->ConsecutiveDecreases = 0;
        
    } else {
        // Stay stable
        state->ConsecutiveIncreases = 0;
        state->ConsecutiveDecreases = 0;
    }
    
    // Apply hysteresis to prevent oscillation
    DOUBLE currentChangePercent = abs((INT64)(adjustmentFactor * state->CurrentRateBps - state->CurrentRateBps)) * 100.0 / state->CurrentRateBps;
    if (currentChangePercent < Context->HysteresisPercent) {
        adjustmentFactor = 1.0; // No change
    }
    
    // Calculate new rate
    newRate = (UINT64)(state->CurrentRateBps * adjustmentFactor);
    
    // Clamp to limits
    UINT64 minRate = AUTORATE_MIN_RATE_MBPS * 1000000ULL / 8;
    UINT64 maxRate = AUTORATE_MAX_RATE_MBPS * 1000000ULL / 8;
    newRate = max(minRate, min(maxRate, newRate));
    
    // Apply manual override if set
    if (Context->ManualRateOverride > 0) {
        newRate = Context->ManualRateOverride;
    }
    
    // Update rate if changed
    if (newRate != state->CurrentRateBps) {
        NetQoSDbgPrint("Autorate update: %llu -> %llu bps (congestion: %.3f, factor: %.3f)",
                       state->CurrentRateBps, newRate, state->CongestionScore, adjustmentFactor);
        
        state->CurrentRateBps = newRate;
        state->TotalRateUpdates++;
        
        // Apply new rate to token bucket
        extern NETQOS_DRIVER_CONTEXT g_DriverContext;
        NetQoSUpdateTokenBucketRate(&g_DriverContext.IngressBucket, newRate);
    }
    
    // Reset interval counters
    state->CeMarksReceived = 0;
    state->PacketsReceived = 0;
    state->PacketLossCount = 0;
    state->CodelDropCount = 0;
    state->LastUpdate = currentTime;
    
    KeReleaseSpinLock(&Context->StateLock, oldIrql);
}

//
// Process received packet for autorate
//
VOID
NetQoSProcessAutoratePacket(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ UINT32 PacketSize,
    _In_ BOOLEAN CeMarked,
    _In_ UINT32 RttMicroseconds
)
{
    PNETQOS_AUTORATE_CONTEXT context;
    KIRQL oldIrql;
    
    context = NetQoSFindAutorateContext(InterfaceIndex);
    if (context == NULL || !context->AutorateEnabled) {
        return;
    }
    
    KeAcquireSpinLock(&context->StateLock, &oldIrql);
    
    // Update counters
    context->State.PacketsReceived++;
    if (CeMarked) {
        context->State.CeMarksReceived++;
    }
    
    // Update RTT measurement
    if (RttMicroseconds > 0) {
        NetQoSUpdateRttSample(&context->State, RttMicroseconds);
    }
    
    // Process active probe if in progress
    if (context->State.ProbeActive) {
        LARGE_INTEGER timestamp;
        KeQuerySystemTime(&timestamp);
        
        context->State.ProbePacketsSent++;
        
        if (context->State.CurrentProbeType == AUTORATE_PROBE_PACKET_PAIR) {
            NetQoSProcessPacketPairProbe(&context->State, PacketSize, timestamp);
        }
    }
    
    KeReleaseSpinLock(&context->StateLock, oldIrql);
    
    // Trigger rate update
    NetQoSUpdateIngressRate(context);
}

//
// Report congestion signal to autorate
//
VOID
NetQoSReportCongestionSignal(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ AUTORATE_SIGNAL_TYPE SignalType,
    _In_ UINT32 SignalStrength
)
{
    PNETQOS_AUTORATE_CONTEXT context;
    KIRQL oldIrql;
    
    context = NetQoSFindAutorateContext(InterfaceIndex);
    if (context == NULL || !context->AutorateEnabled) {
        return;
    }
    
    KeAcquireSpinLock(&context->StateLock, &oldIrql);
    
    switch (SignalType) {
        case AUTORATE_SIGNAL_PACKET_LOSS:
            context->State.PacketLossCount += SignalStrength;
            break;
            
        case AUTORATE_SIGNAL_CODEL_DROP:
            context->State.CodelDropCount += SignalStrength;
            break;
            
        case AUTORATE_SIGNAL_RTT_INFLATION:
        case AUTORATE_SIGNAL_CE_MARKING:
        case AUTORATE_SIGNAL_QUEUE_BUILDUP:
            // These are handled in packet processing
            break;
    }
    
    KeReleaseSpinLock(&context->StateLock, oldIrql);
}

//
// Periodic autorate processing
//
VOID
NetQoSPeriodicAutorateUpdate(
    VOID
)
{
    static UINT32 updateCounter = 0;
    
    // Update every few iterations to reduce overhead
    if ((++updateCounter % 5) != 0) {
        return;
    }
    
    for (UINT32 i = 0; i < g_AutorateContextCount; i++) {
        PNETQOS_AUTORATE_CONTEXT context = &g_AutorateContexts[i];
        
        if (!context->AutorateEnabled) {
            continue;
        }
        
        // Trigger rate update
        NetQoSUpdateIngressRate(context);
        
        // Check if we should start a probe
        if (context->ProbeEnabled && !context->State.ProbeActive) {
            LARGE_INTEGER currentTime;
            LARGE_INTEGER timeDiff;
            
            KeQuerySystemTime(&currentTime);
            timeDiff.QuadPart = currentTime.QuadPart - context->State.LastProbe.QuadPart;
            
            if (timeDiff.QuadPart >= (context->ProbeIntervalMs * 10000LL)) {
                NetQoSStartAutorateProbe(&context->State, AUTORATE_PROBE_PACKET_PAIR);
                context->State.LastProbe = currentTime;
            }
        }
    }
}

//
// Configure autorate parameters
//
NTSTATUS
NetQoSConfigureAutorate(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ BOOLEAN EnableAutorate,
    _In_ BOOLEAN EnableProbes,
    _In_ UINT64 ManualRateOverride,
    _In_ DOUBLE LearningRate,
    _In_ DOUBLE CongestionSensitivity
)
{
    PNETQOS_AUTORATE_CONTEXT context;
    KIRQL oldIrql;
    
    context = NetQoSFindAutorateContext(InterfaceIndex);
    if (context == NULL) {
        return STATUS_NOT_FOUND;
    }
    
    KeAcquireSpinLock(&context->StateLock, &oldIrql);
    
    context->AutorateEnabled = EnableAutorate;
    context->ProbeEnabled = EnableProbes;
    context->ManualRateOverride = ManualRateOverride;
    context->State.LearningRate = LearningRate;
    context->State.CongestionSensitivity = CongestionSensitivity;
    
    KeReleaseSpinLock(&context->StateLock, oldIrql);
    
    NetQoSDbgPrint("Configured autorate for interface %u: enabled=%d, probes=%d, manual=%llu",
                   InterfaceIndex, EnableAutorate, EnableProbes, ManualRateOverride);
    
    return STATUS_SUCCESS;
}

//
// Get autorate statistics
//
NTSTATUS
NetQoSGetAutorateStats(
    _In_ NET_IFINDEX InterfaceIndex,
    _Out_ PNETQOS_AUTORATE_STATS Stats
)
{
    PNETQOS_AUTORATE_CONTEXT context;
    KIRQL oldIrql;
    
    context = NetQoSFindAutorateContext(InterfaceIndex);
    if (context == NULL) {
        return STATUS_NOT_FOUND;
    }
    
    KeAcquireSpinLock(&context->StateLock, &oldIrql);
    
    Stats->CurrentRateBps = context->State.CurrentRateBps;
    Stats->BaselineRateBps = context->State.BaselineRateBps;
    Stats->CongestionScore = context->State.CongestionScore;
    Stats->BaselineRtt = context->State.BaselineRtt;
    Stats->CurrentRtt = context->State.CurrentRtt;
    Stats->RttInflationRatio = context->State.RttInflationRatio;
    Stats->TotalRateUpdates = context->State.TotalRateUpdates;
    Stats->TotalProbesSent = context->State.TotalProbesSent;
    Stats->CongestionEvents = context->State.CongestionEvents;
    Stats->ProbeActive = context->State.ProbeActive;
    
    KeReleaseSpinLock(&context->StateLock, oldIrql);
    
    return STATUS_SUCCESS;
}
