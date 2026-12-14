#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace lsm {

class BloomFilter {
public:
    BloomFilter() = default;

    BloomFilter(std::size_t expected_keys, int bits_per_key)
        : bits_per_key_(std::max(0, bits_per_key)) {
        if (bits_per_key_ == 0 || expected_keys == 0) {
            num_bits_ = 0;
            num_hashes_ = 0;
            return;
        }
        num_bits_ = std::max<std::size_t>(64, expected_keys * static_cast<std::size_t>(bits_per_key_));
        num_hashes_ = std::clamp(static_cast<int>(std::llround(bits_per_key_ * 0.69314718056)), 1, 16);
        bits_.assign((num_bits_ + 63) / 64, 0ULL);
    }

    void add(const std::string& key) {
        if (num_bits_ == 0) return;
        auto [h1, h2] = hash_pair(key);
        for (int i = 0; i < num_hashes_; ++i) {
            std::size_t bit = static_cast<std::size_t>((h1 + static_cast<std::uint64_t>(i) * h2) % num_bits_);
            bits_[bit / 64] |= (1ULL << (bit % 64));
        }
        ++inserted_;
    }

    bool might_contain(const std::string& key) const {
        if (num_bits_ == 0) return true; // Disabled bloom filter cannot reject
        auto [h1, h2] = hash_pair(key);
        for (int i = 0; i < num_hashes_; ++i) {
            std::size_t bit = static_cast<std::size_t>((h1 + static_cast<std::uint64_t>(i) * h2) % num_bits_);
            if ((bits_[bit / 64] & (1ULL << (bit % 64))) == 0) {
                return false;
            }
        }
        return true;
    }

    bool enabled() const { return num_bits_ > 0; }
    int bits_per_key() const { return bits_per_key_; }
    std::size_t num_bits() const { return num_bits_; }
    int num_hashes() const { return num_hashes_; }

    double theoretical_fp_rate() const {
        if (num_bits_ == 0) return 1.0;
        if (inserted_ == 0) return 0.0;
        double m = static_cast<double>(num_bits_);
        double n = static_cast<double>(inserted_);
        double k = static_cast<double>(num_hashes_);
        return std::pow(1.0 - std::exp(-k * n / m), k);
    }

    double fill_ratio() const {
        if (num_bits_ == 0) return 0.0;
        std::size_t set_bits = 0;
        for (std::uint64_t word : bits_) {
            set_bits += static_cast<std::size_t>(__builtin_popcountll(word));
        }
        return static_cast<double>(set_bits) / static_cast<double>(num_bits_);
    }

private:
    static std::uint64_t splitmix64(std::uint64_t x) {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }

    static std::pair<std::uint64_t, std::uint64_t> hash_pair(const std::string& key) {
        std::uint64_t h1 = 14695981039346656037ULL;
        std::uint64_t h2 = 0x517cc1b727220a95ULL;
        for (unsigned char c : key) {
            h1 ^= c;
            h1 *= 1099511628211ULL;
            h2 = splitmix64(h2 ^ (static_cast<std::uint64_t>(c) + 0x9e3779b9ULL));
        }
        h1 = splitmix64(h1);
        h2 = splitmix64(h2 | 1ULL);
        return {h1, h2};
    }

    int bits_per_key_ = 0;
    std::size_t num_bits_ = 0;
    int num_hashes_ = 0;
    std::size_t inserted_ = 0;
    std::vector<std::uint64_t> bits_;
};

} // namespace lsm
