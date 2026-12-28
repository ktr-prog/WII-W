/*
 * Bluetooth-/Wiimote-Treiber ohne libogc (IOS-IPC per Polling, HCI, L2CAP, HID).
 *
 * Laeuft ohne Betriebssystem-Unterstuetzung: spricht IOS per IPC im
 * Polling-Betrieb an, oeffnet den Bluetooth-Dongle (/dev/usb/oh1/57e/305),
 * implementiert ein minimales HCI/L2CAP/HID und setzt die Wiimote-Tasten
 * in GameCube-Pad-Tasten fuer Port 1 um.
 *
 * Einstiegspunkte (werden per Patch aus der Original-DOL angesprungen):
 *   wm_pad_read(status)  ersetzt den Aufruf von PAD_Read in PAD_ScanPads
 *   wm_wode_reset()      ersetzt die PI-Reset-Routine (Neustart nach WODE-Befehl)
 *   wm_sys_reset(a,b,c)  vorgeschaltet vor SYS_ResetSystem
 */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef signed char s8;
typedef int s32;

/* ---- Adressen in der Original-DOL ---- */
#define ORIG_PAD_READ 0x80015550


/* Zeitbasis der Wii: 243 MHz / 4 */
#define TB_PER_MS 60750u

#ifdef HOST_TEST
#include "hosttest.h"
#else
/* ---- Hardware ---- */
#define IPC_REG ((volatile u32 *)0xCD000000)
#define HW_PPCIRQFLAG (*(volatile u32 *)0xCD000030)

#define PHYS(p) (((u32)(p)) & 0x3FFFFFFF)
#define UNCACHED(p) ((void *)((((u32)(p)) & 0x3FFFFFFF) | 0xC0000000))

static inline u32 mftb(void) { u32 t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }
#define IRQ_OFF(m) do { __asm__ volatile("mfmsr %0" : "=r"(m)); __asm__ volatile("mtmsr %0" ::"r"((m) & ~0x8000u)); } while (0)
#define IRQ_RESTORE(m) __asm__ volatile("mtmsr %0" ::"r"(m))
#define DCBF(a) __asm__ volatile("dcbf 0,%0" ::"r"(a) : "memory")
#define SYNC() __asm__ volatile("sync" ::: "memory")
#endif
void *memset(void *d, int c, u32 n) { u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, u32 n) { u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }

static void cpy(volatile u8 *d, const u8 *s, u32 n) { while (n--) *d++ = *s++; }

static inline u16 le16(const volatile u8 *p) { return (u16)(p[0] | (p[1] << 8)); }
static inline void put16(volatile u8 *p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }

/* ------------------------------------------------------------------ */
/* IPC-Speicher. Wird nur ueber eine ungecachte Adresse benutzt.       */
/* ------------------------------------------------------------------ */

struct ipcreq {
	u32 cmd, result, fd;
	u32 arg[5];
	u32 pad[8];
};                                   /* 0x40 Bytes */

struct ioctlv { u32 data, len; };

enum { SLOT_SYNC, SLOT_EVT, SLOT_ACLIN, SLOT_CMD, SLOT_ACLOUT, NSLOTS };

struct slot {
	struct ipcreq req;               /* 0x40 */
	struct ioctlv vec[8];            /* 0x40 */
	u8 f[8][32];                     /* kleine Felder, je 32-Byte-ausgerichtet */
};

#define EVT_BUF 0x120
#define ACL_BUF 0x400
#define TX_BUF 0x80

struct ipcmem {
	struct slot s[NSLOTS];
	u8 path[64];
	u8 evtbuf[EVT_BUF];
	u8 aclbuf[ACL_BUF];
	u8 cmdbuf[TX_BUF];
	u8 acloutbuf[TX_BUF];
	u8 stmin[32];
	u8 stmout[32];
} __attribute__((aligned(32)));

static struct ipcmem ipcmem_storage __attribute__((aligned(32)));
static volatile struct ipcmem *M;

static u8 busy[NSLOTS];
static u8 done[NSLOTS];

#define IOS_OPEN 1
#define IOS_CLOSE 2
#define IOS_IOCTL 6
#define IOS_IOCTLV 7

static void dc_flush_range(void *p, u32 len)
{
	u32 a = (u32)p & ~31u, e = (u32)p + len;
	for (; a < e; a += 32) DCBF(a);
	SYNC();
}

/* Ungecachter Speicher: nur 32-Bit-Zugriffe (Einzelbyte-Schreibzugriffe kommen nicht an) */
static void unc_write(volatile void *dst, const void *src, u32 n)
{
	volatile u32 *d = (volatile u32 *)dst;
	const u8 *q = (const u8 *)src;
	u32 i;
	for (i = 0; i < n; i += 4) {
		u32 v = 0;
		int j;
		for (j = 0; j < 4; j++) v = (v << 8) | (i + j < n ? q[i + j] : 0);
		*d++ = v;
	}
}
static void unc_read(void *dst, volatile const void *src, u32 n)
{
	volatile const u32 *s2 = (volatile const u32 *)src;
	u8 *d = (u8 *)dst;
	u32 i;
	for (i = 0; i < n; i += 4) {
		u32 v = *s2++;
		int j;
		for (j = 0; j < 4 && i + j < n; j++) d[i + j] = (u8)(v >> (24 - 8 * j));
	}
}
static void unc_zero(volatile void *dst, u32 n)
{
	volatile u32 *d = (volatile u32 *)dst;
	u32 i;
	for (i = 0; i < n; i += 4) *d++ = 0;
}

static int slot_of(u32 phys)
{
	int i;
	for (i = 0; i < NSLOTS; i++)
		if (PHYS(&M->s[i].req) == phys) return i;
	return -1;
}

/* Antworten von IOS abholen (nicht blockierend) */
#ifndef HOST_TEST
u32 ipc_diag_sendfail, ipc_diag_noack, ipc_diag_ctrl;

/* Wie libogc: die Interrupt-Freigaben IY1/IY2 (0x30) bleiben immer gesetzt */
static void ipc_ctrl(u32 bit) { IPC_REG[1] = (IPC_REG[1] & 0x30) | bit; }

static void ipc_reinit(void)
{
	IPC_REG[1] = 0x38;                      /* X2 | IY1 | IY2, wie __IPC_Reinitialize */
}

static void ipc_poll(void)
{
	int guard = 16;
	u32 c;
	while (guard--) {
		c = IPC_REG[1];
		if (c & 0x02) {                     /* Y2: Anfrage angenommen */
			ipc_ctrl(0x02);
			HW_PPCIRQFLAG = 0x40000000;
			continue;
		}
		if (c & 0x04) {                     /* Y1: Antwort liegt vor */
			u32 a = IPC_REG[2];
			ipc_ctrl(0x04);
			HW_PPCIRQFLAG = 0x40000000;
			{
				int i = slot_of(a);
				if (i >= 0) { busy[i] = 0; done[i] = 1; }
			}
			ipc_ctrl(0x08);                 /* X2: Antwort verarbeitet */
			continue;
		}
		break;
	}
}

static int ipc_send(int i)
{
	u32 t0 = mftb();
	busy[i] = 1;
	done[i] = 0;
	SYNC();
	/* vorherige Uebergabe abwarten (X1 noch gesetzt?) */
	while (IPC_REG[1] & 0x01) {
		ipc_poll();
		if (mftb() - t0 > 200 * TB_PER_MS) { busy[i] = 0; ipc_diag_sendfail++; ipc_diag_ctrl = IPC_REG[1]; return -1; }
	}
	IPC_REG[0] = PHYS(&M->s[i].req);
	ipc_ctrl(0x01);                         /* X1: ausfuehren */
	t0 = mftb();
	for (;;) {
		u32 c = IPC_REG[1];
		if (c & 0x02) {                     /* Y2: angenommen */
			ipc_ctrl(0x02);
			HW_PPCIRQFLAG = 0x40000000;
			return 0;
		}
		if (c & 0x04) ipc_poll();
		if (mftb() - t0 > 100 * TB_PER_MS) {
			/* keine Quittung gesehen; Antwort kann trotzdem per Y1 kommen */
			ipc_diag_noack++; ipc_diag_ctrl = c;
			return 0;
		}
	}
}

#endif

static s32 ipc_wait(int i, u32 ms)
{
	u32 t0 = mftb();
	while (!done[i]) {
		ipc_poll();
		if (mftb() - t0 > ms * TB_PER_MS) return -0x7fff;
	}
	done[i] = 0;
	return (s32)M->s[i].req.result;
}

static void req_clear(int i)
{
	volatile u32 *p = (volatile u32 *)&M->s[i].req;
	int k;
	for (k = 0; k < 16; k++) p[k] = 0;
}

/* Pfadübergabe an IOS: drei Varianten, die passende wird beim Start ermittelt.
   0 = ungecacht byteweise, 1 = ungecacht wortweise, 2 = gecacht + Cache zurückschreiben (wie libogc) */
int ipc_path_mode = 1;
static char path_cached[64] __attribute__((aligned(32)));

static s32 ios_open_sync(const char *path)
{
	int n = 0;
	u32 pa;
	while (path[n] && n < 63) n++;
	if (ipc_path_mode == 0) {
		int k;
		for (k = 0; k < n; k++) M->path[k] = (u8)path[k];
		M->path[n] = 0;
		pa = PHYS(M->path);
	} else if (ipc_path_mode == 1) {
		volatile u32 *w = (volatile u32 *)M->path;
		int k;
		for (k = 0; k < 16; k++) {
			u32 v = 0;
			int j;
			for (j = 0; j < 4; j++) {
				int idx = k * 4 + j;
				v = (v << 8) | (u32)(idx < n ? (u8)path[idx] : 0);
			}
			w[k] = v;
		}
		pa = PHYS(M->path);
	} else {
		int k;
		for (k = 0; k < 64; k++) path_cached[k] = k < n ? path[k] : 0;
		dc_flush_range(path_cached, 64);
		pa = PHYS(path_cached);
	}
	SYNC();
	req_clear(SLOT_SYNC);
	M->s[SLOT_SYNC].req.cmd = IOS_OPEN;
	M->s[SLOT_SYNC].req.arg[0] = pa;
	M->s[SLOT_SYNC].req.arg[1] = 0;
	if (ipc_send(SLOT_SYNC)) return -1;
	return ipc_wait(SLOT_SYNC, 500);
}

static void ios_close_sync(s32 fd)
{
	req_clear(SLOT_SYNC);
	M->s[SLOT_SYNC].req.cmd = IOS_CLOSE;
	M->s[SLOT_SYNC].req.fd = (u32)fd;
	if (!ipc_send(SLOT_SYNC)) ipc_wait(SLOT_SYNC, 500);
}

/* Ermittelt die funktionierende Variante; Ergebnis je Variante in res[] */
s32 path_probe_res[3];
static int ipc_probe_path_mode(void)
{
	int m, found = -1;
	for (m = 0; m < 3; m++) {
		s32 fd;
		ipc_path_mode = m;
		fd = ios_open_sync("/dev/es");
		path_probe_res[m] = fd;
		if (fd >= 0) { ios_close_sync(fd); if (found < 0) found = m; }
	}
	ipc_path_mode = found >= 0 ? found : 2;
	return found;
}

/* Log-Ausgabe kommt vom Hauptprogramm (Bildschirm-Konsole) */
void lputs(const char *s);
void lhex(u32 v);
void ldec(s32 v);
void ltime(void);

/* ------------------------------------------------------------------ */
/* USB-Transfers zum Bluetooth-Dongle (USBV0-Schnittstelle von oh1)    */
/* ------------------------------------------------------------------ */

#define USBV0_CTRLMSG 0
#define USBV0_BLKMSG 1
#define USBV0_INTRMSG 2

static s32 bt_fd = -1;

static int usb_ctrl_async(int i, u8 reqtype, u8 req, u16 val, u16 idx, u16 len, volatile u8 *data)
{
	volatile struct slot *s = &M->s[i];
	req_clear(i);
	*(volatile u32 *)s->f[0] = (u32)reqtype << 24;
	*(volatile u32 *)s->f[1] = (u32)req << 24;
	*(volatile u32 *)s->f[2] = ((u32)(val & 0xff) << 24) | ((u32)(val >> 8) << 16);   /* little-endian */
	*(volatile u32 *)s->f[3] = ((u32)(idx & 0xff) << 24) | ((u32)(idx >> 8) << 16);
	*(volatile u32 *)s->f[4] = ((u32)(len & 0xff) << 24) | ((u32)(len >> 8) << 16);
	*(volatile u32 *)s->f[5] = 0;
	s->vec[0].data = PHYS(s->f[0]); s->vec[0].len = 1;
	s->vec[1].data = PHYS(s->f[1]); s->vec[1].len = 1;
	s->vec[2].data = PHYS(s->f[2]); s->vec[2].len = 2;
	s->vec[3].data = PHYS(s->f[3]); s->vec[3].len = 2;
	s->vec[4].data = PHYS(s->f[4]); s->vec[4].len = 2;
	s->vec[5].data = PHYS(s->f[5]); s->vec[5].len = 1;
	s->vec[6].data = PHYS(data);    s->vec[6].len = len;
	s->req.cmd = IOS_IOCTLV;
	s->req.fd = (u32)bt_fd;
	s->req.arg[0] = USBV0_CTRLMSG;
	s->req.arg[1] = 6;
	s->req.arg[2] = 1;
	s->req.arg[3] = PHYS(s->vec);
	return ipc_send(i);
}

static int usb_xfer_async(int i, u32 ioctl, u8 ep, u16 len, volatile u8 *data)
{
	volatile struct slot *s = &M->s[i];
	req_clear(i);
	*(volatile u32 *)s->f[0] = (u32)ep << 24;
	*(volatile u32 *)s->f[1] = (u32)len << 16;   /* u16 big-endian */
	s->vec[0].data = PHYS(s->f[0]); s->vec[0].len = 1;
	s->vec[1].data = PHYS(s->f[1]); s->vec[1].len = 2;
	s->vec[2].data = PHYS(data);    s->vec[2].len = len;
	s->req.cmd = IOS_IOCTLV;
	s->req.fd = (u32)bt_fd;
	s->req.arg[0] = ioctl;
	s->req.arg[1] = 2;
	s->req.arg[2] = 1;
	s->req.arg[3] = PHYS(s->vec);
	return ipc_send(i);
}

/* ------------------------------------------------------------------ */
/* Sende-Warteschlangen                                                */
/* ------------------------------------------------------------------ */

#define QLEN 16
struct txq { u8 len[QLEN]; u8 data[QLEN][64]; u8 head, tail; };
static struct txq cmdq, aclq;

static void q_push(struct txq *q, const u8 *d, u32 n)
{
	u8 nt = (u8)((q->tail + 1) % QLEN);
	if (nt == q->head || n > 64) return;     /* voll: verwerfen */
	memcpy(q->data[q->tail], d, n);
	q->len[q->tail] = (u8)n;
	q->tail = nt;
}

static u8 hci_credits = 1;

static void hci_cmd(u16 opcode, const u8 *param, u8 plen)
{
	u8 b[64];
	b[0] = (u8)opcode; b[1] = (u8)(opcode >> 8); b[2] = plen;
	memcpy(b + 3, param, plen);
	q_push(&cmdq, b, 3u + plen);
}

static u16 last_sent_op;
u32 btd_cmds, btd_cmdres = 0x7fff, btd_evts, btd_lastevt, btd_evtres = 0x7fff, btd_aclin, btd_evtreq, btd_opens;
static void tx_pump(void)
{
	if (!busy[SLOT_CMD] && cmdq.head != cmdq.tail && hci_credits) {
		u32 n = cmdq.len[cmdq.head];
		unc_write(M->cmdbuf, cmdq.data[cmdq.head], n);
		cmdq.head = (u8)((cmdq.head + 1) % QLEN);
		hci_credits--;
		last_sent_op = (u16)(cmdq.data[(cmdq.head + QLEN - 1) % QLEN][0] | (cmdq.data[(cmdq.head + QLEN - 1) % QLEN][1] << 8));
		usb_ctrl_async(SLOT_CMD, 0x20, 0, 0, 0, (u16)n, M->cmdbuf);
		btd_cmds++;
	}
	if (!busy[SLOT_ACLOUT] && aclq.head != aclq.tail) {
		u32 n = aclq.len[aclq.head];
		unc_write(M->acloutbuf, aclq.data[aclq.head], n);
		aclq.head = (u8)((aclq.head + 1) % QLEN);
		usb_xfer_async(SLOT_ACLOUT, USBV0_BLKMSG, 0x02, (u16)n, M->acloutbuf);
	}
}

/* ------------------------------------------------------------------ */
/* Verbindungen / L2CAP / HID                                          */
/* ------------------------------------------------------------------ */

#define MAXCONN 4

struct chan {
	u16 lcid, rcid;
	u8 open_req_sent;  /* wir haben Connection Request geschickt */
	u8 connected;      /* rcid bekannt */
	u8 cfg_in;         /* deren Config Request beantwortet */
	u8 cfg_out_sent, cfg_out;
};

struct conn {
	u8 used, up;
	u8 bdaddr[6];
	u16 handle;
	u32 t_up;
	struct chan ctl, itr;
	u8 hid_ready;
	u16 buttons;
};

static struct conn conns[MAXCONN];
static u8 sig_id = 1;

#define PSM_CTL 0x11
#define PSM_ITR 0x13

static void acl_send(struct conn *c, u16 cid, const u8 *payload, u16 n)
{
	u8 b[64];
	if (n + 8 > 64) return;
	put16(b, (u16)(c->handle | 0x2000));
	put16(b + 2, (u16)(n + 4));
	put16(b + 4, n);
	put16(b + 6, cid);
	memcpy(b + 8, payload, n);
	q_push(&aclq, b, 8u + n);
}

static void sig_send(struct conn *c, u8 code, u8 id, const u8 *data, u16 n)
{
	u8 b[48];
	b[0] = code; b[1] = id; put16(b + 2, n);
	memcpy(b + 4, data, n);
	acl_send(c, 0x0001, b, (u16)(n + 4));
}

static void chan_send_cfg(struct conn *c, struct chan *ch)
{
	u8 d[4];
	put16(d, ch->rcid); put16(d + 2, 0);
	sig_send(c, 0x04, sig_id++, d, 4);
	ch->cfg_out_sent = 1;
}

static void chan_connect(struct conn *c, struct chan *ch, u16 psm)
{
	u8 d[4];
	put16(d, psm); put16(d + 2, ch->lcid);
	sig_send(c, 0x02, sig_id++, d, 4);
	ch->open_req_sent = 1;
}

static void hid_send(struct conn *c, const u8 *r, u16 n)
{
	u8 b[24];
	b[0] = 0xA2;
	memcpy(b + 1, r, n);
	acl_send(c, c->itr.rcid, b, (u16)(n + 1));
}

static void hid_setup(struct conn *c)
{
	u8 led[2] = { 0x11, 0x10 };          /* LED 1 an */
	u8 mode[3] = { 0x12, 0x00, 0x30 };   /* nur Tasten */
	hid_send(c, led, 2);
	hid_send(c, mode, 3);
}

static int chan_ready(struct chan *ch) { return ch->connected && ch->cfg_in && ch->cfg_out; }

static void check_ready(struct conn *c)
{
	if (!c->hid_ready && chan_ready(&c->ctl) && chan_ready(&c->itr)) {
		c->hid_ready = 1;
		ltime(); lputs("Wiimote bereit (HID)\n");
		hid_setup(c);
	}
	/* ausgehende Configs, sobald Kanal verbunden */
	if (c->ctl.connected && !c->ctl.cfg_out_sent) chan_send_cfg(c, &c->ctl);
	if (c->itr.connected && !c->itr.cfg_out_sent) chan_send_cfg(c, &c->itr);
}

static struct chan *chan_by_lcid(struct conn *c, u16 lcid)
{
	if (c->ctl.lcid == lcid) return &c->ctl;
	if (c->itr.lcid == lcid) return &c->itr;
	return 0;
}

static void l2cap_signal(struct conn *c, const u8 *p, u16 n)
{
	while (n >= 4) {
		u8 code = p[0], id = p[1];
		u16 len = le16(p + 2);
		const u8 *d = p + 4;
		if (len + 4 > n) return;
		switch (code) {
		case 0x02: { /* Connection Request */
			u16 psm = le16(d), scid = le16(d + 2);
			struct chan *ch = psm == PSM_CTL ? &c->ctl : psm == PSM_ITR ? &c->itr : 0;
			u8 r[8];
			if (ch) {
				ch->rcid = scid; ch->connected = 1;
				ch->cfg_in = 0; ch->cfg_out = 0; ch->cfg_out_sent = 0;
				put16(r, ch->lcid); put16(r + 2, scid); put16(r + 4, 0); put16(r + 6, 0);
			} else {
				put16(r, 0); put16(r + 2, scid); put16(r + 4, 2); put16(r + 6, 0);
			}
			sig_send(c, 0x03, id, r, 8);
			break;
		}
		case 0x03: { /* Connection Response */
			u16 dcid = le16(d), scid = le16(d + 2), res = le16(d + 4);
			struct chan *ch = chan_by_lcid(c, scid);
			if (ch && res == 0) { ch->rcid = dcid; ch->connected = 1; }
			else if (ch && res != 1) ch->open_req_sent = 0;
			break;
		}
		case 0x04: { /* Configuration Request */
			u16 dcid = le16(d), flags = le16(d + 2);
			struct chan *ch = chan_by_lcid(c, dcid);
			u8 r[6];
			put16(r, ch ? ch->rcid : 0); put16(r + 2, flags & 1); put16(r + 4, 0);
			sig_send(c, 0x05, id, r, 6);
			if (ch && !(flags & 1)) ch->cfg_in = 1;
			break;
		}
		case 0x05: { /* Configuration Response */
			u16 scid = le16(d), res = le16(d + 4);
			struct chan *ch = chan_by_lcid(c, scid);
			if (ch && res == 0) ch->cfg_out = 1;
			break;
		}
		case 0x06: { /* Disconnection Request */
			u16 dcid = le16(d), scid = le16(d + 2);
			struct chan *ch = chan_by_lcid(c, dcid);
			u8 r[4];
			put16(r, dcid); put16(r + 2, scid);
			sig_send(c, 0x07, id, r, 4);
			if (ch) { u16 l = ch->lcid; memset(ch, 0, sizeof *ch); ch->lcid = l; }
			c->hid_ready = 0;
			break;
		}
		case 0x07: break;
		case 0x08: sig_send(c, 0x09, id, d, len); break;          /* Echo */
		case 0x0A: { u8 r[4]; put16(r, le16(d)); put16(r + 2, 1); /* Info: nicht unterstuetzt */
			sig_send(c, 0x0B, id, r, 4); break; }
		case 0x01: case 0x09: case 0x0B: break;
		default: { u8 r[2] = { 0, 0 }; sig_send(c, 0x01, id, r, 2); break; }
		}
		p += 4 + len; n -= (u16)(4 + len);
	}
}

static void hid_input(struct conn *c, const u8 *p, u16 n)
{
	if (n < 4 || p[0] != 0xA1) return;
	u8 id = p[1];
	if (id >= 0x20 && id <= 0x3F && id != 0x3D) {
		c->buttons = (u16)(((p[2] << 8) | p[3]) & 0x1F9F);
		if (id == 0x20) {                 /* Status-Report: Modus neu setzen */
			u8 mode[3] = { 0x12, 0x00, 0x30 };
			hid_send(c, mode, 3);
		}
	}
}

static struct conn *conn_by_handle(u16 h)
{
	int i;
	for (i = 0; i < MAXCONN; i++)
		if (conns[i].used && conns[i].up && conns[i].handle == h) return &conns[i];
	return 0;
}

static void acl_input(const u8 *p, u32 n)
{
	if (n < 8) return;
	u16 h = le16(p) & 0x0FFF, pb = (le16(p) >> 12) & 3;
	if (pb == 1) return;                       /* Fortsetzungsfragment: ignorieren */
	struct conn *c = conn_by_handle(h);
	if (!c) return;
	u16 l2len = le16(p + 4), cid = le16(p + 6);
	if (l2len + 8u > n) l2len = (u16)(n - 8);
	const u8 *d = p + 8;
	if (cid == 0x0001) l2cap_signal(c, d, l2len);
	else if (cid == c->itr.lcid) hid_input(c, d, l2len);
	check_ready(c);
}

/* ------------------------------------------------------------------ */
/* HCI                                                                  */
/* ------------------------------------------------------------------ */

#define MAXKEYS 16
static u8 keys_addr[MAXKEYS][6];
static u8 keys_key[MAXKEYS][16];
static u8 nkeys;

enum { ST_OFF, ST_INIT, ST_RESET, ST_KEYS, ST_SCAN, ST_READY, ST_DEAD };
static u8 state = ST_OFF;
static u32 st_t0, cred_t0, bt_retry_at;

static int addr_eq(const u8 *a, const u8 *b) { int i; for (i = 0; i < 6; i++) if (a[i] != b[i]) return 0; return 1; }

static u32 nlogged_evt;
static void hci_event(const u8 *e, u32 n)
{
	btd_evts++;
	btd_lastevt = n >= 5 ? ((u32)e[0] << 16) | ((u32)e[4] << 8) | e[3] : e[0];
	if (n < 2) return;
	if (nlogged_evt < 60) {
		u32 i;
		nlogged_evt++;
		ltime(); lputs("HCI-Event "); lhex(e[0]); lputs(":");
		for (i = 2; i < n && i < 14; i++) { lputs(" "); lhex(e[i]); }
		lputs("\n");
	}
	u8 code = e[0];
	const u8 *p = e + 2;
	int i;
	switch (code) {
	case 0x0E: { /* Command Complete */
		u16 op = le16(p + 1);
		/* Es ist immer nur ein Befehl unterwegs: Bestätigung gehört zum zuletzt gesendeten */
		if (op != last_sent_op && (op & 0xFF) == (last_sent_op & 0xFF)) op = last_sent_op;
		hci_credits = p[0] ? p[0] : 0;
		if (hci_credits > 1) hci_credits = 1;
		if (state == ST_RESET && op == 0x0C03) {
			u8 prm[7] = { 0, 0, 0, 0, 0, 0, 1 };      /* alle gespeicherten Keys lesen */
			hci_cmd(0x0C0D, prm, 7);
			state = ST_KEYS;
		} else if (state == ST_KEYS && op == 0x0C0D) {
			u8 pt[2] = { 0x00, 0x20 };               /* Page-Timeout */
			u8 se = 0x02;                            /* Page Scan an */
			hci_cmd(0x0C18, pt, 2);
			hci_cmd(0x0C1A, &se, 1);
			state = ST_SCAN;
		} else if (state == ST_SCAN && op == 0x0C1A) {
			state = ST_READY;
			ltime(); lputs("HCI bereit, Page Scan an\n");
		}
		break;
	}
	case 0x0F: /* Command Status */
		hci_credits = p[1] ? 1 : 0;
		break;
	case 0x15: { /* Return Link Keys */
		u8 num = p[0];
		for (i = 0; i < num && nkeys < MAXKEYS; i++) {
			memcpy(keys_addr[nkeys], p + 1 + i * 22, 6);
			memcpy(keys_key[nkeys], p + 7 + i * 22, 16);
			nkeys++;
		}
		break;
	}
	case 0x04: { /* Connection Request */
		struct conn *c = 0;
		for (i = 0; i < MAXCONN; i++) if (!conns[i].used) { c = &conns[i]; break; }
		if (c && p[9] == 0x01) {                    /* ACL */
			u8 prm[7];
			memset(c, 0, sizeof *c);
			c->used = 1;
			memcpy(c->bdaddr, p, 6);
			c->ctl.lcid = (u16)(0x40 + (c - conns) * 2);
			c->itr.lcid = (u16)(0x41 + (c - conns) * 2);
			memcpy(prm, p, 6); prm[6] = 0x00;       /* Master werden */
			hci_cmd(0x0409, prm, 7);
		} else {
			u8 prm[7];
			memcpy(prm, p, 6); prm[6] = 0x0D;
			hci_cmd(0x040A, prm, 7);
		}
		break;
	}
	case 0x03: { /* Connection Complete */
		for (i = 0; i < MAXCONN; i++) {
			struct conn *c = &conns[i];
			if (c->used && !c->up && addr_eq(c->bdaddr, p + 3)) {
				ltime(); lputs("ACL-Verbindung Status "); lhex(p[0]); lputs("\n");
				if (p[0] == 0) { c->up = 1; c->handle = le16(p + 1) & 0x0FFF; c->t_up = mftb(); }
				else c->used = 0;
			}
		}
		break;
	}
	case 0x05: { /* Disconnection Complete */
		u16 h = le16(p + 1) & 0x0FFF;
		struct conn *c = conn_by_handle(h);
		if (c) memset(c, 0, sizeof *c);
		break;
	}
	case 0x17: { /* Link Key Request */
		for (i = 0; i < nkeys; i++)
			if (addr_eq(keys_addr[i], p)) {
				u8 prm[22];
				memcpy(prm, p, 6); memcpy(prm + 6, keys_key[i], 16);
				hci_cmd(0x040B, prm, 22);
				return;
			}
		hci_cmd(0x040C, p, 6);
		break;
	}
	case 0x16: /* PIN Code Request: ablehnen */
		hci_cmd(0x040E, p, 6);
		break;
	default:
		break;
	}
}

/* ------------------------------------------------------------------ */
/* Hauptschleife, wird einmal pro PAD-Abfrage aufgerufen               */
/* ------------------------------------------------------------------ */

static u8 stash[ACL_BUF];
static u32 stash_len, stash_t0;

static int conn_pending(void)
{
	int i;
	for (i = 0; i < MAXCONN; i++) if (conns[i].used && !conns[i].up) return 1;
	return 0;
}

static void bt_start(void)
{
	int i;
	if (!M) {
		M = (volatile struct ipcmem *)UNCACHED(&ipcmem_storage);
		dc_flush_range(&ipcmem_storage, sizeof ipcmem_storage);
	}
	for (i = 0; i < NSLOTS; i++) busy[i] = done[i] = 0;
	/* falls noch eine alte Antwort ansteht: wegquittieren */
	ipc_poll();
	bt_fd = ios_open_sync("/dev/usb/oh1/57e/305");
	btd_opens++;
	if (bt_fd < 0) {
		/* USB-Bus nach IOS-Neuladen evtl. noch nicht bereit: später erneut */
		static u32 tries, t_last;
		if (tries == 0 || tries % 8 == 0) { ltime(); lputs("Bluetooth oeffnen: "); ldec(bt_fd); lputs(" (Versuch "); ldec((s32)tries + 1); lputs(")\n"); }
		tries++;
		t_last = mftb();
		(void)t_last;
		state = tries > 60 ? ST_DEAD : ST_OFF;
		bt_retry_at = mftb() + 250u * TB_PER_MS;
		return;
	}
	ltime(); lputs("Bluetooth geoeffnet, fd "); ldec(bt_fd); lputs("\n");
	hci_credits = 1;
	hci_cmd(0x0C03, 0, 0);                         /* HCI Reset */
	state = ST_RESET;
	st_t0 = mftb();
}

static void bt_poll(void)
{
	int i, guard;
	if (state == ST_OFF) {
		if ((s32)(mftb() - bt_retry_at) < 0) return;
		bt_start();
	}
	if (state == ST_OFF) return;
	if (state == ST_DEAD) return;

	for (guard = 0; guard < 16; guard++) {
		int progress = 0;
		ipc_poll();
		if (!busy[SLOT_EVT]) {
			if (done[SLOT_EVT]) {
				s32 r = (s32)M->s[SLOT_EVT].req.result;
				btd_evtres = (u32)r;
				done[SLOT_EVT] = 0;
				if (r > 0) {
					static u8 e[EVT_BUF];
					u32 n = (u32)r > EVT_BUF ? EVT_BUF : (u32)r;
					unc_read(e, M->evtbuf, n);
					{
						static int nraw;
						if (nraw < 3) {
							nraw++;
							ltime(); lputs("roh:");
							lputs(" "); lhex(((volatile u32 *)M->evtbuf)[0]);
							lputs(" "); lhex(((volatile u32 *)M->evtbuf)[1]);
							lputs(" "); lhex(((volatile u32 *)M->evtbuf)[2]);
							lputs(" n="); ldec((s32)n); lputs("\n");
						}
					}
					hci_event(e, n);
				}
				progress = 1;
			}
			usb_xfer_async(SLOT_EVT, USBV0_INTRMSG, 0x81, EVT_BUF, M->evtbuf);
			btd_evtreq++;
		}
		/* zurueckgehaltenes ACL-Paket (kam vor "Connection Complete") */
		if (stash_len) {
			if (conn_by_handle(le16(stash) & 0x0FFF) || mftb() - stash_t0 > 500u * TB_PER_MS) {
				u32 n = stash_len;
				stash_len = 0;
				acl_input(stash, n);
				progress = 1;
			}
		}
		if (!busy[SLOT_ACLIN] && !stash_len) {
			if (done[SLOT_ACLIN]) {
				s32 r = (s32)M->s[SLOT_ACLIN].req.result;
				done[SLOT_ACLIN] = 0;
				if (r > 0) {
					static u8 a[ACL_BUF];
					u32 n = (u32)r > ACL_BUF ? ACL_BUF : (u32)r;
					unc_read(a, M->aclbuf, n);
					if (n >= 2 && !conn_by_handle(le16(a) & 0x0FFF) && conn_pending()) {
						memcpy(stash, a, n);
						stash_len = n;
						stash_t0 = mftb();
					} else {
						acl_input(a, n);
					}
				}
				progress = 1;
			}
			if (!stash_len)
				usb_xfer_async(SLOT_ACLIN, USBV0_BLKMSG, 0x82, ACL_BUF, M->aclbuf);
		}
		if (done[SLOT_CMD]) { done[SLOT_CMD] = 0; progress = 1; btd_cmdres = M->s[SLOT_CMD].req.result; }
		if (done[SLOT_ACLOUT]) { done[SLOT_ACLOUT] = 0; progress = 1; }
		tx_pump();
		if (!progress && !(IPC_REG[1] & 0x04)) break;
	}

	/* verlorene Befehlsfreigabe wiederherstellen */
	if (hci_credits) cred_t0 = mftb();
	else if (mftb() - cred_t0 > 1000u * TB_PER_MS) { hci_credits = 1; cred_t0 = mftb(); }

	/* Init haengt? Nach 3 s nochmal komplett von vorn mit Reset */
	if (state != ST_READY && mftb() - st_t0 > 3000u * TB_PER_MS) {
		hci_credits = 1;
		cmdq.head = cmdq.tail = 0;
		hci_cmd(0x0C03, 0, 0);
		state = ST_RESET;
		st_t0 = mftb();
	}

	/* Fallback: Wiimote oeffnet keine Kanaele -> selbst oeffnen */
	for (i = 0; i < MAXCONN; i++) {
		struct conn *c = &conns[i];
		if (!c->up) continue;
		if (mftb() - c->t_up > 1000u * TB_PER_MS) {
			if (!c->ctl.connected && !c->ctl.open_req_sent) chan_connect(c, &c->ctl, PSM_CTL);
			if (c->ctl.connected && !c->itr.connected && !c->itr.open_req_sent)
				chan_connect(c, &c->itr, PSM_ITR);
		}
		check_ready(c);
	}
	tx_pump();
}

