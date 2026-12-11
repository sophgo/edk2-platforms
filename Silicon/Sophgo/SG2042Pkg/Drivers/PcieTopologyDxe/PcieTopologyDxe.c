/** @file
*
*  PCIe topology snapshot reporter over KCS-over-PCIe (AST2600 BMC).
*
*  The entry point only registers a ReadyToBoot event. PCI root bridges
*  connect during BDS, after DXE dispatch, so discovery, Get Device ID,
*  collection, serialization and the OEM push run in the event callback,
*  when EFI_PCI_IO handles are available.
*
*  Copyright (c) 2026, SOPHGO Technologies Inc. All rights reserved.
*  SPDX-License-Identifier: BSD-2-Clause-Patent
*
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/PcieKcsLib.h>
#include <Guid/EventGroup.h>
#include "PcieTopology.h"

STATIC EFI_GUID  mPcieTopoVarGuid = {
  0x3f1a2b3c, 0x4d5e, 0x6f70,
  { 0x81, 0x92, 0xa3, 0xb4, 0xc5, 0xd6, 0xe7, 0xf8 }
};
STATIC CHAR16  mPcieTopoVarName[] = {
  'P', 'c', 'i', 'e', 'T', 'o', 'p', 'o', 'D', 'b', 'g', 0
};

/**
  Record driver progress in a volatile UEFI variable so it remains readable
  when DEBUG output or a serial console is unavailable. The variable uses
  BOOTSERVICE|RUNTIME access without NON_VOLATILE storage, avoiding variable
  flash writes on repeated boots. Failures are ignored so diagnostics never
  change the driver's functional behavior.
**/
STATIC
VOID
DbgStage (
  IN UINT32  Stage,
  IN UINT32  Status,
  IN UINT32  Aux0,
  IN UINT32  Aux1,
  IN UINT32  Aux2,
  IN UINT32  Aux3
  )
{
  PT_DEBUG_STATUS  Dbg;

  Dbg.Signature = PT_DBG_SIGNATURE;
  Dbg.Stage     = Stage;
  Dbg.Status    = Status;
  Dbg.Aux0      = Aux0;
  Dbg.Aux1      = Aux1;
  Dbg.Aux2      = Aux2;
  Dbg.Aux3      = Aux3;

  if (gRT != NULL && gRT->SetVariable != NULL) {
    gRT->SetVariable (
           mPcieTopoVarName,
           &mPcieTopoVarGuid,
           EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
           sizeof (Dbg),
           &Dbg
           );
  }
}

/**
  Print the collected snapshot tree. Use DEBUG_VERBOSE for per-record lines
  to avoid flooding the console; enable that level in a debug build when
  diagnosing parent mapping.
**/
STATIC
VOID
PrintTopologyTree (
  IN PT_SNAPSHOT  *Snapshot
  )
{
  UINTN  I;

  DEBUG ((DEBUG_INFO, "PcieTopologyDxe: snapshot has %u records\n",
          Snapshot->Count));

  for (I = 0; I < Snapshot->Count; I++) {
    PT_RECORD  *R = &Snapshot->Records[I];

    if (R->Type == PT_TYPE_ROOT_BUS) {
      DEBUG ((DEBUG_VERBOSE, "  [%u] root_bus %04x:%02x parent=%u\n",
              I, R->Domain, R->Bus, R->Parent));
    } else {
      DEBUG ((DEBUG_VERBOSE,
              "  [%u] dev %04x:%02x:%02x.%x kind=%u %04x:%04x "
              "link=%u/x%u parent=%u\n",
              I, R->Domain, R->Bus, R->DevFn >> 3, R->DevFn & 7,
              R->Kind, R->Vendor, R->Device, R->LSpeed, R->LWidth,
              R->Parent));
    }
  }
}

/**
  Run the whole report flow once: KCS discovery, channel check (Get
  Device ID), topology collection, binary serialization and the OEM
  fragmented push. Every failure path releases its allocations and never
  blocks the boot.
**/
STATIC
VOID
PcieTopologyPushNow (
  VOID
  )
{
  EFI_STATUS         Status;
  PCIE_KCS_CONTEXT   *Context;
  UINT32             KcsStatus;
  UINT32             PciCommand;
  PT_SNAPSHOT        *Snapshot;
  UINT8              *Buffer;
  UINTN              Length;
  PT_SEND_REPORT     Report;

  Status = PcieKcsInitialize (&Context);
  {
    UINT32  FailStep = 0, BarKb = 0, Matches = 0;
    PcieKcsGetLastDiag (&FailStep, &BarKb, &Matches);
    DbgStage (PT_DBG_KCS_INIT, (UINT32)Status,
              EFI_ERROR (Status) ? 0 : (Context->BarIndex << 24) | Context->BarLength,
              EFI_ERROR (Status) ? 0 : (UINT32)((Context->SegmentNumber << 16) |
                                                (Context->BusNumber << 8) |
                                                (Context->DeviceNumber << 3) |
                                                Context->FunctionNumber),
              Matches, FailStep);
  }
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN,
            "PcieTopologyDxe: AST2600/KCS init failed (%r); skip reporting\n",
            Status));
    return;
  }

  DEBUG ((DEBUG_INFO,
          "PcieTopologyDxe: AST2600 at %04x:%02x:%02x.%x BAR%d Len=0x%x\n",
          (UINT32)Context->SegmentNumber, (UINT32)Context->BusNumber,
          (UINT32)Context->DeviceNumber, (UINT32)Context->FunctionNumber,
          (UINT32)Context->BarIndex, Context->BarLength));

  PciCommand = 0;
  Context->PciIo->Pci.Read (
                      Context->PciIo,
                      EfiPciIoWidthUint32,
                      0x04,
                      1,
                      &PciCommand
                      );
  DEBUG ((DEBUG_INFO, "PcieTopologyDxe: PCI Command/Status = 0x%08x\n",
          PciCommand));

  KcsStatus = 0;
  Status = Context->PciIo->Mem.Read (
                                 Context->PciIo,
                                 EfiPciIoWidthUint32,
                                 (UINT8)Context->BarIndex,
                                 Context->CsrOffset,
                                 1,
                                 &KcsStatus
                                 );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "PcieTopologyDxe: KCS status read failed: %r\n",
            Status));
  } else {
    DEBUG ((DEBUG_INFO,
            "PcieTopologyDxe: KCS initial Status = 0x%02x (State=%d IBF=%d OBF=%d)\n",
            KcsStatus & 0xFF,
            (KcsStatus & KCS_STATUS_STATE_MASK) >> KCS_STATUS_STATE_SHIFT,
            (KcsStatus & KCS_STATUS_IBF) != 0,
            (KcsStatus & KCS_STATUS_OBF) != 0));
  }

  //
  // Send Get Device ID (NetFn 0x06, Cmd 0x01) to verify that the
  // KCS-over-PCIe channel can complete an IPMI request/response transaction.
  //
  {
    UINT8   Response[24];
    UINTN   ResponseSize;

    ResponseSize = sizeof (Response);
    ZeroMem (Response, sizeof (Response));
    Status = PcieKcsSendIpmi (Context, 0x06, 0x01, NULL, 0,
                              Response, &ResponseSize);
    DbgStage (PT_DBG_DEVICE_ID, (UINT32)Status,
              EFI_ERROR (Status) ? 0 : (UINT32)ResponseSize,
              EFI_ERROR (Status) ? 0 : Response[2], 0, 0);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR,
              "PcieTopologyDxe: Get Device ID failed: %r\n", Status));
    } else if (ResponseSize < 3) {
      DEBUG ((DEBUG_ERROR,
              "PcieTopologyDxe: short response (%d bytes)\n", ResponseSize));
    } else {
      UINT8  Index;
      DEBUG ((DEBUG_INFO, "PcieTopologyDxe: response(%d):", ResponseSize));
      for (Index = 0; Index < ResponseSize && Index < sizeof (Response);
           Index++) {
        DEBUG ((DEBUG_INFO, " %02x", Response[Index]));
      }
      DEBUG ((DEBUG_INFO, "\n"));

      if (((Response[0] >> 2) != 0x07) || (Response[1] != 0x01) ||
          (Response[2] != 0x00))
      {
        DEBUG ((DEBUG_ERROR,
                "PcieTopologyDxe: unexpected NetFn/Cmd/CC: %02x %02x %02x\n",
                Response[0], Response[1], Response[2]));
      } else {
        DEBUG ((DEBUG_INFO,
                "PcieTopologyDxe: Get Device ID OK, CC=0. "
                "DeviceId=0x%02x IpmiVer=0x%02x\n",
                ResponseSize > 3 ? Response[3] : 0,
                ResponseSize > 7 ? Response[7] : 0));
      }
    }
  }

  //
  // Collect, serialize and send after ReadyToBoot, when PCI enumeration is
  // complete and the snapshot can cover every device exposed through PciIo.
  //
  Snapshot = AllocateZeroPool (sizeof (*Snapshot));
  if (Snapshot == NULL) {
    DEBUG ((DEBUG_ERROR, "PcieTopologyDxe: snapshot alloc failed\n"));
    PcieKcsDestroy (Context);
    return;
  }

  Status = PcieTopologyCollect (Snapshot);
  DbgStage (PT_DBG_COLLECT, (UINT32)Status,
            EFI_ERROR (Status) ? 0 : Snapshot->Count, 0, 0, 0);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "PcieTopologyDxe: topology collect failed: %r\n",
            Status));
    FreePool (Snapshot);
    PcieKcsDestroy (Context);
    return;
  }
  PrintTopologyTree (Snapshot);

  Buffer = AllocateZeroPool (PT_MAX_TOTAL);
  if (Buffer == NULL) {
    DEBUG ((DEBUG_ERROR, "PcieTopologyDxe: serialize buf alloc failed\n"));
    FreePool (Snapshot);
    PcieKcsDestroy (Context);
    return;
  }

  Length = 0;
  Status = PcieTopologySerialize (Snapshot, Buffer, PT_MAX_TOTAL, &Length);
  DbgStage (PT_DBG_SERIALIZE, (UINT32)Status,
            EFI_ERROR (Status) ? 0 : (UINT32)Length, 0, 0, 0);
  // Free the working snapshot; the push only needs the serialized bytes.
  FreePool (Snapshot);

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "PcieTopologyDxe: serialize failed: %r\n", Status));
    FreePool (Buffer);
    PcieKcsDestroy (Context);
    return;
  }
  DEBUG ((DEBUG_INFO, "PcieTopologyDxe: PT/v1 serialized %u bytes\n", Length));

  ZeroMem (&Report, sizeof (Report));
  Status = PcieTopologySendChunks (Context, Buffer, Length, &Report);
  DbgStage (PT_DBG_SEND, (UINT32)Status, Report.ChunksSent, Report.LastCc, 0, 0);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN,
            "PcieTopologyDxe: OEM push incomplete (%r); last_good_offset=%d\n",
            Status, (INT64)Report.LastGoodOffset));
  } else {
    DEBUG ((DEBUG_INFO,
            "PcieTopologyDxe: OEM push complete, %u bytes in %u chunks\n",
            Length, Report.ChunksSent));
  }

  if (!EFI_ERROR (Status)) {
    DbgStage (PT_DBG_DONE, (UINT32)Status, (UINT32)Length, Report.ChunksSent, 0, 0);
  }

  FreePool (Buffer);
  PcieKcsDestroy (Context);
}

STATIC EFI_EVENT  mPushEvent  = NULL;
STATIC BOOLEAN    mPushed     = FALSE;   // prevent duplicate reports

#ifdef HOST_TEST
VOID
PcieTopologyTestReset (
  VOID
  )
{
  mPushed    = FALSE;
  mPushEvent = NULL;
}
#endif

/**
  ReadyToBoot notify: run the report flow once. Guarded by mPushed so the
  OEM request can never be issued twice, even if the event fires again
  (several boot managers signal ReadyToBoot per boot attempt).
**/
STATIC
VOID
EFIAPI
PcieTopologyReadyToBootPush (
  IN EFI_EVENT  Event,
  IN VOID       *NotifyContext
  )
{
  if (mPushed) {
    return;
  }
  mPushed = TRUE;

  if (Event != NULL) {
    gBS->CloseEvent (Event);
    mPushEvent = NULL;
  }

  DbgStage (PT_DBG_READY, 0, 0, 0, 0, 0);
  PcieTopologyPushNow ();
}

EFI_STATUS
EFIAPI
PcieTopologyDxeDriverEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  DbgStage (PT_DBG_ENTRY, 0, 0, 0, 0, 0);

  //
  // Do not access PCI devices here. PciBusDxe enumerates lazily and platform
  // root bridges connect in BDS, so DXE dispatch may expose no EFI_PCI_IO
  // handles. Wait for ReadyToBoot, when the topology can be collected.
  //
  Status = EfiCreateEventReadyToBootEx (
             TPL_CALLBACK,
             PcieTopologyReadyToBootPush,
             NULL,
             &mPushEvent
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR,
            "PcieTopologyDxe: CreateEvent failed (%r); push now\n", Status));
    mPushEvent = NULL;
    // Run the normal callback path synchronously so event creation failure
    // does not lose the snapshot; the callback releases all resources.
    PcieTopologyReadyToBootPush (NULL, NULL);
  }

  return EFI_SUCCESS;
}
