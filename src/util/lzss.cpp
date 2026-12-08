#include "lzss.h"

#include <fstream>

namespace fv {

Bytes readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw FormatError("cannot open " + path);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void writeFile(const std::string& path, const Bytes& data) {
    std::ofstream f(path, std::ios::binary);
    if (!f) throw FormatError("cannot write " + path);
    f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

namespace lzss {

static constexpr int N = 4096;
static constexpr int F = 18;
static constexpr int THRESHOLD = 2;

Bytes decompress(const uint8_t* src, size_t srcLen, size_t outLen) {
    Bytes out;
    out.reserve(outLen);
    uint8_t ring[N] = {};
    int r = N - F;
    unsigned flags = 0;
    size_t i = 0;
    while (out.size() < outLen) {
        flags >>= 1;
        if (!(flags & 0x100)) {
            if (i >= srcLen) break;
            flags = src[i++] | 0xFF00u;
        }
        if (flags & 1) {
            if (i >= srcLen) break;
            uint8_t c = src[i++];
            out.push_back(c);
            ring[r] = c;
            r = (r + 1) & (N - 1);
        } else {
            if (i + 1 >= srcLen) break;
            int a = src[i], b = src[i + 1];
            i += 2;
            int pos = a | ((b & 0xF0) << 4);
            int len = (b & 0x0F) + THRESHOLD + 1;
            for (int k = 0; k < len && out.size() < outLen; ++k) {
                uint8_t c = ring[(pos + k) & (N - 1)];
                out.push_back(c);
                ring[r] = c;
                r = (r + 1) & (N - 1);
            }
        }
    }
    if (out.size() != outLen) throw FormatError("LZSS stream ended early");
    return out;
}

// Greedy encoder with hash chains over the logical ring buffer. Positions are
// tracked in "virtual" stream coordinates where the first N-F bytes are the
// zero-filled prefix of the ring, so matches into the initial zeros are legal
// exactly like the decoder expects.
Bytes compress(const uint8_t* src, size_t srcLen) {
    const size_t pre = N - F;
    std::vector<uint8_t> v(pre + srcLen, 0);
    std::copy(src, src + srcLen, v.begin() + pre);
    const size_t total = v.size();

    constexpr int HBITS = 15;
    std::vector<int32_t> head(1 << HBITS, -1), prev(total, -1);
    auto hash = [&](size_t p) {
        return ((v[p] << 10) ^ (v[p + 1] << 5) ^ v[p + 2]) & ((1 << HBITS) - 1);
    };
    auto insert = [&](size_t p) {
        if (p + 2 >= total) return;
        int h = hash(p);
        prev[p] = head[h];
        head[h] = int32_t(p);
    };
    // Seed the zero prefix (only the tail can ever be referenced).
    for (size_t p = (pre > size_t(N) ? pre - N : 0); p < pre; ++p) insert(p);

    Bytes out;
    out.reserve(srcLen / 2 + 64);
    size_t flagPos = 0;
    int bit = 8;
    size_t p = pre;
    while (p < total) {
        if (bit == 8) {
            flagPos = out.size();
            out.push_back(0);
            bit = 0;
        }
        int bestLen = 0;
        size_t bestPos = 0;
        size_t maxLen = std::min<size_t>(F, total - p);
        if (maxLen > size_t(THRESHOLD) && p + 2 < total) {
            int cand = head[hash(p)];
            int chain = 0;
            // Window: decoder ring holds the last N bytes; but writing the
            // current match overwrites ring slots, so keep distance <= N - F.
            while (cand >= 0 && chain < 256) {
                size_t c = size_t(cand);
                if (p - c > size_t(N - F)) break;
                size_t l = 0;
                while (l < maxLen && v[c + l] == v[p + l]) ++l;
                if (int(l) > bestLen) {
                    bestLen = int(l);
                    bestPos = c;
                    if (l == maxLen) break;
                }
                cand = prev[c];
                ++chain;
            }
        }
        if (bestLen > THRESHOLD) {
            // Ring index of virtual position x is x mod N (prefix starts at 0
            // which maps to ring index 0 .. and stream byte 0 sits at N-F).
            int ringPos = int(bestPos % N);
            out.push_back(uint8_t(ringPos & 0xFF));
            out.push_back(uint8_t(((ringPos >> 4) & 0xF0) | (bestLen - THRESHOLD - 1)));
            for (int k = 0; k < bestLen; ++k) insert(p + k);
            p += size_t(bestLen);
        } else {
            out[flagPos] |= uint8_t(1 << bit);
            out.push_back(v[p]);
            insert(p);
            ++p;
        }
        ++bit;
    }
    return out;
}

}  // namespace lzss
}  // namespace fv
