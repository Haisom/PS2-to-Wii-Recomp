#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "ps2/cpu.hpp"

namespace ps2::state {

// A state file is the bytes a little-endian host writes. A big-endian host (the Wii) reads and writes the same bytes: what
// pod() and vec() move is turned around field by field. A structure says what its fields are with a state_swap() overload
// next to it, `void state_swap(T &v) { ps2::state::swap_fields(v.a, v.b, ...); }`: every field, in any order. Without
// one a big-endian build does not compile, so no structure is forgotten. The layouts are the same on both hosts as long as a
// structure holds no pointer, size_t or long (x86-64 against 32-bit PowerPC).
template <typename T>
void swap_value(T &v);

template <typename... Fields>
void swap_fields(Fields &...fields) { (swap_value(fields), ...); }

inline void state_swap(Reg128 &v) {
    // lane order: the 16 bytes back to front
    auto *b = reinterpret_cast<unsigned char *>(&v);
    for (int i = 0; i < 8; ++i) {
        const unsigned char t = b[i];
        b[i] = b[15 - i];
        b[15 - i] = t;
    }
}

template <typename T, std::size_t N>
void state_swap(std::array<T, N> &v);

template <typename T>
void swap_value(T &v) {
    if constexpr (std::is_array_v<T>) {
        for (auto &item : v) swap_value(item);
    } else if constexpr (std::is_enum_v<T>) {
        using U = std::underlying_type_t<T>;
        v = static_cast<T>(bswap(static_cast<U>(v)));
    } else if constexpr (std::is_integral_v<T>) {
        v = bswap(v);
    } else if constexpr (std::is_floating_point_v<T>) {
        if constexpr (sizeof(T) == 4) {
            std::uint32_t bits;
            std::memcpy(&bits, &v, 4);
            bits = bswap(bits);
            std::memcpy(&v, &bits, 4);
        } else {
            std::uint64_t bits;
            std::memcpy(&bits, &v, 8);
            bits = bswap(bits);
            std::memcpy(&v, &bits, 8);
        }
    } else {
        state_swap(v);  // a structure: its own overload, found where the structure is declared
    }
}

template <typename T, std::size_t N>
void state_swap(std::array<T, N> &v) {
    for (T &item : v) swap_value(item);
}

}

namespace ps2 {
#ifdef PS2_FAST_FP
inline void state_swap(FpuReg &v) { v = bswap(static_cast<std::uint32_t>(v)); }  // (its bits, like the integer it stands for)
#endif
inline void state_swap(Vu0Regs &v) { state::swap_fields(v.vf, v.acc, v.vi, v.q, v.p, v.i, v.r, v.mac, v.status, v.clip, v.cmsar0, v.tpc); }
inline void state_swap(Cpu &v) { state::swap_fields(v.r, v.hi, v.lo, v.sa, v.pc, v.budget, v.base, v.f, v.facc, v.fcr31, v.vu0, v.cop0, v.pcr, v.pcr_at); }
}

namespace ps2::state {

template <typename T>
inline constexpr bool kOneByte = sizeof(std::remove_all_extents_t<T>) == 1 && std::is_arithmetic_v<std::remove_all_extents_t<T>>;

class Stream {
public:
    explicit Stream(bool saving) : saving_(saving) {}
    virtual ~Stream() = default;
    bool saving() const { return saving_; }
    bool loading() const { return !saving_; }
    void set_version(std::uint32_t v) { version_ = v; }
    std::uint32_t version() const { return version_; }
    virtual void bytes(void *data, std::size_t size) = 0;

    template <typename T>
    void pod(T &v) {
        static_assert(std::is_trivially_copyable_v<T>);
        if constexpr (kBigEndianHost && !kOneByte<T>) {
            if (saving()) {
                T copy;
                std::memcpy(&copy, &v, sizeof copy);
                swap_value(copy);
                bytes(&copy, sizeof copy);
            } else {
                bytes(&v, sizeof v);
                swap_value(v);
            }
        } else {
            bytes(&v, sizeof v);
        }
    }

    void size(std::size_t &v) {
        std::uint64_t wide = v;
        pod(wide);
        v = static_cast<std::size_t>(wide);
    }

    void tag(const char *name) {
        char text[8] = {};
        std::strncpy(text, name, sizeof text);
        char got[8];
        std::memcpy(got, text, sizeof got);
        bytes(got, sizeof got);
        if (loading() && std::memcmp(got, text, sizeof got) != 0) throw std::runtime_error(std::string("state section mismatch at ") + name);
    }

    std::uint32_t count(std::size_t n) {
        std::uint32_t v = static_cast<std::uint32_t>(n);
        pod(v);
        return v;
    }

    void str(std::string &s) {
        const std::uint32_t n = count(s.size());
        if (loading()) s.resize(n);
        bytes(s.data(), n);
    }

    template <typename T>
    void vec(std::vector<T> &v) {
        static_assert(std::is_trivially_copyable_v<T>);
        const std::uint32_t n = count(v.size());
        if (loading()) v.resize(n);
        if constexpr (kBigEndianHost && !kOneByte<T>) {
            for (T &item : v) pod(item);
        } else {
            bytes(v.data(), static_cast<std::size_t>(n) * sizeof(T));
        }
    }

    template <typename T, typename F>
    void vec(std::vector<T> &v, F each) {
        const std::uint32_t n = count(v.size());
        if (loading()) v.assign(n, T{});
        for (T &item : v) each(item);
    }

    template <typename T>
    void deque(std::deque<T> &d) {
        static_assert(std::is_trivially_copyable_v<T>);
        const std::uint32_t n = count(d.size());
        if (loading()) d.assign(n, T{});
        for (T &item : d) pod(item);
    }

    template <typename T, typename F>
    void deque(std::deque<T> &d, F each) {
        const std::uint32_t n = count(d.size());
        if (loading()) d.assign(n, T{});
        for (T &item : d) each(item);
    }

    template <typename T>
    void set(std::set<T> &s) {
        static_assert(std::is_trivially_copyable_v<T>);
        const std::uint32_t n = count(s.size());
        if (saving()) {
            for (T item : s) pod(item);
            return;
        }
        s.clear();
        for (std::uint32_t i = 0; i < n; ++i) {
            T item{};
            pod(item);
            s.insert(item);
        }
    }

    template <typename K, typename V, typename F>
    void map(std::map<K, V> &m, F each) {
        static_assert(std::is_trivially_copyable_v<K>);
        const std::uint32_t n = count(m.size());
        if (saving()) {
            for (auto &[k, v] : m) {
                K key = k;
                pod(key);
                each(v);
            }
            return;
        }
        m.clear();
        for (std::uint32_t i = 0; i < n; ++i) {
            K key{};
            pod(key);
            each(m[key]);
        }
    }

    template <typename K, typename V>
    void map(std::map<K, V> &m) {
        map(m, [this](V &v) { pod(v); });
    }

    template <typename V, typename F>
    void string_map(std::map<std::string, V> &m, F each) {
        const std::uint32_t n = count(m.size());
        if (saving()) {
            for (auto &[k, v] : m) {
                std::string key = k;
                str(key);
                each(v);
            }
            return;
        }
        m.clear();
        for (std::uint32_t i = 0; i < n; ++i) {
            std::string key;
            str(key);
            each(m[key]);
        }
    }

private:
    bool saving_;
    std::uint32_t version_{};
};

class Writer : public Stream {
public:
    Writer() : Stream(true) {}
    void bytes(void *data, std::size_t size) override {
        const auto *p = static_cast<const std::uint8_t *>(data);
        out.insert(out.end(), p, p + size);
    }
    std::vector<std::uint8_t> out;
};

class Reader : public Stream {
public:
    Reader(const std::uint8_t *data, std::size_t size) : Stream(false), at_(data), end_(data + size) {}
    void bytes(void *data, std::size_t size) override {
        if (static_cast<std::size_t>(end_ - at_) < size) throw std::runtime_error("state file is truncated");
        std::memcpy(data, at_, size);
        at_ += size;
    }

private:
    const std::uint8_t *at_;
    const std::uint8_t *end_;
};

}
