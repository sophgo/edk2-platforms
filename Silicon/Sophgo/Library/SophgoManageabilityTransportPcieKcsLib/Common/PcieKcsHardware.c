#include "ManageabilityTransportPcieKcs.h"
#include <IndustryStandard/Acpi10.h>
#include <IndustryStandard/Pci22.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define AST2600_VENDOR_ID  0x1A03
#define AST2600_DEVICE_ID  0x2402
#define AST2600_KCS_BAR    1

/** Check the BAR before enabling memory decode. KCS does not need DMA. **/
STATIC
EFI_STATUS
PrepareKcsWindow (
  IN EFI_PCI_IO_PROTOCOL  *PciIo
  )
{
  EFI_STATUS                         Status;
  EFI_ACPI_ADDRESS_SPACE_DESCRIPTOR  *Bar;
  UINT32                             Command;

  Status = PciIo->GetBarAttributes (PciIo, AST2600_KCS_BAR, NULL, (VOID **)&Bar);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Bar->Desc != ACPI_ADDRESS_SPACE_DESCRIPTOR) ||
      (Bar->ResType != ACPI_ADDRESS_SPACE_TYPE_MEM) ||
      (Bar->AddrLen < AST2600_KCS_CSR_OFFSET + sizeof (UINT32)))
  {
    FreePool (Bar);
    return EFI_UNSUPPORTED;
  }

  FreePool (Bar);
  Status = PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, PCI_COMMAND_OFFSET, 1, &Command);
  if (EFI_ERROR (Status) || ((Command & EFI_PCI_COMMAND_MEMORY_SPACE) != 0)) {
    return Status;
  }

  Status = PciIo->Attributes (
                    PciIo,
                    EfiPciIoAttributeOperationEnable,
                    EFI_PCI_IO_ATTRIBUTE_MEMORY,
                    NULL
                    );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = PciIo->Pci.Read (PciIo, EfiPciIoWidthUint32, PCI_COMMAND_OFFSET, 1, &Command);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return ((Command & EFI_PCI_COMMAND_MEMORY_SPACE) != 0) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

/** Only touch device attributes after identifying a unique function. **/
EFI_STATUS
PcieKcsBind (
  OUT EFI_PCI_IO_PROTOCOL  **PciIo
  )
{
  EFI_STATUS           Status;
  EFI_HANDLE           *Handles;
  UINTN                Count;
  UINTN                Index;
  EFI_PCI_IO_PROTOCOL  *Device;
  EFI_PCI_IO_PROTOCOL  *Match;
  UINT32               Id;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Match = NULL;
  for (Index = 0; Index < Count; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&Device);
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = Device->Pci.Read (Device, EfiPciIoWidthUint32, PCI_VENDOR_ID_OFFSET, 1, &Id);
    if (EFI_ERROR (Status) || ((UINT16)Id != AST2600_VENDOR_ID) || ((Id >> 16) != AST2600_DEVICE_ID)) {
      continue;
    }

    if (Match != NULL) {
      FreePool (Handles);
      DEBUG ((DEBUG_ERROR, "PCIe KCS: multiple AST2600 functions found\n"));
      return EFI_UNSUPPORTED;
    }

    Match = Device;
  }

  FreePool (Handles);
  if (Match == NULL) {
    return EFI_NOT_FOUND;
  }

  Status = PrepareKcsWindow (Match);
  if (!EFI_ERROR (Status)) {
    *PciIo = Match;
    DEBUG ((DEBUG_INFO, "PCIe KCS: AST2600 BAR1 ready\n"));
  }

  return Status;
}

EFI_STATUS
PcieKcsRead (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  IN  UINT64               Offset,
  OUT UINT8                *Value
  )
{
  EFI_STATUS  Status;
  UINT32      Data;

  Status = PciIo->Mem.Read (PciIo, EfiPciIoWidthUint32, AST2600_KCS_BAR, Offset, 1, &Data);
  if (!EFI_ERROR (Status)) {
    *Value = (UINT8)Data;
  }

  return Status;
}

EFI_STATUS
PcieKcsWrite (
  IN EFI_PCI_IO_PROTOCOL  *PciIo,
  IN UINT64               Offset,
  IN UINT8                Value
  )
{
  UINT32  Data;

  Data = Value;
  return PciIo->Mem.Write (PciIo, EfiPciIoWidthUint32, AST2600_KCS_BAR, Offset, 1, &Data);
}
