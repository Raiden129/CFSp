//
// NetQoS Driver - Common definitions and structures
// Advanced Network QoS with FQ-CoDel and Traffic Shaping
//

#ifndef _NETQOS_COMMON_H_
#define _NETQOS_COMMON_H_

#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <initguid.h>
#include <fwpsk.h>
#include <fwpmk.h>
#include <ndis.h>
#include <ntstrsafe.h>

//
// Driver version and identification
//
#define NETQOS_DRIVER_VERSION_MAJOR     1
#define NETQOS_DRIVER_VERSION_MINOR     0
#define NETQOS_DRIVER_VERSION_BUILD     0
#define NETQOS_DRIVER_VERSION_REVISION  1

//
// Device and symbolic link names
//
#define NETQOS_DEVICE_NAME              L"\\Device\\NetQoSDriver"
#define NETQOS_SYMBOLIC_LINK_NAME       L"\\DosDevices\\NetQoSDriver"

//
// Performance constraints
//
#define NETQOS_MAX_PACKET_LATENCY_US    150     // Target: <150 microseconds per packet
#define NETQOS_TARGET_THROUGHPUT_GBPS   1       // Target: 1 Gbps
#define NETQOS_BATCH_SIZE               32      // Process packets in batches
#define NETQOS_MAX_FLOWS                65536   // Maximum concurrent flows
#define NETQOS_MAX_INTERFACES           16      // Maximum supported interfaces
#define NETQOS_FLOW_TIMEOUT_SEC         300     // Flow timeout in seconds
#define NETQOS_MAX_QUEUE_SIZE           1000    // Maximum packets per queue

//
// Hash table configuration (8-way set-associative like Cake)
//
#define NETQOS_HASH_BUCKETS             8192    // Number of hash buckets
#define NETQOS_HASH_WAYS                8       // 8-way set-associative
#define NETQOS_HASH_BUCKET_SIZE         (NETQOS_HASH_WAYS * sizeof(PNETQOS_FLOW))

//
// Queue limits and CoDel parameters
//
#define NETQOS_DEFAULT_QUEUE_LIMIT      1000    // Default queue limit in packets
#define NETQOS_CODEL_TARGET_MS          5       // CoDel target delay (5ms)
#define NETQOS_CODEL_INTERVAL_MS        100     // CoDel interval (100ms)
#define NETQOS_DRR_QUANTUM              1514    // DRR quantum (MTU size)

//
// Token bucket parameters
//
#define NETQOS_TOKEN_BUCKET_SIZE        (10 * 1024 * 1024)  // 10MB bucket
#define NETQOS_MIN_BANDWIDTH_BPS        1000                // 1 Kbps minimum
#define NETQOS_MAX_BANDWIDTH_BPS        (10ULL * 1024 * 1024 * 1024) // 10 Gbps maximum

//
// IOCTL definitions
//
#define NETQOS_IOCTL_BASE               0x8000

#define IOCTL_NETQOS_SET_BANDWIDTH \
    CTL_CODE(FILE_DEVICE_NETWORK, NETQOS_IOCTL_BASE + 1, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_NETQOS_GET_STATS \
    CTL_CODE(FILE_DEVICE_NETWORK, NETQOS_IOCTL_BASE + 2, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_NETQOS_SET_PRESET \
    CTL_CODE(FILE_DEVICE_NETWORK, NETQOS_IOCTL_BASE + 3, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_NETQOS_LIST_FLOWS \
    CTL_CODE(FILE_DEVICE_NETWORK, NETQOS_IOCTL_BASE + 4, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_NETQOS_SET_DSCP_POLICY \
    CTL_CODE(FILE_DEVICE_NETWORK, NETQOS_IOCTL_BASE + 5, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_NETQOS_ENABLE_CAKE_FEATURES \
    CTL_CODE(FILE_DEVICE_NETWORK, NETQOS_IOCTL_BASE + 6, METHOD_BUFFERED, FILE_ANY_ACCESS)

//
// Flow key for 5-tuple classification
//
typedef struct _NETQOS_FLOW_KEY {
    union {
        struct {
            UINT32 SrcIPv4;
            UINT32 DstIPv4;
            UINT32 Reserved1;
            UINT32 Reserved2;
        } IPv4;
        struct {
            UINT8 SrcIPv6[16];
            UINT8 DstIPv6[16];
        } IPv6;
    } Address;
    UINT16 SrcPort;
    UINT16 DstPort;
    UINT8 Protocol;
    UINT8 IpVersion;    // 4 or 6
    UINT16 Reserved;
} NETQOS_FLOW_KEY, *PNETQOS_FLOW_KEY;

//
// COBALT (CoDel + BLUE) state per flow  
//
typedef struct _NETQOS_COBALT_STATE {
    // CoDel state
    LARGE_INTEGER FirstAboveTime;   // Time when delay first went above target
    LARGE_INTEGER DropNext;         // Time for next drop
    UINT32 Count;                   // Drop count
    BOOLEAN Dropping;               // Currently in dropping state
    
    // BLUE state for stabilization
    UINT32 BlueDropRate;            // Current drop rate (0-1024)
    LARGE_INTEGER LastBlueUpdate;   // Last time BLUE was updated
    UINT32 IdlePeriods;             // Consecutive idle periods
    UINT32 BusyPeriods;             // Consecutive busy periods
    BOOLEAN BlueActive;             // Whether BLUE is actively dropping
    
    // COBALT thresholds
    UINT32 TargetDelay;             // Target delay in microseconds
    UINT32 Interval;                // Update interval in microseconds
    
} NETQOS_COBALT_STATE, *PNETQOS_COBALT_STATE;

//
// Per-flow statistics
//
typedef struct _NETQOS_FLOW_STATS {
    UINT64 PacketsEnqueued;
    UINT64 PacketsDequeued;
    UINT64 PacketsDropped;
    UINT64 BytesEnqueued;
    UINT64 BytesDequeued;
    UINT64 BytesDropped;
    UINT32 CurrentQueueDepth;
    UINT32 MaxQueueDepth;
    LARGE_INTEGER LastActivity;
    LARGE_INTEGER SojournTime;      // Current sojourn time
} NETQOS_FLOW_STATS, *PNETQOS_FLOW_STATS;

//
// Flow structure
//
typedef struct _NETQOS_FLOW {
    LIST_ENTRY ListEntry;           // For hash bucket chaining
    NETQOS_FLOW_KEY Key;            // Flow identification
    
    // Queueing state
    LIST_ENTRY PacketQueue;         // Queue of packets
    UINT32 QueueLength;             // Current queue length
    UINT32 QueueLimit;              // Maximum queue length
    
    // DRR state
    UINT32 Deficit;                 // DRR deficit counter
    UINT32 Quantum;                 // DRR quantum
    
    // COBALT state (CoDel + BLUE)
    NETQOS_COBALT_STATE CobaltState;
    
    // Statistics
    NETQOS_FLOW_STATS Stats;
    
    // Timestamps
    LARGE_INTEGER LastActivity;
    LARGE_INTEGER CreationTime;
    
    // Priority and classification
    UINT8 Priority;                 // Current flow priority (0-7)
    UINT8 Reserved1;
    UINT16 Reserved2;
    
    // CAKE isolation state
    NETQOS_CAKE_ISOLATION CakeIsolation;
    
    // Reference counting
    LONG RefCount;
    
    // Per-CPU flow management
    LIST_ENTRY PerCpuListEntry;    // For per-CPU flow lists
    UINT32 AssignedCpu;            // CPU this flow is assigned to
    BOOLEAN IsActive;              // Whether flow has queued packets
    LARGE_INTEGER LastCpuActivity; // Last activity on assigned CPU
    
    // Offload-aware fairness state
    NETQOS_OFFLOAD_STATE OffloadState;
    
    // Dual queue (L4S) state
    NETQOS_DUAL_QUEUE DualQueue;
    NETQOS_L4S_PROBE_STATE L4sProbeState;
    
    // HQFQ scheduler entry (when using HQFQ instead of DRR)
    PHQFQ_FLOW_ENTRY HqfqEntry;
    BOOLEAN UseHqfqScheduler;
    
} NETQOS_FLOW, *PNETQOS_FLOW;

//
// Packet descriptor for queuing
//
typedef struct _NETQOS_PACKET {
    LIST_ENTRY ListEntry;
    PNET_BUFFER_LIST NetBufferList;
    LARGE_INTEGER EnqueueTime;      // For sojourn time calculation
    UINT32 PacketSize;              // Wire size including overhead
    UINT8 Priority;                 // DSCP-derived priority
} NETQOS_PACKET, *PNETQOS_PACKET;

//
// Token bucket state
//
typedef struct _NETQOS_TOKEN_BUCKET {
    UINT64 Tokens;                  // Current token count
    UINT64 Capacity;                // Bucket capacity
    UINT64 Rate;                    // Refill rate (tokens per second)
    LARGE_INTEGER LastRefill;       // Last refill time
    KSPIN_LOCK Lock;                // Synchronization
} NETQOS_TOKEN_BUCKET, *PNETQOS_TOKEN_BUCKET;

//
// Global driver context
//
typedef struct _NETQOS_DRIVER_CONTEXT {
    // WFP engine handle
    HANDLE WfpEngineHandle;
    
    // Callout IDs
    UINT32 InboundCalloutIdV4;
    UINT32 OutboundCalloutIdV4;
    UINT32 InboundCalloutIdV6;
    UINT32 OutboundCalloutIdV6;
    
    // Injection handles
    HANDLE InjectionHandle;
    
    // Flow hash table (8-way set-associative)
    PLIST_ENTRY FlowHashTable;
    KSPIN_LOCK HashTableLock[NETQOS_HASH_BUCKETS];
    
    // Token buckets
    NETQOS_TOKEN_BUCKET IngressBucket;
    NETQOS_TOKEN_BUCKET EgressBucket;
    
    // Worker thread for deferred processing
    PKTHREAD WorkerThread;
    KEVENT WorkerEvent;
    BOOLEAN StopWorker;
    
    // Per-CPU data structures
    ULONG ProcessorCount;
    PNETQOS_PERCPU_DATA PerCpuData;
    
    // Global statistics
    NETQOS_GLOBAL_STATS GlobalStats;
    
    // Configuration
    NETQOS_CONFIG Config;
    
    // LWF (Lightweight Filter) support
    PDRIVER_OBJECT WdfDriverObject;
    BOOLEAN LwfEnabled;
    BOOLEAN CompatibilityMode;
    
    // Hardware offload and DCB ETS support
    BOOLEAN HardwareQosEnabled;
    BOOLEAN HardwareQosSupported;
    NETQOS_HARDWARE_QOS_CAPABILITIES HardwareCapabilities;
    NETQOS_HARDWARE_QOS_CONFIG HardwareConfig;
    NETQOS_HARDWARE_QOS_STATS HardwareStats;
    
    // Virtual miniport (MUX) support
    BOOLEAN VirtualMiniportEnabled;
    BOOLEAN VirtualMiniportSupported;
    NETQOS_VIRTUAL_MINIPORT_CONTEXT VirtualMiniportContext;
    NETQOS_VIRTUAL_MINIPORT_STATS VirtualMiniportStats;
    
} NETQOS_DRIVER_CONTEXT, *PNETQOS_DRIVER_CONTEXT;

//
// Lock-free ring buffer for high-performance packet processing
//
typedef struct _NETQOS_LOCKFREE_RING {
    DECLSPEC_CACHEALIGN volatile LONG Head;     // Producer index (cache-line aligned)
    DECLSPEC_CACHEALIGN volatile LONG Tail;     // Consumer index (cache-line aligned)
    UINT32 Mask;                                // Ring buffer mask (size - 1)
    PNETQOS_PACKET* Entries;                    // Ring buffer entries
} NETQOS_LOCKFREE_RING, *PNETQOS_LOCKFREE_RING;

//
// Per-CPU flow table entry (CPU-local flows to minimize locking)
//
typedef struct _NETQOS_PERCPU_FLOW_TABLE {
    DECLSPEC_CACHEALIGN KSPIN_LOCK Lock;
    LIST_ENTRY ActiveFlows;         // Flows with queued packets
    LIST_ENTRY IdleFlows;           // Flows without queued packets
    UINT32 ActiveFlowCount;
    UINT32 TotalFlowCount;
    LARGE_INTEGER LastCleanup;
} NETQOS_PERCPU_FLOW_TABLE, *PNETQOS_PERCPU_FLOW_TABLE;

//
// Per-CPU data to minimize locking and maximize cache efficiency
//
typedef struct _NETQOS_PERCPU_DATA {
    // Lock-free ring buffer for packets (power of 2 size for fast modulo)
    DECLSPEC_CACHEALIGN NETQOS_LOCKFREE_RING IngressRing;
    DECLSPEC_CACHEALIGN NETQOS_LOCKFREE_RING EgressRing;
    
    // CPU-local flow table for RSS flows
    NETQOS_PERCPU_FLOW_TABLE FlowTable;
    
    // Local batch buffers
    PNET_BUFFER_LIST BatchBuffer[NETQOS_BATCH_SIZE];
    PNETQOS_FLOW FlowBuffer[NETQOS_BATCH_SIZE];
    UINT32 BatchCount;
    
    // CPU-local DRR scheduler state
    UINT32 LastServedFlow;          // Round-robin position
    LARGE_INTEGER QuantumResetTime; // When to reset all deficits
    
    // CPU-local statistics (avoid cache bouncing)
    DECLSPEC_CACHEALIGN UINT64 PacketsProcessed;
    UINT64 PacketsDropped;
    UINT64 BytesProcessed;
    UINT64 CyclesSpent;
    
    // Performance counters
    UINT64 FastPathHits;
    UINT64 SlowPathHits;
    UINT64 CacheHits;
    UINT64 CacheMisses;
    UINT64 LockContentions;
    
    // RSS affinity info
    UINT32 CpuNumber;
    UINT32 RssHash;                 // RSS hash base for this CPU
    
} NETQOS_PERCPU_DATA, *PNETQOS_PERCPU_DATA;

//
// Global statistics
//
typedef struct _NETQOS_GLOBAL_STATS {
    UINT64 TotalPacketsProcessed;
    UINT64 TotalPacketsDropped;
    UINT64 TotalBytesProcessed;
    UINT64 TotalBytesDropped;
    UINT32 ActiveFlows;
    UINT32 TotalFlows;
    LARGE_INTEGER UptimeStart;
} NETQOS_GLOBAL_STATS, *PNETQOS_GLOBAL_STATS;

//
// CAKE isolation tins (flow/host/host-pair)
//
typedef struct _NETQOS_CAKE_TIN {
    UINT64 BytesSent;
    UINT64 PacketsSent;
    UINT32 ActiveFlows;
    LARGE_INTEGER LastActivity;
} NETQOS_CAKE_TIN, *PNETQOS_CAKE_TIN;

//
// CAKE isolation state
//
typedef struct _NETQOS_CAKE_ISOLATION {
    // Flow isolation (individual 5-tuple flows)
    NETQOS_CAKE_TIN FlowTin;
    
    // Host isolation (per source/destination IP)
    UINT32 SrcHostHash;
    UINT32 DstHostHash;
    NETQOS_CAKE_TIN SrcHostTin;
    NETQOS_CAKE_TIN DstHostTin;
    
    // Host-pair isolation (per src-dst pair)
    UINT32 HostPairHash;
    NETQOS_CAKE_TIN HostPairTin;
    
    // Isolation weights for scheduling
    UINT32 FlowWeight;
    UINT32 HostWeight;
    UINT32 HostPairWeight;
} NETQOS_CAKE_ISOLATION, *PNETQOS_CAKE_ISOLATION;

//
// Configuration structure
//
typedef struct _NETQOS_CONFIG {
    UINT64 IngressBandwidth;        // bps
    UINT64 EgressBandwidth;         // bps
    UINT32 CodelTarget;             // microseconds
    UINT32 CodelInterval;           // microseconds
    UINT32 DefaultQueueLimit;       // packets
    BOOLEAN EcnEnabled;
    BOOLEAN CakeTripleIsolate;
    BOOLEAN CakeAckFilter;
    BOOLEAN CakeOverheadCompensation;
    UINT32 CakeOverheadBytes;
    UINT8 DefaultDscp;
} NETQOS_CONFIG, *PNETQOS_CONFIG;

//
// IOCTL structures
//
typedef struct _NETQOS_BANDWIDTH_CONFIG {
    UINT64 IngressBandwidth;
    UINT64 EgressBandwidth;
} NETQOS_BANDWIDTH_CONFIG, *PNETQOS_BANDWIDTH_CONFIG;

typedef struct _NETQOS_PRESET_CONFIG {
    UINT32 PresetId;                // 0=Gaming, 1=Streaming, 2=Bulk, etc.
    UINT64 IngressBandwidth;
    UINT64 EgressBandwidth;
    UINT32 Priority;
    BOOLEAN LowLatency;
} NETQOS_PRESET_CONFIG, *PNETQOS_PRESET_CONFIG;

typedef struct _NETQOS_FLOW_INFO {
    NETQOS_FLOW_KEY Key;
    NETQOS_FLOW_STATS Stats;
    UINT8 Priority;
    UINT32 QueueDepth;
} NETQOS_FLOW_INFO, *PNETQOS_FLOW_INFO;

//
// Function prototypes
//

// main.c
DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_UNLOAD NetQoSDriverUnload;

// device.c
EVT_WDF_DEVICE_D0_ENTRY NetQoSDeviceD0Entry;
EVT_WDF_DEVICE_D0_EXIT NetQoSDeviceD0Exit;
NTSTATUS NetQoSCreateDevice(PWDFDEVICE_INIT DeviceInit);

// wfp_callout.c
NTSTATUS NetQoSRegisterWfpCallouts(PNETQOS_DRIVER_CONTEXT DriverContext);
VOID NetQoSUnregisterWfpCallouts(PNETQOS_DRIVER_CONTEXT DriverContext);
VOID NTAPI NetQoSInboundCallout(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
);

// flow_manager.c
PNETQOS_FLOW NetQoSFindOrCreateFlow(
    PNETQOS_DRIVER_CONTEXT DriverContext,
    PNETQOS_FLOW_KEY FlowKey
);
VOID NetQoSReleaseFlow(PNETQOS_FLOW Flow);
UINT32 NetQoSHashFlowKey(PNETQOS_FLOW_KEY FlowKey);

// fq_codel.c
NTSTATUS NetQoSEnqueuePacket(
    PNETQOS_FLOW Flow,
    PNET_BUFFER_LIST NetBufferList
);
PNET_BUFFER_LIST NetQoSDequeuePacket(PNETQOS_FLOW Flow);
BOOLEAN NetQoSCoDelShouldDrop(
    PNETQOS_FLOW Flow,
    LARGE_INTEGER SojournTime
);

// token_bucket.c
NTSTATUS NetQoSInitializeTokenBucket(
    PNETQOS_TOKEN_BUCKET Bucket,
    UINT64 Rate,
    UINT64 Capacity
);
BOOLEAN NetQoSConsumeTokens(
    PNETQOS_TOKEN_BUCKET Bucket,
    UINT32 TokensNeeded
);
VOID NetQoSRefillTokenBucket(PNETQOS_TOKEN_BUCKET Bucket);

// ioctl_handler.c
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL NetQoSEvtIoDeviceControl;
NTSTATUS NetQoSHandleSetBandwidth(PVOID InputBuffer, size_t InputBufferLength, size_t* BytesReturned);
NTSTATUS NetQoSHandleGetStats(PVOID OutputBuffer, size_t OutputBufferLength, size_t* BytesReturned);
NTSTATUS NetQoSHandleSetPreset(PVOID InputBuffer, size_t InputBufferLength, size_t* BytesReturned);
NTSTATUS NetQoSHandleListFlows(PVOID OutputBuffer, size_t OutputBufferLength, size_t* BytesReturned);
NTSTATUS NetQoSHandleSetDscpPolicy(PVOID InputBuffer, size_t InputBufferLength, size_t* BytesReturned);
NTSTATUS NetQoSHandleEnableCakeFeatures(PVOID InputBuffer, size_t InputBufferLength, size_t* BytesReturned);
NTSTATUS NetQoSValidateIoctlParams(ULONG IoControlCode, size_t InputBufferLength, size_t OutputBufferLength);

// statistics.c
VOID NetQoSUpdateFlowStats(
    PNETQOS_FLOW Flow,
    UINT32 PacketSize,
    BOOLEAN Dropped
);
VOID NetQoSUpdateGlobalStats(
    PNETQOS_DRIVER_CONTEXT DriverContext,
    UINT32 PacketSize,
    BOOLEAN Dropped
);
NTSTATUS NetQoSGetDriverStats(PNETQOS_DRIVER_CONTEXT DriverContext, PNETQOS_GLOBAL_STATS Stats);
NTSTATUS NetQoSResetStats(PNETQOS_DRIVER_CONTEXT DriverContext);
NTSTATUS NetQoSGetTopFlows(PNETQOS_DRIVER_CONTEXT DriverContext, PNETQOS_FLOW_INFO FlowArray, UINT32 MaxFlows, NETQOS_SORT_CRITERIA SortBy, PUINT32 FlowCount);
NTSTATUS NetQoSGetBandwidthUtilization(PNETQOS_DRIVER_CONTEXT DriverContext, PUINT64 IngressUtilization, PUINT64 EgressUtilization);

// Additional function prototypes
VOID NetQoSWorkerThread(PVOID StartContext);
VOID NetQoSProcessDeferredWork(PNETQOS_DRIVER_CONTEXT DriverContext);
UINT32 NetQoSCalculatePacketSize(PNET_BUFFER_LIST NetBufferList);
VOID NTAPI NetQoSInjectComplete(VOID* Context, NET_BUFFER_LIST* NetBufferList, BOOLEAN DispatchLevel);
NTSTATUS NetQoSExtractFlowKey(const FWPS_INCOMING_VALUES* InFixedValues, PNETQOS_FLOW_KEY FlowKey, BOOLEAN IsIPv6);
NTSTATUS NetQoSExtractFlowKeyFast(const FWPS_INCOMING_VALUES* InFixedValues, PNETQOS_FLOW_KEY FlowKey, BOOLEAN IsIPv6);
NTSTATUS NetQoSExtractPortsFromPacket(const FWPS_INCOMING_VALUES* InFixedValues, PNETQOS_FLOW_KEY FlowKey, BOOLEAN IsIPv6);
UINT32 NetQoSCalculatePacketSizeFast(PNET_BUFFER_LIST NetBufferList);
BOOLEAN NetQoSCanProcessImmediately(PNETQOS_FLOW Flow, PNETQOS_TOKEN_BUCKET Bucket, UINT32 PacketSize);
PNETQOS_FLOW NetQoSFindOrCreateFlowFast(PNETQOS_DRIVER_CONTEXT DriverContext, PNETQOS_FLOW_KEY FlowKey, UINT32 FlowHash);
BOOLEAN NetQoSCompareFlowKeys(PNETQOS_FLOW_KEY Key1, PNETQOS_FLOW_KEY Key2);
VOID NetQoSInitializeHashSalt(VOID);
VOID NetQoSInitializeCakeIsolation(PNETQOS_FLOW Flow, PNETQOS_FLOW_KEY FlowKey);
UINT32 NetQoSHashHost(PUCHAR Address, UINT32 Length);
VOID NetQoSUpdateCakeIsolation(PNETQOS_FLOW Flow, UINT32 PacketSize);
UINT32 NetQoSCalculateCakeWeight(PNETQOS_FLOW Flow);
VOID NetQoSCleanupIdleFlows(PNETQOS_DRIVER_CONTEXT DriverContext);
NTSTATUS NetQoSGetFlowStats(PNETQOS_DRIVER_CONTEXT DriverContext, PNETQOS_FLOW_KEY FlowKey, PNETQOS_FLOW_STATS Stats);
PNET_BUFFER_LIST NetQoSFairQueueScheduler(PNETQOS_DRIVER_CONTEXT DriverContext, PNETQOS_FLOW* SelectedFlow);
UINT32 NetQoSBulkDequeue(PNETQOS_DRIVER_CONTEXT DriverContext, PNET_BUFFER_LIST* PacketArray, PNETQOS_FLOW* FlowArray, UINT32 MaxPackets);
UINT8 NetQoSExtractDscpPriority(PNET_BUFFER_LIST NetBufferList);
BOOLEAN NetQoSIsPureTcpAck(PNET_BUFFER_LIST NetBufferList);
UINT32 NetQoSFilterTcpAcks(PNETQOS_FLOW Flow);
NTSTATUS NetQoSUpdateTokenBucketRate(PNETQOS_TOKEN_BUCKET Bucket, UINT64 NewRate);
VOID NetQoSGetTokenBucketStatus(PNETQOS_TOKEN_BUCKET Bucket, PUINT64 CurrentTokens, PUINT64 Capacity, PUINT64 Rate);
NTSTATUS NetQoSMarkPacketECN(PNET_BUFFER_LIST NetBufferList);
NTSTATUS NetQoSSetPacketDSCP(PNET_BUFFER_LIST NetBufferList, UINT8 DscpValue);
VOID NetQoSRecalculateIPv4Checksum(PUCHAR IpHeader);
NETQOS_SHAPING_ACTION NetQoSApplyBandwidthShaping(PNETQOS_DRIVER_CONTEXT DriverContext, PNET_BUFFER_LIST NetBufferList, BOOLEAN IsIngress, UINT32 PacketSize);
NTSTATUS NetQoSApplyPriorityMarking(PNET_BUFFER_LIST NetBufferList, UINT8 Priority);
UINT32 NetQoSCalculateOverhead(UINT32 BasePacketSize, NETQOS_LINK_TYPE LinkType);
UINT32 NetQoSBatchConsumeTokens(PNETQOS_TOKEN_BUCKET Bucket, PUINT32 PacketSizes, PBOOLEAN Results, UINT32 PacketCount);

// lwf_miniport.c
NTSTATUS NetQoSRegisterLwf(PNETQOS_DRIVER_CONTEXT DriverContext);
VOID NetQoSUnregisterLwf(VOID);
NTSTATUS NetQoSLwfExtractFlowFromNbl(PNET_BUFFER_LIST NetBufferList, PNETQOS_FLOW_KEY FlowKey);

// cobalt.c
VOID NetQoSInitializeCobaltState(PNETQOS_COBALT_STATE CobaltState, UINT32 TargetDelay, UINT32 Interval);
BOOLEAN NetQoSCobaltShouldDrop(PNETQOS_FLOW Flow, LARGE_INTEGER SojournTime, BOOLEAN IsWiFi);
VOID NetQoSInitializeCobaltRandom(VOID);
VOID NetQoSGetCobaltStats(PNETQOS_FLOW Flow, PUINT32 DropRate, PUINT32 CodelCount, PBOOLEAN BlueActive);
VOID NetQoSResetCobaltState(PNETQOS_FLOW Flow);
VOID NetQoSAdaptCobaltTarget(PNETQOS_FLOW Flow, BOOLEAN IsWiFi, UINT32 MeasuredRtt);

// percpu_processing.c
NTSTATUS NetQoSInitializePerCpuData(PNETQOS_DRIVER_CONTEXT DriverContext);
VOID NetQoSCleanupPerCpuData(PNETQOS_DRIVER_CONTEXT DriverContext);
UINT32 NetQoSGetFlowCpu(PNETQOS_FLOW_KEY FlowKey, UINT32 ProcessorCount);
NTSTATUS NetQoSAddFlowToPerCpu(PNETQOS_PERCPU_DATA PerCpuData, PNETQOS_FLOW Flow);
VOID NetQoSRemoveFlowFromPerCpu(PNETQOS_PERCPU_DATA PerCpuData, PNETQOS_FLOW Flow);
VOID NetQoSUpdateFlowActivity(PNETQOS_PERCPU_DATA PerCpuData, PNETQOS_FLOW Flow, BOOLEAN IsActive);
PNET_BUFFER_LIST NetQoSPerCpuDrrScheduler(PNETQOS_PERCPU_DATA PerCpuData, PNETQOS_FLOW* SelectedFlow);
UINT32 NetQoSProcessPerCpuPackets(PNETQOS_DRIVER_CONTEXT DriverContext, BOOLEAN IsIngress, UINT32 MaxPackets);
VOID NetQoSCleanupPerCpuFlows(PNETQOS_PERCPU_DATA PerCpuData);
VOID NetQoSGetPerCpuStats(PNETQOS_DRIVER_CONTEXT DriverContext, UINT32 CpuNumber, PNETQOS_PERCPU_STATS Stats);

// offload_fairness.c
VOID NetQoSInitializeOffloadState(PNETQOS_OFFLOAD_STATE OffloadState);
BOOLEAN NetQoSIsLsoPacket(PNET_BUFFER_LIST NetBufferList, PUINT32 PayloadLength, PUINT32 Mss);
BOOLEAN NetQoSIsRscPacket(PNET_BUFFER_LIST NetBufferList, PUINT32 CoalescedSegments);
NETQOS_OFFLOAD_ACTION NetQoSApplyOffloadFairness(PNET_BUFFER_LIST NetBufferList, PNETQOS_FLOW Flow, BOOLEAN ShaperActive, PNET_BUFFER_LIST* ProcessedNbl, PUINT32 VirtualDeficitUsed);
VOID NetQoSGetOffloadStats(PNETQOS_FLOW Flow, PNETQOS_OFFLOAD_STATS Stats);
NTSTATUS NetQoSConfigureOffloadFairness(BOOLEAN EnableOffloadAwareFairness, BOOLEAN ForceSegmentationForElephants, BOOLEAN PreserveOffloadsForMice, UINT32 ElephantThreshold);

// etw_events.c
NTSTATUS NetQoSInitializeEtw(VOID);
VOID NetQoSCleanupEtw(VOID);
VOID NetQoSEtwLogFlowCreated(PNETQOS_FLOW Flow);
VOID NetQoSEtwLogFlowDeleted(PNETQOS_FLOW Flow, PNETQOS_FLOW_STATS FinalStats);
VOID NetQoSEtwLogPacketDropped(PNETQOS_FLOW Flow, UINT32 PacketSize, NETQOS_DROP_REASON DropReason, LARGE_INTEGER SojournTime);
VOID NetQoSEtwLogCongestionState(PNETQOS_FLOW Flow, LARGE_INTEGER SojournTime, BOOLEAN EcnMarked);
VOID NetQoSEtwLogBandwidthUpdate(PNETQOS_DRIVER_CONTEXT DriverContext);
VOID NetQoSEtwLogPerformanceStats(UINT32 CpuNumber, PNETQOS_PERCPU_STATS Stats);
VOID NetQoSEtwLogOffloadState(PNETQOS_FLOW Flow);
VOID NetQoSEtwLogAntiCheatDetected(PWSTR AntiCheatName, BOOLEAN CompatibilityModeEnabled);
VOID NetQoSEtwLogError(NTSTATUS ErrorCode, PWSTR ErrorDescription);
VOID NetQoSEtwReportPeriodicStats(PNETQOS_DRIVER_CONTEXT DriverContext);

// anticheat_detection.c
NTSTATUS NetQoSInitializeAntiCheatDetection(VOID);
VOID NetQoSCleanupAntiCheatDetection(VOID);
VOID NetQoSPerformAntiCheatScan(VOID);
VOID NetQoSActivateCompatibilityMode(PWSTR AntiCheatName);
VOID NetQoSDeactivateCompatibilityMode(VOID);
BOOLEAN NetQoSIsCompatibilityModeActive(VOID);
VOID NetQoSGetAntiCheatStatus(PNETQOS_ANTICHEAT_STATUS Status);
NTSTATUS NetQoSConfigureAntiCheatDetection(BOOLEAN EnableDetection, BOOLEAN ForceCompatMode);
VOID NetQoSPeriodicAntiCheatScan(VOID);

// hqfq_scheduler.c
NTSTATUS NetQoSInitializeHqfq(PNETQOS_DRIVER_CONTEXT DriverContext, UINT64 LinkCapacity);
VOID NetQoSCleanupHqfq(PNETQOS_DRIVER_CONTEXT DriverContext);
NTSTATUS NetQoSHqfqInsertFlow(UINT32 CpuNumber, PNETQOS_FLOW Flow, UINT32 TierIndex);
VOID NetQoSHqfqRemoveFlow(UINT32 CpuNumber, PNETQOS_FLOW Flow);
VOID NetQoSHqfqUpdateFinishTime(UINT32 CpuNumber, PNETQOS_FLOW Flow, UINT32 PacketSize);
PNET_BUFFER_LIST NetQoSHqfqSchedulePacket(UINT32 CpuNumber, PNETQOS_FLOW* SelectedFlow);
VOID NTAPI NetQoSHqfqPacingDpc(PKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2);

// dual_queue_l4s.c
VOID NetQoSInitializeDualQueue(PNETQOS_DUAL_QUEUE DualQueue);
VOID NetQoSInitializeL4sProbeState(PNETQOS_L4S_PROBE_STATE ProbeState);
BOOLEAN NetQoSIsEct1Packet(PNET_BUFFER_LIST NetBufferList);
NTSTATUS NetQoSSetEct1Marking(PNET_BUFFER_LIST NetBufferList);
NETQOS_QUEUE_SELECTION NetQoSDetermineQueueForPacket(PNET_BUFFER_LIST NetBufferList, PNETQOS_FLOW Flow, PNETQOS_L4S_PROBE_STATE ProbeState);
NTSTATUS NetQoSEnqueueToDualQueue(PNETQOS_DUAL_QUEUE DualQueue, PNET_BUFFER_LIST NetBufferList, NETQOS_QUEUE_SELECTION QueueChoice);
PNET_BUFFER_LIST NetQoSDequeueFromDualQueue(PNETQOS_DUAL_QUEUE DualQueue, PNETQOS_QUEUE_SELECTION* QueueUsed);
NTSTATUS NetQoSConfigureL4sDualQueue(BOOLEAN EnableDualQueue, BOOLEAN EnableAutoProbe, DOUBLE CeResponseThreshold, DOUBLE RttReductionThreshold);
NTSTATUS NetQoSAddL4sWhitelistEndpoint(UINT32 IpAddress);
PNETQOS_PACKET NetQoSCreatePacketDescriptor(PNET_BUFFER_LIST NetBufferList, UINT32 PacketSize);
VOID NetQoSCompleteL4sProbe(PNETQOS_L4S_PROBE_STATE ProbeState);
VOID NetQoSEtwLogL4sProbeResult(PNETQOS_L4S_PROBE_STATE ProbeState);

// autorate_ingress.c
NTSTATUS NetQoSInitializeAutorate(VOID);
VOID NetQoSCleanupAutorate(VOID);
NTSTATUS NetQoSAddAutorateInterface(NET_IFINDEX InterfaceIndex, UINT64 InitialRateBps);
VOID NetQoSProcessAutoratePacket(NET_IFINDEX InterfaceIndex, PNET_BUFFER_LIST NetBufferList, UINT32 PacketSize, BOOLEAN CeMarked, UINT32 RttMicroseconds);
VOID NetQoSReportCongestionSignal(NET_IFINDEX InterfaceIndex, UINT32 SignalType, UINT32 SignalStrength);
VOID NetQoSPeriodicAutorateUpdate(VOID);
NTSTATUS NetQoSConfigureAutorate(NET_IFINDEX InterfaceIndex, BOOLEAN EnableAutorate, BOOLEAN EnableProbes, UINT64 ManualRateOverride, DOUBLE LearningRate, DOUBLE CongestionSensitivity);
NTSTATUS NetQoSGetAutorateStats(NET_IFINDEX InterfaceIndex, PNETQOS_AUTORATE_STATS Stats);

// Drop reason enumeration
typedef enum _NETQOS_DROP_REASON {
    NETQOS_DROP_QUEUE_FULL = 1,
    NETQOS_DROP_COBALT_CODEL = 2,
    NETQOS_DROP_COBALT_BLUE = 3,
    NETQOS_DROP_BANDWIDTH_LIMIT = 4,
    NETQOS_DROP_MEMORY_ALLOCATION = 5,
    NETQOS_DROP_OFFLOAD_FAIRNESS = 6
} NETQOS_DROP_REASON;

//
// Anti-cheat detection structures
//
typedef struct _NETQOS_ANTICHEAT_STATUS {
    BOOLEAN DetectionEnabled;
    BOOLEAN CompatModeActive;
    UINT32 TotalScans;
    UINT32 DriversScanned;
    UINT32 ProcessesScanned;
    UINT32 AntiCheatDetections;
    BOOLEAN UserNotified;
    WCHAR DetectedAntiCheat[64];
} NETQOS_ANTICHEAT_STATUS, *PNETQOS_ANTICHEAT_STATUS;

//
// HQFQ and L4S structures
//
typedef enum _NETQOS_QUEUE_SELECTION {
    NETQOS_QUEUE_CLASSIC = 0,
    NETQOS_QUEUE_L4S = 1
} NETQOS_QUEUE_SELECTION;

// Forward declarations for HQFQ
typedef struct _HQFQ_PERCPU_SCHEDULER HQFQ_PERCPU_SCHEDULER, *PHQFQ_PERCPU_SCHEDULER;
typedef struct _HQFQ_FLOW_ENTRY HQFQ_FLOW_ENTRY, *PHQFQ_FLOW_ENTRY;

// Forward declarations for L4S
typedef struct _NETQOS_DUAL_QUEUE NETQOS_DUAL_QUEUE, *PNETQOS_DUAL_QUEUE;
typedef struct _NETQOS_L4S_PROBE_STATE NETQOS_L4S_PROBE_STATE, *PNETQOS_L4S_PROBE_STATE;

// HQFQ scheduler structures
typedef struct _HQFQ_FLOW_ENTRY {
    LIST_ENTRY ListEntry;
    PNETQOS_FLOW Flow;
    UINT64 FinishTime;      // 32.32 fixed-point finish time
    UINT32 Priority;
    UINT32 Weight;
    BOOLEAN IsActive;
} HQFQ_FLOW_ENTRY, *PHQFQ_FLOW_ENTRY;

typedef struct _HQFQ_PERCPU_SCHEDULER {
    KSPIN_LOCK Lock;
    LIST_ENTRY ActiveFlows;
    UINT32 ActiveFlowCount;
    UINT64 CurrentTime;
    UINT64 LinkCapacity;    // Bytes per second
    UINT64 VirtualTime;     // Current virtual time
} HQFQ_PERCPU_SCHEDULER, *PHQFQ_PERCPU_SCHEDULER;

// L4S dual queue structures
typedef struct _NETQOS_L4S_PROBE_STATE {
    BOOLEAN ProbeActive;
    BOOLEAN ProbeSuccessful;
    LARGE_INTEGER ProbeStartTime;
    LARGE_INTEGER ProbeEndTime;
    UINT32 ProbeDuration;
    UINT32 CeMarkCount;
    UINT32 TotalPacketCount;
    DOUBLE CeRatio;
    BOOLEAN ShouldUseL4s;
} NETQOS_L4S_PROBE_STATE, *PNETQOS_L4S_PROBE_STATE;

typedef struct _NETQOS_DUAL_QUEUE {
    LIST_ENTRY ClassicQueue;
    LIST_ENTRY L4sQueue;
    UINT32 ClassicQueueLength;
    UINT32 L4sQueueLength;
    UINT32 ClassicQueueLimit;
    UINT32 L4sQueueLimit;
    BOOLEAN DualQueueEnabled;
    BOOLEAN L4sEnabled;
} NETQOS_DUAL_QUEUE, *PNETQOS_DUAL_QUEUE;

// Forward declarations for Autorate
typedef struct _NETQOS_AUTORATE_STATS NETQOS_AUTORATE_STATS, *PNETQOS_AUTORATE_STATS;

// Forward declarations for Hardware Offload
typedef struct _NETQOS_HARDWARE_INTERFACE_CONTEXT NETQOS_HARDWARE_INTERFACE_CONTEXT, *PNETQOS_HARDWARE_INTERFACE_CONTEXT;

//
// Autorate statistics structure
//
typedef struct _NETQOS_AUTORATE_STATS {
    UINT64 CurrentRateBps;
    UINT64 BaselineRateBps;
    DOUBLE CongestionScore;
    UINT32 BaselineRtt;
    UINT32 CurrentRtt;
    DOUBLE RttInflationRatio;
    UINT64 TotalRateUpdates;
    UINT64 TotalProbesSent;
    UINT64 CongestionEvents;
    BOOLEAN ProbeActive;
} NETQOS_AUTORATE_STATS, *PNETQOS_AUTORATE_STATS;

// lockfree_ring.c
NTSTATUS NetQoSInitializeLockFreeRing(PNETQOS_LOCKFREE_RING Ring, UINT32 Size);
VOID NetQoSCleanupLockFreeRing(PNETQOS_LOCKFREE_RING Ring);
BOOLEAN NetQoSRingEnqueue(PNETQOS_LOCKFREE_RING Ring, PNETQOS_PACKET Packet);
PNETQOS_PACKET NetQoSRingDequeue(PNETQOS_LOCKFREE_RING Ring);
UINT32 NetQoSRingBulkDequeue(PNETQOS_LOCKFREE_RING Ring, PNETQOS_PACKET* Packets, UINT32 MaxPackets);
BOOLEAN NetQoSRingIsEmpty(PNETQOS_LOCKFREE_RING Ring);
UINT32 NetQoSRingCount(PNETQOS_LOCKFREE_RING Ring);
UINT32 NetQoSFastHash(PUCHAR Data, UINT32 Length, UINT32 Seed);
BOOLEAN NetQoSFastMemoryCompare(PUCHAR Data1, PUCHAR Data2, UINT32 Length);
VOID NetQoSPrefetchMemory(PVOID Address);
UINT64 NetQoSGetCycles(VOID);
UINT64 NetQoSCyclesToMicroseconds(UINT64 Cycles);

//
// Shaping action types
//
typedef enum _NETQOS_SHAPING_ACTION {
    NETQOS_ACTION_FORWARD,
    NETQOS_ACTION_DROP,
    NETQOS_ACTION_QUEUE
} NETQOS_SHAPING_ACTION;

//
// Link types for overhead calculation
//
typedef enum _NETQOS_LINK_TYPE {
    NETQOS_LINK_ETHERNET,
    NETQOS_LINK_WIFI,
    NETQOS_LINK_PPP,
    NETQOS_LINK_VLAN
} NETQOS_LINK_TYPE;

//
// Sort criteria for flow listing
//
typedef enum _NETQOS_SORT_CRITERIA {
    NETQOS_SORT_BY_BYTES,
    NETQOS_SORT_BY_PACKETS,
    NETQOS_SORT_BY_DROPS,
    NETQOS_SORT_BY_QUEUE_DEPTH
} NETQOS_SORT_CRITERIA;

//
// Per-CPU statistics structure
//
typedef struct _NETQOS_PERCPU_STATS {
    UINT32 CpuNumber;
    UINT64 PacketsProcessed;
    UINT64 PacketsDropped;
    UINT64 BytesProcessed;
    UINT64 FastPathHits;
    UINT64 SlowPathHits;
    UINT64 CacheHits;
    UINT64 CacheMisses;
    UINT64 LockContentions;
    UINT32 ActiveFlows;
    UINT32 TotalFlows;
    UINT32 IngressRingCount;
    UINT32 EgressRingCount;
    UINT64 AvgProcessingTimeUs;
} NETQOS_PERCPU_STATS, *PNETQOS_PERCPU_STATS;

//
// Offload-aware fairness structures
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

// Offload statistics structure
typedef struct _NETQOS_OFFLOAD_STATS {
    BOOLEAN IsElephantFlow;
    BOOLEAN TsoEnabled;
    BOOLEAN RscEnabled;
    BOOLEAN ChecksumOffloadEnabled;
    UINT64 TotalVirtualSegments;
    UINT64 ActualPacketsSent;
    UINT64 BytesSentWithOffload;
    UINT64 BytesSentWithoutOffload;
    UINT64 BytesSentLastSecond;
    UINT32 VirtualDeficit;
    UINT32 VirtualQuantum;
} NETQOS_OFFLOAD_STATS, *PNETQOS_OFFLOAD_STATS;

//
// Offload action types
//
typedef enum _NETQOS_OFFLOAD_ACTION {
    NETQOS_OFFLOAD_FORWARD_ORIGINAL,    // Forward original packet with offloads
    NETQOS_OFFLOAD_FORWARD_SEGMENTED,   // Forward software-segmented packets
    NETQOS_OFFLOAD_DROP                 // Drop due to fairness constraints
} NETQOS_OFFLOAD_ACTION;

//
// Utility macros
//
#define NETQOS_HASH_BUCKET(hash) ((hash) % NETQOS_HASH_BUCKETS)
#define NETQOS_HASH_WAY(hash) (((hash) / NETQOS_HASH_BUCKETS) % NETQOS_HASH_WAYS)

#define NETQOS_TAG_GENERAL      'qteN'
#define NETQOS_TAG_FLOW         'fteN'
#define NETQOS_TAG_PACKET       'pteN'
#define NETQOS_TAG_STATS        'steN'

//
// Debug macros
//
#if DBG
#define NetQoSDbgPrint(format, ...) \
    DbgPrint("[NetQoS] " format "\n", __VA_ARGS__)
#else
#define NetQoSDbgPrint(format, ...) ((void)0)
#endif

// Hardware offload and DCB ETS support
typedef struct _NETQOS_HARDWARE_QOS_CAPABILITIES {
    BOOLEAN DcbEtsSupported;
    BOOLEAN DcbPfcSupported;
    BOOLEAN QosHardwareQueuesSupported;
    BOOLEAN QosPriorityMappingSupported;
    UINT32 MaxTrafficClasses;
    UINT32 MaxQueuesPerClass;
    UINT32 SupportedBandwidthGranularity;
    BOOLEAN HardwareTimestampingSupported;
    BOOLEAN HardwareEcnMarkingSupported;
} NETQOS_HARDWARE_QOS_CAPABILITIES, *PNETQOS_HARDWARE_QOS_CAPABILITIES;

// Hardware interface context structure
typedef struct _NETQOS_HARDWARE_INTERFACE_CONTEXT {
    NET_IFINDEX InterfaceIndex;
    BOOLEAN HardwareQosSupported;
    BOOLEAN HardwareQosEnabled;
    NETQOS_HARDWARE_QOS_CAPABILITIES Capabilities;
    NETQOS_HARDWARE_QOS_CONFIG Config;
    NETQOS_HARDWARE_QOS_STATS Stats;
    NDIS_HANDLE NdisBindingHandle;
    BOOLEAN FallbackToSoftware;
    LARGE_INTEGER LastFallbackCheck;
} NETQOS_HARDWARE_INTERFACE_CONTEXT, *PNETQOS_HARDWARE_INTERFACE_CONTEXT;

typedef struct _NETQOS_HARDWARE_QOS_CONFIG {
    BOOLEAN HardwareAccelerationEnabled;
    BOOLEAN DcbEtsEnabled;
    BOOLEAN DcbPfcEnabled;
    UINT32 TrafficClassCount;
    UINT32 QueuesPerClass;
    UINT64 BandwidthAllocation[8]; // Per-traffic class bandwidth
    UINT32 PriorityMapping[8];      // DSCP to traffic class mapping
    BOOLEAN HardwareTimestampingEnabled;
    BOOLEAN HardwareEcnMarkingEnabled;
} NETQOS_HARDWARE_QOS_CONFIG, *PNETQOS_HARDWARE_QOS_CONFIG;

typedef struct _NETQOS_HARDWARE_QOS_STATS {
    UINT64 HardwareQueuePackets[8][16]; // [traffic_class][queue_index]
    UINT64 HardwareQueueBytes[8][16];
    UINT64 HardwareQueueDrops[8][16];
    UINT64 HardwareQueueOverflows[8][16];
    UINT64 DcbEtsBandwidthUtilization[8];
    UINT64 DcbPfcPauseFrames[8];
    UINT64 HardwareTimestampingAccuracy;
    UINT64 HardwareEcnMarkingCount;
    BOOLEAN HardwareAccelerationActive;
    BOOLEAN FallbackToSoftware;
} NETQOS_HARDWARE_QOS_STATS, *PNETQOS_HARDWARE_QOS_STATS;

// Virtual miniport (MUX) support
typedef struct _NETQOS_VIRTUAL_MINIPORT_CONTEXT {
    NDIS_HANDLE NdisMiniportHandle;
    NDIS_HANDLE NdisAdapterHandle;
    NDIS_HANDLE NdisFilterHandle;
    BOOLEAN IsAttached;
    BOOLEAN IsPaused;
    BOOLEAN IsRunning;
    UINT32 InterfaceIndex;
    UINT64 LinkSpeed;
    NET_IF_MEDIA_CONNECT_STATE MediaState;
    NET_IF_OPER_STATUS OperStatus;
    NDIS_MEDIUM MediumType;
    UINT32 MaxFrameSize;
    BOOLEAN SupportsOffloads;
    BOOLEAN SupportsHardwareQos;
    PNETQOS_HARDWARE_QOS_CAPABILITIES HardwareCapabilities;
    PNETQOS_HARDWARE_QOS_CONFIG HardwareConfig;
    PNETQOS_HARDWARE_QOS_STATS HardwareStats;
} NETQOS_VIRTUAL_MINIPORT_CONTEXT, *PNETQOS_VIRTUAL_MINIPORT_CONTEXT;

typedef struct _NETQOS_VIRTUAL_MINIPORT_STATS {
    UINT64 PacketsReceived;
    UINT64 PacketsTransmitted;
    UINT64 BytesReceived;
    UINT64 BytesTransmitted;
    UINT64 PacketsDropped;
    UINT64 PacketsFiltered;
    UINT64 PacketsShaped;
    UINT64 PacketsMarked;
    UINT64 PacketsSegmented;
    UINT64 PacketsCoalesced;
    UINT64 HardwareQueueUtilization[8][16];
    UINT64 SoftwareQueueUtilization[8];
    UINT64 FlowTableHits;
    UINT64 FlowTableMisses;
    UINT64 AqmDrops;
    UINT64 ShaperDrops;
    UINT64 OffloadDrops;
} NETQOS_VIRTUAL_MINIPORT_STATS, *PNETQOS_VIRTUAL_MINIPORT_STATS;

// Hardware offload and DCB ETS functions
NTSTATUS NetQoSInitializeHardwareQos(PNETQOS_DRIVER_CONTEXT DriverContext);
VOID NetQoSCleanupHardwareQos(PNETQOS_DRIVER_CONTEXT DriverContext);
NTSTATUS NetQoSProbeHardwareCapabilities(PNET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities);
NTSTATUS NetQoSConfigureHardwareQos(PNET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CONFIG Config);
NTSTATUS NetQoSEnableHardwareAcceleration(PNET_IFINDEX InterfaceIndex, BOOLEAN Enable);
NTSTATUS NetQoSMapFlowToHardwareQueue(PNETQOS_FLOW Flow, PUINT32 TrafficClass, PUINT32 QueueIndex);
NTSTATUS NetQoSGetHardwareQosStats(PNET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_STATS Stats);
NTSTATUS NetQoSValidateHardwareConfig(PNETQOS_HARDWARE_QOS_CONFIG Config);
NTSTATUS NetQoSFallbackToSoftwareQos(PNET_IFINDEX InterfaceIndex);
BOOLEAN NetQoSIsHardwareAccelerationSupported(PNET_IFINDEX InterfaceIndex);
NTSTATUS NetQoSConfigureDcbEts(PNET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CONFIG Config);
NTSTATUS NetQoSConfigureDcbPfc(PNET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CONFIG Config);

// Hardware offload helper functions
NTSTATUS NetQoSProbeGlobalHardwareCapabilities(PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities);
NTSTATUS NetQoSOpenNdisBinding(PNET_IFINDEX InterfaceIndex, PNDIS_HANDLE NdisHandle);
NTSTATUS NetQoSCloseNdisBinding(NDIS_HANDLE NdisHandle);
NTSTATUS NetQoSQueryNdisOid(NDIS_HANDLE NdisHandle, NDIS_OID Oid, PVOID InputBuffer, UINT32 InputBufferSize, PVOID OutputBuffer, PUINT32 OutputBufferSize);
NTSTATUS NetQoSSetNdisOid(NDIS_HANDLE NdisHandle, NDIS_OID Oid, PVOID InputBuffer, UINT32 InputBufferSize);
PNETQOS_HARDWARE_INTERFACE_CONTEXT NetQoSFindInterfaceContext(NET_IFINDEX InterfaceIndex);
NTSTATUS NetQoSCreateInterfaceContext(NET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities);
BOOLEAN NetQoSHardwareSupportsConfig(PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities, PNETQOS_HARDWARE_QOS_CONFIG Config);
NTSTATUS NetQoSDisableHardwareAcceleration(PNET_IFINDEX InterfaceIndex);
UINT32 NetQoSCalculateFlowHash(PNETQOS_FLOW Flow);
NET_IFINDEX NetQoSGetFlowInterfaceIndex(PNETQOS_FLOW Flow);

// Virtual miniport (MUX) functions
NTSTATUS NetQoSInitializeVirtualMiniport(PNETQOS_DRIVER_CONTEXT DriverContext);
VOID NetQoSCleanupVirtualMiniport(PNETQOS_DRIVER_CONTEXT DriverContext);
NTSTATUS NetQoSCreateVirtualMiniport(PNETQOS_VIRTUAL_MINIPORT_CONTEXT* MiniportContext);
NTSTATUS NetQoSDestroyVirtualMiniport(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSAttachVirtualMiniport(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, PNET_IFINDEX PhysicalInterface);
NTSTATUS NetQoSDetachVirtualMiniport(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSStartVirtualMiniport(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSStopVirtualMiniport(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSPauseVirtualMiniport(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSResumeVirtualMiniport(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSProcessVirtualMiniportPacket(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, PNET_BUFFER_LIST NetBufferList, BOOLEAN IsIngress);
PNET_BUFFER_LIST NetQoSGetVirtualMiniportPacket(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, BOOLEAN IsIngress);
NTSTATUS NetQoSGetVirtualMiniportStats(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, PNETQOS_VIRTUAL_MINIPORT_STATS Stats);
NTSTATUS NetQoSConfigureVirtualMiniportQos(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, PNETQOS_HARDWARE_QOS_CONFIG Config);
NTSTATUS NetQoSMapVirtualMiniportToPhysical(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, PNET_IFINDEX PhysicalInterface);
NTSTATUS NetQoSValidateVirtualMiniportConfig(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);

// Virtual miniport helper functions
NTSTATUS NetQoSStartVirtualMiniportWorkerThread(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSStopVirtualMiniportWorkerThread(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSApplyQosConfigToQueues(PNETQOS_HARDWARE_QOS_CONFIG Config);
NTSTATUS NetQoSGetInterfaceProperties(NET_IFINDEX InterfaceIndex, PNET_IF_MEDIA_CONNECT_STATE MediaState, PNET_IF_OPER_STATUS OperStatus, PUINT64 LinkSpeed);
UINT32 NetQoSCalculatePacketFlowHash(PNET_BUFFER_LIST NetBufferList);
UINT32 NetQoSGetPacketPriority(PNET_BUFFER_LIST NetBufferList);
UINT32 NetQoSGetPacketSize(PNET_BUFFER_LIST NetBufferList);
VOID NetQoSProcessIngressPacket(PNET_BUFFER_LIST NetBufferList);
VOID NetQoSProcessEgressPacket(PNET_BUFFER_LIST NetBufferList);
NTSTATUS NetQoSVirtualMiniportInitialize(PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext, PNDIS_HANDLE MiniportDriverContext);
NTSTATUS NetQoSVirtualMiniportHalt(PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext);
NTSTATUS NetQoSVirtualMiniportStart(PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext);
NTSTATUS NetQoSVirtualMiniportStop(PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext);

// Global variables
extern NETQOS_DRIVER_CONTEXT g_DriverContext;
extern KIRQL g_OldIrql;

// Global variable definitions (to be defined in main.c)

// Missing helper functions that need to be implemented
NTSTATUS NetQoSProbeGlobalHardwareCapabilities(PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities);
NTSTATUS NetQoSOpenNdisBinding(NET_IFINDEX InterfaceIndex, PNDIS_HANDLE NdisHandle);
NTSTATUS NetQoSCloseNdisBinding(NDIS_HANDLE NdisHandle);
NTSTATUS NetQoSQueryNdisOid(NDIS_HANDLE NdisHandle, NDIS_OID Oid, PVOID InputBuffer, UINT32 InputBufferSize, PVOID OutputBuffer, PUINT32 OutputBufferSize);
NTSTATUS NetQoSSetNdisOid(NDIS_HANDLE NdisHandle, NDIS_OID Oid, PVOID InputBuffer, UINT32 InputBufferSize);
PNETQOS_HARDWARE_INTERFACE_CONTEXT NetQoSFindInterfaceContext(NET_IFINDEX InterfaceIndex);
NTSTATUS NetQoSCreateInterfaceContext(NET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities);
BOOLEAN NetQoSHardwareSupportsConfig(PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities, PNETQOS_HARDWARE_QOS_CONFIG Config);
NTSTATUS NetQoSDisableHardwareAcceleration(NET_IFINDEX InterfaceIndex);
UINT32 NetQoSCalculateFlowHash(PNETQOS_FLOW Flow);
NET_IFINDEX NetQoSGetFlowInterfaceIndex(PNETQOS_FLOW Flow);

// Virtual miniport helper functions
NTSTATUS NetQoSStartVirtualMiniportWorkerThread(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSStopVirtualMiniportWorkerThread(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
NTSTATUS NetQoSApplyQosConfigToQueues(PNETQOS_HARDWARE_QOS_CONFIG Config);
NTSTATUS NetQoSGetInterfaceProperties(NET_IFINDEX InterfaceIndex, PNET_IF_MEDIA_CONNECT_STATE MediaState, PNET_IF_OPER_STATUS OperStatus, PUINT64 LinkSpeed);
UINT32 NetQoSCalculatePacketFlowHash(PNET_BUFFER_LIST NetBufferList);
UINT32 NetQoSGetPacketPriority(PNET_BUFFER_LIST NetBufferList);
UINT32 NetQoSGetPacketSize(PNET_BUFFER_LIST NetBufferList);
VOID NetQoSProcessIngressPacket(PNET_BUFFER_LIST NetBufferList);
VOID NetQoSProcessEgressPacket(PNET_BUFFER_LIST NetBufferList);

// Missing flow manager functions
PNETQOS_FLOW NetQoSFindOrCreateFlowFast(PNETQOS_DRIVER_CONTEXT DriverContext, PNETQOS_FLOW_KEY FlowKey, UINT32 FlowHash);
UINT32 NetQoSFastHash(PUCHAR Data, UINT32 Length, UINT32 Seed);
UINT32 NetQoSCalculatePacketSizeFast(PNET_BUFFER_LIST NetBufferList);
BOOLEAN NetQoSCanProcessImmediately(PNETQOS_FLOW Flow, PNETQOS_TOKEN_BUCKET Bucket, UINT32 PacketSize);
NTSTATUS NetQoSExtractFlowKeyFast(const FWPS_INCOMING_VALUES* InFixedValues, PNETQOS_FLOW_KEY FlowKey, BOOLEAN IsIPv6);
