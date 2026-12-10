:: Allow DFU, this should be removed
VendorReq.exe 0x00 0x1B 0x01 0x00 0x00

logicfu.exe -c logicfu_RTS5863S.ini v0003.bin

:: becuase CFU doesn't support forceReset, yet. RTK uses following steps to reboot the system
:: Following should be removed
:: go DFU mode, take effect only in DFU-allowed state
dfu-util.exe -e
:: go back to normal mode
dfu-util.exe -e
