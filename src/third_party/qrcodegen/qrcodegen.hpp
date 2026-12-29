#pragma once

// Lightweight MIT-licensed QR Code generator (Byte mode, Versions 1-10, ECC Level M).
// Produces a clean square boolean module matrix suitable for crisp PDF vector rendering.

#include <cstdint>
#include <string>
#include <vector>

namespace qrcodegen {

enum class EccLevel : int {
    Low = 0,
    Medium = 1
};

class QrCode {
public:
    static QrCode encodeText(const std::string& text, EccLevel ecl = EccLevel::Medium);

    int size() const noexcept { return size_; }
    int version() const noexcept { return version_; }
    bool getModule(int x, int y) const noexcept;
    bool valid() const noexcept { return size_ > 0 && modules_.size() == static_cast<size_t>(size_ * size_); }

private:
    QrCode() = default;

    void setFunctionModule(int x, int y, bool is_dark);
    void drawFinderPattern(int cx, int cy);
    void drawAlignmentPattern(int cx, int cy);
    void drawFunctionPatterns();
    void drawFormatBits(int mask);
    void drawVersionBits();
    void drawCodewords(const std::vector<uint8_t>& data);
    void applyMask(int mask);
    long computePenaltyScore() const;

    int version_ = 0;
    int size_ = 0;
    EccLevel ecl_ = EccLevel::Medium;
    std::vector<uint8_t> modules_;
    std::vector<uint8_t> is_function_;
};

} // namespace qrcodegen
