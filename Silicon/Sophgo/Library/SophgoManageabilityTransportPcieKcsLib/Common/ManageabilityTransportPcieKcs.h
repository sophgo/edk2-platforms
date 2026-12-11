#pragma once

#include <Uefi.h>
#include <Protocol/PciIo.h>
#include <Library/ManageabilityTransportIpmiLib.h>

// BAR-relative offsets. Each register occupies a DWORD, with bits 7:0 valid.
#define AST2600_KCS_DATA_OFFSET  0xE80
#define AST2600_KCS_CSR_OFFSET   0xE84

EFI_STATUS
PcieKcsBind (
  OUT EFI_PCI_IO_PROTOCOL  **PciIo
  );

EFI_STATUS
PcieKcsRead (
  IN  EFI_PCI_IO_PROTOCOL  *PciIo,
  IN  UINT64               Offset,
  OUT UINT8                *Value
  );

EFI_STATUS
PcieKcsWrite (
  IN EFI_PCI_IO_PROTOCOL  *PciIo,
  IN UINT64               Offset,
  IN UINT8                Value
  );

EFI_STATUS
PcieKcsTransfer (
  IN     EFI_PCI_IO_PROTOCOL           *PciIo,
  IN OUT MANAGEABILITY_TRANSFER_TOKEN  *Transfer
  );
