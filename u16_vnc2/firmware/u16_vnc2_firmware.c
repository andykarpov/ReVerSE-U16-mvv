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

#define VOS_DEV_USBHOST_1 0
#define VOS_DEV_USBHOST_2 1
#define VOS_DEV_UART 2
#define VOS_DEV_GPIO_PORT_A 3
#define VOS_DEV_USBHOST_HID_1 4
#define VOS_DEV_USBHOST_HID_2 5

#define VOS_NUMBER_DEVICES 6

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


void firmware(uint8 hostId, uint8 hidId);

VOS_HANDLE hUART; // UART Interface Driver
VOS_HANDLE hGPIO_PORT_A; // GPIO Port A Driver

#define MAX_STRING_LEN 255
#define REPORT_BUF_SIZE 64	// per-port receive buffer
#define PACKET_DATA_LEN 8	// FPGA deserializers expect exactly 8 data bytes
uint8 buf[REPORT_BUF_SIZE];
uint8 buf2[REPORT_BUF_SIZE];

vos_mutex_t rxLock;
vos_mutex_t pktLock;	// one whole packet (and the NEWFRAME pin) at a time
int connectedCount = 0;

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
#endif		

void number(uint8 val)
{	
	vos_lock_mutex(&rxLock);

#ifdef DEBUG			
	{
		unsigned char nibble;

		
		nibble = (val >> 4) + '0';
		if (nibble > '9') nibble += ('A' - '9' - 1);

		vos_dev_write(hUART, &nibble, (uint16) 1, NULL);

		nibble = (val & 15) + '0';
		if (nibble > '9') nibble += ('A' - '9' - 1);

		vos_dev_write(hUART, &nibble, (uint16) 1, NULL);
	}
#else	
	vos_dev_write(hUART, &val, (uint8) 1, NULL);
#endif	
	vos_unlock_mutex(&rxLock);

}

uint8 nextzxMode = 0;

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

	
	// Initialise USB HID Device
	usbHostHID_init(VOS_DEV_USBHOST_HID_1);
	
	// Initialise USB HID Device
	usbHostHID_init(VOS_DEV_USBHOST_HID_2);
	
	// Initialise USB Host
	usbhostContext.if_count = 8;
	usbhostContext.ep_count = 16;
	usbhostContext.xfer_count = 2;
	usbhostContext.iso_xfer_count = 2;
	usbhost_init(VOS_DEV_USBHOST_1, VOS_DEV_USBHOST_2, &usbhostContext);
	
	// init mutexes
	vos_init_mutex(&rxLock, 1);
	vos_unlock_mutex(&rxLock);
	vos_init_mutex(&pktLock, 1);
	vos_unlock_mutex(&pktLock);

	iomux_setup();

	// start processes
	vos_create_thread_ex(20, 1024, firmware, "Port1", sizeof(uint8) * 2, (uint8)VOS_DEV_USBHOST_1, (uint8) VOS_DEV_USBHOST_HID_1);
	vos_create_thread_ex(20, 1024, firmware, "Port2", sizeof(uint8) * 2, (uint8)VOS_DEV_USBHOST_2, (uint8) VOS_DEV_USBHOST_HID_2);

	vos_start_scheduler();

main_loop:
	goto main_loop;
}

unsigned char usbhost_connect_state(VOS_HANDLE hUSB)
{
	unsigned char connectstate = PORT_STATE_DISCONNECTED;
	usbhost_ioctl_cb_t hc_iocb;

	if (hUSB)
	{
		hc_iocb.ioctl_code = VOS_IOCTL_USBHOST_GET_CONNECT_STATE;
		hc_iocb.get        = &connectstate;
		vos_dev_ioctl(hUSB, &hc_iocb);

    	// repeat if connected to see if we move to enumerated
		if (connectstate == PORT_STATE_CONNECTED)
		{
			vos_dev_ioctl(hUSB, &hc_iocb);
		}
	}
	return connectstate;
}


VOS_HANDLE hid_attach(VOS_HANDLE hUSB, unsigned char devHID, usbhost_device_handle_ex *ifOut)
{
	usbhost_device_handle_ex ifHID = 0;
	usbhost_ioctl_cb_t hc_iocb;
	usbhost_ioctl_cb_class_t hc_iocb_class;
	usbHostHID_ioctl_t hid_iocb;
	usbHostHID_ioctl_cb_attach_t hid_att;
	VOS_HANDLE hHID;

	// find HID class device
	hc_iocb_class.dev_class = USB_CLASS_HID;
	hc_iocb_class.dev_subclass = USB_SUBCLASS_ANY;
	hc_iocb_class.dev_protocol = USB_PROTOCOL_ANY;

	// user ioctl to find first hub device
	hc_iocb.ioctl_code = VOS_IOCTL_USBHOST_DEVICE_FIND_HANDLE_BY_CLASS;
	hc_iocb.handle.dif = NULL;
	hc_iocb.set = &hc_iocb_class;
	hc_iocb.get = &ifHID;

	if (vos_dev_ioctl(hUSB, &hc_iocb) != USBHOST_OK)
	{
		return NULL;
	}

	*ifOut = ifHID;

	// now we have a device, intialise a HID driver with it
	hHID = vos_dev_open(devHID);

	// perform attach
	hid_att.hc_handle = hUSB;
	hid_att.ifDev = ifHID;

	hid_iocb.ioctl_code = VOS_IOCTL_USBHOSTHID_ATTACH;
	hid_iocb.set = &hid_att;
	hid_iocb.get = NULL;

	if (vos_dev_ioctl(hHID, &hid_iocb) != USBHOSTHID_OK)
	{
		vos_dev_close(hHID);
		hHID = NULL;
	}

	return hHID;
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


void led(uint8 on)
{
	vos_gpio_write_pin(LEDPIN, on);
}

// Send one packet to the FPGA: header byte (port in bit 7, device kind in
// bits 6..0) followed by the report, zero padded to 8 bytes.
// Both port threads call this; the packet lock keeps their bytes and the
// NEWFRAME pin from interleaving.
void send_packet(uint8 hostId, uint8 deviceType, uint8 *report, uint16 len)
{
	uint16 i;

	vos_lock_mutex(&pktLock);

	check_core_mode();

	// pkg start gpio
	vos_gpio_write_pin(PKGSTARTPIN, 1);
	vos_gpio_write_pin(PKGSTARTPIN2, 1);

	// send port id in first bit and deviceType in remaining
	number((uint8)((hostId << 7) | deviceType));

	// longer reports would overrun the 0..8 byte counter in the FPGA
	if (len > PACKET_DATA_LEN)
		len = PACKET_DATA_LEN;

	for (i = 0; i < len; i++)
	{
		number(report[i]);
	}

	// for mouse - make the similar buffer size with keyboard and joystick
	for (; i < PACKET_DATA_LEN; i++)
	{
		number((uint8)0);
	}
#ifdef DEBUG
	message(eol);
#endif
	// let the last byte leave the UART before NEWFRAME drops
	vos_delay_msecs(1);
	vos_gpio_write_pin(PKGSTARTPIN, 0);
	vos_gpio_write_pin(PKGSTARTPIN2, 0);

	vos_unlock_mutex(&pktLock);
}
		

// Interface class, subclass and protocol of an attached interface.
// Boot keyboards report subclass 1 / protocol 1, boot mice 1 / 2.
uint8 get_class_info(VOS_HANDLE hUSB, usbhost_device_handle_ex ifDev, usbhost_ioctl_cb_class_t *cls)
{
	usbhost_ioctl_cb_t hc_iocb;

	cls->dev_class = 0;
	cls->dev_subclass = 0;
	cls->dev_protocol = 0;
	hc_iocb.ioctl_code = VOS_IOCTL_USBHOST_DEVICE_GET_CLASS_INFO;
	hc_iocb.handle.dif = ifDev;
	hc_iocb.get = cls;
	return vos_dev_ioctl(hUSB, &hc_iocb) == USBHOST_OK;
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

// Returns non-zero while a device is enumerated on the port.
uint8 port_enumerated(VOS_HANDLE hUSB)
{
	return usbhost_connect_state(hUSB) == PORT_STATE_ENUMERATED;
}

// Blink the LED (when nothing is in use) until the port is empty again.
void wait_unplug(VOS_HANDLE hUSB)
{
	while (port_enumerated(hUSB))
	{
		vos_delay_msecs(250);
		if(!connectedCount)
			led(OFF);
		vos_delay_msecs(250);
		led(ON);
	}
}

#define ATTACH_TRIES 5		// attach/probe attempts before giving up on a device

// Read the report descriptor and input report size of an attached HID
// device. Returns the device kind (HID Generic Desktop usage: 2 mouse,
// 4 joystick, 6 keyboard, ...) or 0 if the device is not supported.
uint8 hid_probe(VOS_HANDLE hHID, usbhost_ioctl_cb_class_t *cls, uint8 *localBuf, uint8 *reportLen)
{
	usbHostHID_ioctl_t hid_iocb;
	unsigned char status;
	uint8 deviceType;

	// A boot keyboard is switched to the boot protocol: its report is then
	// always the 8-byte layout the FPGA expects (modifiers, reserved,
	// 6 key codes), whatever its report descriptor says (report IDs,
	// NKRO bitmaps, media keys first, ...).
	if (cls->dev_subclass == 1 && cls->dev_protocol == 1)
	{
		if (hid_set_boot_protocol(hHID))
		{
#ifdef DEBUG
			message("Boot keyboard");
			message(eol);
#endif
			*reportLen = PACKET_DATA_LEN;
			return 0x06;
		}
#ifdef DEBUG
		message("SET_PROTOCOL failed, using report descriptor");
		message(eol);
#endif
	}

	// get report descriptor
	hid_iocb.descriptorType = USB_DESCRIPTOR_TYPE_REPORT;
	hid_iocb.descriptorIndex = USB_HID_DESCRIPTOR_INDEX_ZERO;
	hid_iocb.Length = REPORT_BUF_SIZE;
	hid_iocb.get.data = localBuf;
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
		message("Report descriptor:\r");
		for (i = 0; i < REPORT_BUF_SIZE; i++)
		{
			if ((i & 7) == 0)
			{
				message(eol); number((unsigned char) i); message(": ");
			}
			number((unsigned char) localBuf[i]); message(" ");
		}
		message(eol);
	}
#endif
	// check for Generic desktop and usage start
	if (localBuf[0] != 0x05 || localBuf[1] != 0x01 || localBuf[2] != 0x09)
	{
#ifdef DEBUG
		message("Unrecognized device\r\n");
#endif
		return 0;
	}
	deviceType = localBuf[3];

	// get report length (typically 8 but can be up to 64)
	hid_iocb.ioctl_code = VOS_IOCTL_USBHOSTHID_GET_IN_REPORT_SIZE;
	status = vos_dev_ioctl(hHID, &hid_iocb);
	if (status != USBHOSTHID_OK)
	{
#ifdef DEBUG
		message("Get Report Length failed - code ");
		number(status);
		message(eol);
#endif
		return 0;
	}
	// never read more than the receive buffer holds
	if (hid_iocb.Length > REPORT_BUF_SIZE)
		hid_iocb.Length = REPORT_BUF_SIZE;
	*reportLen = (uint8) hid_iocb.Length;

	return deviceType;
}

void firmware(uint8 hostId, uint8 hidId)
{
	unsigned char status;
	unsigned short num_read;
	uint8 reportLen = 0;
	uint8 deviceType;
	VOS_HANDLE hUSBHOST;
	VOS_HANDLE hUSBHOST_HID;
	usbhost_device_handle_ex ifHID;
	usbhost_ioctl_cb_class_t cls;
	uint8 * localBuf = hostId == 0 ? &buf[0] : &buf2[0];
	uint8 failures = 0;
	uint8 enumerated;

	// the host controller handle stays open for the life of the thread
	hUSBHOST = vos_dev_open(hostId);

	while (1)
	{
		// wait for enumeration to complete
		do
		{
			vos_delay_msecs(250);
			if(!connectedCount)
				led(OFF);
			vos_delay_msecs(250);
			led(ON);

#ifdef DEBUG
			message("Waiting for enumeration ");
			number(hostId);
			message(eol);
#endif
			enumerated = port_enumerated(hUSBHOST);
			if (!enumerated)
				failures = 0;	// port empty: next device gets all its tries
		} while (!enumerated);

#ifdef DEBUG
		message("Enumeration complete ");
		number(hostId);
		message(eol);
#endif

		hUSBHOST_HID = hid_attach(hUSBHOST, hidId, &ifHID);
		if (hUSBHOST_HID == NULL)
		{
#ifdef DEBUG
			message("No HID device found");
			message(eol);
#endif
			deviceType = 0;
		}
		else
		{
			get_class_info(hUSBHOST, ifHID, &cls);
#ifdef DEBUG
			message("Interface class/subclass/protocol ");
			number(cls.dev_class); message(" ");
			number(cls.dev_subclass); message(" ");
			number(cls.dev_protocol);
			message(eol);
#endif
			deviceType = hid_probe(hUSBHOST_HID, &cls, localBuf, &reportLen);
			if (deviceType == 0)
				HID_detach(hUSBHOST_HID);
		}

		if (deviceType == 0)
		{
			// retry a few times (transient errors right after power-up),
			// then leave the device alone until it is unplugged
			if (++failures < ATTACH_TRIES)
			{
				vos_delay_msecs(1000);
				continue;
			}
			wait_unplug(hUSBHOST);
			failures = 0;
			continue;
		}
		failures = 0;

		connectedCount++;
		led(ON);

		while (1)
		{
			status = vos_dev_read(hUSBHOST_HID, localBuf, (uint16)reportLen, &num_read);
			if (status != USBHOSTHID_OK)
			{
#ifdef DEBUG
				message("USB Read Failed - code ");
				number(status);
				message(eol);
#endif
				break;
			}
			send_packet(hostId, deviceType, localBuf, num_read);
		}

#ifdef DEBUG
		message("Disconnected ");
		number(hostId);
		message(eol);
#endif
		connectedCount--;
		if(!connectedCount)
			led(OFF);

		// detach and close the HID driver; if the device is still plugged
		// in (read error), the next loop re-attaches it
		HID_detach(hUSBHOST_HID);
	}
}
