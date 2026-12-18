#pragma once

#include <Uefi.h>

#define PT_TYPE_ROOT_BUS  0x01
#define PT_TYPE_PCI_DEV   0x02

#define PT_KIND_HOST_BRIDGE  0x01
#define PT_KIND_BRIDGE       0x02
#define PT_KIND_ENDPOINT     0x03

#define PT_PARENT_NONE  MAX_UINT16
#define PT_SLOT_LEN     64
#define PT_MAX_TOTAL    MAX_UINT16

#pragma pack(1)
typedef struct {
  UINT8     Type;
  UINT16    Parent;  // Zero-based record index, or PT_PARENT_NONE.
  UINT16    Domain;
  UINT8     Bus;
  UINT8     DevFn;
  UINT8     Kind;
  UINT16    Vendor;
  UINT16    Device;
  UINT8     LSpeed;
  UINT8     LWidth;
  CHAR8     Slot[PT_SLOT_LEN];
  UINT8     NSlot;   // Zero if no slot label is available.
} PT_RECORD;
#pragma pack()

typedef struct {
  PT_RECORD    *Records;
  UINTN        Count;
} PT_SNAPSHOT;

/** The caller owns Snapshot->Records on success. **/
EFI_STATUS
PcieTopologyCollect (
  OUT PT_SNAPSHOT  *Snapshot
  );

EFI_STATUS
PcieTopologySerialize (
  IN  CONST PT_SNAPSHOT  *Snapshot,
  OUT UINT8              *Buffer,
  IN  UINTN              Capacity,
  OUT UINTN              *Length
  );

EFI_STATUS
PcieTopologySend (
  IN CONST UINT8  *Data,
  IN UINTN        DataSize
  );
