#include "third_party/qrcodegen/qrcodegen.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace qrcodegen {

namespace {

// QR Version 1..10 specs for ECC Level L (index 0) and Level M (index 1).
struct VersionSpec {
    int total_codewords;
    int ec_codewords_per_block;
    int num_blocks;
};

// Table from ISO/IEC 18004 (Versions 1..10)
constexpr VersionSpec kSpecsL[10] = {
    {26,   7, 1}, {44,  10, 1}, {70,  15, 1}, {100, 20, 1}, {134, 26, 1},
    {172, 18, 2}, {196, 20, 2}, {242, 24, 2}, {292, 30, 2}, {346, 18, 4}
};

constexpr VersionSpec kSpecsM[10] = {
    {26,  10, 1}, {44,  16, 1}, {70,  26, 1}, {100, 18, 2}, {134, 24, 2},
    {172, 16, 4}, {196, 18, 4}, {242, 22, 4}, {292, 22, 5}, {346, 26, 5}
};

int dataCodewordsFor(int version, EccLevel ecl) noexcept {
    const VersionSpec& s = (ecl == EccLevel::Low) ? kSpecsL[version - 1] : kSpecsM[version - 1];
    return s.total_codewords - s.ec_codewords_per_block * s.num_blocks;
}

std::vector<int> alignmentPositions(int version) {
    if (version <= 1) {
        return {};
    }
    const int size = version * 4 + 17;
    const int num_align = version / 7 + 2;
    const int step = (version == 32) ? 26 : ((version * 4 + num_align * 2 + 1) / (num_align * 2 - 2)) * 2;
    std::vector<int> result;
    result.push_back(6);
    for (int pos = size - 7; static_cast<int>(result.size()) < num_align; pos -= step) {
        result.insert(result.begin() + 1, pos);
    }
    return result;
}

uint8_t gfMultiply(uint8_t x, uint8_t y) noexcept {
    uint8_t z = 0;
    for (int i = 7; i >= 0; --i) {
        z = static_cast<uint8_t>((z << 1) ^ ((z >> 7) * 0x11D));
        z ^= static_cast<uint8_t>(((y >> i) & 1) * x);
    }
    return z;
}

std::vector<uint8_t> reedSolomonComputeDivisor(int degree) {
    std::vector<uint8_t> result(static_cast<size_t>(degree), 0);
    result.back() = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (size_t j = 0; j < result.size(); ++j) {
            result[j] = gfMultiply(result[j], root);
            if (j + 1 < result.size()) {
                result[j] ^= result[j + 1];
            }
        }
        root = gfMultiply(root, 0x02);
    }
    return result;
}

std::vector<uint8_t> reedSolomonComputeRemainder(
    const uint8_t* data,
    size_t len,
    const std::vector<uint8_t>& divisor
) {
    std::vector<uint8_t> result(divisor.size(), 0);
    for (size_t i = 0; i < len; ++i) {
        const uint8_t factor = static_cast<uint8_t>(data[i] ^ result[0]);
        result.erase(result.begin());
        result.push_back(0);
        for (size_t j = 0; j < divisor.size(); ++j) {
            result[j] ^= gfMultiply(divisor[j], factor);
        }
    }
    return result;
}

void appendBits(uint32_t val, int len, std::vector<uint8_t>& bits) {
    for (int i = len - 1; i >= 0; --i) {
        bits.push_back(static_cast<uint8_t>((val >> i) & 1u));
    }
}

std::vector<uint8_t> addEccAndInterleave(
    const std::vector<uint8_t>& data,
    int version,
    EccLevel ecl
) {
    const VersionSpec& spec = (ecl == EccLevel::Low) ? kSpecsL[version - 1] : kSpecsM[version - 1];
    const int num_blocks = spec.num_blocks;
    const int block_ecc_len = spec.ec_codewords_per_block;
    const int raw_codewords = spec.total_codewords;
    const int num_short_blocks = num_blocks - (raw_codewords % num_blocks);
    const int short_block_len = raw_codewords / num_blocks;

    const auto rs_div = reedSolomonComputeDivisor(block_ecc_len);
    std::vector<std::vector<uint8_t>> blocks;
    blocks.reserve(static_cast<size_t>(num_blocks));

    size_t k = 0;
    for (int i = 0; i < num_blocks; ++i) {
        const int dat_len = short_block_len - block_ecc_len + (i < num_short_blocks ? 0 : 1);
        std::vector<uint8_t> dat(data.begin() + static_cast<std::ptrdiff_t>(k),
                                 data.begin() + static_cast<std::ptrdiff_t>(k + dat_len));
        k += static_cast<size_t>(dat_len);
        const auto ecc = reedSolomonComputeRemainder(dat.data(), dat.size(), rs_div);
        if (i < num_short_blocks) {
            dat.push_back(0);
        }
        dat.insert(dat.end(), ecc.begin(), ecc.end());
        blocks.push_back(std::move(dat));
    }

    std::vector<uint8_t> result;
    result.reserve(static_cast<size_t>(raw_codewords));
    for (size_t i = 0; i < blocks[0].size(); ++i) {
        for (int j = 0; j < num_blocks; ++j) {
            if (static_cast<int>(i) != short_block_len - block_ecc_len || j >= num_short_blocks) {
                result.push_back(blocks[static_cast<size_t>(j)][i]);
            }
        }
    }
    return result;
}

} // namespace

bool QrCode::getModule(int x, int y) const noexcept {
    if (x < 0 || y < 0 || x >= size_ || y >= size_) {
        return false;
    }
    return modules_[static_cast<size_t>(y * size_ + x)] != 0;
}

void QrCode::setFunctionModule(int x, int y, bool is_dark) {
    if (x < 0 || y < 0 || x >= size_ || y >= size_) {
        return;
    }
    const size_t idx = static_cast<size_t>(y * size_ + x);
    modules_[idx] = is_dark ? 1u : 0u;
    is_function_[idx] = 1u;
}

void QrCode::drawFinderPattern(int cx, int cy) {
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -4; dx <= 4; ++dx) {
            const int dist = std::max(std::abs(dx), std::abs(dy));
            const int xx = cx + dx;
            const int yy = cy + dy;
            if (xx >= 0 && xx < size_ && yy >= 0 && yy < size_) {
                setFunctionModule(xx, yy, dist != 2 && dist != 4);
            }
        }
    }
}

void QrCode::drawAlignmentPattern(int cx, int cy) {
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            setFunctionModule(cx + dx, cy + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
        }
    }
}

void QrCode::drawFunctionPatterns() {
    // Timing patterns.
    for (int i = 0; i < size_; ++i) {
        setFunctionModule(6, i, (i % 2) == 0);
        setFunctionModule(i, 6, (i % 2) == 0);
    }

    // 3 Finder patterns.
    drawFinderPattern(3, 3);
    drawFinderPattern(size_ - 4, 3);
    drawFinderPattern(3, size_ - 4);

    // Alignment patterns.
    const auto align_pos = alignmentPositions(version_);
    const size_t num_align = align_pos.size();
    for (size_t i = 0; i < num_align; ++i) {
        for (size_t j = 0; j < num_align; ++j) {
            if (!((i == 0 && j == 0) || (i == 0 && j == num_align - 1) || (i == num_align - 1 && j == 0))) {
                drawAlignmentPattern(align_pos[i], align_pos[j]);
            }
        }
    }

    // Reserve format & version areas.
    drawFormatBits(0);
    drawVersionBits();
}

void QrCode::drawFormatBits(int mask) {
    // Format bits for L = 1, M = 0 in QR spec.
    const int ecl_bits = (ecl_ == EccLevel::Low) ? 1 : 0;
    const int data = (ecl_bits << 3) | mask;
    int rem = data;
    for (int i = 0; i < 10; ++i) {
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    }
    const int bits = ((data << 10) | rem) ^ 0x5412;

    for (int i = 0; i <= 5; ++i) {
        setFunctionModule(8, i, ((bits >> i) & 1) != 0);
    }
    setFunctionModule(8, 7, ((bits >> 6) & 1) != 0);
    setFunctionModule(8, 8, ((bits >> 7) & 1) != 0);
    setFunctionModule(7, 8, ((bits >> 8) & 1) != 0);
    for (int i = 9; i < 15; ++i) {
        setFunctionModule(14 - i, 8, ((bits >> i) & 1) != 0);
    }

    for (int i = 0; i < 8; ++i) {
        setFunctionModule(size_ - 1 - i, 8, ((bits >> i) & 1) != 0);
    }
    for (int i = 8; i < 15; ++i) {
        setFunctionModule(8, size_ - 15 + i, ((bits >> i) & 1) != 0);
    }
    setFunctionModule(8, size_ - 8, true); // Dark module
}

void QrCode::drawVersionBits() {
    if (version_ < 7) {
        return;
    }
    int rem = version_;
    for (int i = 0; i < 12; ++i) {
        rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    }
    const int bits = (version_ << 12) | rem;
    for (int i = 0; i < 18; ++i) {
        const bool bit = ((bits >> i) & 1) != 0;
        const int a = size_ - 11 + (i % 3);
        const int b = i / 3;
        setFunctionModule(a, b, bit);
        setFunctionModule(b, a, bit);
    }
}

void QrCode::drawCodewords(const std::vector<uint8_t>& data) {
    size_t bit_idx = 0;
    for (int right = size_ - 1; right >= 1; right -= 2) {
        if (right == 6) {
            right = 5;
        }
        for (int vert = 0; vert < size_; ++vert) {
            for (int j = 0; j < 2; ++j) {
                const int x = right - j;
                const bool upward = ((right + 1) & 2) == 0;
                const int y = upward ? (size_ - 1 - vert) : vert;
                const size_t idx = static_cast<size_t>(y * size_ + x);
                if (is_function_[idx] == 0 && bit_idx < data.size() * 8u) {
                    const bool dark = ((data[bit_idx >> 3] >> (7 - (bit_idx & 7))) & 1u) != 0;
                    modules_[idx] = dark ? 1u : 0u;
                    ++bit_idx;
                }
            }
        }
    }
}

void QrCode::applyMask(int mask) {
    for (int y = 0; y < size_; ++y) {
        for (int x = 0; x < size_; ++x) {
            const size_t idx = static_cast<size_t>(y * size_ + x);
            if (is_function_[idx] != 0) {
                continue;
            }
            bool invert = false;
            switch (mask) {
                case 0: invert = ((x + y) % 2) == 0; break;
                case 1: invert = (y % 2) == 0; break;
                case 2: invert = (x % 3) == 0; break;
                case 3: invert = ((x + y) % 3) == 0; break;
                case 4: invert = ((x / 3 + y / 2) % 2) == 0; break;
                case 5: invert = ((x * y) % 2 + (x * y) % 3) == 0; break;
                case 6: invert = (((x * y) % 2 + (x * y) % 3) % 2) == 0; break;
                case 7: invert = (((x + y) % 2 + (x * y) % 3) % 2) == 0; break;
                default: break;
            }
            if (invert) {
                modules_[idx] ^= 1u;
            }
        }
    }
}

long QrCode::computePenaltyScore() const {
    long score = 0;
    // Rule 1: adjacent modules in row/col of same color
    for (int y = 0; y < size_; ++y) {
        int run = 1;
        bool prev = getModule(0, y);
        for (int x = 1; x < size_; ++x) {
            const bool cur = getModule(x, y);
            if (cur == prev) {
                ++run;
                if (run == 5) score += 3;
                else if (run > 5) score += 1;
            } else {
                prev = cur;
                run = 1;
            }
        }
    }
    for (int x = 0; x < size_; ++x) {
        int run = 1;
        bool prev = getModule(x, 0);
        for (int y = 1; y < size_; ++y) {
            const bool cur = getModule(x, y);
            if (cur == prev) {
                ++run;
                if (run == 5) score += 3;
                else if (run > 5) score += 1;
            } else {
                prev = cur;
                run = 1;
            }
        }
    }
    // Rule 2: 2x2 blocks
    for (int y = 0; y < size_ - 1; ++y) {
        for (int x = 0; x < size_ - 1; ++x) {
            const bool c = getModule(x, y);
            if (c == getModule(x + 1, y) && c == getModule(x, y + 1) && c == getModule(x + 1, y + 1)) {
                score += 3;
            }
        }
    }
    return score;
}

QrCode QrCode::encodeText(const std::string& text, EccLevel ecl) {
    QrCode qr;
    qr.ecl_ = ecl;

    // Truncate extremely long URLs to fit Version 10 capacity safely.
    const int max_v10_bytes = dataCodewordsFor(10, ecl) - 3;
    const std::string payload = (static_cast<int>(text.size()) > max_v10_bytes)
        ? text.substr(0, static_cast<size_t>(std::max(1, max_v10_bytes)))
        : text;

    int chosen_version = 10;
    for (int v = 1; v <= 10; ++v) {
        const int count_bits = (v <= 9) ? 8 : 16;
        const int needed_bits = 4 + count_bits + static_cast<int>(payload.size()) * 8;
        if (needed_bits <= dataCodewordsFor(v, ecl) * 8) {
            chosen_version = v;
            break;
        }
    }

    qr.version_ = chosen_version;
    qr.size_ = chosen_version * 4 + 17;
    qr.modules_.assign(static_cast<size_t>(qr.size_ * qr.size_), 0u);
    qr.is_function_.assign(static_cast<size_t>(qr.size_ * qr.size_), 0u);

    const int data_capacity_bits = dataCodewordsFor(chosen_version, ecl) * 8;
    std::vector<uint8_t> bits;
    bits.reserve(static_cast<size_t>(data_capacity_bits));

    // Mode indicator: 0100 (Byte mode)
    appendBits(0x4u, 4, bits);
    // Character count indicator
    const int count_bits = (chosen_version <= 9) ? 8 : 16;
    appendBits(static_cast<uint32_t>(payload.size()), count_bits, bits);
    // Payload bytes
    for (unsigned char ch : payload) {
        appendBits(static_cast<uint32_t>(ch), 8, bits);
    }

    // Terminator (up to 4 zero bits)
    const int term = std::min(4, data_capacity_bits - static_cast<int>(bits.size()));
    for (int i = 0; i < term; ++i) {
        bits.push_back(0u);
    }
    // Pad to byte boundary
    while ((bits.size() % 8u) != 0u) {
        bits.push_back(0u);
    }

    // Pack bits into bytes
    std::vector<uint8_t> data_bytes;
    data_bytes.reserve(static_cast<size_t>(dataCodewordsFor(chosen_version, ecl)));
    for (size_t i = 0; i < bits.size(); i += 8u) {
        uint8_t b = 0;
        for (size_t j = 0; j < 8u; ++j) {
            b = static_cast<uint8_t>((b << 1) | bits[i + j]);
        }
        data_bytes.push_back(b);
    }

    // Pad alternating 0xEC / 0x11 codewords
    const size_t target_bytes = static_cast<size_t>(dataCodewordsFor(chosen_version, ecl));
    for (uint8_t pad = 0xEC; data_bytes.size() < target_bytes; pad ^= (0xEC ^ 0x11)) {
        data_bytes.push_back(pad);
    }

    const auto all_codewords = addEccAndInterleave(data_bytes, chosen_version, ecl);
    qr.drawFunctionPatterns();
    qr.drawCodewords(all_codewords);

    // Choose best mask (0..7)
    int best_mask = 0;
    long best_penalty = std::numeric_limits<long>::max();
    for (int mask = 0; mask < 8; ++mask) {
        qr.applyMask(mask);
        qr.drawFormatBits(mask);
        const long pen = qr.computePenaltyScore();
        if (pen < best_penalty) {
            best_penalty = pen;
            best_mask = mask;
        }
        qr.applyMask(mask); // Undo mask
    }
    qr.applyMask(best_mask);
    qr.drawFormatBits(best_mask);
    return qr;
}

} // namespace qrcodegen
