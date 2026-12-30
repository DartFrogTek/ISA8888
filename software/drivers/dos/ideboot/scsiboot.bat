@echo off
rem Starts the PC from the disk on a SCSI card on the ISA8888: ideboot.bat with that disk.
rem   scsiboot         if the disk has no DOS yet, DOS and the drivers are copied to it first
rem   scsiboot new     copies them again, for newer versions
rem First of all after the power was off for 30 seconds.
ideboot scsi %1
