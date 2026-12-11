/** @file
*
*  KCS-over-PCIe transport library for the AST2600 BMC on Sophgo SG2042.
*
*  Locates the AST2600 PCIe function through EFI_PCI_IO_PROTOCOL, validates
*  its BAR1 KCS register window, and runs the IPMI 2.0 KCS state machine
*  with bounded timeouts and abort recovery.
*
*  Copyright (c) 2026, SOPHGO Technologies Inc. All rights reserved.
*  SPDX-License-Identifier: BSD-2-Clause-Patent
*
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/PcieKcsLib.h>
#include <IndustryStandard/Pci22.h>
#include <IndustryStandard/Acpi10.h>

//
// Record why initialization failed: no matching device, Memory Space Enable
// unavailable, insufficient BAR coverage, or multiple matching devices.
// PcieTopologyDxe publishes these details through the volatile PcieTopoDbg
// UEFI variable.
//
STATIC UINT32  mDiagFailStep;
STATIC UINT32  mDiagBarLenKb;
STATIC UINT32  mDiagMatchCount;

VOID
EFIAPI
PcieKcsGetLastDiag (
  OUT UINT32  *FailStep,
  OUT UINT32  *BarLenKb,
  OUT UINT32  *MatchCount
  )
{
  *FailStep   = mDiagFailStep;
  *BarLenKb   = mDiagBarLenKb;
  *MatchCount = mDiagMatchCount;
}

/**
  Read one PCI configuration-space value through PciIo->Pci.Read().

  Offset is configuration-space-relative (not EFI_PCI_ADDRESS encoded).
**/
STATIC
EFI_STATUS
KcsReadPci32 (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  IN  UINT32               Offset,
  OUT UINT32               *Value
  )
{
  return PciIo->Pci.Read (
                      PciIo,
                      EfiPciIoWidthUint32,
                      Offset,
                      1,
                      Value
                      );
}

/**
  Verify that the BAR window covering the KCS registers is usable:
  the resource descriptor covers BAR1 + 0xE80 .. 0xE84 and the PCI
  Command register has Memory Space Enable set.
**/
STATIC
EFI_STATUS
KcsCheckBarResources (
  IN PCIE_KCS_CONTEXT  *Context
  )
{
  EFI_STATUS                       Status;
  VOID                             *Resources;
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR *Descriptor;
  UINT64                           WindowEnd;

  //
  // Memory Space Enable in the PCI Command register.
  //
  UINT32 Command;
  Status = KcsReadPci32 (Context->PciIo, PCI_COMMAND_OFFSET, &Command);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "PcieKcs: PCI Command read failed: %r\n", Status));
    return Status;
  }

  DEBUG ((DEBUG_INFO, "PcieKcs: PCI Command/Status = 0x%08x\n", Command));

  if ((Command & EFI_PCI_COMMAND_MEMORY_SPACE) == 0) {
    //
    // The platform may assign the AST2600 BAR while leaving Memory Space
    // Enable clear when no UEFI driver claims the BMC function. Enable only
    // memory decoding; KCS needs no DMA, so leave other attribute bits
    // unchanged. Read the Command register again to confirm MSE is active.
    //
    DEBUG ((DEBUG_WARN, "PcieKcs: MSE clear (Command=0x%04x), enabling\n",
            Command & 0xFFFF));
    Context->PciIo->Attributes (
                      Context->PciIo,
                      EfiPciIoAttributeOperationEnable,
                      EFI_PCI_IO_ATTRIBUTE_MEMORY,
                      NULL
                      );
    Status = KcsReadPci32 (Context->PciIo, PCI_COMMAND_OFFSET, &Command);
    if (EFI_ERROR (Status) || (Command & EFI_PCI_COMMAND_MEMORY_SPACE) == 0) {
      DEBUG ((DEBUG_ERROR, "PcieKcs: MSE enable failed (Command=0x%04x)\n",
              Command & 0xFFFF));
      mDiagFailStep = KCS_INIT_STEP_NO_MSE;
      return EFI_UNSUPPORTED;
    }
    DEBUG ((DEBUG_INFO, "PcieKcs: MSE enabled (Command=0x%04x)\n",
            Command & 0xFFFF));
  }

  Status = Context->PciIo->GetBarAttributes (
                             Context->PciIo,
                             Context->BarIndex,
                             NULL,
                             &Resources
                             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "PcieKcs: GetBarAttributes BAR%d failed: %r\n",
            Context->BarIndex, Status));
    return Status;
  }

  WindowEnd = Context->DataOffset + 4;
  if (Context->CsrOffset + 4 > WindowEnd) {
    WindowEnd = Context->CsrOffset + 4;
  }

  Status = EFI_UNSUPPORTED;
  for (Descriptor = Resources;
       Descriptor->Desc != ACPI_END_TAG_DESCRIPTOR;
       Descriptor++)
  {
    if (Descriptor->Desc != ACPI_ADDRESS_SPACE_DESCRIPTOR) {
      continue;
    }

    if (Descriptor->ResType != ACPI_ADDRESS_SPACE_TYPE_MEM) {
      continue;
    }

    // Mem.Read offsets are BAR-relative. AddrTranslationOffset describes
    // host address translation, not the start of this BAR window.
    if (Descriptor->AddrLen >= WindowEnd)
    {
      Context->BarLength = (Descriptor->AddrLen > MAX_UINT32) ?
                           MAX_UINT32 : (UINT32)Descriptor->AddrLen;
      Status = EFI_SUCCESS;
      break;
    }
  }

  FreePool (Resources);

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR,
            "PcieKcs: BAR%d does not cover KCS window 0x%lx..0x%lx\n",
            Context->BarIndex, Context->DataOffset, WindowEnd));
    mDiagFailStep = KCS_INIT_STEP_BAR;
  }

  return Status;
}

EFI_STATUS
EFIAPI
PcieKcsInitialize (
  OUT PCIE_KCS_CONTEXT  **Context
  )
{
  EFI_STATUS           Status;
  EFI_HANDLE           *HandleBuffer;
  UINTN                HandleCount;
  UINTN                Index;
  UINT32               VidDid;
  EFI_PCI_IO_PROTOCOL  *PciIo;
  PCIE_KCS_CONTEXT     *Found;
  UINTN                FoundCount;

  if (Context == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Context = NULL;

  mDiagFailStep   = KCS_INIT_STEP_NONE;
  mDiagBarLenKb   = 0;
  mDiagMatchCount = 0;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiPciIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &HandleBuffer
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Found      = NULL;
  FoundCount = 0;

  for (Index = 0; Index < HandleCount; Index++) {
    Status = gBS->HandleProtocol (
                    HandleBuffer[Index],
                    &gEfiPciIoProtocolGuid,
                    (VOID **)&PciIo
                    );
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = KcsReadPci32 (PciIo, PCI_VENDOR_ID_OFFSET, &VidDid);
    if (EFI_ERROR (Status)) {
      continue;
    }

    if ((VidDid & 0xFFFF) != AST2600_PCI_VENDOR_ID ||
        (VidDid >> 16) != AST2600_PCI_DEVICE_ID)
    {
      continue;
    }

    FoundCount++;
    DEBUG ((DEBUG_INFO, "PcieKcs: AST2600 candidate #%d at handle %d\n",
            FoundCount, Index));

    if (Found != NULL) {
      // More than one match: ambiguous, bail out without touching hardware.
      continue;
    }

    Found = AllocateZeroPool (sizeof (PCIE_KCS_CONTEXT));
    if (Found == NULL) {
      FreePool (HandleBuffer);
      return EFI_OUT_OF_RESOURCES;
    }

    Found->PciIo      = PciIo;
    Found->BarIndex   = AST2600_KCS_BAR_INDEX;
    Found->DataOffset = AST2600_KCS_DATA_OFFSET;
    Found->CsrOffset  = AST2600_KCS_CSR_OFFSET;

    PciIo->GetLocation (
             PciIo,
             &Found->SegmentNumber,
             &Found->BusNumber,
             &Found->DeviceNumber,
             &Found->FunctionNumber
             );

    DEBUG ((DEBUG_INFO,
            "PcieKcs: AST2600 at Segment %d Bus %d Dev %d Func %d\n",
            Found->SegmentNumber, Found->BusNumber,
            Found->DeviceNumber, Found->FunctionNumber));

    Status = KcsCheckBarResources (Found);
    if (EFI_ERROR (Status)) {
      if (Found->BarLength != 0) {
        mDiagBarLenKb = Found->BarLength >> 10;
      }
      if (mDiagFailStep == KCS_INIT_STEP_NONE) {
        mDiagFailStep = KCS_INIT_STEP_BAR;  // Command read / GetBarAttributes err
      }
      FreePool (Found);
      Found = NULL;
    } else {
      mDiagBarLenKb = Found->BarLength >> 10;
    }
  }

  FreePool (HandleBuffer);

  if (FoundCount == 0) {
    DEBUG ((DEBUG_INFO, "PcieKcs: AST2600 %04x:%04x not found\n",
            AST2600_PCI_VENDOR_ID, AST2600_PCI_DEVICE_ID));
    mDiagFailStep = KCS_INIT_STEP_NOT_FOUND;
    return EFI_NOT_FOUND;
  }

  mDiagMatchCount = (UINT32)FoundCount;

  if (FoundCount > 1) {
    DEBUG ((DEBUG_ERROR, "PcieKcs: %d AST2600 matches, refusing to choose\n",
            FoundCount));
    if (Found != NULL) {
      FreePool (Found);
    }
    mDiagFailStep = KCS_INIT_STEP_MULTI;
    return EFI_UNSUPPORTED;
  }

  if (Found == NULL) {
    // Single match but its BAR/Command checks failed.
    return EFI_UNSUPPORTED;
  }

  *Context = Found;
  DEBUG ((DEBUG_INFO,
          "PcieKcs: initialized, BAR%d Data=+0x%lx Cmd/Status=+0x%lx\n",
          Found->BarIndex, Found->DataOffset, Found->CsrOffset));
  return EFI_SUCCESS;
}

//
// ---------------------------------------------------------------------------
// KCS state machine
//
// Use 32-bit accesses with the low 8 bits valid at BAR1 + 0xE80 (Data) and
// BAR1 + 0xE84 (Command/Status). All waits are bounded; errors are logged
// with status, state and phase.
// ---------------------------------------------------------------------------
//

#define KCS_STATUS_POLL_INTERVAL_US  1000        // 1 ms between status polls
#define KCS_IBF_TIMEOUT_US           50000       // 50 ms per IBF wait
#define KCS_OBF_TIMEOUT_US           500000      // 500 ms for a response byte
#define KCS_ABORT_ENTRY_TIMEOUT_US   20000       // 20 ms: abort needs an idle channel
#define KCS_FINAL_DUMMY_TIMEOUT_US   10000       // 10 ms: dummy OBF is optional
#define KCS_MAX_ERROR_RETRIES        2           // limit recovery delay during boot
#define KCS_MAX_RESPONSE_BYTES       64

STATIC
EFI_STATUS
KcsRead32 (
  IN  PCIE_KCS_CONTEXT  *Context,
  IN  UINT64            Offset,
  OUT UINT32            *Value
  )
{
  return Context->PciIo->Mem.Read (
                               Context->PciIo,
                               EfiPciIoWidthUint32,
                               (UINT8)Context->BarIndex,
                               Offset,
                               1,
                               Value
                               );
}

STATIC
EFI_STATUS
KcsWrite32 (
  IN PCIE_KCS_CONTEXT  *Context,
  IN UINT64            Offset,
  IN UINT32            Value
  )
{
  return Context->PciIo->Mem.Write (
                               Context->PciIo,
                               EfiPciIoWidthUint32,
                               (UINT8)Context->BarIndex,
                               Offset,
                               1,
                               &Value
                               );
}

STATIC
EFI_STATUS
KcsReadStatus (
  IN  PCIE_KCS_CONTEXT  *Context,
  OUT UINT8             *Status
  )
{
  EFI_STATUS  IoStatus;
  UINT32      Value;

  IoStatus = KcsRead32 (Context, Context->CsrOffset, &Value);
  if (!EFI_ERROR (IoStatus)) {
    *Status = (UINT8)(Value & 0xFF);
  }
  return IoStatus;
}

STATIC
EFI_STATUS
KcsReadData (
  IN  PCIE_KCS_CONTEXT  *Context,
  OUT UINT8             *Data
  )
{
  EFI_STATUS  Status;
  UINT32      Value;

  Status = KcsRead32 (Context, Context->DataOffset, &Value);
  if (!EFI_ERROR (Status)) {
    *Data = (UINT8)(Value & 0xFF);
  }
  return Status;
}

STATIC
EFI_STATUS
KcsWriteData (
  IN PCIE_KCS_CONTEXT  *Context,
  IN UINT8             Data
  )
{
  return KcsWrite32 (Context, Context->DataOffset, (UINT32)Data);
}

STATIC
EFI_STATUS
KcsWriteCommand (
  IN PCIE_KCS_CONTEXT  *Context,
  IN UINT8             Command
  )
{
  return KcsWrite32 (Context, Context->CsrOffset, (UINT32)Command);
}

STATIC
EFI_STATUS
KcsWaitIbfClearTimeout (
  IN PCIE_KCS_CONTEXT  *Context,
  IN CONST CHAR8       *Phase,
  IN UINT32            TimeoutUs
  )
{
  UINT32      Elapsed;
  UINT8       Status;
  EFI_STATUS  Result;

  Elapsed = 0;
  while (Elapsed < TimeoutUs) {
    Result = KcsReadStatus (Context, &Status);
    if (EFI_ERROR (Result)) {
      return Result;
    }
    if ((Status & KCS_STATUS_IBF) == 0) {
      return EFI_SUCCESS;
    }
    gBS->Stall (KCS_STATUS_POLL_INTERVAL_US);
    Elapsed += KCS_STATUS_POLL_INTERVAL_US;
  }

  DEBUG ((DEBUG_ERROR,
          "PcieKcs: IBF timeout, phase=%a status=0x%02x\n", Phase, Status));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
KcsWaitIbfClear (
  IN PCIE_KCS_CONTEXT  *Context,
  IN CONST CHAR8       *Phase
  )
{
  return KcsWaitIbfClearTimeout (Context, Phase, KCS_IBF_TIMEOUT_US);
}

STATIC
EFI_STATUS
KcsWaitObfTimeout (
  IN  PCIE_KCS_CONTEXT  *Context,
  IN  CONST CHAR8       *Phase,
  IN  UINT32            TimeoutUs,
  OUT UINT8             *LastStatus OPTIONAL
  )
{
  UINT32      Elapsed;
  UINT8       Status;
  EFI_STATUS  Result;

  Elapsed = 0;
  while (Elapsed < TimeoutUs) {
    Result = KcsReadStatus (Context, &Status);
    if (EFI_ERROR (Result)) {
      return Result;
    }
    if ((Status & KCS_STATUS_OBF) != 0) {
      if (LastStatus != NULL) {
        *LastStatus = Status;
      }
      return EFI_SUCCESS;
    }
    gBS->Stall (KCS_STATUS_POLL_INTERVAL_US);
    Elapsed += KCS_STATUS_POLL_INTERVAL_US;
  }

  DEBUG ((DEBUG_ERROR,
          "PcieKcs: OBF timeout, phase=%a status=0x%02x\n", Phase, Status));
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
KcsWaitObfSet (
  IN  PCIE_KCS_CONTEXT  *Context,
  IN  CONST CHAR8       *Phase,
  OUT UINT8             *LastStatus OPTIONAL
  )
{
  return KcsWaitObfTimeout (Context, Phase, KCS_OBF_TIMEOUT_US, LastStatus);
}

/**
  Drain any pending output byte (clears OBF).
**/
STATIC
EFI_STATUS
KcsClearObf (
  IN PCIE_KCS_CONTEXT  *Context
  )
{
  EFI_STATUS  Status;
  UINT8       KcsStatus;
  UINT8       Dummy;

  Status = KcsReadStatus (Context, &KcsStatus);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((KcsStatus & KCS_STATUS_OBF) != 0) {
    return KcsReadData (Context, &Dummy);
  }
  return EFI_SUCCESS;
}

STATIC
UINT8
KcsGetState (
  IN UINT8  Status
  )
{
  return (UINT8)((Status & KCS_STATUS_STATE_MASK) >> KCS_STATUS_STATE_SHIFT);
}

/**
  GET_STATUS/ABORT recovery (IPMI 2.0 Figure 9-8 + Linux ipmi_kcs_sm.c
  KCS_ERROR0..3). Brings a stuck channel back to IDLE, or fails bounded.
**/
STATIC
EFI_STATUS
KcsAbortChannel (
  IN PCIE_KCS_CONTEXT  *Context
  )
{
  EFI_STATUS  Status;
  UINT8       KcsStatus;
  UINT8       Dummy;

  Status = KcsWaitIbfClearTimeout (Context, "abort-entry",
                                   KCS_ABORT_ENTRY_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  KcsClearObf (Context);

  Status = KcsWriteCommand (Context, KCS_CMD_GET_STATUS_ABORT);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = KcsWaitIbfClear (Context, "abort-cmd");
  if (EFI_ERROR (Status)) {
    return Status;
  }
  KcsClearObf (Context);
  Status = KcsWriteData (Context, 0x00);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = KcsWaitIbfClear (Context, "abort-null");
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = KcsReadStatus (Context, &KcsStatus);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (KcsGetState (KcsStatus) != KCS_STATE_READ) {
    DEBUG ((DEBUG_ERROR,
            "PcieKcs: abort not in READ state, status=0x%02x\n",
            KcsStatus));
    return EFI_DEVICE_ERROR;
  }

  Status = KcsWaitObfSet (Context, "abort-read", NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = KcsReadData (Context, &Dummy);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = KcsWriteData (Context, KCS_CMD_READ_BYTE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = KcsWaitIbfClear (Context, "abort-readbyte");
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = KcsReadStatus (Context, &KcsStatus);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (KcsGetState (KcsStatus) != KCS_STATE_IDLE) {
    DEBUG ((DEBUG_ERROR, "PcieKcs: abort not in IDLE state, status=0x%02x\n",
            KcsStatus));
    return EFI_DEVICE_ERROR;
  }
  KcsClearObf (Context);

  return EFI_SUCCESS;
}

/**
  Single KCS write phase per IPMI 2.0 Figure 9-6.
**/
STATIC
EFI_STATUS
KcsWriteRequest (
  IN PCIE_KCS_CONTEXT  *Context,
  IN CONST UINT8       *Request,
  IN UINTN             RequestSize
  )
{
  EFI_STATUS  Status;
  UINTN       Index;
  UINT8       KcsStatus;
  CHAR8       Phase[24];

  Status = KcsWaitIbfClear (Context, "write-entry");
  if (EFI_ERROR (Status)) {
    return Status;
  }
  KcsClearObf (Context);

  Status = KcsWriteCommand (Context, KCS_CMD_WRITE_START);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = KcsWaitIbfClear (Context, "write-start");
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = KcsReadStatus (Context, &KcsStatus);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (KcsGetState (KcsStatus) != KCS_STATE_WRITE) {
    DEBUG ((DEBUG_ERROR,
            "PcieKcs: not in WRITE state after WRITE_START, status=0x%02x\n",
            KcsStatus));
    return EFI_NOT_READY;
  }
  KcsClearObf (Context);

  for (Index = 0; Index < RequestSize; Index++) {
    if (Index + 1 == RequestSize) {
      Status = KcsWriteCommand (Context, KCS_CMD_WRITE_END);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      Status = KcsWaitIbfClear (Context, "write-end");
      if (EFI_ERROR (Status)) {
        return Status;
      }
      Status = KcsReadStatus (Context, &KcsStatus);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      if (KcsGetState (KcsStatus) != KCS_STATE_WRITE) {
        DEBUG ((DEBUG_ERROR,
                "PcieKcs: not in WRITE state after WRITE_END, status=0x%02x\n",
                KcsStatus));
        return EFI_NOT_READY;
      }
      KcsClearObf (Context);
    }

    Status = KcsWriteData (Context, Request[Index]);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (Index + 1 < RequestSize) {
      AsciiSPrint (Phase, sizeof (Phase), "write-data-%d", Index);
      Status = KcsWaitIbfClear (Context, Phase);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      Status = KcsReadStatus (Context, &KcsStatus);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      if (KcsGetState (KcsStatus) != KCS_STATE_WRITE) {
        DEBUG ((DEBUG_ERROR,
                "PcieKcs: lost WRITE state at data byte %d, status=0x%02x\n",
                Index, KcsStatus));
        return EFI_NOT_READY;
      }
      KcsClearObf (Context);
    }
  }

  return EFI_SUCCESS;
}

/**
  Single KCS read phase per IPMI 2.0 Figure 9-7.
  ResponseData receives NetFn/LUN, Cmd, CC and data bytes.
**/
STATIC
EFI_STATUS
KcsReadResponse (
  IN     PCIE_KCS_CONTEXT  *Context,
  OUT    UINT8             *ResponseData,
  IN OUT UINTN             *ResponseSize
  )
{
  EFI_STATUS  Status;
  UINTN       Received;
  UINT8       KcsStatus;
  UINT8       DataByte;
  CHAR8       Phase[24];

  Received = 0;

  for (;;) {
    AsciiSPrint (Phase, sizeof (Phase), "read-wait-%d", Received);
    Status = KcsWaitIbfClear (Context, Phase);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = KcsReadStatus (Context, &KcsStatus);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (KcsGetState (KcsStatus) == KCS_STATE_READ) {
      Status = KcsWaitObfSet (Context, "read-obf", NULL);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      if (Received >= *ResponseSize) {
        DEBUG ((DEBUG_ERROR,
                "PcieKcs: response exceeds buffer (%d bytes)\n", *ResponseSize));
        return EFI_BUFFER_TOO_SMALL;
      }
      Status = KcsReadData (Context, &DataByte);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      ResponseData[Received++] = DataByte;

      Status = KcsWaitIbfClear (Context, "read-ack");
      if (EFI_ERROR (Status)) {
        return Status;
      }
      Status = KcsWriteData (Context, KCS_CMD_READ_BYTE);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      continue;
    }

    if (KcsGetState (KcsStatus) == KCS_STATE_IDLE) {
      //
      // Last (dummy) byte. Some BMCs never raise OBF here, so use a short
      // bounded wait to catch the normal dummy readback without adding a
      // long delay to every successful transaction.
      //
      KcsWaitObfTimeout (Context, "read-final-dummy",
                         KCS_FINAL_DUMMY_TIMEOUT_US, NULL);
      KcsReadData (Context, &DataByte);
      *ResponseSize = Received;
      return EFI_SUCCESS;
    }

    DEBUG ((DEBUG_ERROR,
            "PcieKcs: unexpected state %d during read, status=0x%02x\n",
            KcsGetState (KcsStatus), KcsStatus));
    return EFI_DEVICE_ERROR;
  }
}

EFI_STATUS
EFIAPI
PcieKcsSendIpmi (
  IN     PCIE_KCS_CONTEXT  *Context,
  IN     UINT8             NetFn,
  IN     UINT8             Command,
  IN     CONST UINT8       *RequestData  OPTIONAL,
  IN     UINTN             RequestSize,
  OUT    UINT8             *ResponseData,
  IN OUT UINTN             *ResponseSize
  )
{
  EFI_STATUS  Status;
  UINTN       Attempt;
  UINT8       Request[3 + 252];
  UINTN       RequestLength;
  UINTN       LocalResponseSize;

  if (Context == NULL || ResponseData == NULL || ResponseSize == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (NetFn > 0x3F) {
    return EFI_INVALID_PARAMETER;
  }
  if (RequestSize > 252) {
    return EFI_INVALID_PARAMETER;
  }
  if (RequestSize > 0 && RequestData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Request[0] = (UINT8)((NetFn << 2) | 0); // LUN 0
  Request[1] = Command;
  if (RequestSize > 0) {
    CopyMem (&Request[2], RequestData, RequestSize);
  }
  RequestLength = 2 + RequestSize;

  for (Attempt = 0; Attempt <= KCS_MAX_ERROR_RETRIES; Attempt++) {
    if (Attempt > 0) {
      DEBUG ((DEBUG_WARN, "PcieKcs: abort+retry %d\n", Attempt));
      Status = KcsAbortChannel (Context);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "PcieKcs: abort failed (%r), stop\n", Status));
        return EFI_DEVICE_ERROR;
      }
    }

    Status = KcsWriteRequest (Context, Request, RequestLength);
    if (!EFI_ERROR (Status)) {
      LocalResponseSize = *ResponseSize;
      if (LocalResponseSize > KCS_MAX_RESPONSE_BYTES) {
        LocalResponseSize = KCS_MAX_RESPONSE_BYTES;
      }
      Status = KcsReadResponse (Context, ResponseData, &LocalResponseSize);
      if (!EFI_ERROR (Status)) {
        *ResponseSize = LocalResponseSize;
        return EFI_SUCCESS;
      }
    }

    DEBUG ((DEBUG_WARN, "PcieKcs: transaction failed (%r), attempt %d\n",
            Status, Attempt));
  }

  return EFI_DEVICE_ERROR;
}

VOID
EFIAPI
PcieKcsDestroy (
  IN PCIE_KCS_CONTEXT  *Context  OPTIONAL
  )
{
  if (Context != NULL) {
    FreePool (Context);
  }
}
