/** @file
*
*  KCS-over-PCIe transport library for the AST2600 BMC on Sophgo SG2042.
*
*  Copyright (c) 2026, SOPHGO Technologies Inc. All rights reserved.
*  SPDX-License-Identifier: BSD-2-Clause-Patent
*
**/

#ifndef PCIE_KCS_LIB_H_
#define PCIE_KCS_LIB_H_

#include <Uefi.h>
#include <Protocol/PciIo.h>

//
// AST2600 BMC PCIe function (ASPEED vendor, AST2600 SoC device).
//
#define AST2600_PCI_VENDOR_ID  0x1A03
#define AST2600_PCI_DEVICE_ID  0x2402

//
// KCS register window inside AST2600 BAR1. Registers are spaced four bytes
// apart and accessed as 32-bit values; only the low 8 bits carry KCS data,
// and no bit shifting is applied.
//
#define AST2600_KCS_BAR_INDEX   1
#define AST2600_KCS_DATA_OFFSET  0xE80  // Data in / Data out (logical reg 0)
#define AST2600_KCS_CSR_OFFSET   0xE84  // Command / Status   (logical reg 1)

//
// IPMI KCS control codes (IPMI Spec 2.0, Table 12).
//
#define KCS_CMD_GET_STATUS_ABORT  0x60
#define KCS_CMD_WRITE_START       0x61
#define KCS_CMD_WRITE_END         0x62
#define KCS_CMD_READ_BYTE         0x68

//
// IPMI KCS status register bits (IPMI Spec 2.0, Table 11).
//
#define KCS_STATUS_OBF       BIT0
#define KCS_STATUS_IBF       BIT1
#define KCS_STATUS_SMS_ATN   BIT2
#define KCS_STATUS_CMD_DATA  BIT3
#define KCS_STATUS_STATE_MASK    (BIT6 | BIT7)
#define KCS_STATUS_STATE_SHIFT  6

//
// KCS state machine states (bits[7:6] of the status register).
//
#define KCS_STATE_IDLE   0
#define KCS_STATE_READ   1
#define KCS_STATE_WRITE  2
#define KCS_STATE_ERROR  3

typedef struct {
  EFI_PCI_IO_PROTOCOL    *PciIo;
  UINTN                  BarIndex;
  UINT64                 DataOffset;   // BAR-relative offset of Data register
  UINT64                 CsrOffset;    // BAR-relative offset of Command/Status
  UINTN                  BusNumber;    // GetLocation values at discovery
  UINTN                  DeviceNumber;
  UINTN                  FunctionNumber;
  UINTN                  SegmentNumber;
  UINT32                 BarLength;    // Resource length covering the KCS window
} PCIE_KCS_CONTEXT;

/**
  Locate the AST2600 BMC PCIe function and prepare the KCS register window.

  @param[out] Context  Newly allocated context on success. Free with
                       PcieKcsDestroy().

  @retval EFI_SUCCESS            AST2600 found exactly once with a valid BAR.
  @retval EFI_INVALID_PARAMETER  Context is NULL.
  @retval EFI_NOT_FOUND          No matching PCIe device.
  @retval EFI_UNSUPPORTED        More than one matching device, or BAR invalid.
  @retval EFI_OUT_OF_RESOURCES   Allocation failed.
**/
EFI_STATUS
EFIAPI
PcieKcsInitialize (
  OUT PCIE_KCS_CONTEXT  **Context
  );

/**
  Send one IPMI KCS write phase (control code WRITE_START ... WRITE_END plus
  request bytes), then read the full response.

  The response buffer contains the complete IPMI KCS response packet:
  NetFn/LUN byte, Command byte, Completion Code byte, then data bytes.
  The caller checks the Completion Code.

  @param[in]      Context      Initialized context.
  @param[in]      NetFn        Request NetFn (6-bit value, not shifted).
  @param[in]      Command      IPMI command byte.
  @param[in]      RequestData  Optional command data bytes.
  @param[in]      RequestSize  Number of RequestData bytes.
  @param[out]     ResponseData Buffer for NetFn, Cmd, CC and data.
  @param[in,out]  ResponseSize On entry, capacity; on exit, bytes returned.

  @retval EFI_SUCCESS            Response received.
  @retval others                 KCS transport error; channel state unknown.
**/
EFI_STATUS
EFIAPI
PcieKcsSendIpmi (
  IN     PCIE_KCS_CONTEXT  *Context,
  IN     UINT8             NetFn,
  IN     UINT8             Command,
  IN     CONST UINT8       *RequestData  OPTIONAL,
  IN     UINTN             RequestSize,
  OUT    UINT8             *ResponseData,
  IN OUT UINTN             *ResponseSize
  );

/**
  Release resources allocated by PcieKcsInitialize().

  @param[in]  Context  Context to free. Safe to call with NULL.
**/
VOID
EFIAPI
PcieKcsDestroy (
  IN PCIE_KCS_CONTEXT  *Context  OPTIONAL
  );

//
// KCS init failure sub-steps reported via PcieKcsGetLastDiag().
//
#define KCS_INIT_STEP_NONE       0
#define KCS_INIT_STEP_NOT_FOUND  1
#define KCS_INIT_STEP_NO_MSE     2  // Command register lacks Memory Space Enable
#define KCS_INIT_STEP_BAR        3  // BAR descriptor does not cover KCS window
#define KCS_INIT_STEP_MULTI      4  // more than one AST2600 match

/**
  Return diagnostic details from the last PcieKcsInitialize() failure.

  @param[out] FailStep   KCS_INIT_STEP_* sub-step, or NONE.
  @param[out] BarLenKb   KCS BAR length in KB, 0 when not reached.
  @param[out] MatchCount Number of AST2600 functions matched.
**/
VOID
EFIAPI
PcieKcsGetLastDiag (
  OUT UINT32  *FailStep,
  OUT UINT32  *BarLenKb,
  OUT UINT32  *MatchCount
  );

#endif // PCIE_KCS_LIB_H_
