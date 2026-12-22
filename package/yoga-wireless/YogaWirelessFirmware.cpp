// SPDX-License-Identifier: MIT
// Board firmware whitelist. The NGPUADD2 importer transfers the decoded
// allocation only on success. Published buffers live for the kernel lifetime.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <libkern/crypto/sha2.h>

extern "C" {
bool yoga_wireless_import(const char *, const uint8_t *, size_t);
const uint8_t *yoga_wireless_blob(const char *, size_t *);
uint32_t yoga_wireless_mask(void);
}

namespace {
struct Image {
    const char *name;
    size_t size;
    char digest[65];
};
// linux-firmware 15fadb6da305801f74233d07602d174e58c4a611
constexpr Image images[] = {
    {"amss.bin", 6090816, "43aadfd3df887f27de74020273aee484bac6a31dd53068f91baf2a9b094d6a68"},
    {"board-2.bin", 2253964, "1abee7132dbccb523cca44a8de4e8968aa7bf5a5fcc032c338f687f94ea5bf4e"},
    {"m3.bin", 299660, "0e72f44df7defc269fe92dcea25d4d409046c04b77d41c510c52879b3dfc1055"},
    {"hmtbtfw20.tlv", 270120, "f1c00f4640a5c4e5dc36a2574d3d1d0afcfd1ab58a84f217dce4b1bb73cba981"},
    {"hmtnv20.b112", 9556, "f8d027c5f0ea54456d23b903c55e1a87b06df97ff26b83e3fd02ac6b265b5264"},
};
constexpr unsigned count = sizeof(images) / sizeof(images[0]);
const uint8_t *buffers[count];

unsigned indexFor(const char *name)
{
    for (unsigned i = 0; name && i < count; ++i)
        if (!strcmp(name, images[i].name)) return i;
    return count;
}
} // namespace

extern "C" bool yoga_wireless_import(const char *name, const uint8_t *data, size_t size)
{
    const unsigned i = indexFor(name);
    if (i == count || !data || size != images[i].size ||
        __atomic_load_n(&buffers[i], __ATOMIC_ACQUIRE)) return false;
    SHA256_CTX context;
    uint8_t digest[32];
    SHA256_Init(&context);
    SHA256_Update(&context, data, size);
    SHA256_Final(digest, &context);
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned j = 0; j < sizeof(digest); ++j) {
        if (images[i].digest[2*j] != hex[digest[j] >> 4] ||
            images[i].digest[2*j+1] != hex[digest[j] & 15]) return false;
    }
    const uint8_t *empty = nullptr;
    return __atomic_compare_exchange_n(&buffers[i], &empty, data, false,
                                       __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

extern "C" const uint8_t *yoga_wireless_blob(const char *name, size_t *size)
{
    if (!size) return nullptr;
    *size = 0;
    const unsigned i = indexFor(name);
    if (i == count) return nullptr;
    const auto *data = __atomic_load_n(&buffers[i], __ATOMIC_ACQUIRE);
    if (data) *size = images[i].size;
    return data;
}

extern "C" uint32_t yoga_wireless_mask(void)
{
    uint32_t mask = 0;
    for (unsigned i = 0; i < count; ++i)
        if (__atomic_load_n(&buffers[i], __ATOMIC_ACQUIRE)) mask |= 1u << i;
    return mask;
}
