/* On-screen keyboard for menu text fields (player name, hostname, server
 * address, port). Geometry is in the logical 320x200 menu canvas, so the
 * desktop mouse and the VR laser hit the same keys. */
#ifndef TEXT_KEYBOARD_H
#define TEXT_KEYBOARD_H

#define TEXT_KEYBOARD_COLS		 10
#define TEXT_KEYBOARD_CHAR_KEYS	 40
#define TEXT_KEYBOARD_ROWS		 5 /* four character rows and the wide row */

enum
{
	TEXT_KEYBOARD_SHIFT = TEXT_KEYBOARD_CHAR_KEYS,
	TEXT_KEYBOARD_SPACE,
	TEXT_KEYBOARD_BACKSPACE,
	TEXT_KEYBOARD_CLEAR,
	TEXT_KEYBOARD_DONE,
	TEXT_KEYBOARD_KEY_COUNT
};

/* Unshifted and shifted characters of the 40 character keys, row by row.
 * Lower case by default; ':' and '.' for addresses and ports. No quote
 * characters: names are passed to the console quoted. */
static const char text_keyboard_lower[TEXT_KEYBOARD_CHAR_KEYS + 1] = "1234567890qwertyuiopasdfghjkl:zxcvbnm.-_";
static const char text_keyboard_upper[TEXT_KEYBOARD_CHAR_KEYS + 1] = "!@#$%^&*()QWERTYUIOPASDFGHJKL;ZXCVBNM,/+";

typedef struct
{
	int x, y, w, h;
} text_keyboard_rect_t;

static inline text_keyboard_rect_t TextKeyboard_KeyRect (int key)
{
	text_keyboard_rect_t r = {10 + (key % TEXT_KEYBOARD_COLS) * 30, 52 + (key / TEXT_KEYBOARD_COLS) * 24, 28, 22};
	if (key >= TEXT_KEYBOARD_CHAR_KEYS)
	{
		r.x = 10 + (key - TEXT_KEYBOARD_CHAR_KEYS) * 60;
		r.y = 152;
		r.w = 56;
	}
	return r;
}

static inline int TextKeyboard_Contains (text_keyboard_rect_t r, int x, int y)
{
	return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/* Key under a canvas point, or -1. */
static inline int TextKeyboard_KeyAt (int x, int y)
{
	for (int key = 0; key < TEXT_KEYBOARD_KEY_COUNT; ++key)
		if (TextKeyboard_Contains (TextKeyboard_KeyRect (key), x, y))
			return key;
	return -1;
}

/* Character a key types (0 for the wide keys). */
static inline char TextKeyboard_Char (int key, int shift)
{
	if (key < 0 || key >= TEXT_KEYBOARD_CHAR_KEYS)
		return key == TEXT_KEYBOARD_SPACE ? ' ' : 0;
	return shift ? text_keyboard_upper[key] : text_keyboard_lower[key];
}

/* Left/right wrap within the keyboard's key order. */
static inline int TextKeyboard_KeyHorizontal (int key, int direction)
{
	return (key + TEXT_KEYBOARD_KEY_COUNT + direction) % TEXT_KEYBOARD_KEY_COUNT;
}

/* Up/down to the nearest key (by centre) in the next row, wrapping. */
static inline int TextKeyboard_KeyVertical (int key, int direction)
{
	const text_keyboard_rect_t current = TextKeyboard_KeyRect (key);
	const int row = (key / TEXT_KEYBOARD_COLS + TEXT_KEYBOARD_ROWS + direction) % TEXT_KEYBOARD_ROWS;
	const int first = row * TEXT_KEYBOARD_COLS;
	int best = first, distance = 1000;
	for (int i = first; i < first + TEXT_KEYBOARD_COLS && i < TEXT_KEYBOARD_KEY_COUNT; i++)
	{
		const text_keyboard_rect_t candidate = TextKeyboard_KeyRect (i);
		int dx = candidate.x + candidate.w / 2 - current.x - current.w / 2;
		if (dx < 0)
			dx = -dx;
		if (dx < distance)
		{
			distance = dx;
			best = i;
		}
	}
	return best;
}

#endif
