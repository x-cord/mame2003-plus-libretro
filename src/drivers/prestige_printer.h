/***************************************************************************

    Super Note Club Printer (Bandai; a VTech thermal printer)

    Centronics interface, as driven by the base unit ROM at 0x17c00-0x17f4d:
        port 0x20   data, output (0x22 = 0xff is its direction register).
                    Read once at boot: the firmware's print function does
                    nothing if bit 7 was set.
        port 0x21   bit 6 out: /STROBE, bit 7 in: BUSY (0x23 = 0x40 is its
                    direction register)
    The firmware waits for BUSY low, writes the data, lowers /STROBE, waits
    for BUSY high and raises /STROBE. While paper is printed BUSY stays high.

    Commands sent by the firmware (ESC/P style):
        1b 40               initialize, before the first printout only
        1b 2a 40 nl nh ...  bit image in mode 0x40: n cells of 8 bytes. A cell
                            is 4 dots wide and 8 lines high, a byte per line
                            with two bits per dot. 0 is the paper; the
                            firmware sends the darkest LCD colour as 3.
    The screen is ten of these images with 40 cells. No line or form feed is
    sent, so an image advances the paper by itself.

    Assumptions: the head is as wide as the LCD (a line of the printer's own
    text has 25 characters of 6 dots), the high bit of a dot is the more
    significant one, the time to print a line, and that a printout ends when
    no more data arrives. The printer's text mode needs its undumped font and
    is not emulated; the firmware's text routine has no callers.

***************************************************************************/

#define PRESTIGE_PRINTER_WIDTH     160
#define PRESTIGE_PRINTER_ROWBYTES  (PRESTIGE_PRINTER_WIDTH / 4)
#define PRESTIGE_PRINTER_BAND      8
#define PRESTIGE_PRINTER_SCREEN    80
#define PRESTIGE_PRINTER_MAXHEIGHT (PRESTIGE_PRINTER_SCREEN * 16)
#define PRESTIGE_PRINTER_LINE_TIME TIME_IN_MSEC(25)
#define PRESTIGE_PRINTER_CUT_TIME  TIME_IN_MSEC(750)

static struct
{
	mame_timer *timer;
	UINT8 data;			/* port 0x20 */
	UINT8 control;		/* port 0x21 */
	int command;		/* bytes of the current command received */
	int cells;			/* cells of the current image */
	int received;		/* bytes of the current image received */
	int feeding;		/* received lines the head has yet to print */
	int rows;			/* printed lines */
	unsigned sequence;
	UINT8 pixels[PRESTIGE_PRINTER_ROWBYTES * PRESTIGE_PRINTER_MAXHEIGHT];
} prestige_printer;

/* Write the printout, 0 to 255, for the frontend to pick up and delete. */
static void prestige_printer_cut(void)
{
	char path[64], temp[80];
	UINT8 line[PRESTIGE_PRINTER_WIDTH];
	FILE *file;
	int x, y, ok;

	if (prestige_printer.rows)
	{
		sprintf(path, "/tmp/snotec-print-%08u.pgm", ++prestige_printer.sequence);
		sprintf(temp, "%s.tmp", path);
		file = fopen(temp, "wb");
		if (file)
		{
			ok = fprintf(file, "P5\n%d %d\n255\n", PRESTIGE_PRINTER_WIDTH, prestige_printer.rows) > 0;
			for (y = 0; y < prestige_printer.rows && ok; y++)
			{
				for (x = 0; x < PRESTIGE_PRINTER_WIDTH; x++)
				{
					UINT8 dots = prestige_printer.pixels[y * PRESTIGE_PRINTER_ROWBYTES + x / 4];
					line[x] = 255 - 85 * ((dots >> (6 - 2 * (x & 3))) & 3);
				}
				ok = fwrite(line, 1, sizeof(line), file) == sizeof(line);
			}
			if (fclose(file)) ok = 0;
			if (ok) rename(temp, path);
			else remove(temp);
		}
	}
	prestige_printer.rows = 0;
}

static void prestige_printer_tick(int param)
{
	if (!prestige_printer.feeding)
	{
		/* idle, or an image was abandoned */
		prestige_printer.command = 0;
		prestige_printer_cut();
		return;
	}
	prestige_printer.rows++;
	prestige_printer.feeding--;
	timer_adjust(prestige_printer.timer, prestige_printer.feeding ?
		PRESTIGE_PRINTER_LINE_TIME : PRESTIGE_PRINTER_CUT_TIME, 0, 0);
}

static void prestige_printer_byte(UINT8 data)
{
	switch (prestige_printer.command)
	{
		case 0:
			if (data == 0x1b) prestige_printer.command = 1;
			break;

		case 1:
			prestige_printer.command = data == 0x2a ? 2 : 0;
			break;

		case 2:
			prestige_printer.command = data == 0x40 ? 3 : 0;
			break;

		case 3:
			prestige_printer.cells = data;
			prestige_printer.command = 4;
			break;

		case 4:
			prestige_printer.cells |= data << 8;
			prestige_printer.received = 0;
			prestige_printer.command = prestige_printer.cells ? 5 : 0;
			if (prestige_printer.rows + PRESTIGE_PRINTER_BAND > PRESTIGE_PRINTER_MAXHEIGHT)
				prestige_printer_cut();
			memset(prestige_printer.pixels + prestige_printer.rows * PRESTIGE_PRINTER_ROWBYTES,
				0, PRESTIGE_PRINTER_BAND * PRESTIGE_PRINTER_ROWBYTES);
			timer_adjust(prestige_printer.timer, PRESTIGE_PRINTER_CUT_TIME, 0, 0);
			break;

		case 5:
		{
			int cell = prestige_printer.received / PRESTIGE_PRINTER_BAND;
			int line = prestige_printer.rows + prestige_printer.received % PRESTIGE_PRINTER_BAND;

			if (cell < PRESTIGE_PRINTER_ROWBYTES)
				prestige_printer.pixels[line * PRESTIGE_PRINTER_ROWBYTES + cell] = data;
			if (++prestige_printer.received < prestige_printer.cells * PRESTIGE_PRINTER_BAND)
				break;
			prestige_printer.command = 0;
			prestige_printer.feeding = PRESTIGE_PRINTER_BAND;
			timer_adjust(prestige_printer.timer, PRESTIGE_PRINTER_LINE_TIME, 0, 0);
			break;
		}
	}
}

static READ_HANDLER( prestige_printer_data_r )
{
	return 0x7f;
}

static WRITE_HANDLER( prestige_printer_data_w )
{
	prestige_printer.data = data;
}

static READ_HANDLER( prestige_printer_control_r )
{
	int busy = !(prestige_printer.control & 0x40) || prestige_printer.feeding;

	return (prestige_printer.control & 0x40) | (busy ? 0x80 : 0);
}

static WRITE_HANDLER( prestige_printer_control_w )
{
	int strobe = (prestige_printer.control & 0x40) && !(data & 0x40);

	prestige_printer.control = data;
	if (strobe && !prestige_printer.feeding)
		prestige_printer_byte(prestige_printer.data);
}

/* The state of the printer is not part of save states: paper that has been
   printed cannot be undone, and an interrupted image is dropped. */
static void prestige_printer_reset(void)
{
	timer_adjust(prestige_printer.timer, TIME_NEVER, 0, 0);
	prestige_printer.control = 0x40;
	prestige_printer.command = 0;
	prestige_printer.feeding = 0;
	prestige_printer.rows = 0;
}

static void prestige_printer_init(void)
{
	prestige_printer.timer = timer_alloc(prestige_printer_tick);
	prestige_printer_reset();
}

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
EMSCRIPTEN_KEEPALIVE int prestige_printer_rows(void) { return prestige_printer.rows; }
EMSCRIPTEN_KEEPALIVE const unsigned char *prestige_printer_pixels(void) { return prestige_printer.pixels; }
/* The paper ends after a whole number of screens. */
EMSCRIPTEN_KEEPALIVE int prestige_printer_height(void)
{
	int screens = (prestige_printer.rows + prestige_printer.feeding +
		PRESTIGE_PRINTER_SCREEN - 1) / PRESTIGE_PRINTER_SCREEN;
	return (screens ? screens : 1) * PRESTIGE_PRINTER_SCREEN;
}
#endif
