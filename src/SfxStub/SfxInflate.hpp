#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace quickarc::sfx {

inline uint32_t ComputeCrc32(const uint8_t* data, size_t len, uint32_t seed = 0) noexcept {
    static const auto table = []() {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = ~seed;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

namespace detail {

class BitReader {
public:
    BitReader(const uint8_t* data, size_t size) noexcept
        : data_(data), size_(size) {}

    void EnsureBits(int n) noexcept {
        while (bitCount_ < n && bytePos_ < size_) {
            bitBuf_ |= static_cast<uint64_t>(data_[bytePos_++]) << bitCount_;
            bitCount_ += 8;
        }
    }

    bool ReadBits(int n, uint32_t& out) noexcept {
        if (n == 0) {
            out = 0;
            return true;
        }
        EnsureBits(n);
        if (bitCount_ < n) return false;
        out = static_cast<uint32_t>(bitBuf_ & ((1ull << n) - 1ull));
        bitBuf_ >>= n;
        bitCount_ -= n;
        return true;
    }

    void AlignToByte() noexcept {
        int drop = bitCount_ & 7;
        bitBuf_ >>= drop;
        bitCount_ -= drop;
    }

    bool ReadAlignedBytes(uint8_t* dst, size_t len) noexcept {
        AlignToByte();
        size_t copied = 0;
        while (copied < len && bitCount_ >= 8) {
            dst[copied++] = static_cast<uint8_t>(bitBuf_ & 0xFFu);
            bitBuf_ >>= 8;
            bitCount_ -= 8;
        }
        size_t rem = len - copied;
        if (rem > 0) {
            if (bytePos_ + rem > size_) return false;
            std::memcpy(dst + copied, data_ + bytePos_, rem);
            bytePos_ += rem;
        }
        return true;
    }

    uint32_t PeekBits(int n) noexcept {
        EnsureBits(n);
        return static_cast<uint32_t>(bitBuf_ & ((1ull << n) - 1ull));
    }

    bool DropBits(int n) noexcept {
        if (bitCount_ < n) return false;
        bitBuf_ >>= n;
        bitCount_ -= n;
        return true;
    }

    int AvailableBits() const noexcept { return bitCount_; }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t bytePos_ = 0;
    uint64_t bitBuf_ = 0;
    int bitCount_ = 0;
};

struct HuffmanTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<uint16_t> symbols;
    int maxLen = 0;
    bool empty = true;

    bool Build(const int* lengths, int numSymbols) {
        count.fill(0);
        symbols.clear();
        maxLen = 0;
        empty = true;

        for (int i = 0; i < numSymbols; ++i) {
            int len = lengths[i];
            if (len < 0 || len > kMaxBits) return false;
            if (len > 0) {
                count[len]++;
                if (len > maxLen) maxLen = len;
            }
        }
        if (maxLen == 0) {
            // Empty tree is legal for dynamic distance tables when block has only literals.
            empty = true;
            return true;
        }

        int left = 1;
        for (int len = 1; len <= maxLen; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false; // Over-subscribed
        }

        std::array<int, kMaxBits + 1> offsets{};
        int total = 0;
        for (int len = 1; len <= maxLen; ++len) {
            offsets[len] = total;
            total += count[len];
        }
        symbols.resize(static_cast<size_t>(total));
        for (int sym = 0; sym < numSymbols; ++sym) {
            int len = lengths[sym];
            if (len != 0) {
                symbols[static_cast<size_t>(offsets[len]++)] = static_cast<uint16_t>(sym);
            }
        }
        empty = false;
        return true;
    }

    bool Decode(BitReader& br, uint16_t& outSym) const noexcept {
        if (empty) return false;
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= maxLen; ++len) {
            uint32_t bit = 0;
            if (!br.ReadBits(1, bit)) return false;
            code |= static_cast<int>(bit);
            int c = count[len];
            if (code - c < first) {
                outSym = symbols[static_cast<size_t>(index + (code - first))];
                return true;
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return false;
    }
};

inline bool BuildFixedTrees(HuffmanTable& litLen, HuffmanTable& dist) {
    int llLengths[288];
    for (int i = 0; i <= 143; ++i) llLengths[i] = 8;
    for (int i = 144; i <= 255; ++i) llLengths[i] = 9;
    for (int i = 256; i <= 279; ++i) llLengths[i] = 7;
    for (int i = 280; i <= 287; ++i) llLengths[i] = 8;

    int distLengths[32];
    for (int i = 0; i < 32; ++i) distLengths[i] = 5;

    return litLen.Build(llLengths, 288) && dist.Build(distLengths, 32);
}

inline bool BuildDynamicTrees(BitReader& br, HuffmanTable& litLen, HuffmanTable& dist) {
    uint32_t hlitRaw = 0, hdistRaw = 0, hclenRaw = 0;
    if (!br.ReadBits(5, hlitRaw) || !br.ReadBits(5, hdistRaw) || !br.ReadBits(4, hclenRaw)) {
        return false;
    }
    int hlit = static_cast<int>(hlitRaw) + 257;
    int hdist = static_cast<int>(hdistRaw) + 1;
    int hclen = static_cast<int>(hclenRaw) + 4;
    if (hlit > 286 || hdist > 30) return false;

    static constexpr int kOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };
    int codeLenLengths[19]{};
    for (int i = 0; i < hclen; ++i) {
        uint32_t v = 0;
        if (!br.ReadBits(3, v)) return false;
        codeLenLengths[kOrder[i]] = static_cast<int>(v);
    }

    HuffmanTable codeLenTree;
    if (!codeLenTree.Build(codeLenLengths, 19) || codeLenTree.empty) return false;

    int total = hlit + hdist;
    int lengths[320]{};
    int idx = 0;
    while (idx < total) {
        uint16_t sym = 0;
        if (!codeLenTree.Decode(br, sym)) return false;
        if (sym < 16) {
            lengths[idx++] = static_cast<int>(sym);
        } else if (sym == 16) {
            if (idx == 0) return false;
            uint32_t extra = 0;
            if (!br.ReadBits(2, extra)) return false;
            int repeat = 3 + static_cast<int>(extra);
            if (idx + repeat > total) return false;
            int prev = lengths[idx - 1];
            for (int r = 0; r < repeat; ++r) lengths[idx++] = prev;
        } else if (sym == 17) {
            uint32_t extra = 0;
            if (!br.ReadBits(3, extra)) return false;
            int repeat = 3 + static_cast<int>(extra);
            if (idx + repeat > total) return false;
            for (int r = 0; r < repeat; ++r) lengths[idx++] = 0;
        } else if (sym == 18) {
            uint32_t extra = 0;
            if (!br.ReadBits(7, extra)) return false;
            int repeat = 11 + static_cast<int>(extra);
            if (idx + repeat > total) return false;
            for (int r = 0; r < repeat; ++r) lengths[idx++] = 0;
        } else {
            return false;
        }
    }

    if (lengths[256] == 0) return false; // End-of-block symbol must have non-zero code length
    return litLen.Build(lengths, hlit) && dist.Build(lengths + hlit, hdist);
}

inline bool DecodeHuffmanBlock(
    BitReader& br,
    const HuffmanTable& litLen,
    const HuffmanTable& dist,
    std::vector<uint8_t>& out,
    size_t maxOutSize) {
    static constexpr uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        uint16_t sym = 0;
        if (!litLen.Decode(br, sym)) return false;
        if (sym < 256) {
            if (out.size() >= maxOutSize) return false;
            out.push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256) {
            return true;
        } else if (sym <= 285) {
            int lenIdx = static_cast<int>(sym) - 257;
            uint32_t extra = 0;
            if (!br.ReadBits(kLenExtra[lenIdx], extra)) return false;
            size_t matchLen = static_cast<size_t>(kLenBase[lenIdx] + extra);

            uint16_t dsym = 0;
            if (dist.empty || !dist.Decode(br, dsym) || dsym >= 30) return false;
            uint32_t dextra = 0;
            if (!br.ReadBits(kDistExtra[dsym], dextra)) return false;
            size_t matchDist = static_cast<size_t>(kDistBase[dsym] + dextra);

            if (matchDist == 0 || matchDist > out.size()) return false;
            if (out.size() + matchLen > maxOutSize) return false;

            // Byte-by-byte copy preserves overlapping LZ77 RLE backreferences (matchDist < matchLen).
            size_t startPos = out.size() - matchDist;
            out.reserve(out.size() + matchLen);
            for (size_t i = 0; i < matchLen; ++i) {
                out.push_back(out[startPos + i]);
            }
        } else {
            return false;
        }
    }
}

} // namespace detail

inline bool InflateRaw(
    const uint8_t* src,
    size_t srcLen,
    std::vector<uint8_t>& out,
    size_t maxOutSize) {
    out.clear();
    if (srcLen == 0) {
        return true;
    }

    detail::BitReader br(src, srcLen);
    detail::HuffmanTable fixedLitLen, fixedDist;
    bool fixedBuilt = false;

    for (;;) {
        uint32_t bfinal = 0, btype = 0;
        if (!br.ReadBits(1, bfinal) || !br.ReadBits(2, btype)) {
            return false;
        }

        if (btype == 0) {
            uint8_t hdr[4]{};
            if (!br.ReadAlignedBytes(hdr, 4)) return false;
            uint16_t len = static_cast<uint16_t>(hdr[0] | (hdr[1] << 8));
            uint16_t nlen = static_cast<uint16_t>(hdr[2] | (hdr[3] << 8));
            if (len != static_cast<uint16_t>(nlen ^ 0xFFFFu)) return false;
            if (out.size() + len > maxOutSize) return false;
            if (len > 0) {
                size_t prev = out.size();
                out.resize(prev + len);
                if (!br.ReadAlignedBytes(out.data() + prev, len)) return false;
            }
        } else if (btype == 1) {
            if (!fixedBuilt) {
                if (!detail::BuildFixedTrees(fixedLitLen, fixedDist)) return false;
                fixedBuilt = true;
            }
            if (!detail::DecodeHuffmanBlock(br, fixedLitLen, fixedDist, out, maxOutSize)) {
                return false;
            }
        } else if (btype == 2) {
            detail::HuffmanTable dynLitLen, dynDist;
            if (!detail::BuildDynamicTrees(br, dynLitLen, dynDist)) return false;
            if (!detail::DecodeHuffmanBlock(br, dynLitLen, dynDist, out, maxOutSize)) {
                return false;
            }
        } else {
            return false; // Reserved block type 3
        }

        if (bfinal != 0) {
            return true;
        }
    }
}

} // namespace quickarc::sfx
