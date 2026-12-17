//---------------------------------------------------------------------------
//-- (c) 2015-2016 Alexey Spirkov
//-- I am happy for anyone to use this for non-commercial use.
//-- If my vhdl/c files are used commercially or otherwise sold,
//-- please contact me for explicit permission at me _at_ alsp.net.
//-- This applies for source and binary form and derived works.
//---------------------------------------------------------------------------


#include "vos.h"
#include "USB.h"
#include "USBHost.h"
#include "ioctl.h"
#include "UART.h"
#include "GPIO.h"
#include "USBHID.h"
#include "USBHostHID.h"
#include "hidparse.h"

#define VOS_DEV_USBHOST_1 0
#define VOS_DEV_USBHOST_2 1
#define VOS_DEV_UART 2
#define VOS_DEV_GPIO_PORT_A 3
#define VOS_DEV_USBHOST_HID_1 4		// first of MAX_SLOTS HID driver instances

// HID interfaces served at once, over both ports (composite devices,
// devices behind hubs). Each slot has its own HID driver and reader thread.
#define MAX_SLOTS 4

#define VOS_NUMBER_DEVICES (VOS_DEV_USBHOST_HID_1 + MAX_SLOTS)

#ifdef _VDEBUG
#define DEBUG 1
#endif

#define ON 1
#define OFF 0
// NEWFRAME (high while a packet is sent): pin 12 (GPIO A1) for most cores,
// also mirrored to pin 30 (GPIO A5) for u16_nextzx, which takes it on
// USB_SI and drives USB_NCS (VNC2 pin 32, GPIO A3) low to ask for it.
#define PKGSTARTPIN GPIO_A_1
#define PKGSTARTPIN2 GPIO_A_5
#define LEDPIN GPIO_A_2
#define NEXTZXPIN GPIO_A_3

#define MAX_STRING_LEN 255
#define REPORT_BUF_SIZE 64	// per-slot receive buffer
#define DESC_BUF_SIZE 256	// report descriptor buffer (probing only)
#define PACKET_DATA_LEN 8	// FPGA deserializers expect exactly 8 data bytes
#define ATTACH_TRIES 5		// scans of a port before giving up on an interface
#define SCAN_TICKS 4		// manager ticks (250 ms) between scans

VOS_HANDLE hUART;		// UART Interface Driver
VOS_HANDLE hGPIO_PORT_A;	// GPIO Port A Driver
VOS_HANDLE hUSB[2];		// USB host ports

typedef struct _slot_t
{
	VOS_HANDLE hHID;		// HID driver, open while the slot is in use
	usbhost_device_handle_ex ifDev;	// interface served; 0 if the slot is free
	uint8 usbPort;			// 0 or 1
	uint8 kind;			// packet type: 2 mouse, 4 joystick, 6 keyboard
	uint8 reportLen;		// bytes to read per report
	uint8 parsed;			// translate reports with hp (else pass through)
	hp_dev_t hp;			// report layout from the report descriptor
	vos_semaphore_t go;		// starts the reader thread
	uint8 buf[REPORT_BUF_SIZE];
} slot_t;

slot_t slots[MAX_SLOTS];
uint8 descBuf[DESC_BUF_SIZE];

vos_mutex_t rxLock;
vos_mutex_t pktLock;	// one whole packet (and the NEWFRAME pins) at a time
vos_mutex_t slotLock;	// slot ownership, connectedCount, kick
vos_mutex_t kbdLock;	// kbd[], kbdValid[]
int connectedCount = 0;
uint8 rescan[2];	// scans left for each port (manager only)
uint8 kick[2];		// a reader stopped: rescan this port
// last keyboard report of each slot: the cores clear their key matrix on
// every keyboard packet, so all keyboards of a port are sent as one
uint8 kbd[MAX_SLOTS][PACKET_DATA_LEN];
uint8 kbdValid[MAX_SLOTS];
uint8 nextzxMode = 0;

void manager(void);
void reader(uint8 n);

#ifdef DEBUG

char *eol = "\r\n";

void message(char *str)
{
	int length = 0;
	char *tmp = str;

	while ((tmp[length] != '\0') && (length < MAX_STRING_LEN))
		length++;                           /*calculate string length*/

	vos_lock_mutex(&rxLock);
	vos_dev_write(hUART, (uint8 *) str, (uint16) length, NULL);
	vos_unlock_mutex(&rxLock);
}

void number(uint8 val)
{
	unsigned char nibble[2];

	nibble[0] = (val >> 4) + '0';
	if (nibble[0] > '9') nibble[0] += ('A' - '9' - 1);
	nibble[1] = (val & 15) + '0';
	if (nibble[1] > '9') nibble[1] += ('A' - '9' - 1);

	vos_lock_mutex(&rxLock);
	vos_dev_write(hUART, nibble, (uint16) 2, NULL);
	vos_unlock_mutex(&rxLock);
}
#endif

// Pin 30 goes to FPGA pin 50 (USB_SI). Only drive it when the core asks for
// it: other cores may use that FPGA pin as an output.
void pin30_as_output(uint8 on)
{
	if (on)
	{
		vos_iomux_define_output(30, IOMUX_OUT_GPIO_PORT_A_5);
		vos_iocell_set_config(30, 3, 0, 1, VOS_IOCELL_PULL_DOWN_75K);
	}
	else
	{
		vos_iomux_define_input(30, IOMUX_IN_GPIO_PORT_A_5);
		vos_iocell_set_config(30, 0, 0, 0, VOS_IOCELL_PULL_DOWN_75K);
	}
}

// Follow the core: a nextzx core holds VNC2 pin 32 low.
void check_core_mode(void)
{
	uint8 val = 1;

	vos_gpio_read_pin(NEXTZXPIN, &val);
	val = val ? 0 : 1;
	if (val != nextzxMode)
	{
		nextzxMode = val;
		pin30_as_output(val);
	}
}

void iomux_setup(void)
{
		// Debugger to pin 11 as Bi-Directional.
		vos_iomux_define_bidi(11, IOMUX_IN_DEBUGGER, IOMUX_OUT_DEBUGGER);
		// GPIO_Port_A_1 to pin 12 as Output.
		vos_iomux_define_output(12, IOMUX_OUT_GPIO_PORT_A_1);
		vos_iocell_set_config(12, 0, 0, 0, 2);
		// GPIO_Port_A_2 to pin 14 as Output.
		vos_iomux_define_output(14, IOMUX_OUT_GPIO_PORT_A_2);
		vos_iocell_set_config(14, 3, 0, 0, 2);
		// GPIO_Port_A_3 to pin 32 as Input (low: u16_nextzx wants NEWFRAME on pin 30).
		vos_iomux_define_input(32, IOMUX_IN_GPIO_PORT_A_3);
		vos_iocell_set_config(32, 3, 0, 1, VOS_IOCELL_PULL_UP_75K);
		// pin 30 stays an input until a nextzx core asks for it
		pin30_as_output(0);
		// UART_TXD to pin 23 as Output.
		vos_iomux_define_output(23, IOMUX_OUT_UART_TXD);
		// UART_RXD to pin 24 as Input.
		vos_iomux_define_input(24, IOMUX_IN_UART_RXD);
		// UART_RTS_N to pin 25 as Output.
		vos_iomux_define_output(25, IOMUX_OUT_UART_RTS_N);
		// UART_CTS_N to pin 26 as Input.
		vos_iomux_define_input(26, IOMUX_IN_UART_CTS_N);
		vos_iocell_set_config(26, 0, 0, 0, 1);
}

/* Main code - entry point to firmware */
void main(void)
{
	// UART Driver configuration context
	uart_context_t uartContext;
	common_ioctl_cb_t uart_iocb;

	// GPIO Port A configuration context
	gpio_context_t gpioContextA;

	// USB Host configuration context
	usbhost_context_t usbhostContext;
	uint8 i;

	// Kernel Initialisation
	vos_init(50, VOS_TICK_INTERVAL, VOS_NUMBER_DEVICES);
	vos_set_clock_frequency(VOS_48MHZ_CLOCK_FREQUENCY);
	vos_set_idle_thread_tcb_size(512);

	// MUX ports
	iomux_setup();

	// Initialise UART
	uartContext.buffer_size = VOS_BUFFER_SIZE_128_BYTES;
	uart_init(VOS_DEV_UART,&uartContext);
	hUART = vos_dev_open(VOS_DEV_UART);

	// enable DMA on UART
	uart_iocb.ioctl_code = VOS_IOCTL_COMMON_ENABLE_DMA;
	uart_iocb.set.param = DMA_ACQUIRE_AS_REQUIRED;
	vos_dev_ioctl(hUART, &uart_iocb);

	// UART set baud rate
	uart_iocb.ioctl_code = VOS_IOCTL_UART_SET_BAUD_RATE;
	uart_iocb.set.uart_baud_rate = 115200;
	vos_dev_ioctl(hUART, &uart_iocb);

	// Initialise GPIO A
	gpioContextA.port_identifier = GPIO_PORT_A;
	gpio_init(VOS_DEV_GPIO_PORT_A,&gpioContextA);
	hGPIO_PORT_A = vos_dev_open(VOS_DEV_GPIO_PORT_A);

	// Init GPIO pins
	vos_gpio_set_port_mode(GPIO_PORT_A, 0b00100110);	// A1, A2, A5 outputs; A3 input
	vos_gpio_write_port(GPIO_PORT_A, 0x00);

	// one HID driver instance per slot
	for (i = 0; i < MAX_SLOTS; i++)
	{
		usbHostHID_init(VOS_DEV_USBHOST_HID_1 + i);
		slots[i].hHID = NULL;
				slots[i].ifDev = 0;
		kbdValid[i] = 0;
		vos_init_semaphore(&slots[i].go, 0);
	}

	// Initialise USB Host: room for hubs and composite devices
	// (memory: if*37 + ep*24 + xfer*10 + iso*28 bytes)
	usbhostContext.if_count = 16;
	usbhostContext.ep_count = 16;
	usbhostContext.xfer_count = MAX_SLOTS + 4;
	usbhostContext.iso_xfer_count = 1;
	usbhost_init(VOS_DEV_USBHOST_1, VOS_DEV_USBHOST_2, &usbhostContext);

	// init mutexes
	vos_init_mutex(&rxLock, 1);
	vos_unlock_mutex(&rxLock);
	vos_init_mutex(&pktLock, 1);
	vos_unlock_mutex(&pktLock);
		vos_init_mutex(&slotLock, 1);
	vos_unlock_mutex(&slotLock);
	vos_init_mutex(&kbdLock, 1);
	vos_unlock_mutex(&kbdLock);

	iomux_setup();

	// start processes
	vos_create_thread_ex(20, 1024, manager, "Manager", 0);
	for (i = 0; i < MAX_SLOTS; i++)
		vos_create_thread_ex(20, 768, reader, "Reader", sizeof(uint8), i);

	vos_start_scheduler();

main_loop:
	goto main_loop;
}

void led(uint8 on)
{
	vos_gpio_write_pin(LEDPIN, on);
}

// Send one packet to the FPGA: header byte (port in bit 7, device kind in
// bits 6..0) followed by the report, zero padded to 8 bytes.
// All reader threads call this; the packet lock keeps their bytes and the
// NEWFRAME pins from interleaving.
void send_packet(uint8 hostId, uint8 deviceType, uint8 *report, uint16 len)
{
	uint8 pkt[PACKET_DATA_LEN + 1];
	uint8 i;

	// longer reports would overrun the 0..8 byte counter in the FPGA
	if (len > PACKET_DATA_LEN)
		len = PACKET_DATA_LEN;

	// port id in the top bit, device type in the rest
	pkt[0] = (uint8)((hostId << 7) | deviceType);
	for (i = 0; i < PACKET_DATA_LEN; i++)
		pkt[i + 1] = (i < len) ? report[i] : (uint8)0;

	vos_lock_mutex(&pktLock);

	check_core_mode();

	vos_gpio_write_pin(PKGSTARTPIN, 1);
	vos_gpio_write_pin(PKGSTARTPIN2, 1);
#ifdef DEBUG
	for (i = 0; i <= PACKET_DATA_LEN; i++)
		number(pkt[i]);
	message(eol);
#else
	vos_lock_mutex(&rxLock);
	vos_dev_write(hUART, pkt, (uint16)(PACKET_DATA_LEN + 1), NULL);
	vos_unlock_mutex(&rxLock);
#endif
	// let the last byte leave the UART before NEWFRAME drops
		// (2: one tick can be shorter than 1 ms)
	vos_delay_msecs(2);
	vos_gpio_write_pin(PKGSTARTPIN, 0);
	vos_gpio_write_pin(PKGSTARTPIN2, 0);

	vos_unlock_mutex(&pktLock);
}

// Interface class, subclass and protocol of an interface.
// Boot keyboards report subclass 1 / protocol 1, boot mice 1 / 2.
uint8 get_class_info(VOS_HANDLE hUSBp, usbhost_device_handle_ex ifDev, usbhost_ioctl_cb_class_t *cls)
{
	usbhost_ioctl_cb_t hc_iocb;

	cls->dev_class = 0;
	cls->dev_subclass = 0;
	cls->dev_protocol = 0;
	hc_iocb.ioctl_code = VOS_IOCTL_USBHOST_DEVICE_GET_CLASS_INFO;
	hc_iocb.handle.dif = ifDev;
	hc_iocb.get = cls;
	return vos_dev_ioctl(hUSBp, &hc_iocb) == USBHOST_OK;
}

// Switch a HID interface to the boot protocol (fixed report formats).
uint8 hid_set_boot_protocol(VOS_HANDLE hHID)
{
	usbHostHID_ioctl_t hid_iocb;

	vos_memset(&hid_iocb, 0, sizeof(hid_iocb));
	hid_iocb.ioctl_code = VOS_IOCTL_USBHOSTHID_SET_PROTOCOL;
	hid_iocb.protocolType = USB_HID_PROTOCOL_TYPE_BOOT;
	hid_iocb.set.data = NULL;	// SET_PROTOCOL has no data stage
	return vos_dev_ioctl(hHID, &hid_iocb) == USBHOSTHID_OK;
}

void HID_detach(VOS_HANDLE hHID)
{
	usbHostHID_ioctl_t hid_iocb;

	if (hHID)
	{
		hid_iocb.ioctl_code = VOS_IOCTL_USBHOSTHID_DETACH;
		vos_dev_ioctl(hHID, &hid_iocb);
		vos_dev_close(hHID);
	}
}

// Attach the slot's HID driver to an interface. Returns the open handle.
VOS_HANDLE hid_attach(uint8 n, VOS_HANDLE hUSBp, usbhost_device_handle_ex ifDev)
{
	usbHostHID_ioctl_t hid_iocb;
	usbHostHID_ioctl_cb_attach_t hid_att;
	VOS_HANDLE hHID;

	hHID = vos_dev_open(VOS_DEV_USBHOST_HID_1 + n);

	hid_att.hc_handle = hUSBp;
	hid_att.ifDev = ifDev;
	hid_iocb.ioctl_code = VOS_IOCTL_USBHOSTHID_ATTACH;
	hid_iocb.set.att = &hid_att;
	hid_iocb.get.data = NULL;

	if (vos_dev_ioctl(hHID, &hid_iocb) != USBHOSTHID_OK)
	{
		vos_dev_close(hHID);
		hHID = NULL;
	}
	return hHID;
}

// Find the device kind and report size of an attached HID interface.
// Returns the packet type (HID Generic Desktop usage: 2 mouse, 4 joystick,
// 6 keyboard) or 0 if the interface is not supported.
uint8 hid_probe(VOS_HANDLE hHID, usbhost_ioctl_cb_class_t *cls, slot_t *s)
{
	usbHostHID_ioctl_t hid_iocb;
	unsigned char status;
		uint8 deviceType;
	hp_dev_t *hp;


	// A boot keyboard is switched to the boot protocol: its report is then
	// always the 8-byte layout the FPGA expects (modifiers, reserved,
	// 6 key codes), whatever its report descriptor says.
	if (cls->dev_subclass == 1 && cls->dev_protocol == 1)
	{
		if (hid_set_boot_protocol(hHID))
		{
#ifdef DEBUG
			message("Boot keyboard");
			message(eol);
#endif
			s->reportLen = PACKET_DATA_LEN;
			s->parsed = 0;
			return 0x06;
		}
#ifdef DEBUG
		message("SET_PROTOCOL failed, using report descriptor");
		message(eol);
#endif
	}

	// get report descriptor
	vos_memset(descBuf, 0, DESC_BUF_SIZE);
	vos_memset(&hid_iocb, 0, sizeof(hid_iocb));
	hid_iocb.descriptorType = USB_DESCRIPTOR_TYPE_REPORT;
	hid_iocb.descriptorIndex = USB_HID_DESCRIPTOR_INDEX_ZERO;
	hid_iocb.Length = DESC_BUF_SIZE;
	hid_iocb.get.data = descBuf;
	hid_iocb.ioctl_code = VOS_IOCTL_USBHOSTHID_GET_DESCRIPTOR;
	status = vos_dev_ioctl(hHID, &hid_iocb);
	if (status != USBHOSTHID_OK)
	{
#ifdef DEBUG
		message("Get report descriptor failed - code ");
		number(status);
		message(eol);
#endif
		return 0;
	}
#ifdef DEBUG
	{
		int i;
		message("Report descriptor:");
		for (i = 0; i < DESC_BUF_SIZE; i++)
		{
			if ((i & 15) == 0)
			{
				message(eol); number((unsigned char) i); message(": ");
			}
			number((unsigned char) descBuf[i]); message(" ");
		}
		message(eol);
	}
#endif
	// mice, keyboards and joysticks/gamepads, also several in one
	// interface (report IDs); reports are translated to fixed layouts
	s->parsed = 0;
	deviceType = 0;
		hp = &s->hp;
	if (hp_parse(descBuf, DESC_BUF_SIZE, hp))
	{
		s->parsed = 1;
		deviceType = hp->fn[0].kind;
	}
	// otherwise the old way: Generic Desktop usage of the first collection,
	// reports passed through
		else if (descBuf[0] == 0x05 && descBuf[1] == 0x01 && descBuf[2] == 0x09)
	{
		// only types the cores know (and that leave the port bit alone)
		deviceType = descBuf[3];
		if (deviceType != 0x02 && deviceType != 0x04 && deviceType != 0x06)
			deviceType = 0;
	}
#ifdef DEBUG
	message("Parsed functions ");
	number(hp->nfunc);
	message(" type ");
	number(deviceType);
	message(eol);
#endif
	if (deviceType == 0)
		return 0;

	// get report length (the interrupt endpoint packet size)
	hid_iocb.ioctl_code = VOS_IOCTL_USBHOSTHID_GET_IN_REPORT_SIZE;
	status = vos_dev_ioctl(hHID, &hid_iocb);
	if (status != USBHOSTHID_OK)
		return 0;
	// never read more than the receive buffer holds
	if (hid_iocb.Length > REPORT_BUF_SIZE)
		hid_iocb.Length = REPORT_BUF_SIZE;
	s->reportLen = (uint8) hid_iocb.Length;

	return deviceType;
}

// Store slot n's keyboard report (NULL: keyboard gone) and send the union
// of all keyboards on its port: modifiers ORed, key codes concatenated.
void send_keyboard(uint8 n, uint8 *report)
{
	uint8 out[PACKET_DATA_LEN];
	uint8 i, j, k, nkeys = 0;
	uint8 pn = slots[n].usbPort;

	vos_lock_mutex(&kbdLock);
	if (report)
	{
		for (i = 0; i < PACKET_DATA_LEN; i++)
			kbd[n][i] = report[i];
		kbdValid[n] = 1;
	}
	else
		kbdValid[n] = 0;

	for (i = 0; i < PACKET_DATA_LEN; i++)
		out[i] = 0;
	for (i = 0; i < MAX_SLOTS; i++)
	{
		if (!kbdValid[i])
			continue;
		if (slots[i].usbPort != pn)
			continue;
		out[0] |= kbd[i][0];
		for (j = 2; j < PACKET_DATA_LEN; j++)
		{
			k = kbd[i][j];
			if (k != 0 && nkeys < 6)
			{
				out[2 + nkeys] = k;
				nkeys++;
			}
		}
	}
	send_packet(pn, 0x06, out, PACKET_DATA_LEN);
	vos_unlock_mutex(&kbdLock);
}

// Reader thread: serves one slot. The manager fills the slot and signals
// "go"; the thread forwards reports until the device goes away, then frees
// the slot and asks for a rescan of its port.
void reader(uint8 n)
{
	slot_t *s = &slots[n];
	unsigned char status;
	unsigned short num_read;
			uint8 out[PACKET_DATA_LEN];
	uint8 kind, i;
	hp_dev_t *hp;

	// VinC crashes on &s->hp in an expression
	hp = &s->hp;

	while (1)
	{
		vos_wait_semaphore(&s->go);

		vos_lock_mutex(&slotLock);
		connectedCount++;
		vos_unlock_mutex(&slotLock);

		while (1)
		{
			status = vos_dev_read(s->hHID, s->buf, (uint16) s->reportLen, &num_read);
			if (status != USBHOSTHID_OK)
			{
#ifdef DEBUG
				message("Read failed, slot ");
				number(n);
				message(" code ");
				number(status);
				message(eol);
#endif
				break;
			}
			if (num_read == 0)
				continue;
						if (s->parsed)
			{
				if (!hp_translate(hp, s->buf, num_read, out, &kind))
					continue;
			}
			else
			{
				kind = s->kind;
				for (i = 0; i < PACKET_DATA_LEN; i++)
					out[i] = (i < num_read) ? s->buf[i] : (uint8)0;
			}
			if (kind == 0x06)
				send_keyboard(n, out);
			else
				send_packet(s->usbPort, kind, out, PACKET_DATA_LEN);
		}

				HID_detach(s->hHID);

		// release the keys this keyboard was holding
		if (kbdValid[n])
			send_keyboard(n, NULL);

		vos_lock_mutex(&slotLock);
		s->hHID = NULL;
		s->ifDev = 0;
		connectedCount--;
				// unplugged, or a transient error: either way look at the port again
		kick[s->usbPort] = 1;
		vos_unlock_mutex(&slotLock);
	}
}

// Is this interface already served by a slot?
uint8 slot_owner(uint8 pn, usbhost_device_handle_ex ifDev)
{
	uint8 i;

	for (i = 0; i < MAX_SLOTS; i++)
		if (slots[i].ifDev == ifDev && slots[i].usbPort == pn)
			return 1;
	return 0;
}

// Attach every HID interface of a port that no slot serves yet.
// Returns the number of interfaces that could not be attached.
uint8 scan_port(uint8 pn)
{
	usbhost_ioctl_cb_t hc_iocb;
	usbhost_ioctl_cb_class_t cls;
	usbhost_device_handle_ex ifDev = 0;
	usbhost_device_handle_ex next;
	VOS_HANDLE hHID;
	uint8 failures = 0;
	uint8 n, kind, owned;

	while (1)
	{
		next = 0;
		hc_iocb.ioctl_code = VOS_IOCTL_USBHOST_DEVICE_GET_NEXT_HANDLE;
		hc_iocb.handle.dif = ifDev;
		hc_iocb.get = &next;
		if (vos_dev_ioctl(hUSB[pn], &hc_iocb) != USBHOST_OK || next == 0)
			break;
		ifDev = next;

		// hubs, mass storage and the like are none of our business
		if (!get_class_info(hUSB[pn], ifDev, &cls))
			continue;
		if (cls.dev_class != USB_CLASS_HID)
			continue;

		vos_lock_mutex(&slotLock);
		owned = slot_owner(pn, ifDev);
		for (n = 0; n < MAX_SLOTS; n++)
			if (slots[n].ifDev == 0)
				break;
		vos_unlock_mutex(&slotLock);
		if (owned)
			continue;
		if (n == MAX_SLOTS)
		{
#ifdef DEBUG
			message("No free slot");
			message(eol);
#endif
			break;
		}

#ifdef DEBUG
		message("Port ");
		number(pn);
		message(" HID interface, subclass/protocol ");
		number(cls.dev_subclass); message(" ");
		number(cls.dev_protocol);
		message(eol);
#endif
		hHID = hid_attach(n, hUSB[pn], ifDev);
		kind = 0;
		if (hHID)
		{
			kind = hid_probe(hHID, &cls, &slots[n]);
			if (kind == 0)
				HID_detach(hHID);
		}
		if (kind == 0)
		{
			failures++;
			continue;
		}

		vos_lock_mutex(&slotLock);
		slots[n].hHID = hHID;
		slots[n].ifDev = ifDev;
		slots[n].usbPort = pn;
		slots[n].kind = kind;
		vos_unlock_mutex(&slotLock);
#ifdef DEBUG
		message("Slot ");
		number(n);
		message(" type ");
		number(kind);
		message(eol);
#endif
		vos_signal_semaphore(&slots[n].go);
	}
	return failures;
}

#ifdef DEBUG
// Check the parser as compiled by VinC against two known answers
// (same data as test/test_hidparse.c).
uint8 stMouseDesc[] = { 0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x02, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x10, 0x15, 0x00, 0x25, 0x01, 0x95, 0x10, 0x75, 0x01, 0x81, 0x02, 0x05, 0x01, 0x16, 0x01, 0xF8, 0x26, 0xFF, 0x07, 0x75, 0x0C, 0x95, 0x02, 0x09, 0x30, 0x09, 0x31, 0x81, 0x06, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x09, 0x38, 0x81, 0x06, 0xC0, 0xC0 };
uint8 stMouseRep[] = { 0x02, 0x01, 0x00, 0x2C, 0xB1, 0xFF, 0xFF };
uint8 stMouseOut[] = { 0x01, 0x7F, 0xFB, 0xFF, 0x00, 0x00, 0x00, 0x00 };
uint8 stPadDesc[] = { 0x05, 0x01, 0x09, 0x04, 0xA1, 0x01, 0xA1, 0x02, 0x75, 0x08, 0x95, 0x05, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x35, 0x00, 0x46, 0xFF, 0x00, 0x09, 0x30, 0x09, 0x30, 0x09, 0x30, 0x09, 0x30, 0x09, 0x31, 0x81, 0x02, 0x75, 0x04, 0x95, 0x01, 0x25, 0x07, 0x46, 0x3B, 0x01, 0x65, 0x14, 0x09, 0x39, 0x81, 0x42, 0x65, 0x00, 0x75, 0x01, 0x95, 0x0C, 0x25, 0x01, 0x45, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x0C, 0x81, 0x02, 0x06, 0x00, 0xFF, 0x75, 0x01, 0x95, 0x08, 0x25, 0x01, 0x45, 0x01, 0x09, 0x01, 0x81, 0x02, 0xC0, 0xA1, 0x02, 0x75, 0x08, 0x95, 0x07, 0x46, 0xFF, 0x00, 0x26, 0xFF, 0x00, 0x09, 0x02, 0x91, 0x02, 0xC0, 0xC0 };
uint8 stPadRep[] = { 0x7F, 0x7F, 0x7F, 0xFF, 0x00, 0x5F, 0x21, 0x00 };
uint8 stPadOut[] = { 0x7F, 0x7F, 0x7F, 0xFF, 0x00, 0x5F, 0x21, 0x00 };
hp_dev_t stDev;

uint8 self_test_one(uint8 *desc, uint16 dlen, uint8 *rep, uint16 rlen, uint8 wantKind, uint8 *want)
{
	uint8 out[PACKET_DATA_LEN];
	uint8 kind = 0;
	uint8 i;

	hp_parse(desc, dlen, &stDev);
	if (!hp_translate(&stDev, rep, rlen, out, &kind))
		return 0;
	if (kind != wantKind)
		return 0;
	for (i = 0; i < PACKET_DATA_LEN; i++)
	{
		if (out[i] != want[i])
			return 0;
	}
	return 1;
}

void self_test(void)
{
	message("Parser self test: mouse ");
	message(self_test_one(stMouseDesc, sizeof(stMouseDesc), stMouseRep, sizeof(stMouseRep), 0x02, stMouseOut) ? "PASS" : "FAIL");
	message(", gamepad ");
	message(self_test_one(stPadDesc, sizeof(stPadDesc), stPadRep, sizeof(stPadRep), 0x04, stPadOut) ? "PASS" : "FAIL");
	message(eol);
}
#endif

unsigned char usbhost_connect_state(VOS_HANDLE hUSBp)
{
	unsigned char connectstate = PORT_STATE_DISCONNECTED;
	usbhost_ioctl_cb_t hc_iocb;

	hc_iocb.ioctl_code = VOS_IOCTL_USBHOST_GET_CONNECT_STATE;
	hc_iocb.get = &connectstate;
	vos_dev_ioctl(hUSBp, &hc_iocb);
	return connectstate;
}

// Manager thread: watches both ports for (re)enumeration, including
// devices plugged into hubs, attaches HID interfaces to free slots,
// blinks the LED while nothing is connected and follows the core mode.
void manager(void)
{
	usbhost_ioctl_cb_t hc_iocb;
	unsigned short enumHandle[2];
	unsigned short h;
	uint8 wait[2];
	uint8 pn, blink = 0;

	for (pn = 0; pn < 2; pn++)
	{
		hUSB[pn] = vos_dev_open(pn == 0 ? VOS_DEV_USBHOST_1 : VOS_DEV_USBHOST_2);
		// handles become invalid (USBHOST_NOT_FOUND) when their device goes,
		// also behind a hub
		hc_iocb.ioctl_code = VOS_IOCTL_USBHOST_SET_HANDLE_MODE_EXTENDED;
		vos_dev_ioctl(hUSB[pn], &hc_iocb);
		enumHandle[pn] = 0;
		rescan[pn] = ATTACH_TRIES;	// devices present at power-up
		kick[pn] = 0;
		wait[pn] = 0;
	}

#ifdef DEBUG
	{
		unsigned short hfree, hmax;
		vos_heap_space(&hfree, &hmax);
		message("VNC2 HID host, heap free ");
		number((uint8)(hfree >> 8)); number((uint8) hfree);
		message(eol);
	}
	self_test();
#endif

	while (1)
	{
		vos_delay_msecs(250);

		if (connectedCount)
			led(ON);
		else
			led(blink ^= 1);

		vos_lock_mutex(&pktLock);
		check_core_mode();
		vos_unlock_mutex(&pktLock);

		for (pn = 0; pn < 2; pn++)
		{
			h = 0;
			hc_iocb.ioctl_code = VOS_IOCTL_USBHOST_GET_ENUMERATION_HANDLE;
			hc_iocb.get = &h;
			vos_dev_ioctl(hUSB[pn], &hc_iocb);
			if (h != enumHandle[pn])
			{
				// something was plugged or unplugged on this port
				enumHandle[pn] = h;
				rescan[pn] = ATTACH_TRIES;
				wait[pn] = 2;	// let enumeration settle
			}

			vos_lock_mutex(&slotLock);
			if (kick[pn])
			{
				kick[pn] = 0;
				rescan[pn] = ATTACH_TRIES;
			}
			vos_unlock_mutex(&slotLock);

			if (!rescan[pn])
				continue;
			if (wait[pn])
			{
				wait[pn]--;
				continue;
			}
			wait[pn] = SCAN_TICKS;

			// nothing to look at until the port (and any hub) is enumerated;
			// that does not use up the scans
			if (usbhost_connect_state(hUSB[pn]) != PORT_STATE_ENUMERATED)
				continue;

			if (scan_port(pn))
				rescan[pn]--;
			else
				rescan[pn] = 0;
		}
	}
}
