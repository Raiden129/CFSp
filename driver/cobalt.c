//
// NetQoS Driver - COBALT (CoDel + BLUE) Implementation
// Advanced AQM combining CoDel's adaptive delay control with BLUE's rate-based stabilization
// Optimized for Wi-Fi and variable-latency environments
//

#include "netqos_common.h"

//
// COBALT constants
//
#define COBALT_TARGET_DEFAULT_US    3000        // 3ms target delay (gaming-optimized)
#define COBALT_INTERVAL_DEFAULT_US  100000      // 100ms interval
#define COBALT_MAX_COUNT            16          // Maximum CoDel drop count

// BLUE parameters
#define BLUE_UPDATE_INTERVAL_US     50000       // 50ms BLUE update interval
#define BLUE_MAX_DROP_RATE          1024        // Maximum drop rate (1024 = 100%)
#define BLUE_IDLE_THRESHOLD         5           // Idle periods before reducing drop rate
#define BLUE_BUSY_THRESHOLD         3           // Busy periods before increasing drop rate
#define BLUE_INCREMENT              32          // Drop rate increment/decrement
#define BLUE_WIFI_BOOST             64          // Extra increment for Wi-Fi environments

// Performance constants
#define COBALT_RANDOM_SEED          0x9E3779B9  // Golden ratio for random number generation
#define US_TO_SYSTEM_TIME(us)       ((LONGLONG)(us) * 10)

//
// Per-CPU random state for BLUE probabilistic dropping
//
typedef struct _COBALT_RANDOM_STATE {
    UINT32 Seed;
    DECLSPEC_CACHEALIGN UINT32 Counter;
} COBALT_RANDOM_STATE, *PCOBALT_RANDOM_STATE;

static COBALT_RANDOM_STATE g_RandomState[64]; // Support up to 64 CPUs

//
// Initialize COBALT state for a flow
//
VOID
NetQoSInitializeCobaltState(
    _Out_ PNETQOS_COBALT_STATE CobaltState,
    _In_ UINT32 TargetDelay,
    _In_ UINT32 Interval
)
{
    RtlZeroMemory(CobaltState, sizeof(NETQOS_COBALT_STATE));
    
    CobaltState->TargetDelay = TargetDelay;
    CobaltState->Interval = Interval;
    CobaltState->BlueDropRate = 0;
    CobaltState->BlueActive = FALSE;
    
    KeQuerySystemTime(&CobaltState->LastBlueUpdate);
    
    NetQoSDbgPrint("Initialized COBALT: target=%u us, interval=%u us", 
                   TargetDelay, Interval);
}

//
// Fast random number generator for per-CPU BLUE dropping
//
FORCEINLINE
UINT32
CobaltFastRandom(
    _In_ UINT32 CpuNumber
)
{
    PCOBALT_RANDOM_STATE state = &g_RandomState[CpuNumber % 64];
    
    // Xorshift algorithm for fast random generation
    UINT32 x = state->Seed ^ InterlockedIncrement(&state->Counter);
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state->Seed = x;
    
    return x;
}

//
// Update BLUE algorithm state
//
VOID
CobaltUpdateBlueState(
    _Inout_ PNETQOS_COBALT_STATE CobaltState,
    _In_ BOOLEAN QueueIsBusy,
    _In_ BOOLEAN IsWiFi
)
{
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    UINT32 increment = BLUE_INCREMENT;
    
    KeQuerySystemTime(&currentTime);
    timeDiff.QuadPart = currentTime.QuadPart - CobaltState->LastBlueUpdate.QuadPart;
    
    // Only update BLUE state periodically
    if (timeDiff.QuadPart < US_TO_SYSTEM_TIME(BLUE_UPDATE_INTERVAL_US)) {
        return;
    }
    
    // Increase increment for Wi-Fi environments (more aggressive)
    if (IsWiFi) {
        increment += BLUE_WIFI_BOOST;
    }
    
    if (QueueIsBusy) {
        CobaltState->BusyPeriods++;
        CobaltState->IdlePeriods = 0;
        
        // Increase drop rate if consistently busy
        if (CobaltState->BusyPeriods >= BLUE_BUSY_THRESHOLD) {
            CobaltState->BlueDropRate = min(
                CobaltState->BlueDropRate + increment,
                BLUE_MAX_DROP_RATE);
            CobaltState->BlueActive = TRUE;
            CobaltState->BusyPeriods = 0;
            
            NetQoSDbgPrint("BLUE: Increased drop rate to %u", CobaltState->BlueDropRate);
        }
    } else {
        CobaltState->IdlePeriods++;
        CobaltState->BusyPeriods = 0;
        
        // Decrease drop rate if consistently idle
        if (CobaltState->IdlePeriods >= BLUE_IDLE_THRESHOLD) {
            if (CobaltState->BlueDropRate > increment) {
                CobaltState->BlueDropRate -= increment;
            } else {
                CobaltState->BlueDropRate = 0;
                CobaltState->BlueActive = FALSE;
            }
            CobaltState->IdlePeriods = 0;
            
            NetQoSDbgPrint("BLUE: Decreased drop rate to %u", CobaltState->BlueDropRate);
        }
    }
    
    CobaltState->LastBlueUpdate = currentTime;
}

//
// Check if BLUE algorithm should drop packet
//
BOOLEAN
CobaltBlueShouldDrop(
    _In_ PNETQOS_COBALT_STATE CobaltState,
    _In_ UINT32 CpuNumber
)
{
    if (!CobaltState->BlueActive || CobaltState->BlueDropRate == 0) {
        return FALSE;
    }
    
    // Probabilistic dropping based on current drop rate
    UINT32 random = CobaltFastRandom(CpuNumber);
    UINT32 threshold = (BLUE_MAX_DROP_RATE - CobaltState->BlueDropRate) << 22;
    
    return (random < threshold);
}

//
// CoDel control law for calculating next drop time
//
LARGE_INTEGER
CobaltControlLaw(
    _In_ LARGE_INTEGER DropNext,
    _In_ UINT32 Count,
    _In_ UINT32 Interval
)
{
    LARGE_INTEGER nextDrop;
    UINT64 delta;
    
    // Calculate time until next drop: interval / sqrt(count)
    // Use optimized integer square root
    UINT32 sqrtCount = 1;
    if (Count > 1) {
        sqrtCount = 1;
        UINT32 temp = Count;
        while (temp >= 4) {
            sqrtCount++;
            temp >>= 2; // Divide by 4
        }
        if (sqrtCount < 1) sqrtCount = 1;
    }
    
    delta = US_TO_SYSTEM_TIME(Interval) / sqrtCount;
    nextDrop.QuadPart = DropNext.QuadPart + delta;
    
    return nextDrop;
}

//
// Enhanced CoDel algorithm with BLUE stabilization
//
BOOLEAN
CobaltCodelShouldDrop(
    _Inout_ PNETQOS_COBALT_STATE CobaltState,
    _In_ LARGE_INTEGER SojournTime,
    _In_ LARGE_INTEGER CurrentTime
)
{
    LARGE_INTEGER targetTime = {.QuadPart = US_TO_SYSTEM_TIME(CobaltState->TargetDelay)};
    BOOLEAN drop = FALSE;
    
    if (SojournTime.QuadPart < targetTime.QuadPart) {
        //
        // Sojourn time is below target - no CoDel drop
        //
        CobaltState->FirstAboveTime.QuadPart = 0;
    } else {
        if (CobaltState->FirstAboveTime.QuadPart == 0) {
            //
            // First time sojourn exceeds target
            //
            CobaltState->FirstAboveTime = CurrentTime;
        } else {
            LARGE_INTEGER timeDiff;
            timeDiff.QuadPart = CurrentTime.QuadPart - CobaltState->FirstAboveTime.QuadPart;
            
            if (timeDiff.QuadPart >= US_TO_SYSTEM_TIME(CobaltState->Interval)) {
                //
                // Sojourn has been above target for more than interval
                //
                drop = TRUE;
            }
        }
    }
    
    if (CobaltState->Dropping) {
        if (!drop) {
            //
            // Exit dropping state
            //
            CobaltState->Dropping = FALSE;
            NetQoSDbgPrint("COBALT: Exiting CoDel dropping state");
        } else if (CurrentTime.QuadPart >= CobaltState->DropNext.QuadPart) {
            //
            // Time for next drop
            //
            CobaltState->Count++;
            if (CobaltState->Count > COBALT_MAX_COUNT) {
                CobaltState->Count = COBALT_MAX_COUNT;
            }
            
            CobaltState->DropNext = CobaltControlLaw(
                CobaltState->DropNext, 
                CobaltState->Count, 
                CobaltState->Interval);
            drop = TRUE;
            
            NetQoSDbgPrint("COBALT: CoDel dropping packet, count=%u", CobaltState->Count);
        }
    } else if (drop) {
        //
        // Enter dropping state
        //
        CobaltState->Dropping = TRUE;
        CobaltState->Count = 1;
        CobaltState->DropNext = CobaltControlLaw(
            CurrentTime, 
            CobaltState->Count, 
            CobaltState->Interval);
        
        NetQoSDbgPrint("COBALT: Entering CoDel dropping state");
    }
    
    return drop;
}

//
// Main COBALT algorithm - combines CoDel and BLUE
//
BOOLEAN
NetQoSCobaltShouldDrop(
    _In_ PNETQOS_FLOW Flow,
    _In_ LARGE_INTEGER SojournTime,
    _In_ BOOLEAN IsWiFi
)
{
    LARGE_INTEGER currentTime;
    UINT32 cpuNumber = KeGetCurrentProcessorNumber();
    BOOLEAN queueIsBusy;
    BOOLEAN codelDrop;
    BOOLEAN blueDrop;
    
    KeQuerySystemTime(&currentTime);
    
    //
    // Determine if queue is busy (threshold-based)
    //
    queueIsBusy = (Flow->QueueLength > (Flow->QueueLimit / 4)) ||
                  (SojournTime.QuadPart > US_TO_SYSTEM_TIME(Flow->CobaltState.TargetDelay * 2));
    
    //
    // Update BLUE state based on queue business
    //
    CobaltUpdateBlueState(&Flow->CobaltState, queueIsBusy, IsWiFi);
    
    //
    // Check CoDel algorithm
    //
    codelDrop = CobaltCodelShouldDrop(&Flow->CobaltState, SojournTime, currentTime);
    
    //
    // Check BLUE algorithm
    //
    blueDrop = CobaltBlueShouldDrop(&Flow->CobaltState, cpuNumber);
    
    //
    // COBALT decision: drop if either algorithm says to drop
    // But prefer CoDel for precision, BLUE for stabilization
    //
    if (codelDrop) {
        NetQoSDbgPrint("COBALT: CoDel drop (sojourn=%lld us)", 
                       SojournTime.QuadPart / 10);
        return TRUE;
    }
    
    if (blueDrop && queueIsBusy) {
        NetQoSDbgPrint("COBALT: BLUE drop (rate=%u, queue=%u)", 
                       Flow->CobaltState.BlueDropRate, Flow->QueueLength);
        return TRUE;
    }
    
    return FALSE;
}

//
// Initialize per-CPU random state
//
VOID
NetQoSInitializeCobaltRandom(
    VOID
)
{
    LARGE_INTEGER systemTime;
    KeQuerySystemTime(&systemTime);
    
    for (UINT32 i = 0; i < 64; i++) {
        g_RandomState[i].Seed = COBALT_RANDOM_SEED ^ (UINT32)systemTime.LowPart ^ (i * 0x9E3779B9);
        g_RandomState[i].Counter = i;
    }
    
    NetQoSDbgPrint("Initialized COBALT random state for %u CPUs", 64);
}

//
// Get COBALT statistics for monitoring
//
VOID
NetQoSGetCobaltStats(
    _In_ PNETQOS_FLOW Flow,
    _Out_ PUINT32 DropRate,
    _Out_ PUINT32 CodelCount,
    _Out_ PBOOLEAN BlueActive
)
{
    *DropRate = Flow->CobaltState.BlueDropRate;
    *CodelCount = Flow->CobaltState.Count;
    *BlueActive = Flow->CobaltState.BlueActive;
}

//
// Reset COBALT state (useful for flow reset or configuration changes)
//
VOID
NetQoSResetCobaltState(
    _Inout_ PNETQOS_FLOW Flow
)
{
    UINT32 targetDelay = Flow->CobaltState.TargetDelay;
    UINT32 interval = Flow->CobaltState.Interval;
    
    NetQoSInitializeCobaltState(&Flow->CobaltState, targetDelay, interval);
    
    NetQoSDbgPrint("Reset COBALT state for flow");
}

//
// Adaptive target adjustment based on network conditions
//
VOID
NetQoSAdaptCobaltTarget(
    _Inout_ PNETQOS_FLOW Flow,
    _In_ BOOLEAN IsWiFi,
    _In_ UINT32 MeasuredRtt
)
{
    UINT32 newTarget = COBALT_TARGET_DEFAULT_US;
    
    //
    // Adjust target based on environment
    //
    if (IsWiFi) {
        // Wi-Fi needs higher target due to variable delays
        newTarget = COBALT_TARGET_DEFAULT_US * 2; // 6ms for Wi-Fi
    }
    
    //
    // Further adjust based on measured RTT
    //
    if (MeasuredRtt > 0) {
        // Target should be at least 10% of RTT but not more than 50ms
        UINT32 rttBasedTarget = MeasuredRtt / 10;
        newTarget = max(newTarget, min(rttBasedTarget, 50000));
    }
    
    //
    // Only update if significantly different to avoid thrashing
    //
    if (abs((INT32)newTarget - (INT32)Flow->CobaltState.TargetDelay) > 1000) {
        Flow->CobaltState.TargetDelay = newTarget;
        NetQoSDbgPrint("Adapted COBALT target to %u us (RTT=%u us, WiFi=%d)", 
                       newTarget, MeasuredRtt, IsWiFi);
    }
}
