#include "../Common/ManageabilityTransportPcieKcs.h"
#include <Library/BaseMemoryLib.h>

STATIC MANAGEABILITY_TRANSPORT_TOKEN  mSession;
STATIC EFI_PCI_IO_PROTOCOL            *mPciIo;
STATIC BOOLEAN                        mBusy;

/** PCI enumeration may not have run when IpmiProtocolDxe is dispatched. **/
STATIC
EFI_STATUS
EFIAPI
PcieKcsInit (
  IN MANAGEABILITY_TRANSPORT_TOKEN                 *TransportToken,
  IN MANAGEABILITY_TRANSPORT_HARDWARE_INFORMATION  HardwareInfo OPTIONAL
  )
{
  // The default KCS I/O ports do not describe this PCIe interface.
  return (TransportToken == &mSession) ? EFI_SUCCESS : EFI_INVALID_PARAMETER;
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

  // Non-idle hardware may be left over from a previous transaction. Only
  // the transfer engine can recover it; do not gate it out here.
  if (TransportToken != &mSession) {
    Status = EFI_INVALID_PARAMETER;
  } else if (mBusy) {
    Status = EFI_NOT_READY;
  } else if (mPciIo == NULL) {
    Status = PcieKcsBind (&mPciIo);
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
  L"PCIe KCS",
  { &mFunctions }
};

/** IpmiProtocolDxe owns the single synchronous session for this channel. **/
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

  mPciIo             = NULL;
  mSession.Transport = NULL;
  return EFI_SUCCESS;
}
