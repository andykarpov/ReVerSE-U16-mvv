# ftd2xx.dll stand-in for VinPrg.exe/VinDbg.dll (32-bit Windows DLL)
CC := i686-w64-mingw32-gcc

ftd2xx.dll: ftd2xx_shim.c ftd2xx.def
	$(CC) -O2 -Wall -shared -o $@ ftd2xx_shim.c ftd2xx.def -Wl,--kill-at,--enable-stdcall-fixup -static-libgcc

clean:
	rm -f ftd2xx.dll
