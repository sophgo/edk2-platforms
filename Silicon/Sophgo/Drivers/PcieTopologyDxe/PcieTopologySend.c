#include "PcieTopology.h"
#include <IndustryStandard/Ipmi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IpmiLib.h>

#define PT_IPMI_NETFN    0x30
#define PT_IPMI_CMD      0x54
#define PT_CHUNK_MAX     200
#define PT_CHUNK_HEADER  5

EFI_STATUS
PcieTopologySend (
  IN CONST UINT8  *Data,
  IN UINTN        DataSize
  )
{
  EFI_STATUS  Status;
  UINT8       Request[PT_CHUNK_HEADER + PT_CHUNK_MAX];
  UINT8       Response[8];
  UINT32      ResponseSize;
  UINTN       Offset;
  UINT8       Chunk;

  // The BMC reassembles by total length and offset, both little endian.
  Request[0] = (UINT8)DataSize;
  Request[1] = (UINT8)(DataSize >> 8);
  for (Offset = 0; Offset < DataSize; Offset += Chunk) {
    Chunk      = (UINT8)MIN (DataSize - Offset, PT_CHUNK_MAX);
    Request[2] = (UINT8)Offset;
    Request[3] = (UINT8)(Offset >> 8);
    Request[4] = Chunk;
    CopyMem (&Request[PT_CHUNK_HEADER], Data + Offset, Chunk);

    ResponseSize = sizeof (Response);
    Status       = IpmiSubmitCommand (
                     PT_IPMI_NETFN,
                     PT_IPMI_CMD,
                     Request,
                     PT_CHUNK_HEADER + Chunk,
                     Response,
                     &ResponseSize
                     );
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "PCIe topology: offset %u: %r\n", (UINT32)Offset, Status));
      return Status;
    }

    if (ResponseSize == 0) {
      return EFI_PROTOCOL_ERROR;
    }

    if (Response[0] != IPMI_COMP_CODE_NORMAL) {
      DEBUG ((DEBUG_WARN, "PCIe topology: offset %u rejected, CC=0x%02x\n", (UINT32)Offset, Response[0]));
      return EFI_DEVICE_ERROR;
    }
  }

  return EFI_SUCCESS;
}
