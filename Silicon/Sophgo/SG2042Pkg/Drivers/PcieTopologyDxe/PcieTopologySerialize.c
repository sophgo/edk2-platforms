/** @file
*
*  Serialize the PCIe topology snapshot into the binary format expected by
*  the BMC: header "PT\x01", 7B root_bus / 16B pci_device formatted areas,
*  then the per-record string set. Each string and the string set itself are
*  NUL-terminated, so an empty set contains exactly two zero bytes. All
*  multi-byte fields are little-endian.
*
*  Copyright (c) 2026, SOPHGO Technologies Inc. All rights reserved.
*  SPDX-License-Identifier: BSD-2-Clause-Patent
*
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include "PcieTopology.h"

STATIC
UINTN
PtSlotLen (
  IN CONST PT_RECORD  *Rec
  )
{
  UINTN  Len = 0;
  while (Len < sizeof (Rec->Slot) && Rec->Slot[Len] != '\0') {
    Len++;
  }
  return Len;
}

STATIC
UINTN
PtStrSetLen (
  IN CONST PT_RECORD  *Rec
  )
{
  // string + its NUL + set-terminating NUL; empty set = double 00
  if (Rec->NSlot != 0) {
    return PtSlotLen (Rec) + 2;
  }
  return 2;
}

/**
  Serialize Snapshot into Buffer in the binary format expected by the BMC.

  @param[in]  Snapshot   Records to serialize (Count may be 0 -> header only).
  @param[out] Buffer     Destination buffer.
  @param[in]  Capacity   Bytes available in Buffer.
  @param[out] Length     Bytes written on success.

  @retval EFI_SUCCESS            Serialized; *Length holds the total size.
  @retval EFI_INVALID_PARAMETER  NULL argument or unknown record Type.
  @retval EFI_BUFFER_TOO_SMALL   Total exceeds Capacity or PT_MAX_TOTAL.
**/
EFI_STATUS
EFIAPI
PcieTopologySerialize (
  IN  CONST PT_SNAPSHOT  *Snapshot,
  OUT UINT8              *Buffer,
  IN  UINTN              Capacity,
  OUT UINTN              *Length
  )
{
  UINT8   *P;
  UINTN   Total;
  UINTN   I;

  if (Snapshot == NULL || Buffer == NULL || Length == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Total = 3; // table header
  for (I = 0; I < Snapshot->Count; I++) {
    CONST PT_RECORD  *R = &Snapshot->Records[I];

    if (R->Type == PT_TYPE_ROOT_BUS) {
      Total += PT_ROOT_BUS_LEN;
    } else if (R->Type == PT_TYPE_PCI_DEV) {
      Total += PT_PCI_DEV_LEN;
    } else {
      return EFI_INVALID_PARAMETER;
    }
    Total += PtStrSetLen (R);
  }

  if (Total > PT_MAX_TOTAL || Total > Capacity) {
    return EFI_BUFFER_TOO_SMALL;
  }

  P = Buffer;
  *P++ = PT_MAGIC_0;
  *P++ = PT_MAGIC_1;
  *P++ = PT_VERSION;

  for (I = 0; I < Snapshot->Count; I++) {
    CONST PT_RECORD  *R = &Snapshot->Records[I];

    *P++ = R->Type;
    *P++ = (R->Type == PT_TYPE_ROOT_BUS) ? PT_ROOT_BUS_LEN : PT_PCI_DEV_LEN;
    *P++ = (UINT8)(R->Parent & 0xFF);
    *P++ = (UINT8)(R->Parent >> 8);
    *P++ = (UINT8)(R->Domain & 0xFF);
    *P++ = (UINT8)(R->Domain >> 8);
    *P++ = R->Bus;

    if (R->Type == PT_TYPE_PCI_DEV) {
      *P++ = R->DevFn;
      *P++ = R->Kind;
      *P++ = (UINT8)(R->Vendor & 0xFF);
      *P++ = (UINT8)(R->Vendor >> 8);
      *P++ = (UINT8)(R->Device & 0xFF);
      *P++ = (UINT8)(R->Device >> 8);
      *P++ = R->LSpeed;
      *P++ = R->LWidth;
      *P++ = (R->NSlot != 0) ? 1 : 0;
    }

    if (R->NSlot != 0) {
      UINTN  Len = PtSlotLen (R);
      CopyMem (P, R->Slot, Len);
      P += Len;
      *P++ = 0x00; // string NUL
      *P++ = 0x00; // set terminator
    } else {
      *P++ = 0x00; // empty string set = double 00
      *P++ = 0x00;
    }
  }

  *Length = Total;
  return EFI_SUCCESS;
}
