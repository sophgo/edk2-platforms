#include "ManageabilityTransportPcieKcs.h"
#include <IndustryStandard/IpmiKcs.h>
#include <Library/TimerLib.h>

#define KCS_POLL_US           1000
#define KCS_IBF_TIMEOUT_US    50000
#define KCS_OBF_TIMEOUT_US    500000
#define KCS_ABORT_TIMEOUT_US  20000
#define KCS_DUMMY_TIMEOUT_US  10000
#define KCS_WRITE_RETRIES     2
#define KCS_MAX_PAYLOAD       252

#define KCS_STATE(Csr)  ((Csr) >> 6)

STATIC
EFI_STATUS
WaitForStatus (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  IN  UINT8                Mask,
  IN  UINT8                Expected,
  IN  UINTN                TimeoutUs,
  OUT UINT8                *Csr
  )
{
  EFI_STATUS  Status;
  UINTN       Elapsed;

  for (Elapsed = 0; Elapsed < TimeoutUs; Elapsed += KCS_POLL_US) {
    Status = PcieKcsRead (PciIo, AST2600_KCS_CSR_OFFSET, Csr);
    if (EFI_ERROR (Status) || ((*Csr & Mask) == Expected)) {
      return Status;
    }

    MicroSecondDelay (KCS_POLL_US);
  }

  return EFI_TIMEOUT;
}

/** Drain dummy output only after the BMC has consumed the previous byte. **/
STATIC
EFI_STATUS
WaitForInput (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  IN  UINTN                TimeoutUs,
  OUT UINT8                *Csr
  )
{
  EFI_STATUS  Status;
  UINT8       Dummy;

  Status = WaitForStatus (PciIo, IPMI_KCS_IBF, 0, TimeoutUs, Csr);
  if (!EFI_ERROR (Status) && ((*Csr & IPMI_KCS_OBF) != 0)) {
    Status = PcieKcsRead (PciIo, AST2600_KCS_DATA_OFFSET, &Dummy);
  }

  return Status;
}

STATIC
EFI_STATUS
WaitForState (
  IN EFI_PCI_IO_PROTOCOL  *PciIo,
  IN IPMI_KCS_STATE       ExpectedState
  )
{
  EFI_STATUS  Status;
  UINT8       Csr;

  Status = WaitForInput (PciIo, KCS_IBF_TIMEOUT_US, &Csr);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return (KCS_STATE (Csr) == ExpectedState) ? EFI_SUCCESS : EFI_NOT_READY;
}

/** Read one response byte and acknowledge it, or finish the final Idle cycle. **/
STATIC
EFI_STATUS
ReadByte (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  OUT UINT8                *Data,
  OUT BOOLEAN              *Done
  )
{
  EFI_STATUS  Status;
  UINT8       Csr;

  Status = WaitForStatus (PciIo, IPMI_KCS_IBF, 0, KCS_IBF_TIMEOUT_US, &Csr);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Done = KCS_STATE (Csr) == IpmiKcsIdleState;
  if (!*Done && (KCS_STATE (Csr) != IpmiKcsReadState)) {
    return EFI_DEVICE_ERROR;
  }

  if ((Csr & IPMI_KCS_OBF) == 0) {
    Status = WaitForStatus (
               PciIo,
               IPMI_KCS_OBF,
               IPMI_KCS_OBF,
               *Done ? KCS_DUMMY_TIMEOUT_US : KCS_OBF_TIMEOUT_US,
               &Csr
               );
    if (*Done && (Status == EFI_TIMEOUT)) {
      // Some controllers omit the final dummy byte.
      return EFI_SUCCESS;
    }

    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  Status = PcieKcsRead (PciIo, AST2600_KCS_DATA_OFFSET, Data);
  if (EFI_ERROR (Status) || *Done) {
    return Status;
  }

  return PcieKcsWrite (PciIo, AST2600_KCS_DATA_OFFSET, IPMI_KCS_CONTROL_CODE_READ);
}

STATIC
EFI_STATUS
AbortTransaction (
  IN EFI_PCI_IO_PROTOCOL  *PciIo
  )
{
  EFI_STATUS  Status;
  UINT8       ErrorCode;
  UINT8       Csr;
  BOOLEAN     Done;

  Status = WaitForInput (PciIo, KCS_ABORT_TIMEOUT_US, &Csr);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = PcieKcsWrite (PciIo, AST2600_KCS_CSR_OFFSET, IPMI_KCS_CONTROL_CODE_GET_STATUS_ABORT);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = WaitForInput (PciIo, KCS_IBF_TIMEOUT_US, &Csr);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = PcieKcsWrite (PciIo, AST2600_KCS_DATA_OFFSET, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ReadByte (PciIo, &ErrorCode, &Done);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return Done ? EFI_DEVICE_ERROR : WaitForState (PciIo, IpmiKcsIdleState);
}

/** Leave the final data byte to the caller: writing it commits the request. **/
STATIC
EFI_STATUS
WriteRequestPrefix (
  IN EFI_PCI_IO_PROTOCOL           *PciIo,
  IN MANAGEABILITY_TRANSFER_TOKEN  *Transfer
  )
{
  EFI_STATUS  Status;
  UINT8       *Header;
  UINT8       *Payload;
  UINT32      Index;
  UINT32      Size;
  UINT8       Data;

  Header  = Transfer->TransmitHeader;
  Payload = Transfer->TransmitPackage.TransmitPayload;
  Size    = Transfer->TransmitHeaderSize + Transfer->TransmitPackage.TransmitSizeInByte;

  Status = WaitForState (PciIo, IpmiKcsIdleState);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = PcieKcsWrite (PciIo, AST2600_KCS_CSR_OFFSET, IPMI_KCS_CONTROL_CODE_WRITE_START);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; Index < Size - 1; Index++) {
    Status = WaitForState (PciIo, IpmiKcsWriteState);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Data   = (Index < Transfer->TransmitHeaderSize) ? Header[Index] : Payload[Index - Transfer->TransmitHeaderSize];
    Status = PcieKcsWrite (PciIo, AST2600_KCS_DATA_OFFSET, Data);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  Status = WaitForState (PciIo, IpmiKcsWriteState);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = PcieKcsWrite (PciIo, AST2600_KCS_CSR_OFFSET, IPMI_KCS_CONTROL_CODE_WRITE_END);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return WaitForState (PciIo, IpmiKcsWriteState);
}

/** Validate the two KCS header bytes. IpmiLib expects the completion code first. **/
STATIC
EFI_STATUS
ReadResponse (
  IN     EFI_PCI_IO_PROTOCOL                  *PciIo,
  IN     MANAGEABILITY_IPMI_TRANSPORT_HEADER  *Request,
  IN OUT MANAGEABILITY_RECEIVE_PACKAGE        *Response
  )
{
  EFI_STATUS  Status;
  UINT32      Index;
  UINT8       Data;
  BOOLEAN     Done;

  for (Index = 0; ; Index++) {
    Status = ReadByte (PciIo, &Data, &Done);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (Done) {
      if (Index <= sizeof (IPMI_KCS_RESPONSE_HEADER)) {
        return EFI_PROTOCOL_ERROR;
      }

      Response->ReceiveSizeInByte = Index - sizeof (IPMI_KCS_RESPONSE_HEADER);
      return EFI_SUCCESS;
    }

    if (Index == 0) {
      if (Data != (((Request->NetFn | 1) << 2) | Request->Lun)) {
        return EFI_PROTOCOL_ERROR;
      }
    } else if (Index == 1) {
      if (Data != Request->Command) {
        return EFI_PROTOCOL_ERROR;
      }
    } else {
      if (Index - sizeof (IPMI_KCS_RESPONSE_HEADER) >= Response->ReceiveSizeInByte) {
        return EFI_BUFFER_TOO_SMALL;
      }

      Response->ReceiveBuffer[Index - sizeof (IPMI_KCS_RESPONSE_HEADER)] = Data;
    }
  }
}

EFI_STATUS
PcieKcsTransfer (
  IN     EFI_PCI_IO_PROTOCOL           *PciIo,
  IN OUT MANAGEABILITY_TRANSFER_TOKEN  *Transfer
  )
{
  MANAGEABILITY_IPMI_TRANSPORT_HEADER  *Header;
  MANAGEABILITY_TRANSMIT_PACKAGE       *Request;
  EFI_STATUS                           Status;
  UINTN                                Retry;
  UINT8                                LastByte;

  Header  = Transfer->TransmitHeader;
  Request = &Transfer->TransmitPackage;
  if ((Header == NULL) || (Transfer->TransmitHeaderSize != sizeof (*Header)) ||
      ((Request->TransmitSizeInByte != 0) && (Request->TransmitPayload == NULL)) ||
      (Request->TransmitSizeInByte > KCS_MAX_PAYLOAD) || (Transfer->ReceivePackage.ReceiveBuffer == NULL))
  {
    return EFI_INVALID_PARAMETER;
  }

  for (Retry = 0; ; Retry++) {
    Status = WriteRequestPrefix (PciIo, Transfer);
    if (!EFI_ERROR (Status)) {
      break;
    }

    if (EFI_ERROR (AbortTransaction (PciIo)) || (Retry == KCS_WRITE_RETRIES)) {
      return Status;
    }
  }

  // A failed final write or a missing reply does not prove non-execution.
  LastByte = (Request->TransmitSizeInByte == 0) ? Header->Command :
             Request->TransmitPayload[Request->TransmitSizeInByte - 1];
  Status = PcieKcsWrite (PciIo, AST2600_KCS_DATA_OFFSET, LastByte);
  if (!EFI_ERROR (Status)) {
    Status = ReadResponse (PciIo, Header, &Transfer->ReceivePackage);
  }

  if (EFI_ERROR (Status)) {
    AbortTransaction (PciIo);
  }

  return Status;
}
