#include "../Common/ManageabilityTransportPcieKcs.h"
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

STATIC MANAGEABILITY_TRANSPORT_TOKEN  mSession;
STATIC EFI_PCI_IO_PROTOCOL            *mPciIo;
STATIC BOOLEAN                        mBusy;
STATIC EFI_EVENT                      mPciIoNotifyEvent;
STATIC VOID                           *mPciIoRegistration;

STATIC
VOID
EFIAPI
OnPciIoInstalled (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_HANDLE           Handle;
  EFI_PCI_IO_PROTOCOL  *PciIo;
  EFI_STATUS           Status;
  UINTN                Size;

  for (;;) {
    Size   = sizeof (Handle);
    Status = gBS->LocateHandle (ByRegisterNotify, NULL, mPciIoRegistration, &Size, &Handle);
    if (EFI_ERROR (Status)) {
      return;
    }

    Status = gBS->HandleProtocol (Handle, &gEfiPciIoProtocolGuid, (VOID **)&PciIo);
    if (!EFI_ERROR (Status) && !EFI_ERROR (Ast2600PcieKcsInit (PciIo))) {
      mPciIo = PciIo;
      gBS->CloseEvent (Event);
      mPciIoNotifyEvent = NULL;
      return;
    }
  }
}

STATIC
VOID
StopPciIoNotify (
  VOID
  )
{
  if (mPciIoNotifyEvent != NULL) {
    gBS->CloseEvent (mPciIoNotifyEvent);
    mPciIoNotifyEvent = NULL;
  }
}

EFI_STATUS
EFIAPI
Ast2600PcieKcsDestructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  StopPciIoNotify ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PcieKcsInit (
  IN MANAGEABILITY_TRANSPORT_TOKEN                 *TransportToken,
  IN MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInfo OPTIONAL
  )
{
  EFI_STATUS  Status;

  if (TransportToken != &mSession) {
    return EFI_INVALID_PARAMETER;
  }

  if ((mPciIo != NULL) || (mPciIoNotifyEvent != NULL)) {
    return EFI_ALREADY_STARTED;
  }

  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnPciIoInstalled, NULL, &mPciIoNotifyEvent);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->RegisterProtocolNotify (&gEfiPciIoProtocolGuid, mPciIoNotifyEvent, &mPciIoRegistration);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SignalEvent (mPciIoNotifyEvent);
  }

  if (EFI_ERROR (Status)) {
    StopPciIoNotify ();
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
PcieKcsStatus (
  IN  MANAGEABILITY_TRANSPORT_TOKEN              *TransportToken,
  OUT MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  *AdditionalStatus OPTIONAL
  )
{
  EFI_STATUS  Status;

  if (TransportToken != &mSession) {
    Status = EFI_INVALID_PARAMETER;
  } else if (mBusy || (mPciIo == NULL)) {
    Status = EFI_NOT_READY;
  } else {
    Status = EFI_SUCCESS;
  }

  if (AdditionalStatus != NULL) {
    *AdditionalStatus = EFI_ERROR (Status) ? MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NOT_AVAILABLE :
                        MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_NO_ERRORS;
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
PcieKcsReset (
  IN  MANAGEABILITY_TRANSPORT_TOKEN              *TransportToken,
  OUT MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS  *AdditionalStatus OPTIONAL
  )
{
  return EFI_UNSUPPORTED;
}

STATIC
VOID
EFIAPI
PcieKcsTransmitReceive (
  IN MANAGEABILITY_TRANSPORT_TOKEN  *TransportToken,
  IN MANAGEABILITY_TRANSFER_TOKEN   *Transfer
  )
{
  EFI_STATUS  Status;

  Status = PcieKcsStatus (TransportToken, &Transfer->TransportAdditionalStatus);
  if (!EFI_ERROR (Status)) {
    mBusy  = TRUE;
    Status = PcieKcsTransfer (mPciIo, Transfer);
    mBusy  = FALSE;
    if (EFI_ERROR (Status)) {
      Transfer->TransportAdditionalStatus = MANAGEABILITY_TRANSPORT_ADDITIONAL_STATUS_ERROR;
    }
  }

  Transfer->TransferStatus = Status;
}

STATIC MANAGEABILITY_TRANSPORT_FUNCTION_V1_0  mFunctions = {
  PcieKcsInit,
  PcieKcsStatus,
  PcieKcsReset,
  PcieKcsTransmitReceive
};

STATIC MANAGEABILITY_TRANSPORT  mTransport = {
  &gManageabilityTransportKcsGuid,
  MANAGEABILITY_TRANSPORT_TOKEN_VERSION,
  L"AST2600 PCIe KCS",
  { &mFunctions }
};

EFI_STATUS
AcquireTransportSession (
  IN  EFI_GUID                       *ManageabilityProtocolSpec,
  OUT MANAGEABILITY_TRANSPORT_TOKEN  **TransportToken
  )
{
  if ((ManageabilityProtocolSpec == NULL) || (TransportToken == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (!CompareGuid (ManageabilityProtocolSpec, &gManageabilityProtocolIpmiGuid)) {
    return EFI_UNSUPPORTED;
  }

  if (mSession.Transport != NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  mSession.ManageabilityProtocolSpecification = &gManageabilityProtocolIpmiGuid;
  mSession.Transport                         = &mTransport;
  *TransportToken                            = &mSession;
  return EFI_SUCCESS;
}

EFI_STATUS
GetTransportCapability (
  IN  MANAGEABILITY_TRANSPORT_TOKEN       *TransportToken,
  OUT MANAGEABILITY_TRANSPORT_CAPABILITY  *TransportCapability
  )
{
  if ((TransportToken != &mSession) || (TransportCapability == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *TransportCapability = MANAGEABILITY_TRANSPORT_CAPABILITY_MAXIMUM_PAYLOAD_NOT_AVAILABLE;
  return EFI_SUCCESS;
}

EFI_STATUS
ReleaseTransportSession (
  IN MANAGEABILITY_TRANSPORT_TOKEN  *TransportToken
  )
{
  if ((TransportToken != &mSession) || (mSession.Transport == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  StopPciIoNotify ();
  mPciIo             = NULL;
  mSession.Transport = NULL;
  return EFI_SUCCESS;
}
