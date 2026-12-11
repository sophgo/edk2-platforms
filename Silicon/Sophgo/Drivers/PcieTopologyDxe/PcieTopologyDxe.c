#include "PcieTopology.h"
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

STATIC
EFI_STATUS
ReportPcieTopology (
  VOID
  )
{
  EFI_STATUS   Status;
  PT_SNAPSHOT  Snapshot;
  UINT8        *Buffer;
  UINTN        Length;

  Status = PcieTopologyCollect (&Snapshot);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Buffer = AllocateZeroPool (PT_MAX_TOTAL);
  if (Buffer == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Exit;
  }

  Status = PcieTopologySerialize (&Snapshot, Buffer, PT_MAX_TOTAL, &Length);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = PcieTopologySend (Buffer, Length);
  if (!EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "PCIe topology: reported %u records (%u bytes)\n", (UINT32)Snapshot.Count, (UINT32)Length));
  }

Exit:
  FreePool (Snapshot.Records);
  if (Buffer != NULL) {
    FreePool (Buffer);
  }

  return Status;
}

STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS  Status;

  // Multiple boot attempts can signal ReadyToBoot more than once.
  gBS->CloseEvent (Event);
  Status = ReportPcieTopology ();
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "PCIe topology: report failed: %r\n", Status));
  }
}

EFI_STATUS
EFIAPI
PcieTopologyDxeDriverEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_EVENT  Event;

  return EfiCreateEventReadyToBootEx (TPL_CALLBACK, OnReadyToBoot, NULL, &Event);
}
