/** @file
*
*  PCIe topology snapshot records shared by the collector and serializer.
*
*  The serializer produces the binary format expected by the BMC. All
*  multi-byte fields are little-endian on the wire.
*
*  Copyright (c) 2026, SOPHGO Technologies Inc. All rights reserved.
*  SPDX-License-Identifier: BSD-2-Clause-Patent
*
**/

#ifndef PCIE_TOPOLOGY_H_
#define PCIE_TOPOLOGY_H_

#include <Uefi.h>

#define PT_MAGIC_0      0x50  // 'P'
#define PT_MAGIC_1      0x54  // 'T'
#define PT_VERSION      0x01

#define PT_TYPE_ROOT_BUS  0x01
#define PT_TYPE_PCI_DEV   0x02
#define PT_ROOT_BUS_LEN   7    // formatted area, Type through Bus
#define PT_PCI_DEV_LEN    16   // formatted area, Type through SlotString#

#define PT_PARENT_NONE  0xFFFF

#define PT_KIND_HOST_BRIDGE  0x01
#define PT_KIND_BRIDGE       0x02
#define PT_KIND_ENDPOINT     0x03

// Max devices per snapshot; bounded so the static record pool stays small.
#define PT_MAX_RECORDS   384
#define PT_SLOT_LEN      64
#define PT_MAX_TOTAL     65535

#pragma pack(1)
typedef struct {
  UINT8   Type;    // PT_TYPE_ROOT_BUS / PT_TYPE_PCI_DEV
  UINT16  Parent;  // 0-based parent record index; PT_PARENT_NONE = none
  UINT16  Domain;  // PCI segment
  UINT8   Bus;
  UINT8   DevFn;   // (Device << 3) | Function
  UINT8   Kind;    // PT_KIND_*
  UINT16  Vendor;
  UINT16  Device;
  UINT8   LSpeed;  // 0 unknown, else 1..6 (Gen1..Gen6)
  UINT8   LWidth;  // 0 unknown, else 1/2/4/8/16/32
  CHAR8   Slot[PT_SLOT_LEN];
  UINT8   NSlot;   // 0 = empty string set
} PT_RECORD;
#pragma pack()

typedef struct {
  PT_RECORD  Records[PT_MAX_RECORDS];
  UINTN      Count;
} PT_SNAPSHOT;

/**
  Enumerate every EFI_PCI_IO_PROTOCOL handle and fill Snapshot with root-bus
  records followed by PCI device records.

  Read-only on config space: no command-register or bridge window writes,
  so KCS access to the AST2600 cannot be disturbed. Slot strings are left
  empty (BIOS has no sysfs label equivalent); unknown fields degrade to 0.

  @param[out] Snapshot  Snapshot to fill. Zeroed on entry.

  @retval EFI_SUCCESS           At least one record collected.
  @retval EFI_INVALID_PARAMETER Snapshot is NULL.
  @retval EFI_NOT_FOUND         No PCI handles at all.
**/
EFI_STATUS
EFIAPI
PcieTopologyCollect (
  OUT PT_SNAPSHOT  *Snapshot
  );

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
  );

#include <Library/PcieKcsLib.h>

#define PT_IPMI_NETFN     0x30
#define PT_IPMI_CMD       0x54
#define PT_MAX_CHUNK      200   // payload bytes per request (5B header + 200)

//
// Record driver progress in a volatile UEFI runtime variable ("PcieTopoDbg")
// that Linux can read through efivarfs after boot. This remains available
// when DEBUG output is compiled out or no serial console is usable. The
// variable is not non-volatile, so repeated boots do not wear variable flash.
//
#define PT_DBG_SIGNATURE  0x50445442  // 'PTDB'

#define PT_DBG_ENTRY      1   // ReadyToBoot event armed (or fallback taken)
#define PT_DBG_READY      2   // ReadyToBoot callback entered
#define PT_DBG_KCS_INIT   3   // PcieKcsInitialize returned
#define PT_DBG_DEVICE_ID  4   // Get Device ID transaction finished
#define PT_DBG_COLLECT    5   // topology collection finished
#define PT_DBG_SERIALIZE  6   // topology serialization finished
#define PT_DBG_SEND       7   // OEM chunk push finished (success or failure)
#define PT_DBG_DONE       8   // whole report flow completed successfully

#pragma pack(1)
typedef struct {
  UINT32  Signature;  // PT_DBG_SIGNATURE
  UINT32  Stage;      // last PT_DBG_* stage reached
  UINT32  Status;     // low 32 bits of the EFI_STATUS at that stage
  UINT32  Aux0;       // stage-specific detail (BAR len / count / length / chunks)
  UINT32  Aux1;       // stage-specific detail (BDF / response size / last CC)
  // PT_DBG_KCS_INIT failure details (see PcieKcsGetLastDiag):
  UINT32  Aux2;       // number of AST2600 1a03:2402 matches found
  UINT32  Aux3;       // KCS init fail step (see PcieKcsLib.h) and BAR size KB
} PT_DEBUG_STATUS;
#pragma pack()

typedef struct {
  UINTN      TotalLen;      // serialized bytes
  UINTN      ChunksSent;    // requests accepted with CC=0
  UINTN      LastGoodOffset;// offset of last CC=0 chunk (PT_PARENT_NONE if none)
  UINT8      LastCc;        // last completion code seen
  EFI_STATUS Status;        // overall result
} PT_SEND_REPORT;

/**
  Send the serialized topology table as OEM 0x30/0x54 chunked requests.

  Request data: [total_len u16 LE][offset u16 LE][len u8][payload].
  Stops on the first non-zero completion code (incl. 0xC7/0xCC) or
  transport error; never retries the chunk itself beyond the KCS
  transport's own bounded recovery.

  @param[in]  Context  Initialized KCS context.
  @param[in]  Data     Serialized topology table.
  @param[in]  DataLen  Table length in bytes (3..65535).
  @param[out] Report   Optional counters; may be NULL.

  @retval EFI_SUCCESS            All chunks accepted.
  @retval EFI_INVALID_PARAMETER  Bad arguments.
  @retval EFI_DEVICE_ERROR       Non-zero CC or transport failure; see Report.
**/
EFI_STATUS
EFIAPI
PcieTopologySendChunks (
  IN  PCIE_KCS_CONTEXT  *Context,
  IN  CONST UINT8       *Data,
  IN  UINTN             DataLen,
  OUT PT_SEND_REPORT    *Report  OPTIONAL
  );

#endif // PCIE_TOPOLOGY_H_
