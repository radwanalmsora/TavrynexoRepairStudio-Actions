// Based on the well-known canonical-Huffman decoding approach (puff), rewritten as a streaming decoder.
#include "inflate.h"
#include "binio.h"

namespace trs {
namespace {

constexpr int MAXBITS = 15;
constexpr int MAXLCODES = 286;
constexpr int MAXDCODES = 30;
constexpr int FIXLCODES = 288;

struct Err { int code; };  // 1 = input ended, 2 = data error

struct Huffman {
    short count[MAXBITS + 1];
    short symbol[FIXLCODES];
};

struct State {
    ByteSource* src;
    const InflateSink* sink;
    uint32_t bitbuf = 0;
    int bitcnt = 0;
    uint64_t consumed = 0;
    uint8_t win[32768];
    uint64_t out = 0;
    uint64_t flushed = 0;
    uint32_t crc = 0;

    int bits(int need) {
        uint32_t val = bitbuf;
        while (bitcnt < need) {
            int b = src->next();
            if (b < 0) throw Err{1};
            consumed++;
            val |= (uint32_t)b << bitcnt;
            bitcnt += 8;
        }
        bitbuf = val >> need;
        bitcnt -= need;
        return (int)(val & ((1u << need) - 1));
    }
    void flush() {
        size_t n = (size_t)(out - flushed);
        if (!n) return;
        crc = Crc32Update(crc, win, n);
        if (*sink) (*sink)(win, n);
        flushed = out;
    }
    void emit(uint8_t b) {
        win[out & 32767] = b;
        out++;
        if ((out & 32767) == 0) flush();
    }
};

int construct(Huffman* h, const short* length, int n) {
    for (int len = 0; len <= MAXBITS; len++) h->count[len] = 0;
    for (int s = 0; s < n; s++) h->count[length[s]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return left;
    }
    short offs[MAXBITS + 1];
    offs[1] = 0;
    for (int len = 1; len < MAXBITS; len++) offs[len + 1] = offs[len] + h->count[len];
    for (int s = 0; s < n; s++)
        if (length[s] != 0) h->symbol[offs[length[s]]++] = (short)s;
    return left;
}

int decode(State& s, const Huffman* h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= MAXBITS; len++) {
        code |= s.bits(1);
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    throw Err{2};
}

const short lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const short dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

void codes(State& s, const Huffman* lencode, const Huffman* distcode) {
    for (;;) {
        int symbol = decode(s, lencode);
        if (symbol < 256) s.emit((uint8_t)symbol);
        else if (symbol == 256) return;
        else {
            symbol -= 257;
            if (symbol >= 29) throw Err{2};
            int len = lens[symbol] + s.bits(lext[symbol]);
            int ds = decode(s, distcode);
            if (ds >= 30) throw Err{2};
            uint64_t dist = (uint64_t)dists[ds] + (uint64_t)s.bits(dext[ds]);
            if (dist > s.out) throw Err{2};
            while (len--) s.emit(s.win[(s.out - dist) & 32767]);
        }
    }
}

void stored(State& s) {
    s.bitbuf = 0;
    s.bitcnt = 0;
    int b[4];
    for (int i = 0; i < 4; i++) {
        b[i] = s.src->next();
        if (b[i] < 0) throw Err{1};
        s.consumed++;
    }
    unsigned len = (unsigned)(b[0] | (b[1] << 8));
    unsigned nlen = (unsigned)(b[2] | (b[3] << 8));
    if (len != (~nlen & 0xFFFF)) throw Err{2};
    while (len--) {
        int c = s.src->next();
        if (c < 0) throw Err{1};
        s.consumed++;
        s.emit((uint8_t)c);
    }
}

void fixedBlock(State& s) {
    static bool built = false;
    static Huffman lencode, distcode;
    if (!built) {
        short lengths[FIXLCODES];
        int sym = 0;
        for (; sym < 144; sym++) lengths[sym] = 8;
        for (; sym < 256; sym++) lengths[sym] = 9;
        for (; sym < 280; sym++) lengths[sym] = 7;
        for (; sym < FIXLCODES; sym++) lengths[sym] = 8;
        construct(&lencode, lengths, FIXLCODES);
        for (sym = 0; sym < MAXDCODES; sym++) lengths[sym] = 5;
        construct(&distcode, lengths, MAXDCODES);
        built = true;
    }
    codes(s, &lencode, &distcode);
}

void dynamicBlock(State& s) {
    static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    short lengths[MAXLCODES + MAXDCODES];
    Huffman lencode, distcode;
    int nlen = s.bits(5) + 257;
    int ndist = s.bits(5) + 1;
    int ncode = s.bits(4) + 4;
    if (nlen > MAXLCODES || ndist > MAXDCODES) throw Err{2};
    int index = 0;
    for (; index < ncode; index++) lengths[order[index]] = (short)s.bits(3);
    for (; index < 19; index++) lengths[order[index]] = 0;
    if (construct(&lencode, lengths, 19) != 0) throw Err{2};
    index = 0;
    while (index < nlen + ndist) {
        int symbol = decode(s, &lencode);
        if (symbol < 16) lengths[index++] = (short)symbol;
        else {
            int len = 0, rep;
            if (symbol == 16) {
                if (index == 0) throw Err{2};
                len = lengths[index - 1];
                rep = 3 + s.bits(2);
            } else if (symbol == 17) rep = 3 + s.bits(3);
            else rep = 11 + s.bits(7);
            if (index + rep > nlen + ndist) throw Err{2};
            while (rep--) lengths[index++] = (short)len;
        }
    }
    if (lengths[256] == 0) throw Err{2};
    int err = construct(&lencode, lengths, nlen);
    if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1])) throw Err{2};
    err = construct(&distcode, lengths + nlen, ndist);
    if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1])) throw Err{2};
    codes(s, &lencode, &distcode);
}

}  // namespace

InflateResult Inflate(ByteSource& src, const InflateSink& sink) {
    InflateResult r;
    State s;
    s.src = &src;
    s.sink = &sink;
    try {
        int last;
        do {
            last = s.bits(1);
            int type = s.bits(2);
            if (type == 0) stored(s);
            else if (type == 1) fixedBlock(s);
            else if (type == 2) dynamicBlock(s);
            else throw Err{2};
        } while (!last);
        r.ok = true;
    } catch (const Err& e) {
        r.ok = false;
        r.inputEnded = (e.code == 1);
    }
    s.flush();
    r.consumed = s.consumed;
    r.outBytes = s.out;
    r.crc = s.crc;
    return r;
}

}  // namespace trs
