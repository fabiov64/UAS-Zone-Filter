/*
 * gzip.c — self-contained gzip / DEFLATE decompressor (no zlib dependency).
 *
 * Lets the app open gzip-compressed input directly (e.g. the D-Flight
 * UASZones_ITA_*.json.gz export), mirroring the Android build. The INFLATE core
 * follows the public-domain "puff" reference implementation by Mark Adler
 * (RFC 1951); gz_inflate() adds the gzip container handling (RFC 1952) and a
 * growable output buffer so the decompressed size need not be known in advance.
 */

#include "gzip.h"

#include <stdlib.h>
#include <string.h>

#define MAXBITS   15    /* maximum bits in a code */
#define MAXLCODES 286   /* maximum number of literal/length codes */
#define MAXDCODES 30    /* maximum number of distance codes */
#define FIXLCODES 288   /* number of fixed literal/length codes */

typedef struct {
    /* input state */
    const unsigned char *in;    /* input buffer */
    size_t               inlen; /* available input */
    size_t               inpos; /* bytes consumed so far */
    int                  bitbuf;/* bit accumulator */
    int                  bitcnt;/* number of bits in the accumulator */
    int                  error; /* set when input is exhausted or exhausted */
    /* output state (grown on demand) */
    unsigned char       *out;
    size_t               outlen;
    size_t               outcap;
} state;

typedef struct {
    short *count;   /* number of symbols of each length */
    short *symbol;  /* canonically ordered symbols */
} huffman;

/* Append one byte to the output, growing the buffer as needed. */
static int out_putc(state *s, unsigned char c) {
    if (s->outlen + 1 > s->outcap) {
        size_t nc = s->outcap ? s->outcap * 2 : 65536;
        while (s->outlen + 1 > nc) nc *= 2;
        unsigned char *nb = realloc(s->out, nc);
        if (!nb) { s->error = 1; return -1; }
        s->out = nb;
        s->outcap = nc;
    }
    s->out[s->outlen++] = c;
    return 0;
}

/* Return need bits from the input, least-significant bit first. Flags an error
 * (and returns 0 bits) when the input runs out. */
static int bits(state *s, int need) {
    long val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->inpos >= s->inlen) { s->error = 1; return 0; }
        val |= (long)(s->in[s->inpos++]) << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = (int)(val >> need);
    s->bitcnt -= need;
    return (int)(val & ((1L << need) - 1));
}

/* Decode one symbol using the canonical Huffman table h. Returns the symbol, or
 * a negative value on an invalid code. */
static int decode(state *s, const huffman *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= MAXBITS; len++) {
        code |= bits(s, 1);
        if (s->error) return -10;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -10;
}

/* Build the canonical Huffman table from a list of code lengths. Returns 0 for
 * a complete code, >0 for an incomplete one, <0 for an over-subscribed one. */
static int construct(huffman *h, const short *length, int n) {
    short offs[MAXBITS + 1];
    for (int len = 0; len <= MAXBITS; len++) h->count[len] = 0;
    for (int symbol = 0; symbol < n; symbol++) h->count[length[symbol]]++;
    if (h->count[0] == n) return 0;    /* no codes at all: complete but empty */

    int left = 1;
    for (int len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return left;     /* over-subscribed */
    }

    offs[1] = 0;
    for (int len = 1; len < MAXBITS; len++)
        offs[len + 1] = offs[len] + h->count[len];
    for (int symbol = 0; symbol < n; symbol++)
        if (length[symbol] != 0) h->symbol[offs[length[symbol]]++] = symbol;

    return left;
}

/* Decode literal/length/distance codes until an end-of-block symbol. */
static int codes(state *s, const huffman *lencode, const huffman *distcode) {
    static const short lens[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const short lext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const short dists[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577 };
    static const short dext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

    int symbol;
    do {
        if (s->error) return -13;
        symbol = decode(s, lencode);
        if (symbol < 0) return symbol;
        if (symbol < 256) {                 /* literal byte */
            if (out_putc(s, (unsigned char)symbol)) return -1;
        } else if (symbol > 256) {          /* length/distance pair */
            symbol -= 257;
            if (symbol >= 29) return -10;
            int len = lens[symbol] + bits(s, lext[symbol]);
            symbol = decode(s, distcode);
            if (symbol < 0) return symbol;
            unsigned dist = (unsigned)(dists[symbol] + bits(s, dext[symbol]));
            if (dist > s->outlen) return -11;   /* distance before start */
            for (int i = 0; i < len; i++)
                if (out_putc(s, s->out[s->outlen - dist])) return -1;
        }
    } while (symbol != 256);
    return 0;
}

/* Process a stored (uncompressed) block. */
static int stored(state *s) {
    s->bitbuf = 0;
    s->bitcnt = 0;                       /* discard bits to the byte boundary */
    if (s->inpos + 4 > s->inlen) return -2;
    unsigned len  = (unsigned)s->in[s->inpos] | ((unsigned)s->in[s->inpos + 1] << 8);
    unsigned nlen = (unsigned)s->in[s->inpos + 2] | ((unsigned)s->in[s->inpos + 3] << 8);
    s->inpos += 4;
    if ((len ^ 0xffffu) != nlen) return -3;
    if (s->inpos + len > s->inlen) return -2;
    for (unsigned i = 0; i < len; i++)
        if (out_putc(s, s->in[s->inpos++])) return -1;
    return 0;
}

/* Process a block compressed with the fixed Huffman codes. */
static int fixed(state *s) {
    static int virgin = 1;
    static short lencnt[MAXBITS + 1], lensym[FIXLCODES];
    static short distcnt[MAXBITS + 1], distsym[MAXDCODES];
    static huffman lencode, distcode;

    if (virgin) {
        short lengths[FIXLCODES];
        int symbol;
        lencode.count = lencnt;   lencode.symbol = lensym;
        distcode.count = distcnt; distcode.symbol = distsym;
        for (symbol = 0;   symbol < 144; symbol++) lengths[symbol] = 8;
        for (;             symbol < 256; symbol++) lengths[symbol] = 9;
        for (;             symbol < 280; symbol++) lengths[symbol] = 7;
        for (;             symbol < FIXLCODES; symbol++) lengths[symbol] = 8;
        construct(&lencode, lengths, FIXLCODES);
        for (symbol = 0; symbol < MAXDCODES; symbol++) lengths[symbol] = 5;
        construct(&distcode, lengths, MAXDCODES);
        virgin = 0;
    }
    return codes(s, &lencode, &distcode);
}

/* Process a block compressed with dynamic Huffman codes. */
static int dynamic(state *s) {
    static const short order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    short lengths[MAXLCODES + MAXDCODES];
    short lencnt[MAXBITS + 1], lensym[MAXLCODES];
    short distcnt[MAXBITS + 1], distsym[MAXDCODES];
    huffman lencode  = { lencnt,  lensym  };
    huffman distcode = { distcnt, distsym };

    int nlen  = bits(s, 5) + 257;
    int ndist = bits(s, 5) + 1;
    int ncode = bits(s, 4) + 4;
    if (nlen > MAXLCODES || ndist > MAXDCODES) return -3;

    /* Read the code-length code lengths and build their Huffman table. */
    for (int i = 0; i < 19; i++) lengths[i] = 0;
    for (int i = 0; i < ncode; i++) lengths[order[i]] = (short)bits(s, 3);
    if (s->error) return -13;
    int err = construct(&lencode, lengths, 19);
    if (err != 0) return -4;

    /* Expand them into the literal/length and distance code lengths. */
    int index = 0;
    while (index < nlen + ndist) {
        int symbol = decode(s, &lencode);
        if (symbol < 0) return symbol;
        if (symbol < 16) {
            lengths[index++] = (short)symbol;
        } else {
            int len = 0;
            if (symbol == 16) {
                if (index == 0) return -5;
                len = lengths[index - 1];
                symbol = 3 + bits(s, 2);
            } else if (symbol == 17) {
                symbol = 3 + bits(s, 3);
            } else {
                symbol = 11 + bits(s, 7);
            }
            if (index + symbol > nlen + ndist) return -6;
            while (symbol--) lengths[index++] = (short)len;
        }
    }
    if (s->error) return -13;
    if (lengths[256] == 0) return -9;   /* no end-of-block code */

    err = construct(&lencode, lengths, nlen);
    if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1])) return -7;
    err = construct(&distcode, lengths + nlen, ndist);
    if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1])) return -8;

    return codes(s, &lencode, &distcode);
}

/* Inflate a raw DEFLATE stream held in s. */
static int inflate_raw(state *s) {
    int last, err;
    do {
        last = bits(s, 1);
        int type = bits(s, 2);
        if (s->error) return -13;
        if (type == 0)      err = stored(s);
        else if (type == 1) err = fixed(s);
        else if (type == 2) err = dynamic(s);
        else                return -1;
        if (err) return err;
    } while (!last);
    return 0;
}

int gz_is_gzip(const unsigned char *data, size_t n) {
    return n >= 2 && data[0] == 0x1f && data[1] == 0x8b;
}

int gz_inflate(const unsigned char *src, size_t srclen, char **out, size_t *out_len) {
    /* gzip header (RFC 1952): 10 fixed bytes + optional fields, then the DEFLATE
     * payload, then an 8-byte trailer (CRC32 + ISIZE). */
    if (srclen < 18) return 0;                       /* header(10) + trailer(8) */
    if (src[0] != 0x1f || src[1] != 0x8b || src[2] != 8) return 0;  /* magic + CM=deflate */

    unsigned flg = src[3];
    size_t pos = 10;
    if (flg & 0x04) {                                /* FEXTRA */
        if (pos + 2 > srclen) return 0;
        unsigned xlen = (unsigned)src[pos] | ((unsigned)src[pos + 1] << 8);
        pos += 2 + xlen;
    }
    if (flg & 0x08) { while (pos < srclen && src[pos]) pos++; pos++; }  /* FNAME */
    if (flg & 0x10) { while (pos < srclen && src[pos]) pos++; pos++; }  /* FCOMMENT */
    if (flg & 0x02) pos += 2;                         /* FHCRC */
    if (pos + 8 > srclen) return 0;

    /* ISIZE: original size modulo 2^32 — a good initial capacity hint. */
    size_t tail = srclen - 4;
    size_t isize = (size_t)src[tail] | ((size_t)src[tail + 1] << 8) |
                   ((size_t)src[tail + 2] << 16) | ((size_t)src[tail + 3] << 24);

    state s;
    memset(&s, 0, sizeof s);
    s.in     = src + pos;
    s.inlen  = srclen - pos - 8;                      /* exclude the trailer */
    s.outcap = isize ? isize + 1 : 65536;
    s.out    = malloc(s.outcap);
    if (!s.out) return 0;

    int err = inflate_raw(&s);
    if (err != 0 || s.error) { free(s.out); return 0; }

    /* NUL-terminate (the JSON parser takes an explicit length, but keeping the
     * buffer terminated matches the uncompressed path). */
    if (s.outlen + 1 > s.outcap) {
        unsigned char *nb = realloc(s.out, s.outlen + 1);
        if (!nb) { free(s.out); return 0; }
        s.out = nb;
    }
    s.out[s.outlen] = 0;

    *out     = (char *)s.out;
    *out_len = s.outlen;
    return 1;
}
