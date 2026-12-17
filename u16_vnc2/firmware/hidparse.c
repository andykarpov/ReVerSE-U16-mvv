// Minimal HID report descriptor parser and report translator; see hidparse.h.

#include "hidparse.h"

#define HP_MAX_USAGES 8
#define HP_MAX_IDS 8
#define HP_NONE 0xFF		// no current function (no signed char needed)

// item tags (prefix byte with the size bits cleared)
#define IT_INPUT 0x80
#define IT_COLLECTION 0xA0
#define IT_END_COLLECTION 0xC0
#define IT_USAGE_PAGE 0x04
#define IT_LOGICAL_MIN 0x14
#define IT_LOGICAL_MAX 0x24
#define IT_REPORT_SIZE 0x74
#define IT_REPORT_ID 0x84
#define IT_REPORT_COUNT 0x94
#define IT_USAGE 0x08
#define IT_USAGE_MIN 0x18
#define IT_USAGE_MAX 0x28

typedef struct _hp_state_t
{
	uint16 page;
	uint8 rsize;
	uint16 rcount;
	uint8 rid;
	int32 lmin;
	int32 lmax;
	uint32 lmaxRaw;
	uint8 lmaxSize;
	// locals
	uint16 usage[HP_MAX_USAGES];
	uint16 upage[HP_MAX_USAGES];
	uint8 nusage;
	uint16 umin;
	uint16 umax;
	uint16 uminPage;
	uint8 hasRange;
	// input bit offset per report ID
	uint8 ids[HP_MAX_IDS];
	uint16 bits[HP_MAX_IDS];
	uint8 nids;
} hp_state_t;

static void clear_locals(hp_state_t *st)
{
	st->nusage = 0;
	st->hasRange = 0;
	st->umin = 0;
	st->umax = 0;
}

static uint16 *bit_offset(hp_state_t *st)
{
	uint8 i;

	for (i = 0; i < st->nids; i++)
	{
		if (st->ids[i] == st->rid)
			return (st->bits + i);
	}
	if (st->nids == HP_MAX_IDS)
		return (st->bits + HP_MAX_IDS - 1);
	st->ids[st->nids] = st->rid;
	st->bits[st->nids] = 0;
	st->nids++;
	return (st->bits + st->nids - 1);
}

static void set_field(hp_field_t *f, hp_state_t *st, uint16 off)
{
	f->off = off;
	f->size = st->rsize;
	f->count = 1;
	f->lmin = st->lmin;
	f->lmax = st->lmax;
}

// one element of a variable input item
static void variable_element(hp_func_t *fn, hp_state_t *st, uint16 page, uint16 usage, uint16 off)
{
	hp_field_t *f;

	if (page == 0x01)
	{
		// last X/Y wins: DragonRise pads label all five axes X, X, X, X, Y
		if (usage == 0x30)
			set_field((fn->f + HP_X), st, off);
		else if (usage == 0x31)
			set_field((fn->f + HP_Y), st, off);
		else if (usage == 0x38)
		{
			if (fn->f[HP_WHEEL].size == 0)
				set_field((fn->f + HP_WHEEL), st, off);
		}
		else if (usage == 0x39)
		{
			if (fn->f[HP_HAT].size == 0)
				set_field((fn->f + HP_HAT), st, off);
		}
	}
	else if (page == 0x09)
	{
		f = (fn->f + HP_BTN);
		if (st->rsize != 1)
			return;
		if (f->size == 0)
		{
			set_field(f, st, off);
			f->count = 1;
		}
		else if (off == f->off + f->count && f->count < 16)
			f->count++;
	}
	else if (page == 0x07)
	{
		if (st->rsize != 1)
			return;
		if (usage >= 0xE0 && usage <= 0xE7)
		{
			if (usage == 0xE0)
				set_field((fn->f + HP_MODS), st, off);
			return;
		}
		f = (fn->f + HP_KBITS);
		if (f->size == 0)
		{
			set_field(f, st, off);
			f->count = 1;
			f->umin = (uint8) usage;
		}
		else if (off == f->off + f->count && f->count < 240)
			f->count++;
	}
}

static void input_item(hp_dev_t *dev, uint8 cur, hp_state_t *st, uint8 flags)
{
	hp_func_t *fn;
	uint16 *pos = bit_offset(st);
	uint16 i, usage, page, off;

	if (cur != HP_NONE)
	{
		fn = (dev->fn + cur);
		if (!fn->ridSet)
		{
			fn->rid = st->rid;
			fn->ridSet = 1;
		}
		// fields of other reports in the same collection are not followed
		if (fn->rid == st->rid && (flags & 1) == 0)
		{
			if (flags & 2)
			{
				// variable: one usage per element
				for (i = 0; i < st->rcount && i < 256; i++)
				{
					page = st->page;
					if (st->hasRange)
					{
						usage = st->umin + i;
						if (usage > st->umax)
							usage = st->umax;
						if (st->uminPage)
							page = st->uminPage;
					}
					else if (st->nusage)
					{
						if (i < st->nusage)
						{
							usage = st->usage[i];
							if (st->upage[i])
								page = st->upage[i];
						}
						else
						{
							usage = st->usage[st->nusage - 1];
							if (st->upage[st->nusage - 1])
								page = st->upage[st->nusage - 1];
						}
					}
					else
						break;
					off = *pos + i * st->rsize;
					variable_element(fn, st, page, usage, off);
				}
			}
			else
			{
				// array: keyboard key codes
				page = st->page;
				if (st->hasRange && st->uminPage)
					page = st->uminPage;
				if (page == 0x07 && fn->f[HP_KEYS].size == 0 && st->rsize >= 8)
				{
					set_field((fn->f + HP_KEYS), st, *pos);
					fn->f[HP_KEYS].count = (st->rcount > 16) ? 16 : (uint8) st->rcount;
				}
			}
		}
	}
	*pos += st->rsize * st->rcount;
}

uint8 hp_parse(uint8 *desc, uint16 len, hp_dev_t *dev)
{
	hp_state_t st;
	uint16 i = 0;
	uint8 b, size, tag, depth = 0;
	uint32 data;
	int32 sdata;
	uint8 cur = HP_NONE;
	uint8 kind;

	// the compiler for VNC2 has no memset in scope here
	{
		uint8 *p = (uint8 *) dev;
		uint16 n;
		for (n = 0; n < sizeof(hp_dev_t); n++)
			p[n] = 0;
		p = (uint8 *) &st;
		for (n = 0; n < sizeof(hp_state_t); n++)
			p[n] = 0;
	}
	st.page = 0;

	while (i < len)
	{
		b = desc[i];
		if (b == 0xFE)
		{
			// long item
			if (i + 1 >= len)
				break;
			i += 3 + desc[i + 1];
			continue;
		}
		size = b & 3;
		if (size == 3)
			size = 4;
		tag = b & 0xFC;
		if (i + 1 + size > len)
			break;
		data = 0;
		if (size >= 1)
			data = desc[i + 1];
		if (size >= 2)
			data |= ((uint32) desc[i + 2]) << 8;
		if (size == 4)
		{
			data |= ((uint32) desc[i + 3]) << 16;
			data |= ((uint32) desc[i + 4]) << 24;
		}
		// sign-extended value
		sdata = (int32) data;
		if (size == 1 && (data & 0x80))
			sdata = (int32) data - 0x100;
		if (size == 2 && (data & 0x8000))
			sdata = (int32) data - 0x10000;
		i += 1 + size;

		switch (tag)
		{
		case IT_USAGE_PAGE:
			st.page = (uint16) data;
			break;
		case IT_LOGICAL_MIN:
			st.lmin = sdata;
			break;
		case IT_LOGICAL_MAX:
			st.lmax = sdata;
			st.lmaxRaw = data;
			break;
		case IT_REPORT_SIZE:
			st.rsize = (data > 32) ? 32 : (uint8) data;
			break;
		case IT_REPORT_COUNT:
			st.rcount = (uint16) data;
			break;
		case IT_REPORT_ID:
			st.rid = (uint8) data;
			dev->hasIds = 1;
			break;
		case IT_USAGE:
			if (st.nusage < HP_MAX_USAGES)
			{
				st.usage[st.nusage] = (uint16) data;
				st.upage[st.nusage] = (size == 4) ? (uint16)(data >> 16) : 0;
				st.nusage++;
			}
			break;
		case IT_USAGE_MIN:
			st.umin = (uint16) data;
			st.uminPage = (size == 4) ? (uint16)(data >> 16) : 0;
			st.hasRange = 1;
			break;
		case IT_USAGE_MAX:
			st.umax = (uint16) data;
			st.hasRange = 1;
			break;
		case IT_COLLECTION:
			if (depth == 0 && data == 1 && st.nusage > 0)
			{
				// top level application collection: what kind of device?
				kind = 0;
				if (st.page == 0x01 || st.upage[0] == 0x01)
				{
					if (st.usage[0] == 0x02)
						kind = HP_MOUSE;
					else if (st.usage[0] == 0x04 || st.usage[0] == 0x05)
						kind = HP_JOYSTICK;
					else if (st.usage[0] == 0x06 || st.usage[0] == 0x07)
						kind = HP_KEYBOARD;
				}
				cur = HP_NONE;
				if (kind && dev->nfunc < HP_MAX_FUNCS)
				{
					cur = dev->nfunc;
					dev->fn[dev->nfunc].kind = kind;
					dev->nfunc++;
				}
			}
			depth++;
			clear_locals(&st);
			break;
		case IT_END_COLLECTION:
			if (depth)
				depth--;
			if (depth == 0)
				cur = HP_NONE;
			clear_locals(&st);
			break;
		case IT_INPUT:
			// a non-negative minimum means an unsigned maximum
			if (st.lmin >= 0)
				st.lmax = (int32) st.lmaxRaw;
			input_item(dev, cur, &st, (uint8) data);
			clear_locals(&st);
			break;
		default:
			// output, feature: no input offset; other main items clear locals
			if ((tag & 0x0C) == 0)
				clear_locals(&st);
			break;
		}
	}

	// keep only functions that have something useful
	{
		uint8 n, k = 0;
		hp_func_t *fn;
		for (n = 0; n < dev->nfunc; n++)
		{
			fn = (dev->fn + n);
			if (fn->kind == HP_MOUSE && fn->f[HP_X].size == 0)
				continue;
			if (fn->kind == HP_KEYBOARD && fn->f[HP_KEYS].size == 0 && fn->f[HP_KBITS].size == 0)
				continue;
			if (fn->kind == HP_JOYSTICK && fn->f[HP_X].size == 0 && fn->f[HP_HAT].size == 0 && fn->f[HP_BTN].size == 0)
				continue;
			if (k != n)
			{
				// byte copy: no struct assignment for the VNC2 compiler
				uint8 *dst = (uint8 *)(dev->fn + k);
				uint8 *src = (uint8 *) fn;
				uint16 m;
				for (m = 0; m < sizeof(hp_func_t); m++)
					dst[m] = src[m];
			}
			k++;
		}
		dev->nfunc = k;
	}
	return dev->nfunc;
}

// Read size bits at bit offset off (little endian). Missing bits read 0.
static uint32 get_bits(uint8 *rep, uint16 len, uint16 off, uint8 size)
{
	uint32 v = 0;
	uint8 i;
	uint16 bit;

	for (i = 0; i < size && i < 32; i++)
	{
		bit = off + i;
		if ((bit >> 3) >= len)
			break;
		if (rep[bit >> 3] & (1 << (bit & 7)))
			v |= ((uint32) 1) << i;
	}
	return v;
}

static int32 get_value(hp_field_t *f, uint8 *rep, uint16 len)
{
	uint32 v = get_bits(rep, len, f->off, f->size);

	// signed field: sign-extend
	if (f->lmin < 0 && f->size < 32 && (v & (((uint32) 1) << (f->size - 1))))
		v |= ~((((uint32) 1) << f->size) - 1);
	return (int32) v;
}

static uint8 clamp8(int32 v)
{
	if (v > 127)
		v = 127;
	if (v < -127)
		v = -127;
	return (uint8)(v & 0xFF);
}

// absolute axis -> 00 (low), 7F (centre), FF (high)
static uint8 axis_dir(hp_field_t *f, uint8 *rep, uint16 len)
{
	int32 v, range, n;

	if (f->size == 0)
		return 0x7F;
	v = get_value(f, rep, len);
	range = f->lmax - f->lmin;
	if (range <= 0)
		return 0x7F;
	n = v - f->lmin;
	// lower and upper quarter of the range
	if (n < range / 4)
		return 0x00;
	if (n > range - range / 4)
		return 0xFF;
	return 0x7F;
}

static void add_key(uint8 *out, uint8 *nkeys, uint32 code)
{
	if (code >= 0xE0 && code <= 0xE7)
	{
		out[0] |= (uint8)(1 << (code - 0xE0));
		return;
	}
	if (code == 0 || *nkeys >= 6)
		return;
	out[2 + *nkeys] = (uint8) code;
	(*nkeys)++;
}

uint8 hp_translate(hp_dev_t *dev, uint8 *rep, uint16 len, uint8 *out, uint8 *kind)
{
	hp_func_t *fn = 0;
	hp_field_t *f;
	uint8 n, nkeys = 0;
	uint32 b;
	int32 h;

	if (dev->hasIds)
	{
		if (len < 1)
			return 0;
		for (n = 0; n < dev->nfunc; n++)
		{
			if (dev->fn[n].rid == rep[0])
			{
				fn = (dev->fn + n);
				break;
			}
		}
		rep++;
		len--;
	}
	else if (dev->nfunc)
		fn = (dev->fn + 0);
	if (fn == 0)
		return 0;

	for (n = 0; n < 8; n++)
		out[n] = 0;
	*kind = fn->kind;

	if (fn->kind == HP_MOUSE)
	{
		f = (fn->f + HP_BTN);
		if (f->size)
			out[0] = (uint8) get_bits(rep, len, f->off, (f->count > 8) ? 8 : f->count);
		out[1] = clamp8(get_value((fn->f + HP_X), rep, len));
		if (fn->f[HP_Y].size)
			out[2] = clamp8(get_value((fn->f + HP_Y), rep, len));
		if (fn->f[HP_WHEEL].size)
			out[3] = clamp8(get_value((fn->f + HP_WHEEL), rep, len));
	}
	else if (fn->kind == HP_KEYBOARD)
	{
		f = (fn->f + HP_MODS);
		if (f->size)
			out[0] = (uint8) get_bits(rep, len, f->off, 8);
		f = (fn->f + HP_KEYS);
		if (f->size)
		{
			for (n = 0; n < f->count; n++)
				add_key(out, &nkeys, get_bits(rep, len, f->off + n * f->size, (f->size > 8) ? 8 : f->size));
		}
		f = (fn->f + HP_KBITS);
		if (f->size)
		{
			for (n = 0; n < f->count; n++)
			{
				if (get_bits(rep, len, f->off + n, 1))
					add_key(out, &nkeys, (uint32) f->umin + n);
			}
		}
	}
	else
	{
		out[0] = 0x7F;
		out[1] = 0x7F;
		out[2] = 0x7F;
		out[3] = axis_dir((fn->f + HP_X), rep, len);
		out[4] = axis_dir((fn->f + HP_Y), rep, len);
		// hat switch (d-pad): 0 up, then clockwise in 45 degree steps
		f = (fn->f + HP_HAT);
		if (f->size)
		{
			h = get_value(f, rep, len) - f->lmin;
			if (h >= 0 && h <= 7)
			{
				if (h == 7 || h <= 1)
					out[4] = 0x00;
				if (h >= 3 && h <= 5)
					out[4] = 0xFF;
				if (h >= 1 && h <= 3)
					out[3] = 0xFF;
				if (h >= 5 && h <= 7)
					out[3] = 0x00;
			}
		}
		b = 0;
		f = (fn->f + HP_BTN);
		if (f->size)
			b = get_bits(rep, len, f->off, (f->count > 12) ? 12 : f->count);
		out[5] = (uint8)(((b & 0x0F) << 4) | 0x0F);
		out[6] = (uint8)(b >> 4);
	}
	return 1;
}
