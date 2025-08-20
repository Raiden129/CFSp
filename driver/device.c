//
// NetQoS Driver - Device Management
// WDF device creation and management
//

#include "netqos_common.h"

//
// Create the control device
//
NTSTATUS
NetQoSCreateDevice(
    _Inout_ PWDFDEVICE_INIT DeviceInit
)
{
    NTSTATUS status;
    WDFDEVICE device;
    WDF_DEVICE_OBJECT_CONFIG deviceConfig;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDFQUEUE defaultQueue;
    UNICODE_STRING deviceName;
    UNICODE_STRING symbolicLinkName;

    NetQoSDbgPrint("Creating control device");

    //
    // Set device name
    //
    RtlInitUnicodeString(&deviceName, NETQOS_DEVICE_NAME);
    status = WdfDeviceInitAssignName(DeviceInit, &deviceName);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("WdfDeviceInitAssignName failed: 0x%08X", status);
        return status;
    }

    //
    // Set device characteristics
    //
    WdfDeviceInitSetCharacteristics(DeviceInit, FILE_DEVICE_SECURE_OPEN, FALSE);
    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_NETWORK);

    //
    // Initialize device config
    //
    WDF_DEVICE_OBJECT_CONFIG_INIT(&deviceConfig);
    deviceConfig.EvtDeviceD0Entry = NetQoSDeviceD0Entry;
    deviceConfig.EvtDeviceD0Exit = NetQoSDeviceD0Exit;

    //
    // Create the device
    //
    status = WdfDeviceCreate(&DeviceInit, &deviceConfig, &device);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("WdfDeviceCreate failed: 0x%08X", status);
        return status;
    }

    //
    // Create symbolic link
    //
    RtlInitUnicodeString(&symbolicLinkName, NETQOS_SYMBOLIC_LINK_NAME);
    status = WdfDeviceCreateSymbolicLink(device, &symbolicLinkName);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("WdfDeviceCreateSymbolicLink failed: 0x%08X", status);
        return status;
    }

    //
    // Configure default I/O queue
    //
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = NetQoSEvtIoDeviceControl;

    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &defaultQueue);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("WdfIoQueueCreate failed: 0x%08X", status);
        return status;
    }

    //
    // Finish device initialization
    //
    WdfControlFinishInitializing(device);

    NetQoSDbgPrint("Control device created successfully");
    return STATUS_SUCCESS;
}

//
// Device D0 entry (power up)
//
NTSTATUS
NetQoSDeviceD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(PreviousState);

    NetQoSDbgPrint("Device entering D0 state");
    return STATUS_SUCCESS;
}

//
// Device D0 exit (power down)
//
NTSTATUS
NetQoSDeviceD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(TargetState);

    NetQoSDbgPrint("Device exiting D0 state");
    return STATUS_SUCCESS;
}
