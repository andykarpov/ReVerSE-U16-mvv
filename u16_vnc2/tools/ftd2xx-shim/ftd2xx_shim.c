// ftd2xx.dll stand-in for the FTDI VNC2 debugger tools (VinPrg.exe,
// VinDbg.dll) running under Wine: the "debugger interface" becomes a plain
// COM port (Wine maps COMn to a Linux tty), e.g. any USB-UART wired to the
// VNC2 one-wire debug pin.
//
// VinDbg.dll only uses plain UART calls (1 Mbaud 8N1, no flow control),
// imported by ordinal; ftd2xx.def gives the same ordinals.
//
// Environment:
//   VNC2_DBG_COM   COM port to open (required; vnc2-dbgprog.sh maps COM99
//                  to the tty it is given). Nothing is opened without it:
//                  Wine maps COM33+ to every /dev/ttyACM* on its own.
//   VNC2_DBG_DESC  device description shown to the tools (default "VNC2 Debug")
//   VNC2_DBG_LOG   file to append a hex log of all traffic to
//   VNC2_DBG_ECHO  "strip": read back and drop the echo of every write
//                  (if TX and RX share the wire and the tools do not expect it)
//   VNC2_DBG_TIMEOUT  read timeout in ms (default 1000)

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef ULONG FT_STATUS;
typedef PVOID FT_HANDLE;

#define FT_OK 0
#define FT_INVALID_HANDLE 1
#define FT_DEVICE_NOT_FOUND 2
#define FT_DEVICE_NOT_OPENED 3
#define FT_IO_ERROR 4

typedef struct
{
	ULONG Flags;
	ULONG Type;
	ULONG ID;
	DWORD LocId;
	char SerialNumber[16];
	char Description[64];
	FT_HANDLE ftHandle;
} FT_DEVICE_LIST_INFO_NODE;

#define SHIM_SERIAL "VNC2DBG0"
#define SHIM_LOCID 0x2101

static HANDLE port = INVALID_HANDLE_VALUE;
static FILE *logf;
static int stripEcho;
static DWORD rdTimeout = 1000;
static DCB dcb;

static const char *env(const char *name, const char *def)
{
	const char *v = getenv(name);
	return (v && *v) ? v : def;
}

static void logbytes(const char *dir, const unsigned char *b, DWORD n)
{
	DWORD i;

	if (!logf)
		return;
	fprintf(logf, "%lu %s %lu:", (unsigned long) GetTickCount(), dir, (unsigned long) n);
	for (i = 0; i < n; i++)
		fprintf(logf, " %02X", b[i]);
	fprintf(logf, "\n");
	fflush(logf);
}

static void lognote(const char *fmt, unsigned long a, unsigned long b)
{
	if (!logf)
		return;
	fprintf(logf, "%lu # ", (unsigned long) GetTickCount());
	fprintf(logf, fmt, a, b);
	fprintf(logf, "\n");
	fflush(logf);
}

static void apply_dcb(void)
{
	if (port != INVALID_HANDLE_VALUE && !SetCommState(port, &dcb))
		lognote("SetCommState failed, error %lu (baud %lu)", GetLastError(), dcb.BaudRate);
}

FT_STATUS WINAPI FT_CreateDeviceInfoList(LPDWORD num)
{
	*num = 1;
	return FT_OK;
}

FT_STATUS WINAPI FT_GetDeviceInfoList(FT_DEVICE_LIST_INFO_NODE *dest, LPDWORD num)
{
	memset(dest, 0, sizeof(*dest));
	dest->Type = 5;		// FT_DEVICE_232R
	dest->ID = 0x04036001;
	dest->LocId = SHIM_LOCID;
	strncpy(dest->SerialNumber, SHIM_SERIAL, sizeof(dest->SerialNumber) - 1);
	strncpy(dest->Description, env("VNC2_DBG_DESC", "VNC2 Debug"), sizeof(dest->Description) - 1);
	*num = 1;
	return FT_OK;
}

FT_STATUS WINAPI FT_OpenEx(PVOID arg, DWORD flags, FT_HANDLE *handle)
{
	char name[64];
	COMMTIMEOUTS to;
	const char *l;

	(void) arg;
	if (port != INVALID_HANDLE_VALUE)
		return FT_DEVICE_NOT_OPENED;

	l = getenv("VNC2_DBG_LOG");
	if (l && *l && !logf)
		logf = fopen(l, "a");
	stripEcho = !strcmp(env("VNC2_DBG_ECHO", ""), "strip");
	rdTimeout = (DWORD) atoi(env("VNC2_DBG_TIMEOUT", "1000"));

	if (!getenv("VNC2_DBG_COM") || !*getenv("VNC2_DBG_COM"))
	{
		lognote("VNC2_DBG_COM not set%.0lu%.0lu", 0, 0);
		return FT_DEVICE_NOT_FOUND;
	}
	snprintf(name, sizeof(name), "\\\\.\\%s", getenv("VNC2_DBG_COM"));
	port = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	lognote("open flags %lu -> %lu", flags, port == INVALID_HANDLE_VALUE ? GetLastError() : 0);
	if (port == INVALID_HANDLE_VALUE)
		return FT_DEVICE_NOT_FOUND;

	memset(&dcb, 0, sizeof(dcb));
	dcb.DCBlength = sizeof(dcb);
	GetCommState(port, &dcb);
	dcb.fBinary = TRUE;
	dcb.fParity = FALSE;
	dcb.fOutxCtsFlow = FALSE;
	dcb.fOutxDsrFlow = FALSE;
	dcb.fDtrControl = DTR_CONTROL_ENABLE;
	dcb.fRtsControl = RTS_CONTROL_ENABLE;
	dcb.fOutX = FALSE;
	dcb.fInX = FALSE;
	dcb.ByteSize = 8;
	dcb.StopBits = ONESTOPBIT;
	dcb.Parity = NOPARITY;
	dcb.BaudRate = 9600;
	apply_dcb();

	memset(&to, 0, sizeof(to));
	to.ReadTotalTimeoutConstant = rdTimeout;
	SetCommTimeouts(port, &to);

	*handle = (FT_HANDLE) &port;
	return FT_OK;
}

FT_STATUS WINAPI FT_Close(FT_HANDLE h)
{
	(void) h;
	if (port != INVALID_HANDLE_VALUE)
		CloseHandle(port);
	port = INVALID_HANDLE_VALUE;
	lognote("close%lu%lu", 0, 0);
	return FT_OK;
}

FT_STATUS WINAPI FT_SetBaudRate(FT_HANDLE h, ULONG baud)
{
	(void) h;
	dcb.BaudRate = baud;
	lognote("baud %lu%.0lu", baud, 0);
	apply_dcb();
	return FT_OK;
}

FT_STATUS WINAPI FT_SetDataCharacteristics(FT_HANDLE h, UCHAR bits, UCHAR stop, UCHAR parity)
{
	(void) h;
	dcb.ByteSize = bits;
	dcb.StopBits = stop ? TWOSTOPBITS : ONESTOPBIT;
	dcb.Parity = parity;
	dcb.fParity = parity != 0;
	lognote("data bits %lu parity %lu", bits, parity);
	apply_dcb();
	return FT_OK;
}

FT_STATUS WINAPI FT_SetFlowControl(FT_HANDLE h, USHORT flow, UCHAR xon, UCHAR xoff)
{
	(void) h;
	(void) xon;
	(void) xoff;
	lognote("flow 0x%lx%.0lu", flow, 0);
	dcb.fOutxCtsFlow = (flow & 0x100) != 0;
	dcb.fRtsControl = (flow & 0x100) ? RTS_CONTROL_HANDSHAKE : RTS_CONTROL_ENABLE;
	apply_dcb();
	return FT_OK;
}

FT_STATUS WINAPI FT_SetLatencyTimer(FT_HANDLE h, UCHAR ms)
{
	(void) h;
	lognote("latency %lu%.0lu", ms, 0);
	return FT_OK;
}

FT_STATUS WINAPI FT_ClrDtr(FT_HANDLE h)
{
	(void) h;
	lognote("clr dtr%.0lu%.0lu", 0, 0);
	EscapeCommFunction(port, CLRDTR);
	return FT_OK;
}

FT_STATUS WINAPI FT_Purge(FT_HANDLE h, ULONG mask)
{
	(void) h;
	PurgeComm(port, ((mask & 1) ? PURGE_RXCLEAR : 0) | ((mask & 2) ? PURGE_TXCLEAR : 0));
	return FT_OK;
}

FT_STATUS WINAPI FT_GetQueueStatus(FT_HANDLE h, DWORD *rx)
{
	COMSTAT st;
	DWORD err;

	(void) h;
	*rx = 0;
	if (!ClearCommError(port, &err, &st))
		return FT_IO_ERROR;
	*rx = st.cbInQue;
	return FT_OK;
}

static DWORD read_port(unsigned char *buf, DWORD n)
{
	DWORD got = 0, r;

	while (got < n)
	{
		r = 0;
		if (!ReadFile(port, buf + got, n - got, &r, NULL) || r == 0)
			break;
		got += r;
	}
	return got;
}

FT_STATUS WINAPI FT_Read(FT_HANDLE h, LPVOID buf, DWORD n, LPDWORD ret)
{
	(void) h;
	*ret = read_port((unsigned char *) buf, n);
	logbytes("<", (unsigned char *) buf, *ret);
	if (*ret < n)
		lognote("read timeout: %lu of %lu", *ret, n);
	return FT_OK;
}

FT_STATUS WINAPI FT_Write(FT_HANDLE h, LPVOID buf, DWORD n, LPDWORD ret)
{
	DWORD w = 0;

	(void) h;
	if (!WriteFile(port, buf, n, &w, NULL))
		return FT_IO_ERROR;
	*ret = w;
	logbytes(">", (unsigned char *) buf, w);
	if (stripEcho && w)
	{
		unsigned char echo[512];
		DWORD left = w, k, got;
		while (left)
		{
			k = left > sizeof(echo) ? sizeof(echo) : left;
			got = read_port(echo, k);
			logbytes("echo", echo, got);
			if (got < k)
				break;
			left -= k;
		}
	}
	return FT_OK;
}
