## @file
#  RISC-V EFI on Sophgo SG2042 SRA1-20 RISC-V platform
#
#  Copyright (c) 2025, SOPHGO Inc. All rights reserved.
#  Copyright (c) 2023, Academy of Intelligent Innovation, Shandong Universiy, China.P.R. All rights reserved.<BR>
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = SRA1-20
  PLATFORM_GUID                  = 8014637B-6999-4110-9762-464BE11E935F
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x0001001c
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = RISCV64
  BUILD_TARGETS                  = DEBUG|RELEASE|NOOPT
  DEFINE RTC_VIRTUAL             = TRUE
  DEFINE FIRMWARE_MANAGER_ENABLE = FALSE
  DEFINE ACPI_ENABLE             = TRUE
  DEFINE BMC_ENABLE              = TRUE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Platform/Sophgo/SG2042Pkg/SRA1-20/SRA1-20.fdf


!include Platform/Sophgo/SG2042Pkg/SG2042Common.dsc.inc

[LibraryClasses]
!if $(BMC_ENABLE) == TRUE
  ManageabilityTransportHelperLib|ManageabilityPkg/Library/BaseManageabilityTransportHelperLib/BaseManageabilityTransportHelper.inf
  ManageabilityTransportLib|Silicon/Sophgo/Library/SophgoManageabilityTransportPcieKcsLib/Dxe/DxeManageabilityTransportPcieKcs.inf
  IpmiLib|MdeModulePkg/Library/DxeIpmiLibIpmiProtocol/DxeIpmiLibIpmiProtocol.inf
!endif

################################################################################
#
# PCDs that differ per board.
#
################################################################################
[PcdsFixedAtBuild]
  gSophgoTokenSpaceGuid.PcdSmbiosBoardType|2
  gSophgoTokenSpaceGuid.PcdSmbiosSocketCount|2
  gSophgoTokenSpaceGuid.PcdSmbiosHartCount|128

  # Socket1 (SRA1-20 is a dual-socket board)
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0CfgBase|0xF060000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1CfgBase|0xF060800000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0CfgBase|0xF062000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1CfgBase|0xF062800000

  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Slv0CfgBase|0xC000000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Slv1CfgBase|0xC400000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Slv0CfgBase|0xC800000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Slv1CfgBase|0xCc00000000

  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0Region1BaseAddress|0x0
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0Region1Size|0x100
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0Region2BaseAddress|0xC0000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0Region2Size|0x400000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0Region3BaseAddress|0xE0000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0Region3Size|0x20000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0Region4BaseAddress|0xC200000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link0Region4Size|0x200000000

  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1Region1BaseAddress|0x0
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1Region1Size|0x100
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1Region2BaseAddress|0xC0000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1Region2Size|0x400000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1Region3BaseAddress|0xE0000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1Region3Size|0x20000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1Region4BaseAddress|0xC600000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci0Link1Region4Size|0x200000000

  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0Region1BaseAddress|0x0
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0Region1Size|0x100
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0Region2BaseAddress|0xC0000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0Region2Size|0x400000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0Region3BaseAddress|0xE0000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0Region3Size|0x20000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0Region4BaseAddress|0xCA00000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link0Region4Size|0x200000000

  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1Region1BaseAddress|0x0
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1Region1Size|0x100
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1Region2BaseAddress|0xC0000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1Region2Size|0x400000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1Region3BaseAddress|0xE0000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1Region3Size|0x20000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1Region4BaseAddress|0xCE00000000
  gSophgoSG2042PlatformPkgTokenSpaceGuid.PcdMangoSocket1Pci1Link1Region4Size|0x200000000

################################################################################
#
# Components Section - list of all EDK II Modules needed by this Platform.
#
################################################################################
[Components]

  #
  # ACPI Support
  #
!if $(ACPI_ENABLE) == TRUE
  MdeModulePkg/Universal/Acpi/AcpiTableDxe/AcpiTableDxe.inf
  Silicon/Sophgo/SG2042Pkg/Drivers/AcpiPlatformServerDxe/AcpiPlatformServerDxe.inf
  MdeModulePkg/Universal/Acpi/BootGraphicsResourceTableDxe/BootGraphicsResourceTableDxe.inf
  Silicon/Sophgo/SG2042Pkg/AcpiTables/SRA1-20/SRA1-20-AcpiTables.inf
!endif

!if $(BMC_ENABLE) == TRUE
  ManageabilityPkg/Universal/IpmiProtocol/Dxe/IpmiProtocolDxe.inf
  Silicon/Sophgo/Drivers/PcieTopologyDxe/PcieTopologyDxe.inf
!endif

