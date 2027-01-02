// Minimal uncompressed RGBA PNG writer and 3DS rotated framebuffer converter.
// Dependency-free so both the core runtime (Android/desktop) and standalone tools can use it.
#pragma once
#include <cstdio>
#include <cstring>
#include <vector>

#include "rt.h"

namespace gpu {

// Converts a 3DS guest framebuffer (column-major: one 240-pixel column per stride, bottom-to-top)
// into upright width x 240 RGBA8 (r | g<<8 | b<<16 | 0xFF<<24).
inline void fb_to_rgba(const u8 *base, int width, u32 stride, u32 format, u32 *out) {
    const int height = 240;
    if (!base) {
        memset(out, 0, (size_t)width * height * 4);
        return;
    }
    const u32 fmt = format & 7;
    const int bpp = fmt == 0 ? 4 : fmt == 1 ? 3 : 2;
    const u32 col_stride = stride ? stride : (u32)(height * bpp);
    for (int x = 0; x < width; x++) {
        const u8 *col = base + (size_t)x * col_stride;
        for (int y = 0; y < height; y++) {
            const u8 *p = col + (size_t)(height - 1 - y) * bpp;
            u32 r = 0, g = 0, b = 0;
            switch (fmt) {
            case 0: r = p[3]; g = p[2]; b = p[1]; break;
            case 1: r = p[2]; g = p[1]; b = p[0]; break;
            case 2: {
                u16 v = (u16)(p[0] | (p[1] << 8));
                r = ((v >> 11) & 31) * 255 / 31;
                g = ((v >> 5) & 63) * 255 / 63;
                b = (v & 31) * 255 / 31;
                break;
            }
            case 3: {
                u16 v = (u16)(p[0] | (p[1] << 8));
                r = ((v >> 11) & 31) * 255 / 31;
                g = ((v >> 6) & 31) * 255 / 31;
                b = ((v >> 1) & 31) * 255 / 31;
                break;
            }
            default: {
                u16 v = (u16)(p[0] | (p[1] << 8));
                r = ((v >> 12) & 15) * 17;
                g = ((v >> 8) & 15) * 17;
                b = ((v >> 4) & 15) * 17;
                break;
            }
            }
            out[(size_t)y * width + x] = r | (g << 8) | (b << 16) | 0xFF000000u;
        }
    }
}

namespace detail {
inline u32 png_crc32(const u8 *data, size_t len, u32 init = 0) {
    u32 crc = ~init;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320u : 0u);
    }
    return ~crc;
}

inline void png_put_be32(u8 *p, u32 v) {
    p[0] = (u8)(v >> 24);
    p[1] = (u8)(v >> 16);
    p[2] = (u8)(v >> 8);
    p[3] = (u8)v;
}

inline bool png_write_chunk(FILE *fp, const char type[4], const u8 *data, u32 len) {
    u8 hdr[8];
    png_put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    u32 crc = png_crc32(hdr + 4, 4, 0);
    if (len) crc = png_crc32(data, len, crc);
    u8 crc_be[4];
    png_put_be32(crc_be, crc);
    return fwrite(hdr, 1, 8, fp) == 8 && (len == 0 || fwrite(data, 1, len, fp) == len) &&
           fwrite(crc_be, 1, 4, fp) == 4;
}
}  // namespace detail

// Writes a w x h RGBA8 image (packed r | g<<8 | b<<16 | a<<24) as an uncompressed PNG.
inline bool write_png_rgba(const char *path, const u32 *rgba, int w, int h) {
    if (!path || !rgba || w <= 0 || h <= 0) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;

    static const u8 sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (fwrite(sig, 1, 8, fp) != 8) {
        fclose(fp);
        return false;
    }

    u8 ihdr[13] = {};
    detail::png_put_be32(ihdr + 0, (u32)w);
    detail::png_put_be32(ihdr + 4, (u32)h);
    ihdr[8] = 8;  // bit depth
    ihdr[9] = 6;  // RGBA
    bool ok = detail::png_write_chunk(fp, "IHDR", ihdr, 13);

    // Build raw scanlines: each row has 1 filter byte (0) + w*4 RGBA bytes
    const size_t row_bytes = 1 + (size_t)w * 4;
    const size_t raw_size = row_bytes * (size_t)h;
    std::vector<u8> raw(raw_size);
    u32 s1 = 1, s2 = 0;
    for (int y = 0; y < h; y++) {
        u8 *dst = raw.data() + (size_t)y * row_bytes;
        dst[0] = 0;
        const u32 *src = rgba + (size_t)y * w;
        for (int x = 0; x < w; x++) {
            const u32 px = src[x];
            dst[1 + x * 4 + 0] = (u8)px;
            dst[1 + x * 4 + 1] = (u8)(px >> 8);
            dst[1 + x * 4 + 2] = (u8)(px >> 16);
            dst[1 + x * 4 + 3] = (u8)(px >> 24);
        }
        for (size_t i = 0; i < row_bytes; i++) {
            s1 = (s1 + dst[i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
    }

    // Wrap raw scanlines in zlib stored DEFLATE blocks (max 65535 bytes/block)
    std::vector<u8> idat;
    idat.reserve(raw_size + (raw_size / 65535 + 1) * 5 + 6);
    idat.push_back(0x78);  // CMF
    idat.push_back(0x01);  // FLG
    size_t off = 0;
    while (off < raw_size) {
        const size_t chunk = raw_size - off > 65535 ? 65535 : raw_size - off;
        const bool last = (off + chunk == raw_size);
        idat.push_back(last ? 1 : 0);
        idat.push_back((u8)(chunk & 0xFF));
        idat.push_back((u8)((chunk >> 8) & 0xFF));
        const u16 nlen = (u16)(~chunk);
        idat.push_back((u8)(nlen & 0xFF));
        idat.push_back((u8)((nlen >> 8) & 0xFF));
        idat.insert(idat.end(), raw.data() + off, raw.data() + off + chunk);
        off += chunk;
    }
    const u32 adler = (s2 << 16) | s1;
    u8 adler_be[4];
    detail::png_put_be32(adler_be, adler);
    idat.insert(idat.end(), adler_be, adler_be + 4);

    ok = ok && detail::png_write_chunk(fp, "IDAT", idat.data(), (u32)idat.size());
    ok = ok && detail::png_write_chunk(fp, "IEND", nullptr, 0);
    fclose(fp);
    return ok;
}

}  // namespace gpu
