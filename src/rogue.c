/*
 *  DESCENT TO RING 0 - a roguelike that lives in the GRUB bootloader.
 *
 *  Registers a `rogue` command. It returns success only if the player takes
 *  the stairs on the last level, so a grub.cfg can gate booting on it:
 *
 *      insmod rogue
 *      if rogue; then linux /boot/vmlinuz ...; boot; fi
 *
 *  Copyright (c) 2026 Alexander Sadovsky. MIT license; see LICENSE.
 */

#include <grub/dl.h>
#include <grub/command.h>
#include <grub/term.h>
#include <grub/misc.h>
#include <grub/time.h>
#include <grub/env.h>
#include <grub/err.h>
#include <grub/i18n.h>

/* GRUB only loads modules that declare a GPL-compatible license here. This
   source is MIT (which is GPL-compatible); a built rogue.mod links against
   GRUB and is distributed under GPLv3+ like GRUB itself. */
GRUB_MOD_LICENSE ("GPLv3+");

/* Screen layout. Fits the 80x24 of a serial terminal and the 80x25 of VGA
   text mode; the last column is never written, to stay clear of autowrap. */
#define COLS      78
#define ROWS      23
#define MAPW      78
#define MAPH      20
#define MAP_Y0    1
#define ROW_MSG   0
#define ROW_STAT  21
#define ROW_HELP  22

#define A_HILITE  0x80		/* Reverse video on terminals without color. */
#define A_TEXT    0x07
#define A_DIM     0x08
#define A_BRIGHT  0x0f

enum { T_WALL, T_FLOOR, T_STAIRS };
enum { I_POTION, I_SCROLL, I_WEAPON, I_ARMOR };
enum { R_PLAYING, R_WON, R_DIED, R_FLED };

#define MAX_ROOMS 9
#define MAX_MON   40
#define MAX_ITEM  16
#define MAX_DEPTH 26

struct mtype
{
  char glyph;
  grub_uint8_t color;
  const char *name;
  int hp, atk, xp, mindepth;
  int speed;			/* 0: every other turn, 1: normal, 2: twice. */
};

#define M_BOSS 8
static const struct mtype mtypes[] = {
  {'b', 0x0a, "bit rot", 5, 3, 2, 1, 1},
  {'z', 0x02, "zombie process", 10, 4, 3, 1, 0},
  {'o', 0x0d, "orphaned inode", 10, 4, 4, 2, 1},
  {'s', 0x0c, "segfault", 13, 6, 6, 2, 1},
  {'r', 0x0e, "race condition", 10, 5, 7, 3, 2},
  {'d', 0x09, "deadlock", 22, 5, 8, 3, 1},
  {'B', 0x06, "bad sector", 28, 8, 11, 4, 1},
  {'O', 0x0c, "OOM killer", 34, 10, 15, 5, 1},
  {'P', 0x4f, "KERNEL PANIC", 80, 13, 40, 99, 1},
};

static const char *const level_names[5] = {
  "MBR", "core.img", "/boot/grub", "initramfs", "vmlinuz"
};

static const char *const level_intros[5] = {
  "Sector 0. 446 bytes of code, and something moving in the partition table.",
  "core.img. Cramped corridors between sector 1 and the first partition.",
  "/boot/grub. Modules hang from the ceiling like bats.",
  "The initramfs. Everything here is temporary, including you.",
  "vmlinuz. Somewhere on this level is the kernel entry point.",
};

struct room { int x, y, w, h; };
struct mon { int x, y, type, hp, awake, alive; };
struct item { int x, y, kind, alive, seen; };

static grub_uint8_t map[MAPH][MAPW];
static grub_uint8_t explored[MAPH][MAPW];
static grub_uint8_t visible[MAPH][MAPW];
static struct room rooms[MAX_ROOMS];
static int nrooms;
static struct mon mons[MAX_MON];
static int nmons;
static struct item items[MAX_ITEM];
static int nitems;

static struct
{
  int x, y, hp, maxhp, level, xp, weapon, armor, potions, scrolls;
  int turns, kills;
} pl;

static int depth, max_depth, result;
static const char *killer;
static char msg[COLS + 1];

/* What we want on screen, and what we believe is there. */
static char buf_ch[ROWS][COLS], scr_ch[ROWS][COLS];
static grub_uint8_t buf_at[ROWS][COLS], scr_at[ROWS][COLS];

/* ---- Random numbers ---------------------------------------------------- */

static grub_uint32_t rng_state;

static grub_uint32_t
rnd (void)
{
  grub_uint32_t x = rng_state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  rng_state = x;
  return x;
}

static int
rn (int n)
{
  return (int) ((rnd () >> 4) % (grub_uint32_t) n);
}

static int
rr (int lo, int hi)
{
  return lo + rn (hi - lo + 1);
}

/* ---- Screen ------------------------------------------------------------ */

static void
emit (int x, int y, grub_uint8_t at, const char *s)
{
  struct grub_term_output *term;
  struct grub_term_coordinate pos;

  pos.x = x;
  pos.y = y;
  if (at & A_HILITE)
    grub_term_highlight_color = at & 0x7f;
  else
    grub_term_normal_color = at;
  FOR_ACTIVE_TERM_OUTPUTS (term)
  {
    grub_term_gotoxy (term, pos);
    grub_term_setcolorstate (term, (at & A_HILITE)
			     ? GRUB_TERM_COLOR_HIGHLIGHT
			     : GRUB_TERM_COLOR_NORMAL);
  }
  grub_xputs (s);
}

static void
screen_reset (void)
{
  struct grub_term_output *term;

  grub_term_normal_color = A_TEXT;
  FOR_ACTIVE_TERM_OUTPUTS (term)
    grub_term_setcolorstate (term, GRUB_TERM_COLOR_NORMAL);
  grub_cls ();
  grub_memset (scr_ch, ' ', sizeof (scr_ch));
  grub_memset (scr_at, A_TEXT, sizeof (scr_at));
}

static void
buf_clear (void)
{
  grub_memset (buf_ch, ' ', sizeof (buf_ch));
  grub_memset (buf_at, A_TEXT, sizeof (buf_at));
}

static void
put_str (int y, int x, grub_uint8_t at, const char *s)
{
  for (; *s && x < COLS; s++, x++)
    {
      buf_ch[y][x] = *s;
      buf_at[y][x] = at;
    }
}

static void
put_center (int y, grub_uint8_t at, const char *s)
{
  int len = (int) grub_strlen (s);
  put_str (y, len < COLS ? (COLS - len) / 2 : 0, at, s);
}

static void
flush (void)
{
  struct grub_term_output *term;
  struct grub_term_coordinate park;
  char run[COLS + 1];
  int x, y;

  for (y = 0; y < ROWS; y++)
    for (x = 0; x < COLS;)
      {
	int x0 = x, n = 0;
	grub_uint8_t at = buf_at[y][x];

	if (buf_ch[y][x] == scr_ch[y][x] && buf_at[y][x] == scr_at[y][x])
	  {
	    x++;
	    continue;
	  }
	while (x < COLS && buf_at[y][x] == at
	       && (buf_ch[y][x] != scr_ch[y][x] || buf_at[y][x] != scr_at[y][x]))
	  {
	    run[n++] = buf_ch[y][x];
	    scr_ch[y][x] = buf_ch[y][x];
	    scr_at[y][x] = at;
	    x++;
	  }
	run[n] = 0;
	emit (x0, y, at, run);
      }

  park.x = 0;
  park.y = ROWS;
  grub_term_normal_color = A_TEXT;
  FOR_ACTIVE_TERM_OUTPUTS (term)
  {
    grub_term_setcolorstate (term, GRUB_TERM_COLOR_NORMAL);
    grub_term_gotoxy (term, park);
  }
  grub_refresh ();
}

static void say (const char *fmt, ...) __attribute__ ((format (__printf__, 1, 2)));

/* Append to this turn's message line. */
static void
say (const char *fmt, ...)
{
  va_list ap;
  grub_size_t len = grub_strlen (msg);

  if (len && len < sizeof (msg) - 1)
    msg[len++] = ' ';
  if (len >= sizeof (msg) - 1)
    return;
  va_start (ap, fmt);
  grub_vsnprintf (msg + len, sizeof (msg) - len, fmt, ap);
  va_end (ap);
}

/* ---- Dungeon ----------------------------------------------------------- */

static int
theme (void)
{
  int i = 4 - (max_depth - depth);
  return i < 0 ? 0 : i;
}

static int
mon_at (int x, int y)
{
  int i;
  for (i = 0; i < nmons; i++)
    if (mons[i].alive && mons[i].x == x && mons[i].y == y)
      return i;
  return -1;
}

static int
item_at (int x, int y)
{
  int i;
  for (i = 0; i < nitems; i++)
    if (items[i].alive && items[i].x == x && items[i].y == y)
      return i;
  return -1;
}

static void
carve (int x, int y)
{
  if (x > 0 && x < MAPW - 1 && y > 0 && y < MAPH - 1)
    map[y][x] = T_FLOOR;
}

static void
corridor (int x1, int y1, int x2, int y2)
{
  int x = x1, y = y1;

  if (rn (2))
    {
      for (; x != x2; x += (x2 > x) ? 1 : -1)
	carve (x, y);
      for (; y != y2; y += (y2 > y) ? 1 : -1)
	carve (x, y);
    }
  else
    {
      for (; y != y2; y += (y2 > y) ? 1 : -1)
	carve (x, y);
      for (; x != x2; x += (x2 > x) ? 1 : -1)
	carve (x, y);
    }
  carve (x2, y2);
}

/* A free floor cell, away from the room the player starts in. */
static void
free_spot (int *ox, int *oy)
{
  int tries;

  for (tries = 0; tries < 500; tries++)
    {
      const struct room *r = &rooms[nrooms > 1 ? rr (1, nrooms - 1) : 0];
      int x = rr (r->x, r->x + r->w - 1);
      int y = rr (r->y, r->y + r->h - 1);

      if (map[y][x] != T_FLOOR || mon_at (x, y) >= 0 || item_at (x, y) >= 0
	  || (x == pl.x && y == pl.y))
	continue;
      *ox = x;
      *oy = y;
      return;
    }
  *ox = rooms[nrooms - 1].x;
  *oy = rooms[nrooms - 1].y;
}

static void
add_mon (int type, int x, int y)
{
  struct mon *m;

  if (nmons >= MAX_MON)
    return;
  m = &mons[nmons++];
  m->type = type;
  m->x = x;
  m->y = y;
  m->hp = mtypes[type].hp;
  m->awake = 0;
  m->alive = 1;
}

static void
gen_level (void)
{
  int i, j, tries, n, sx, sy;

  grub_memset (map, T_WALL, sizeof (map));
  grub_memset (explored, 0, sizeof (explored));
  nrooms = nmons = nitems = 0;

  for (tries = 0; tries < 300 && nrooms < MAX_ROOMS; tries++)
    {
      struct room r;
      int ok = 1;

      r.w = rr (5, 14);
      r.h = rr (3, 6);
      r.x = rr (1, MAPW - r.w - 1);
      r.y = rr (1, MAPH - r.h - 1);
      for (i = 0; i < nrooms; i++)
	if (r.x <= rooms[i].x + rooms[i].w && r.x + r.w >= rooms[i].x
	    && r.y <= rooms[i].y + rooms[i].h && r.y + r.h >= rooms[i].y)
	  ok = 0;
      if (!ok)
	continue;
      /* Keep rooms sorted left to right, so the level reads as a journey. */
      for (i = nrooms; i > 0 && rooms[i - 1].x > r.x; i--)
	rooms[i] = rooms[i - 1];
      rooms[i] = r;
      nrooms++;
    }

  for (i = 0; i < nrooms; i++)
    {
      for (j = 0; j < rooms[i].h; j++)
	for (n = 0; n < rooms[i].w; n++)
	  carve (rooms[i].x + n, rooms[i].y + j);
      if (i > 0)
	corridor (rooms[i - 1].x + rooms[i - 1].w / 2,
		  rooms[i - 1].y + rooms[i - 1].h / 2,
		  rooms[i].x + rooms[i].w / 2, rooms[i].y + rooms[i].h / 2);
    }
  /* A couple of extra corridors, so there are loops to run around. */
  for (n = 0; n < 2 && nrooms > 2; n++)
    {
      i = rn (nrooms);
      j = rn (nrooms);
      if (i != j)
	corridor (rooms[i].x + rooms[i].w / 2, rooms[i].y + rooms[i].h / 2,
		  rooms[j].x + rooms[j].w / 2, rooms[j].y + rooms[j].h / 2);
    }

  pl.x = rooms[0].x + rooms[0].w / 2;
  pl.y = rooms[0].y + rooms[0].h / 2;
  sx = rooms[nrooms - 1].x + rooms[nrooms - 1].w / 2;
  sy = rooms[nrooms - 1].y + rooms[nrooms - 1].h / 2;
  map[sy][sx] = T_STAIRS;

  if (depth == max_depth)
    add_mon (M_BOSS, sx - 1, sy);

  n = 4 + 2 * depth;
  for (i = 0; i < n; i++)
    {
      int type, x, y, lvl = theme () + 1;

      do
	type = rn (M_BOSS);
      while (mtypes[type].mindepth > lvl || mtypes[type].mindepth < lvl - 2);
      free_spot (&x, &y);
      add_mon (type, x, y);
    }

  n = rr (3, 5);
  for (i = 0; i < n && nitems < MAX_ITEM; i++)
    {
      struct item *it = &items[nitems];
      int roll = rn (100);

      free_spot (&it->x, &it->y);
      it->kind = roll < 55 ? I_POTION : roll < 70 ? I_SCROLL
	: roll < 88 ? I_WEAPON : I_ARMOR;
      it->alive = 1;
      it->seen = 0;
      nitems++;
    }
}

/* ---- Field of view ----------------------------------------------------- */

static void
cast (int x0, int y0, int x1, int y1)
{
  int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
  int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
  int err = dx + dy, e2, x = x0, y = y0;

  for (;;)
    {
      if (x < 0 || x >= MAPW || y < 0 || y >= MAPH)
	return;
      visible[y][x] = 1;
      if (map[y][x] == T_WALL || (x == x1 && y == y1))
	return;
      e2 = 2 * err;
      if (e2 >= dy)
	{
	  err += dy;
	  x += sx;
	}
      if (e2 <= dx)
	{
	  err += dx;
	  y += sy;
	}
    }
}

#define FOV_RX 13
#define FOV_RY 7

static void
compute_fov (void)
{
  int x, y, i, dx, dy;

  grub_memset (visible, 0, sizeof (visible));
  for (x = -FOV_RX; x <= FOV_RX; x++)
    {
      cast (pl.x, pl.y, pl.x + x, pl.y - FOV_RY);
      cast (pl.x, pl.y, pl.x + x, pl.y + FOV_RY);
    }
  for (y = -FOV_RY; y <= FOV_RY; y++)
    {
      cast (pl.x, pl.y, pl.x - FOV_RX, pl.y + y);
      cast (pl.x, pl.y, pl.x + FOV_RX, pl.y + y);
    }

  /* Rays skip the odd wall cell; any wall touching a lit floor is lit. */
  for (y = 1; y < MAPH - 1; y++)
    for (x = 1; x < MAPW - 1; x++)
      if (visible[y][x] == 1 && map[y][x] != T_WALL)
	for (dy = -1; dy <= 1; dy++)
	  for (dx = -1; dx <= 1; dx++)
	    if (map[y + dy][x + dx] == T_WALL && !visible[y + dy][x + dx])
	      visible[y + dy][x + dx] = 2;

  for (y = 0; y < MAPH; y++)
    for (x = 0; x < MAPW; x++)
      if (visible[y][x])
	explored[y][x] = 1;
  for (i = 0; i < nitems; i++)
    if (items[i].alive && visible[items[i].y][items[i].x])
      items[i].seen = 1;
  for (i = 0; i < nmons; i++)
    if (mons[i].alive && visible[mons[i].y][mons[i].x])
      mons[i].awake = 1;
}

/* ---- Drawing ----------------------------------------------------------- */

static int
xp_needed (void)
{
  return 7 * pl.level * (pl.level + 1);
}

static int
player_atk (void)
{
  return 3 + pl.level + pl.weapon;
}

static void
draw (void)
{
  static const char item_glyphs[] = "!?)[";
  char line[COLS + 1];
  int x, y, i;

  buf_clear ();
  for (y = 0; y < MAPH; y++)
    for (x = 0; x < MAPW; x++)
      {
	char ch;
	grub_uint8_t at;

	if (!explored[y][x])
	  continue;
	switch (map[y][x])
	  {
	  case T_WALL:
	    ch = '#';
	    at = visible[y][x] ? 0x06 : A_DIM;
	    break;
	  case T_STAIRS:
	    ch = '>';
	    at = visible[y][x] ? 0x0b : 0x03;
	    break;
	  default:
	    ch = '.';
	    at = visible[y][x] ? A_TEXT : A_DIM;
	    break;
	  }
	buf_ch[MAP_Y0 + y][x] = ch;
	buf_at[MAP_Y0 + y][x] = at;
      }
  for (i = 0; i < nitems; i++)
    if (items[i].alive && items[i].seen)
      {
	buf_ch[MAP_Y0 + items[i].y][items[i].x] = item_glyphs[items[i].kind];
	buf_at[MAP_Y0 + items[i].y][items[i].x] =
	  visible[items[i].y][items[i].x] ? 0x0e : A_DIM;
      }
  for (i = 0; i < nmons; i++)
    if (mons[i].alive && visible[mons[i].y][mons[i].x])
      {
	buf_ch[MAP_Y0 + mons[i].y][mons[i].x] = mtypes[mons[i].type].glyph;
	buf_at[MAP_Y0 + mons[i].y][mons[i].x] = mtypes[mons[i].type].color;
      }
  buf_ch[MAP_Y0 + pl.y][pl.x] = '@';
  buf_at[MAP_Y0 + pl.y][pl.x] = A_BRIGHT | A_HILITE;

  put_str (ROW_MSG, 0, A_BRIGHT, msg);
  grub_snprintf (line, sizeof (line),
		 "HP %d/%d  Atk %d  Arm %d  Lvl %d  XP %d/%d  !%d ?%d  "
		 "Depth %d/%d %s  T%d",
		 pl.hp, pl.maxhp, player_atk (), pl.armor, pl.level, pl.xp,
		 xp_needed (), pl.potions, pl.scrolls, depth, max_depth,
		 level_names[theme ()], pl.turns);
  put_str (ROW_STAT, 0, pl.hp * 3 <= pl.maxhp ? 0x0c : A_BRIGHT, line);
  put_str (ROW_HELP, 0, A_DIM,
	   "hjklyubn/arrows move  q quaff  r read  > descend  . wait  ? help"
	   "  Esc quit");
  flush ();
}

static int
page (const char *const *lines, grub_uint8_t title_at)
{
  int i;

  buf_clear ();
  for (i = 0; lines[i]; i++)
    put_center (2 + i, i == 0 ? title_at : A_TEXT, lines[i]);
  flush ();
  return grub_getkey ();
}

/* ---- Rules ------------------------------------------------------------- */

static void
gain_xp (int n)
{
  pl.xp += n;
  while (pl.xp >= xp_needed ())
    {
      pl.level++;
      pl.maxhp += 5;
      pl.hp += 5;
      say ("You reach privilege level %d!", pl.level);
    }
}

static void
attack_mon (struct mon *m)
{
  const struct mtype *t = &mtypes[m->type];
  int dmg;

  m->awake = 1;
  if (rn (100) >= 85)
    {
      say ("You miss the %s.", t->name);
      return;
    }
  dmg = rr (1, player_atk ());
  m->hp -= dmg;
  if (m->hp > 0)
    {
      say ("You hit the %s.", t->name);
      return;
    }
  m->alive = 0;
  pl.kills++;
  say ("You kill the %s!", t->name);
  gain_xp (t->xp);
}

static void
pickup (void)
{
  int i = item_at (pl.x, pl.y);

  if (i < 0)
    return;
  items[i].alive = 0;
  switch (items[i].kind)
    {
    case I_POTION:
      pl.potions++;
      say ("You pick up a vial of fsck.");
      break;
    case I_SCROLL:
      pl.scrolls++;
      say ("You pick up a man page.");
      break;
    case I_WEAPON:
      pl.weapon++;
      say ("You find a sharper sed. (+1 attack)");
      break;
    default:
      if (pl.armor < 3)
	{
	  pl.armor++;
	  say ("You put on another checksum. (+1 armor)");
	}
      else
	{
	  pl.maxhp += 3;
	  pl.hp += 3;
	  say ("Your checksums are already perfect. You feel sturdier.");
	}
      break;
    }
}

static int
try_move (int dx, int dy)
{
  int x = pl.x + dx, y = pl.y + dy, i;

  if (x < 0 || x >= MAPW || y < 0 || y >= MAPH || map[y][x] == T_WALL)
    return 0;
  i = mon_at (x, y);
  if (i >= 0)
    {
      attack_mon (&mons[i]);
      return 1;
    }
  pl.x = x;
  pl.y = y;
  pickup ();
  if (map[y][x] == T_STAIRS)
    say (depth == max_depth
	 ? "The kernel entry point. Press > to jump."
	 : "Stairs lead deeper into the disk. Press > to descend.");
  return 1;
}

static int
quaff (void)
{
  if (!pl.potions)
    {
      say ("You have no fsck.");
      return 0;
    }
  pl.potions--;
  pl.hp += 10 + 2 * pl.level + rn (6);
  if (pl.hp > pl.maxhp)
    pl.hp = pl.maxhp;
  say ("You drink the fsck. Your errors are corrected.");
  return 1;
}

static int
read_scroll (void)
{
  int x, y, dx, dy, i;

  if (!pl.scrolls)
    {
      say ("You have nothing to read.");
      return 0;
    }
  pl.scrolls--;
  for (y = 1; y < MAPH - 1; y++)
    for (x = 1; x < MAPW - 1; x++)
      if (map[y][x] != T_WALL)
	for (dy = -1; dy <= 1; dy++)
	  for (dx = -1; dx <= 1; dx++)
	    explored[y + dy][x + dx] = 1;
  for (i = 0; i < nitems; i++)
    items[i].seen = 1;
  say ("You read the man page. `ls -R` scrolls past: you know this level.");
  return 1;
}

static int
sgn (int v)
{
  return v > 0 ? 1 : v < 0 ? -1 : 0;
}

static int
mon_can_enter (int x, int y)
{
  return map[y][x] != T_WALL && mon_at (x, y) < 0
    && !(x == pl.x && y == pl.y);
}

static void
mon_act (struct mon *m)
{
  const struct mtype *t = &mtypes[m->type];
  int dx = sgn (pl.x - m->x), dy = sgn (pl.y - m->y);
  int adx = pl.x > m->x ? pl.x - m->x : m->x - pl.x;
  int ady = pl.y > m->y ? pl.y - m->y : m->y - pl.y;

  if (adx <= 1 && ady <= 1)
    {
      int dmg;

      if (rn (100) >= 70)
	{
	  say ("The %s misses.", t->name);
	  return;
	}
      dmg = rr (1, t->atk) - pl.armor;
      if (dmg < 1)
	dmg = rn (2);
      if (dmg == 0)
	{
	  say ("The %s glances off your checksums.", t->name);
	  return;
	}
      pl.hp -= dmg;
      say ("The %s hits you.", t->name);
      if (pl.hp <= 0)
	{
	  killer = t->name;
	  result = R_DIED;
	}
      return;
    }

  if (dx && dy && mon_can_enter (m->x + dx, m->y + dy))
    {
      m->x += dx;
      m->y += dy;
    }
  else if (dx && (adx >= ady || !dy) && mon_can_enter (m->x + dx, m->y))
    m->x += dx;
  else if (dy && mon_can_enter (m->x, m->y + dy))
    m->y += dy;
  else if (dx && mon_can_enter (m->x + dx, m->y))
    m->x += dx;
}

static void
world_turn (void)
{
  int i, acts;

  pl.turns++;
  if (pl.turns % 12 == 0 && pl.hp < pl.maxhp)
    pl.hp++;
  for (i = 0; i < nmons && result == R_PLAYING; i++)
    {
      if (!mons[i].alive || !mons[i].awake)
	continue;
      acts = mtypes[mons[i].type].speed;
      if (acts == 0)
	acts = pl.turns & 1;
      while (acts-- > 0 && result == R_PLAYING)
	mon_act (&mons[i]);
    }
}

static void
enter_level (void)
{
  gen_level ();
  say ("%s", level_intros[theme ()]);
}

/* ---- Screens ----------------------------------------------------------- */

static void
help (void)
{
  static const char *const lines[] = {
    "DESCENT TO RING 0",
    "",
    "You are the boot process. The kernel is five levels down.",
    "Take the stairs on the last level and the machine boots.",
    "Die, and it does not.",
    "",
    "h j k l  or arrow keys    move, or attack by walking into things",
    "y u b n                   move diagonally                       ",
    ". or space                wait a turn                           ",
    "q                         quaff a vial of fsck (heals)          ",
    "r                         read a man page (maps the level)      ",
    "> or Enter                take the stairs                       ",
    "Esc                       give up                               ",
    "",
    "!  fsck     ?  man page     )  weapon     [  armor     >  stairs",
    "",
    "Letters are things that should not be on a healthy disk.",
    "",
    "Press any key.",
    0
  };
  page (lines, 0x0b);
}

static void
title (int have_seed)
{
  static const char *const lines[] = {
    "D E S C E N T   T O   R I N G   0",
    "",
    "a roguelike in your bootloader",
    "",
    "",
    "The firmware has handed you control and left.",
    "Below you: the MBR, core.img, /boot/grub, the initramfs,",
    "and at the bottom of it all, vmlinuz.",
    "",
    "Reach the stairs on level five and this machine boots.",
    "Fail, and it stays a very expensive roguelike.",
    "",
    "",
    "Press any key to begin. Press ? in the dungeon for help.",
    0
  };
  grub_uint32_t spin = 0;
  int i;

  buf_clear ();
  for (i = 0; lines[i]; i++)
    put_center (4 + i, i == 0 ? 0x0b : A_TEXT, lines[i]);
  flush ();
  /* How long the human takes to press a key is our entropy. */
  while (grub_getkey_noblock () == GRUB_TERM_NO_KEY)
    spin++;
  if (!have_seed)
    rng_state = ((grub_uint32_t) grub_get_time_ms () * 2654435761U) ^ spin;
  if (!rng_state)
    rng_state = 0x2f6e2b1;
}

static void
ending (void)
{
  char l1[COLS + 1], l2[COLS + 1];
  const char *lines[12];
  int n = 0;

  grub_snprintf (l2, sizeof (l2),
		 "%d turns, %d kills, privilege level %d.",
		 pl.turns, pl.kills, pl.level);
  if (result == R_WON)
    {
      lines[n++] = "YOU HAVE REACHED RING 0";
      lines[n++] = "";
      lines[n++] = "The stairs are not stairs. They are a far jump.";
      lines[n++] = "You fall through the entry point, decompressing as you go.";
      lines[n++] = "";
      lines[n++] = l2;
      lines[n++] = "";
      lines[n++] = "Booting the kernel...";
    }
  else if (result == R_DIED)
    {
      grub_snprintf (l1, sizeof (l1), "Killed by a %s on level %d (%s).",
		     killer, depth, level_names[theme ()]);
      lines[n++] = "YOU HAVE DIED";
      lines[n++] = "";
      lines[n++] = l1;
      lines[n++] = l2;
      lines[n++] = "";
      lines[n++] = "The kernel stays where it is. Nothing boots today.";
      lines[n++] = "";
      lines[n++] = "Press any key.";
    }
  else
    {
      lines[n++] = "YOU FLEE BACK TO THE MENU";
      lines[n++] = "";
      lines[n++] = l2;
      lines[n++] = "";
      lines[n++] = "The kernel waits below, unbooted.";
      lines[n++] = "";
      lines[n++] = "Press any key.";
    }
  lines[n] = 0;

  buf_clear ();
  for (n = 0; lines[n]; n++)
    put_center (6 + n, n == 0 ? (result == R_WON ? 0x0a : 0x0c) : A_TEXT,
		lines[n]);
  flush ();
  if (result == R_WON)
    grub_millisleep (2000);
  else
    grub_getkey ();
}

static void
set_env_int (const char *name, int v)
{
  char tmp[16];
  grub_snprintf (tmp, sizeof (tmp), "%d", v);
  grub_env_set (name, tmp);
}

/* ---- The command ------------------------------------------------------- */

static grub_err_t
grub_cmd_rogue (grub_command_t cmd __attribute__ ((unused)),
		int argc, char **args)
{
  struct grub_term_output *term;
  grub_uint8_t saved_normal = grub_term_normal_color;
  grub_uint8_t saved_highlight = grub_term_highlight_color;
  int i, have_seed = 0, acted;

  max_depth = 5;
  for (i = 0; i < argc; i++)
    {
      if (grub_strncmp (args[i], "--seed=", 7) == 0)
	{
	  rng_state = (grub_uint32_t) grub_strtoul (args[i] + 7, 0, 0);
	  have_seed = 1;
	}
      else if (grub_strncmp (args[i], "--depth=", 8) == 0)
	max_depth = (int) grub_strtoul (args[i] + 8, 0, 0);
      else
	return grub_error (GRUB_ERR_BAD_ARGUMENT,
			   N_("usage: rogue [--seed=N] [--depth=N]"));
    }
  if (max_depth < 1 || max_depth > MAX_DEPTH)
    return grub_error (GRUB_ERR_BAD_ARGUMENT, N_("depth must be 1 to %d"),
		       MAX_DEPTH);

  FOR_ACTIVE_TERM_OUTPUTS (term)
    if (grub_term_width (term) < COLS + 1 || grub_term_height (term) < ROWS + 1)
      return grub_error (GRUB_ERR_BAD_ARGUMENT,
			 N_("the dungeon needs an 80x24 terminal"));

  FOR_ACTIVE_TERM_OUTPUTS (term)
    grub_term_setcursor (term, 0);
  screen_reset ();
  title (have_seed);

  grub_memset (&pl, 0, sizeof (pl));
  pl.hp = pl.maxhp = 24;
  pl.level = 1;
  pl.potions = 1;
  depth = 1;
  result = R_PLAYING;
  killer = "mystery";
  msg[0] = 0;
  enter_level ();

  while (result == R_PLAYING)
    {
      int key;

      compute_fov ();
      draw ();
      key = grub_getkey ();
      msg[0] = 0;
      acted = 0;
      switch (key)
	{
	case 'h': case GRUB_TERM_KEY_LEFT:  acted = try_move (-1, 0); break;
	case 'l': case GRUB_TERM_KEY_RIGHT: acted = try_move (1, 0); break;
	case 'k': case GRUB_TERM_KEY_UP:    acted = try_move (0, -1); break;
	case 'j': case GRUB_TERM_KEY_DOWN:  acted = try_move (0, 1); break;
	case 'y': acted = try_move (-1, -1); break;
	case 'u': acted = try_move (1, -1); break;
	case 'b': acted = try_move (-1, 1); break;
	case 'n': acted = try_move (1, 1); break;
	case '.': case ' ': case 's': acted = 1; break;
	case 'q': acted = quaff (); break;
	case 'r': acted = read_scroll (); break;
	case '?': help (); break;
	case '>': case '\r': case '\n':
	  if (map[pl.y][pl.x] != T_STAIRS)
	    say ("There are no stairs here.");
	  else if (depth == max_depth)
	    result = R_WON;
	  else
	    {
	      depth++;
	      enter_level ();
	    }
	  break;
	case GRUB_TERM_ESC:
	  say ("Give up and leave the kernel unbooted? (y/n)");
	  draw ();
	  if (grub_getkey () == 'y')
	    result = R_FLED;
	  msg[0] = 0;
	  break;
	default:
	  break;
	}
      if (acted && result == R_PLAYING)
	world_turn ();
    }

  if (result == R_DIED)
    {
      /* Let the player see what killed them. */
      pl.hp = 0;
      compute_fov ();
      draw ();
      grub_millisleep (900);
    }
  ending ();

  set_env_int ("rogue_turns", pl.turns);
  set_env_int ("rogue_kills", pl.kills);
  set_env_int ("rogue_level", pl.level);
  set_env_int ("rogue_depth", depth);
  grub_env_set ("rogue_result", result == R_WON ? "won"
		: result == R_DIED ? "died" : "fled");

  grub_term_normal_color = saved_normal;
  grub_term_highlight_color = saved_highlight;
  FOR_ACTIVE_TERM_OUTPUTS (term)
    grub_term_setcolorstate (term, GRUB_TERM_COLOR_NORMAL);
  grub_cls ();
  FOR_ACTIVE_TERM_OUTPUTS (term)
    grub_term_setcursor (term, 1);
  grub_refresh ();

  if (result == R_WON)
    return GRUB_ERR_NONE;
  /* A test failure is a quiet "false" to the script engine. */
  return grub_error (GRUB_ERR_TEST_FAILURE, N_("the dungeon wins"));
}

static grub_command_t cmd;

GRUB_MOD_INIT (rogue)
{
  cmd = grub_register_command ("rogue", grub_cmd_rogue,
			       N_("[--seed=N] [--depth=N]"),
			       N_("Descend the dungeon. Succeeds only if you "
				  "reach the kernel."));
}

GRUB_MOD_FINI (rogue)
{
  grub_unregister_command (cmd);
}
