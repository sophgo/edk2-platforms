/** @file
*
*  Send the serialized topology table in OEM 0x30/0x54 requests. Each request
*  carries the total length, payload offset, payload length and at most 200
*  bytes of payload:
*    [total_len u16 LE][offset u16 LE][len u8][payload]
*
*  Chunking and response validation are independent of UEFI event handling.
*
*  Copyright (c) 2026, SOPHGO Technologies Inc. All rights reserved.
*  SPDX-License-Identifier: BSD-2-Clause-Patent
*
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include "PcieTopology.h"

EFI_STATUS
EFIAPI
PcieTopologySendChunks (
  IN  PCIE_KCS_CONTEXT  *Context,
  IN  CONST UINT8       *Data,
  IN  UINTN             DataLen,
  OUT PT_SEND_REPORT    *Report  OPTIONAL
  )
{
  PT_SEND_REPORT  Local;
  UINT8           Request[5 + PT_MAX_CHUNK];
  UINT8           Response[8];
  UINTN           ResponseSize;
  UINTN           Offset;
  UINTN           Chunk;
  EFI_STATUS      Status;

  if (Context == NULL || Data == NULL || DataLen == 0 ||
      DataLen > PT_MAX_TOTAL)
  {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (&Local, sizeof (Local));
  Local.TotalLen       = DataLen;
  Local.LastGoodOffset = (UINTN)-1;

  Offset = 0;
  while (Offset < DataLen) {
    Chunk = DataLen - Offset;
    if (Chunk > PT_MAX_CHUNK) {
      Chunk = PT_MAX_CHUNK;
    }

    Request[0] = (UINT8)(DataLen & 0xFF);
    Request[1] = (UINT8)((DataLen >> 8) & 0xFF);
    Request[2] = (UINT8)(Offset & 0xFF);
    Request[3] = (UINT8)((Offset >> 8) & 0xFF);
    Request[4] = (UINT8)Chunk;
    CopyMem (&Request[5], Data + Offset, Chunk);

    ResponseSize = sizeof (Response);
    ZeroMem (Response, sizeof (Response));
    Status = PcieKcsSendIpmi (Context, PT_IPMI_NETFN, PT_IPMI_CMD,
                              Request, 5 + Chunk,
                              Response, &ResponseSize);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR,
              "PcieTopo: OEM chunk offset=%u transport failed (%r); stop\n",
              Offset, Status));
      Local.Status  = EFI_DEVICE_ERROR;
      Local.LastCc  = 0xFF;
      goto Done;
    }

    if (ResponseSize < 3 || Response[0] != ((PT_IPMI_NETFN | 1) << 2) ||
        Response[1] != PT_IPMI_CMD) {
      DEBUG ((DEBUG_ERROR,
              "PcieTopo: OEM chunk offset=%u bad response (%d: %02x %02x); stop\n",
              Offset, ResponseSize, Response[0], Response[1]));
      Local.Status = EFI_DEVICE_ERROR;
      Local.LastCc = 0xFF;
      goto Done;
    }

    Local.LastCc = Response[2];
    if (Response[2] != 0x00) {
      // Includes 0xC7 (request data length invalid) and 0xCC (invalid
      // data field): log offset and stop, do not retry this chunk.
      DEBUG ((DEBUG_ERROR,
              "PcieTopo: OEM chunk offset=%u rejected CC=0x%02x; stop\n",
              Offset, Response[2]));
      Local.Status = EFI_DEVICE_ERROR;
      goto Done;
    }

    Local.ChunksSent++;
    Local.LastGoodOffset = Offset;
    Offset += Chunk;
  }

  Local.Status = EFI_SUCCESS;

Done:
  DEBUG ((DEBUG_INFO,
          "PcieTopo: OEM push total=%u chunks_ok=%u last_good_offset=%d "
          "last_cc=0x%02x status=%r\n",
          Local.TotalLen, Local.ChunksSent, (INT64)Local.LastGoodOffset,
          Local.LastCc, Local.Status));
  if (Report != NULL) {
    *Report = Local;
  }
  return Local.Status;
}
