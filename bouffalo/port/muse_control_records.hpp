#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static constexpr size_t kControlJsonMax = 8188;

class MuseControlRecords {
public:
    template <typename Handler>
    bool feed(const uint8_t *data, size_t size, Handler handle)
    {
        while (size) {
            if (used_ < kHeaderSize) {
                append(data, size, kHeaderSize);
                if (used_ < kHeaderSize)
                    break;
            }
            uint32_t length = 0;
            for (size_t i = 0; i < kHeaderSize; ++i)
                length |= uint32_t(record_[i]) << (8 * i);
            if (length > kControlJsonMax)
                return false;
            size_t total = kHeaderSize + length;
            append(data, size, total);
            if (used_ == total) {
                if (!handle(record_ + kHeaderSize, length))
                    return false;
                used_ = 0;
            }
        }
        return true;
    }

private:
    static constexpr size_t kHeaderSize = 4;
    uint8_t record_[kHeaderSize + kControlJsonMax];
    size_t used_ = 0;

    void append(const uint8_t *&data, size_t &size, size_t target)
    {
        size_t needed = target - used_;
        size_t count = size < needed ? size : needed;
        memcpy(record_ + used_, data, count);
        used_ += count;
        data += count;
        size -= count;
    }
};
