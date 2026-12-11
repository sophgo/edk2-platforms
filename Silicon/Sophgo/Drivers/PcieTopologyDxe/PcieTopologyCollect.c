#include "PcieTopology.h"
#include <IndustryStandard/Pci22.h>
#include <IndustryStandard/Pci23.h>
#include <IndustryStandard/PciExpress21.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/PciIo.h>

typedef struct {
  UINT16    Domain;
  UINT8     Bus;
  UINT8     DevFn;
  UINT16    Vendor;
  UINT16    Device;
  UINT8     Kind;
  UINT8     SecondaryBus;
  UINT8     LinkSpeed;
  UINT8     LinkWidth;
  UINT16    RootIndex;  // Only host bridges introduce root bus records.
} PCI_FUNCTION;

STATIC
EFI_STATUS
ReadConfig32 (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  IN  UINT32               Offset,
  OUT UINT32               *Value
  )
{
  return PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, Offset, 1, Value);
}

/** Leave the zero-initialized link fields unknown if the capability is absent. **/
STATIC
VOID
ReadLinkStatus (
  IN     EFI_PCI_IO_PROTOCOL  *PciIo,
  IN OUT PCI_FUNCTION         *Function
  )
{
  UINT32                    Value;
  UINT32                    Offset;
  UINTN                     Index;
  PCI_REG_PCIE_LINK_STATUS  Link;

  if (EFI_ERROR (ReadConfig32 (PciIo, PCI_CACHELINE_SIZE_OFFSET, &Value)) ||
      (((Value >> 16) & HEADER_LAYOUT_CODE) > HEADER_TYPE_PCI_TO_PCI_BRIDGE) ||
      EFI_ERROR (ReadConfig32 (PciIo, PCI_CAPABILITY_POINTER_OFFSET, &Value)))
  {
    return;
  }

  // Conventional capabilities occupy at most 48 DWORDs at 0x40..0xFC.
  Offset = Value & 0xFC;
  for (Index = 0; (Index < 48) && (Offset >= 0x40); Index++) {
    if (EFI_ERROR (ReadConfig32 (PciIo, Offset, &Value))) {
      return;
    }

    if ((UINT8)Value == PCI_EXPRESS_CAPABILITY_ID) {
      Offset += OFFSET_OF (PCI_CAPABILITY_PCIEXP, LinkControl);
      if ((Offset >= PCI_MAX_CONFIG_OFFSET) || EFI_ERROR (ReadConfig32 (PciIo, Offset, &Value))) {
        return;
      }

      Link.Uint16 = (UINT16)(Value >> 16);
      if (Link.Bits.CurrentLinkSpeed <= 6) {
        Function->LinkSpeed = (UINT8)Link.Bits.CurrentLinkSpeed;
      }

      switch (Link.Bits.NegotiatedLinkWidth) {
        case 1:
        case 2:
        case 4:
        case 8:
        case 16:
        case 32:
          Function->LinkWidth = (UINT8)Link.Bits.NegotiatedLinkWidth;
          break;
      }

      return;
    }

    Offset = (Value >> 8) & 0xFC;
  }
}

STATIC
EFI_STATUS
ReadFunction (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  OUT PCI_FUNCTION         *Function
  )
{
  EFI_STATUS  Status;
  UINTN       Segment;
  UINTN       Bus;
  UINTN       Device;
  UINTN       Number;
  UINT32      Value;
  UINT8       Subclass;

  Status = PciIo->GetLocation (PciIo, &Segment, &Bus, &Device, &Number);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ReadConfig32 (PciIo, PCI_VENDOR_ID_OFFSET, &Value);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Function->Domain = (UINT16)Segment;
  Function->Bus    = (UINT8)Bus;
  Function->DevFn  = (UINT8)((Device << 3) | Number);
  Function->Vendor = (UINT16)Value;
  Function->Device = (UINT16)(Value >> 16);
  Function->Kind   = PT_KIND_ENDPOINT;

  Status = ReadConfig32 (PciIo, PCI_REVISION_ID_OFFSET, &Value);
  if (!EFI_ERROR (Status) && ((Value >> 24) == PCI_CLASS_BRIDGE)) {
    Subclass = (UINT8)(Value >> 16);
    if (Subclass == PCI_CLASS_BRIDGE_HOST) {
      Function->Kind = PT_KIND_HOST_BRIDGE;
    } else if ((Subclass == PCI_CLASS_BRIDGE_P2P) || (Subclass == PCI_CLASS_BRIDGE_SEMI_TRANSPARENT_P2P)) {
      Function->Kind = PT_KIND_BRIDGE;
      Status         = ReadConfig32 (PciIo, PCI_BRIDGE_PRIMARY_BUS_REGISTER_OFFSET, &Value);
      if (!EFI_ERROR (Status)) {
        Function->SecondaryBus = (UINT8)(Value >> 8);
      }
    }
  }

  ReadLinkStatus (PciIo, Function);
  return EFI_SUCCESS;
}

/** Assign one root record per (segment, bus), in discovery order. **/
STATIC
UINTN
AssignRoots (
  IN OUT PCI_FUNCTION  *Functions,
  IN     UINTN         Count
  )
{
  UINTN  Index;
  UINTN  Previous;
  UINTN  Roots;

  Roots = 0;
  for (Index = 0; Index < Count; Index++) {
    if (Functions[Index].Kind != PT_KIND_HOST_BRIDGE) {
      continue;
    }

    for (Previous = 0; Previous < Index; Previous++) {
      if ((Functions[Previous].Kind == PT_KIND_HOST_BRIDGE) &&
          (Functions[Previous].Domain == Functions[Index].Domain) &&
          (Functions[Previous].Bus == Functions[Index].Bus))
      {
        break;
      }
    }

    Functions[Index].RootIndex = (Previous < Index) ? Functions[Previous].RootIndex : (UINT16)Roots++;
  }

  return Roots;
}

/** Prefer the direct bridge. A segment alone identifies a root only if unique. **/
STATIC
UINT16
FindParent (
  IN CONST PCI_FUNCTION  *Functions,
  IN UINTN               Count,
  IN UINTN               Index,
  IN CONST PT_RECORD     *Roots,
  IN UINTN               RootCount
  )
{
  CONST PCI_FUNCTION  *Child;
  UINTN               Candidate;
  UINT16              Parent;
  UINTN               Matches;

  Child = &Functions[Index];
  for (Candidate = 0; Candidate < Count; Candidate++) {
    if ((Candidate != Index) && (Functions[Candidate].Domain == Child->Domain) &&
        (Functions[Candidate].Kind == PT_KIND_BRIDGE) && (Child->Bus != 0) &&
        (Functions[Candidate].SecondaryBus == Child->Bus))
    {
      return (UINT16)(RootCount + Candidate);
    }
  }

  Parent  = PT_PARENT_NONE;
  Matches = 0;
  for (Candidate = 0; Candidate < RootCount; Candidate++) {
    if (Roots[Candidate].Domain == Child->Domain) {
      if (Roots[Candidate].Bus == Child->Bus) {
        return (UINT16)Candidate;
      }

      Parent = (UINT16)Candidate;
      Matches++;
    }
  }

  return (Matches == 1) ? Parent : PT_PARENT_NONE;
}

STATIC
EFI_STATUS
BuildSnapshot (
  IN  PCI_FUNCTION  *Functions,
  IN  UINTN         Count,
  OUT PT_SNAPSHOT   *Snapshot
  )
{
  UINTN         RootCount;
  UINTN         Index;
  PCI_FUNCTION  *Function;
  PT_RECORD     *Records;
  PT_RECORD     *Record;

  RootCount = AssignRoots (Functions, Count);
  Records   = AllocateZeroPool ((RootCount + Count) * sizeof (*Records));
  if (Records == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for (Index = 0; Index < Count; Index++) {
    Function = &Functions[Index];
    if (Function->Kind == PT_KIND_HOST_BRIDGE) {
      Record         = &Records[Function->RootIndex];
      Record->Type   = PT_TYPE_ROOT_BUS;
      Record->Parent = PT_PARENT_NONE;
      Record->Domain = Function->Domain;
      Record->Bus    = Function->Bus;
    }
  }

  for (Index = 0; Index < Count; Index++) {
    Function       = &Functions[Index];
    Record         = &Records[RootCount + Index];
    Record->Type   = PT_TYPE_PCI_DEV;
    Record->Domain = Function->Domain;
    Record->Bus    = Function->Bus;
    Record->DevFn  = Function->DevFn;
    Record->Kind   = Function->Kind;
    Record->Vendor = Function->Vendor;
    Record->Device = Function->Device;
    Record->LSpeed = Function->LinkSpeed;
    Record->LWidth = Function->LinkWidth;
    Record->Parent = (Function->Kind == PT_KIND_HOST_BRIDGE) ? Function->RootIndex :
                     FindParent (Functions, Count, Index, Records, RootCount);
  }

  Snapshot->Records = Records;
  Snapshot->Count   = RootCount + Count;
  return EFI_SUCCESS;
}

EFI_STATUS
PcieTopologyCollect (
  OUT PT_SNAPSHOT  *Snapshot
  )
{
  EFI_STATUS           Status;
  EFI_HANDLE           *Handles;
  UINTN                HandleCount;
  UINTN                Index;
  UINTN                Count;
  PCI_FUNCTION         *Functions;
  EFI_PCI_IO_PROTOCOL  *PciIo;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Functions = AllocateZeroPool (HandleCount * sizeof (*Functions));
  if (Functions == NULL) {
    FreePool (Handles);
    return EFI_OUT_OF_RESOURCES;
  }

  Count = 0;
  for (Index = 0; Index < HandleCount; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&PciIo);
    if (!EFI_ERROR (Status) && !EFI_ERROR (ReadFunction (PciIo, &Functions[Count]))) {
      Count++;
    }
  }

  FreePool (Handles);
  Status = (Count == 0) ? EFI_NOT_FOUND : BuildSnapshot (Functions, Count, Snapshot);
  FreePool (Functions);
  return Status;
}
