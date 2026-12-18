#include "PcieTopology.h"
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>

#define PT_ROOT_BUS_LEN  7
#define PT_PCI_DEV_LEN   16

STATIC CONST UINT8  mTableHeader[] = { 'P', 'T', 1 };

/** Multi-byte fields in PT/v1 are little endian, regardless of alignment. **/
STATIC
UINT8 *
WriteUint16Le (
  OUT UINT8   *Cursor,
  IN  UINT16  Value
  )
{
  *Cursor++ = (UINT8)Value;
  *Cursor++ = (UINT8)(Value >> 8);
  return Cursor;
}

EFI_STATUS
PcieTopologySerialize (
  IN  CONST PT_SNAPSHOT  *Snapshot,
  OUT UINT8              *Buffer,
  IN  UINTN              Capacity,
  OUT UINTN              *Length
  )
{
  CONST PT_RECORD  *Record;
  UINTN            Index;
  UINTN            SlotLength;
  UINT8            FormattedLength;
  UINT8            *Cursor;

  if (Capacity < sizeof (mTableHeader)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  CopyMem (Buffer, mTableHeader, sizeof (mTableHeader));
  Cursor = Buffer + sizeof (mTableHeader);
  for (Index = 0; Index < Snapshot->Count; Index++) {
    Record = &Snapshot->Records[Index];
    if (Record->Type == PT_TYPE_ROOT_BUS) {
      FormattedLength = PT_ROOT_BUS_LEN;
    } else if (Record->Type == PT_TYPE_PCI_DEV) {
      FormattedLength = PT_PCI_DEV_LEN;
    } else {
      return EFI_INVALID_PARAMETER;
    }

    SlotLength = (Record->NSlot == 0) ? 0 : AsciiStrnLenS (Record->Slot, sizeof (Record->Slot));
    if ((UINTN)(Cursor - Buffer) + FormattedLength + SlotLength + 2 > Capacity) {
      return EFI_BUFFER_TOO_SMALL;
    }

    *Cursor++ = Record->Type;
    *Cursor++ = FormattedLength;
    Cursor    = WriteUint16Le (Cursor, Record->Parent);
    Cursor    = WriteUint16Le (Cursor, Record->Domain);
    *Cursor++ = Record->Bus;
    if (Record->Type == PT_TYPE_PCI_DEV) {
      *Cursor++ = Record->DevFn;
      *Cursor++ = Record->Kind;
      Cursor    = WriteUint16Le (Cursor, Record->Vendor);
      Cursor    = WriteUint16Le (Cursor, Record->Device);
      *Cursor++ = Record->LSpeed;
      *Cursor++ = Record->LWidth;
      *Cursor++ = (Record->NSlot != 0) ? 1 : 0;
    }

    if (SlotLength != 0) {
      CopyMem (Cursor, Record->Slot, SlotLength);
      Cursor += SlotLength;
    }

    // An empty string set also requires both terminators.
    *Cursor++ = 0;
    *Cursor++ = 0;
  }

  *Length = (UINTN)(Cursor - Buffer);
  return EFI_SUCCESS;
}
