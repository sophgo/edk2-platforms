/** @file
*
*  Enumerate every EFI_PCI_IO_PROTOCOL handle, classify each PCI function,
*  and build the parent/child topology record tree.
*
*  Read-only on config space. No command-register or bridge-window writes,
*  so the AST2600 KCS channel cannot be disturbed by the walk.
*
*  Copyright (c) 2026, SOPHGO Technologies Inc. All rights reserved.
*  SPDX-License-Identifier: BSD-2-Clause-Patent
*
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/PciIo.h>
#include <IndustryStandard/Pci22.h>
#include "PcieTopology.h"

#define PT_PCI_CLASS_OFFSET      0x08
#define PT_PCI_BUS_NUM_OFFSET    0x18  // bridges: Pri/Sec/Sub bus numbers
#define PT_PCI_CAP_PTR_OFFSET    0x34
#define PT_PCI_CAP_ID_PCI_EXP    0x10
#define PT_PCI_EXP_LNKCTL_LNKSTA 0x10  // dword at cap+0x10: LNKCTL(lo16)/LNKSTA(hi16)
#define PT_PCI_LINK_SPEED_MASK   0x0F
#define PT_PCI_LINK_WIDTH_MASK   0x03F0
#define PT_PCI_LINK_WIDTH_SHIFT  4

// Internal per-device working entry.
typedef struct {
  UINT16  Domain;
  UINT8   Bus;
  UINT8   DevFn;
  UINT8   Kind;
  UINT16  Vendor;
  UINT16  Device;
  UINT32  ClassCode;
  UINT8   IsBridge;
  UINT8   SecBus;
  UINT8   SubBus;
  UINT16  Parent;   // record index, or PT_PARENT_NONE
  UINT8   LSpeed;
  UINT8   LWidth;
  INT16   RootIdx;  // owning root-bus record index
} PT_DEV;

STATIC
EFI_STATUS
PtReadConfig32 (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  IN  UINT32               Offset,
  OUT UINT32               *Value
  )
{
  return PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, Offset, 1, Value);
}

/**
  Walk the capability list looking for the PCIe capability (ID 0x10).
  Returns the config offset of the capability, or 0 if absent. Bounded to
  48 entries to avoid looping on a corrupt list.
**/
STATIC
UINT8
PtFindPcieCapability (
  IN EFI_PCI_IO_PROTOCOL  *PciIo
  )
{
  UINT32  Reg;
  UINT8   CapPtr;
  UINTN   Guard;

  // Header type must be 0 or 1 for the capability list to be at 0x34.
  if (EFI_ERROR (PtReadConfig32 (PciIo, 0x0C, &Reg))) {
    return 0;
  }
  if (((Reg >> 16) & 0x7F) > 1) {
    return 0;  // CardBus or unknown layout
  }

  if (EFI_ERROR (PtReadConfig32 (PciIo, PT_PCI_CAP_PTR_OFFSET, &Reg))) {
    return 0;
  }
  CapPtr = (UINT8)(Reg & 0xFC);

  for (Guard = 0; Guard < 48 && CapPtr >= 0x40; Guard++) {
    if (EFI_ERROR (PtReadConfig32 (PciIo, CapPtr, &Reg))) {
      return 0;
    }
    if ((Reg & 0xFF) == PT_PCI_CAP_ID_PCI_EXP) {
      return CapPtr;
    }
    CapPtr = (UINT8)((Reg >> 8) & 0xFC);
  }
  return 0;
}

/**
  Read current Link Speed/Width from the PCIe capability. Store 0 when the
  capability is unavailable or a value is outside the supported range so the
  BMC treats that field as unknown.
**/
STATIC
VOID
PtReadLink (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  OUT UINT8                *Speed,
  OUT UINT8                *Width
  )
{
  UINT8   Cap;
  UINT32  Reg;
  UINT8   RawSpeed;
  UINT8   RawWidth;

  *Speed = 0;
  *Width = 0;

  Cap = PtFindPcieCapability (PciIo);
  if (Cap == 0) {
    return;
  }
  if (EFI_ERROR (PtReadConfig32 (PciIo, (UINT32)Cap + PT_PCI_EXP_LNKCTL_LNKSTA, &Reg))) {
    return;
  }
  Reg = (Reg >> 16) & 0xFFFF;  // LNKSTA = upper half of LNKCTL/LNKSTA dword

  RawSpeed = (UINT8)(Reg & PT_PCI_LINK_SPEED_MASK);
  RawWidth = (UINT8)((Reg & PT_PCI_LINK_WIDTH_MASK) >> PT_PCI_LINK_WIDTH_SHIFT);

  if (RawSpeed >= 1 && RawSpeed <= 6) {
    *Speed = RawSpeed;
  }
  switch (RawWidth) {
    case 1: case 2: case 4: case 8: case 16: case 32:
      *Width = RawWidth;
      break;
    default:
      *Width = 0;
      break;
  }
}

STATIC
UINT8
PtClassify (
  IN UINT32  ClassCode
  )
{
  UINT16  Hi = (UINT16)((ClassCode >> 16) & 0xFFFF); // base class + subclass

  if (Hi == 0x0600) {
    return PT_KIND_HOST_BRIDGE;
  }
  if (Hi == 0x0604 || Hi == 0x0609) {
    return PT_KIND_BRIDGE;
  }
  return PT_KIND_ENDPOINT;
}

EFI_STATUS
EFIAPI
PcieTopologyCollect (
  OUT PT_SNAPSHOT  *Snapshot
  )
{
  EFI_STATUS           Status;
  EFI_HANDLE           *Handles;
  UINTN                HandleCount;
  UINTN                Index;
  PT_DEV               *Devs;
  UINTN                DevCount;
  UINTN                RootCount;
  UINTN                I;
  UINTN                J;

  if (Snapshot == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (Snapshot, sizeof (*Snapshot));

  Status = gBS->LocateHandleBuffer (
                  ByProtocol, &gEfiPciIoProtocolGuid, NULL,
                  &HandleCount, &Handles
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Devs = AllocateZeroPool (HandleCount * sizeof (PT_DEV));
  if (Devs == NULL) {
    FreePool (Handles);
    return EFI_OUT_OF_RESOURCES;
  }
  DevCount = 0;

  //
  // Pass 1: gather every device (read-only config accesses).
  //
  for (Index = 0; Index < HandleCount && DevCount < PT_MAX_RECORDS; Index++) {
    EFI_PCI_IO_PROTOCOL  *PciIo;
    UINTN                Seg, Bus, Dev, Func;
    UINT32               VidDid, ClassCode, BusReg;
    PT_DEV               *D;

    Status = gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid,
                                  (VOID **)&PciIo);
    if (EFI_ERROR (Status)) {
      continue;
    }
    Status = PciIo->GetLocation (PciIo, &Seg, &Bus, &Dev, &Func);
    if (EFI_ERROR (Status)) {
      continue;
    }
    if (EFI_ERROR (PtReadConfig32 (PciIo, PCI_VENDOR_ID_OFFSET, &VidDid))) {
      continue;
    }

    D = &Devs[DevCount];
    ZeroMem (D, sizeof (*D));
    D->Domain = (UINT16)Seg;
    D->Bus    = (UINT8)Bus;
    D->DevFn  = (UINT8)((Dev << 3) | Func);
    D->Vendor = (UINT16)(VidDid & 0xFFFF);
    D->Device = (UINT16)(VidDid >> 16);
    D->Parent = PT_PARENT_NONE;
    D->RootIdx = -1;

    if (!EFI_ERROR (PtReadConfig32 (PciIo, PT_PCI_CLASS_OFFSET, &ClassCode))) {
      D->ClassCode = ClassCode;
      D->Kind = PtClassify (ClassCode);
      D->IsBridge = (D->Kind == PT_KIND_BRIDGE) ? 1 : 0;
    } else {
      D->Kind = PT_KIND_ENDPOINT;
    }

    if (D->IsBridge &&
        !EFI_ERROR (PtReadConfig32 (PciIo, PT_PCI_BUS_NUM_OFFSET, &BusReg)))
    {
      D->SecBus = (UINT8)((BusReg >> 8) & 0xFF);
      D->SubBus = (UINT8)((BusReg >> 16) & 0xFF);
    }

    PtReadLink (PciIo, &D->LSpeed, &D->LWidth);

    DEBUG ((DEBUG_INFO,
            "PcieTopo: %04x:%02x:%02x.%x kind=%u %04x:%04x speed=%u width=%u\n",
            D->Domain, D->Bus, D->DevFn >> 3, D->DevFn & 7, D->Kind,
            D->Vendor, D->Device, D->LSpeed, D->LWidth));

    DevCount++;
  }
  FreePool (Handles);

  if (DevCount == 0) {
    FreePool (Devs);
    return EFI_NOT_FOUND;
  }

  //
  // Pass 2: derive parent bridge from secondary/subordinate bus mapping.
  // A device whose bus equals a bridge's secondary bus hangs off that
  // bridge. Host bridges (0x0600) become per-root records' direct children.
  // Unresolvable parents degrade to PT_PARENT_NONE (no fabrication).
  //
  for (I = 0; I < DevCount; I++) {
    if (Devs[I].Kind == PT_KIND_HOST_BRIDGE) {
      continue;
    }
    for (J = 0; J < DevCount; J++) {
      if (I == J || !Devs[J].IsBridge) {
        continue;
      }
      if (Devs[J].Domain != Devs[I].Domain) {
        continue;
      }
      // Device sits on the bus the bridge drives (secondary), not on the
      // bus the bridge itself is enumerated on.
      if (Devs[J].SecBus == Devs[I].Bus && Devs[J].SecBus != 0) {
        Devs[I].Parent = (UINT16)J; // provisional: fixed up after emit
        break;
      }
    }
  }

  //
  // Pass 3: emit records. Root buses first (one per segment whose devices
  // we saw, derived from host bridges / root-bus devices), then devices.
  // Parent indices are remapped from Devs[] index to record index.
  //
  RootCount = 0;
  for (I = 0; I < DevCount && Snapshot->Count < PT_MAX_RECORDS; I++) {
    if (Devs[I].Kind != PT_KIND_HOST_BRIDGE) {
      continue;
    }
    // One root_bus record per (domain, bus) host bridge.
    BOOLEAN Exists = FALSE;
    for (J = 0; J < RootCount; J++) {
      if (Snapshot->Records[J].Domain == Devs[I].Domain &&
          Snapshot->Records[J].Bus == Devs[I].Bus)
      {
        Exists = TRUE;
        Devs[I].RootIdx = (INT16)J;
        break;
      }
    }
    if (Exists) {
      continue;
    }
    PT_RECORD  *R = &Snapshot->Records[Snapshot->Count];
    ZeroMem (R, sizeof (*R));
    R->Type   = PT_TYPE_ROOT_BUS;
    R->Parent = PT_PARENT_NONE;
    R->Domain = Devs[I].Domain;
    R->Bus    = Devs[I].Bus;
    Devs[I].RootIdx = (INT16)RootCount;
    RootCount++;
    Snapshot->Count++;
  }

  //
  // Assign root index to non-host-bridge devices by walking up parents to
  // the host bridge, or falling back to a same-domain root.
  //
  for (I = 0; I < DevCount; I++) {
    UINTN  Cur = I;
    UINTN  Guard;
    if (Devs[I].RootIdx >= 0) {
      continue;
    }
    for (Guard = 0; Guard < DevCount; Guard++) {
      if (Devs[Cur].RootIdx >= 0) {
        Devs[I].RootIdx = Devs[Cur].RootIdx;
        break;
      }
      if (Devs[Cur].Parent == PT_PARENT_NONE || Devs[Cur].Parent >= DevCount) {
        break;
      }
      Cur = Devs[Cur].Parent;
    }
    if (Devs[I].RootIdx < 0) {
      // Fallback: same-domain root, else none.
      for (J = 0; J < DevCount; J++) {
        if (Devs[J].Kind == PT_KIND_HOST_BRIDGE &&
            Devs[J].Domain == Devs[I].Domain && Devs[J].RootIdx >= 0)
        {
          Devs[I].RootIdx = Devs[J].RootIdx;
          break;
        }
      }
    }
  }

  //
  // Emit device records (host bridges included as children of their root),
  // remapping parent Devs[] index -> record index. Record index of Devs[i]
  // is RootCount + i.
  //
  for (I = 0; I < DevCount && Snapshot->Count < PT_MAX_RECORDS; I++) {
    PT_RECORD  *R = &Snapshot->Records[Snapshot->Count];
    ZeroMem (R, sizeof (*R));
    R->Type   = PT_TYPE_PCI_DEV;
    R->Domain = Devs[I].Domain;
    R->Bus    = Devs[I].Bus;
    R->DevFn  = Devs[I].DevFn;
    R->Kind   = Devs[I].Kind;
    R->Vendor = Devs[I].Vendor;
    R->Device = Devs[I].Device;
    R->LSpeed = Devs[I].LSpeed;
    R->LWidth = Devs[I].LWidth;
    R->NSlot  = 0;  // BIOS has no sysfs slot-label equivalent

    if (Devs[I].Kind == PT_KIND_HOST_BRIDGE) {
      // Host bridge's parent is its root_bus record.
      R->Parent = (Devs[I].RootIdx >= 0) ? (UINT16)Devs[I].RootIdx
                                         : PT_PARENT_NONE;
    } else if (Devs[I].Parent != PT_PARENT_NONE && Devs[I].Parent < DevCount) {
      R->Parent = (UINT16)(RootCount + Devs[I].Parent);
    } else if (Devs[I].RootIdx >= 0) {
      // Directly on a root bus.
      R->Parent = (UINT16)Devs[I].RootIdx;
    } else {
      DEBUG ((DEBUG_WARN,
              "PcieTopo: %04x:%02x:%02x.%x has no resolvable parent\n",
              Devs[I].Domain, Devs[I].Bus, Devs[I].DevFn >> 3,
              Devs[I].DevFn & 7));
      R->Parent = PT_PARENT_NONE;
    }

    Snapshot->Count++;
  }

  //
  // A retained child may reference a parent record omitted when the snapshot
  // reached PT_MAX_RECORDS. This can also happen when a child is emitted
  // before its parent. Clear such parent indices instead of leaving dangling
  // references in the topology.
  //
  for (I = 0; I < Snapshot->Count; I++) {
    if (Snapshot->Records[I].Type == PT_TYPE_PCI_DEV &&
        Snapshot->Records[I].Parent != PT_PARENT_NONE &&
        Snapshot->Records[I].Parent >= Snapshot->Count)
    {
      Snapshot->Records[I].Parent = PT_PARENT_NONE;
    }
  }

  DEBUG ((DEBUG_INFO, "PcieTopo: %u root bus(es), %u device record(s)\n",
          RootCount, DevCount));

  FreePool (Devs);
  return EFI_SUCCESS;
}
