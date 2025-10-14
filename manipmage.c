#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/*Types&utils*/

typedef enum {
    CM_UNKNOWN = 0,
    CM_GRAY,
    CM_RGB,
    CM_RGBA,
    CM_INDEXED,
    CM_CMYK,
    CM_YCBCR,
    CM_GRAY_ALPHA
} color_model_t;

typedef struct {
    char      container[8];  /* "PNG", "JPEG", "GIF", "BMP", ... */
    int       width;
    int       height;
    int       bit_depth;     /* bits per canal if relevant (PNG/JPEG). For BMP 24bpp => 8 */
    int       channels;      /* channel number (ex: 3 for RGB) */
    int       has_alpha;     /* 0/1 if aplha probable */
    int       index_depth;   /* index deepness (GIF/bmp≤8bpp), -1 if non applicable */
    color_model_t model;
    const char *notes;       /* I will not write comments for long */
} image_info;

static const char* model_to_str(color_model_t m) {
    switch (m) {
        case CM_GRAY: return "GRAY";
        case CM_RGB: return "RGB";
        case CM_RGBA: return "RGBA";
        case CM_INDEXED: return "INDEXED";
        case CM_CMYK: return "CMYK";
        case CM_YCBCR: return "YCbCr";
        case CM_GRAY_ALPHA: return "GRAY_ALPHA";
        default: return "UNKNOWN";
    }
}

static uint16_t read_be16(const uint8_t *p) { return (uint16_t)((p[0]<<8) | p[1]); }
static uint32_t read_be32(const uint8_t *p) { return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|((uint32_t)p[3]); }
static uint16_t read_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1]<<8)); }
static int32_t  read_le32s(const uint8_t *p){ return (int32_t)(p[0] | (p[1]<<8) | (p[2]<<16) | (p[3]<<24)); }
static uint32_t read_le32(const uint8_t *p) { return (uint32_t)(p[0] | (p[1]<<8) | (p[2]<<16) | (p[3]<<24)); }

static void info_init(image_info *out) {
    memset(out, 0, sizeof(*out));
    strcpy(out->container, "UNK");
    out->width = out->height = -1;
    out->bit_depth = -1;
    out->channels = -1;
    out->has_alpha = 0;
    out->index_depth = -1;
    out->model = CM_UNKNOWN;
    out->notes = NULL;
}

/*PNG parser (header reader bruh)*/

static int parse_png(const uint8_t *buf, size_t len, image_info *out) {
    static const uint8_t sig[8] = {137,80,78,71,13,10,26,10};
    if (len < 8 || memcmp(buf, sig, 8) != 0) return 0;
    size_t off = 8;
    if (len < off + 25) return 0; /* need at least IHDR chunk (len+type+data+crc) */

    /* First chunk should be IHDR if wikipedia didn't lie */
    uint32_t c_len = read_be32(buf+off); off += 4;
    if (off + 4 > len) return 0;
    if (memcmp(buf+off, "IHDR", 4) != 0) return 0;
    off += 4;
    if (c_len != 13 || off + 13 > len) return 0;

    uint32_t w = read_be32(buf+off+0);
    uint32_t h = read_be32(buf+off+4);
    uint8_t bit_depth = buf[off+8];
    uint8_t color_type = buf[off+9];

    strcpy(out->container, "PNG");
    out->width  = (int)w;
    out->height = (int)h;
    out->bit_depth = (int)bit_depth;

    switch (color_type) {
        case 0: out->model = CM_GRAY; out->channels = 1; out->has_alpha = 0; break;
        case 2: out->model = CM_RGB; out->channels = 3; out->has_alpha = 0; break;
        case 3: out->model = CM_INDEXED; out->channels = 1; out->has_alpha = 0; break; /* possibly, tRNS */
        case 4: out->model = CM_GRAY_ALPHA; out->channels = 2; out->has_alpha = 1; break;
        case 6: out->model = CM_RGBA; out->channels = 4; out->has_alpha = 1; break;
        default: out->model = CM_UNKNOWN; out->channels = -1; break;
    }
    return 1;
}

/*JPEG parser*/

static int is_sof_marker(uint8_t m) {
    switch (m) {
        case 0xC0: case 0xC1: case 0xC2: case 0xC3:
        case 0xC5: case 0xC6: case 0xC7:
        case 0xC9: case 0xCA: case 0xCB:
        case 0xCD: case 0xCE: case 0xCF:
            return 1;
        default: return 0;
    }
}

static int parse_jpeg(const uint8_t *buf, size_t len, image_info *out) {
    if (len < 4 || buf[0] != 0xFF || buf[1] != 0xD8) return 0; /* SOI */
    size_t off = 2;
    strcpy(out->container, "JPEG");

    while (off + 4 <= len) {
        if (buf[off] != 0xFF) { off++; continue; }
        while (off < len && buf[off] == 0xFF) off++;
        if (off >= len) break;
        uint8_t marker = buf[off++];
        if (marker == 0xD9) break; /* EOI */
        if (marker == 0xDA) { /* SOS start of scan */ break; }
        if (marker >= 0xD0 && marker <= 0xD7) continue; /* RSTn */
        if (marker == 0x01) continue; /* TEM */

        if (off + 2 > len) break;
        uint16_t seglen = read_be16(buf + off);
        off += 2;
        if (off + seglen - 2 > len) break;

        if (is_sof_marker(marker)) {
            if (seglen < 8) break;
            uint8_t precision = buf[off + 0];
            uint16_t h = read_be16(buf + off + 1);
            uint16_t w = read_be16(buf + off + 3);
            uint8_t components = buf[off + 5];

            out->width  = (int)w;
            out->height = (int)h;
            out->bit_depth = (int)precision;
            out->channels = (int)components;
            out->has_alpha = 0;

            if (components == 1) out->model = CM_GRAY;
            else if (components == 3) out->model = CM_YCBCR;
            else if (components == 4) out->model = CM_CMYK;
            else out->model = CM_UNKNOWN;
            return 1;
        }
        off += (seglen - 2);
    }
    return 1;
}

/*GIF parser (ez)*/

static int parse_gif(const uint8_t *buf, size_t len, image_info *out) {
    if (len < 13) return 0;
    if (!(memcmp(buf, "GIF87a", 6) == 0 || memcmp(buf, "GIF89a", 6) == 0)) return 0;
    strcpy(out->container, "GIF");
    uint16_t w = read_le16(buf + 6);
    uint16_t h = read_le16(buf + 8);
    uint8_t packed = buf[10];

    int gct_flag = (packed & 0x80) ? 1 : 0;
    int gct_size_n = (packed & 0x07);
    int index_depth = gct_flag ? (gct_size_n + 1) : -1;

    out->width  = (int)w;
    out->height = (int)h;
    out->model  = CM_INDEXED;
    out->channels = 1;
    out->index_depth = index_depth;
    out->bit_depth = 8;
    out->has_alpha = 0;
    return 1;
}

/* BMP parser (header + pixel) */

typedef struct {
    int width, height;          /* height>0: bottom-up, height<0: top-down */
    uint16_t bpp;
    uint32_t compression;       /* 0=BI_RGB, 3=BI_BITFIELDS */
    uint32_t data_offset;       /* file offset to pixel array */
    uint32_t dib_size;          /* header size */
    uint32_t colors_used;       /* palette entries; 0 => default 2^bpp */
    /* bitfields (if any) */
    uint32_t red_mask, green_mask, blue_mask, alpha_mask;
    int have_masks;             /* 1 if masks valid */
} bmp_info;

static int parse_bmp_header(const uint8_t *buf, size_t len, image_info *out, bmp_info *bi) {
    if (len < 26) return 0;
    if (!(buf[0] == 'B' && buf[1] == 'M')) return 0;

    strcpy(out->container, "BMP");
    uint32_t off_bits = read_le32(buf + 10);
    uint32_t dib = read_le32(buf + 14);

    int32_t w = 0, h = 0;
    uint16_t bpp = 0;
    uint32_t compression = 0;
    uint32_t colors_used = 0;

    if (dib >= 40 && len >= 14 + dib) {
        w = read_le32s(buf + 18);
        h = read_le32s(buf + 22);
        bpp = read_le16(buf + 28);
        compression = read_le32(buf + 30);
        colors_used = read_le32(buf + 46);
    } else if (dib == 12 && len >= 26) {
        w = (int32_t)read_le16(buf + 18);
        h = (int32_t)read_le16(buf + 20);
        bpp = read_le16(buf + 24);
        compression = 0;
        colors_used = 0;
    } else {
        out->notes = "Unsupported/short DIB header";
    }

    bi->width = (int)w;
    bi->height = (int)h;
    bi->bpp = bpp;
    bi->compression = compression;
    bi->data_offset = off_bits;
    bi->dib_size = dib;
    bi->colors_used = colors_used;
    bi->have_masks = 0;
    bi->red_mask = bi->green_mask = bi->blue_mask = bi->alpha_mask = 0;

    out->width = (int)w;
    out->height = (h<0)? -h : (int)h;

    if (bpp == 1 || bpp == 4 || bpp == 8) {
        out->model = CM_INDEXED;
        out->channels = 1;
        out->index_depth = (int)bpp;
        out->bit_depth = 8;
        out->has_alpha = 0;
    } else if (bpp == 16) {
        out->model = CM_RGB;
        out->channels = 3;
        out->bit_depth = 5; /* approx (5/6 bits) */
        out->has_alpha = 0;
    } else if (bpp == 24) {
        out->model = CM_RGB;
        out->channels = 3;
        out->bit_depth = 8;
        out->has_alpha = 0;
    } else if (bpp == 32) {
        out->model = CM_RGBA;
        out->channels = 4;
        out->bit_depth = 8;
        out->has_alpha = 0;
    } else {
        out->model = CM_UNKNOWN;
        out->channels = -1;
        out->bit_depth = (int)bpp;
    }

    /* read bitfields if exist */
    if (compression == 3) { /* BI_BITFIELDS */
        size_t base = 14 + dib;
        if (dib >= 56 && len >= 14 + 56) {
            bi->red_mask   = read_le32(buf + 40 + 14);
            bi->green_mask = read_le32(buf + 44 + 14);
            bi->blue_mask  = read_le32(buf + 48 + 14);
            bi->alpha_mask = read_le32(buf + 52 + 14);
            bi->have_masks = 1;
            out->has_alpha = (bi->alpha_mask != 0);
        } else if (len >= base + 12) {
            bi->red_mask   = read_le32(buf + base + 0);
            bi->green_mask = read_le32(buf + base + 4);
            bi->blue_mask  = read_le32(buf + base + 8);
            bi->alpha_mask = 0;
            bi->have_masks = 1;
            out->has_alpha = 0;
            if (len >= base + 16) {
                bi->alpha_mask = read_le32(buf + base + 12);
                if (bi->alpha_mask) out->has_alpha = 1;
            }
        }
    }

    return 1;
}

static inline uint32_t u32_popcount(uint32_t x) {
    /* simple popcount */
    x = x - ((x >> 1) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    return (((x + (x >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24;
}

static uint8_t extract_mask8(uint32_t v, uint32_t mask) {
    if (!mask) return 0;
    uint32_t shift = 0;
    while (((mask >> shift) & 1u) == 0u && shift < 32) shift++;
    uint32_t bits = u32_popcount(mask);
    if (bits == 0) return 0;
    uint32_t val = (v & mask) >> shift;
    if (bits >= 8) {
        return (uint8_t)(val >> (bits - 8));
    } else {
        uint32_t res = (val * 255u) / ((1u << bits) - 1u);
        return (uint8_t)res;
    }
}

static int bmp_load_palette(const uint8_t *buf, size_t len, const bmp_info *bi,
                            uint8_t *pal /*cap = 256*4*/, int *out_count) {
    if (!(bi->bpp == 1 || bi->bpp == 4 || bi->bpp == 8)) { *out_count = 0; return 1; }
    uint32_t count = bi->colors_used ? bi->colors_used : (1u << bi->bpp);
    size_t start = 14 + bi->dib_size;
    size_t need = start + (size_t)count * 4;
    if (need > len) return 0;
    for (uint32_t i=0; i<count; i++) {
        pal[4*i+0] = buf[start + 4*i + 0]; /* B */
        pal[4*i+1] = buf[start + 4*i + 1]; /* G */
        pal[4*i+2] = buf[start + 4*i + 2]; /* R */
        pal[4*i+3] = buf[start + 4*i + 3]; /* X */
    }
    *out_count = (int)count;
    return 1;
}

static int bmp_read_pixel_native(const uint8_t *buf, size_t len, const bmp_info *bi,
                                 int x, int y, /* out: */
                                 uint32_t *out_u32,   /* for 16bpp/val raw */
                                 uint8_t  *out_bgra,  /* for 24/32bpp: B,G,R,(A) */
                                 int      *out_bgra_n,
                                 int      *out_index  /* to palettise or some shit */) {

    int width = bi->width;
    int height = (bi->height < 0) ? -bi->height : bi->height;
    if (x < 0 || y < 0 || x >= width || y >= height) return 0;

    uint32_t bpp = bi->bpp;
    uint32_t stride = ((bpp * (uint32_t)width + 31u) / 32u) * 4u;
    int row = (bi->height > 0) ? (height - 1 - y) : y;
    uint64_t row_off = (uint64_t)bi->data_offset + (uint64_t)row * (uint64_t)stride;

    if (row_off >= len) return 0;

    if (bpp == 24) {
        uint64_t off = row_off + (uint64_t)x * 3u;
        if (off + 3u > len) return 0;
        out_bgra[0] = buf[off + 0]; /* B */
        out_bgra[1] = buf[off + 1]; /* G */
        out_bgra[2] = buf[off + 2]; /* R */
        *out_bgra_n = 3;
        *out_index = -1;
        *out_u32 = 0;
        return 1;
    } else if (bpp == 32) {
        uint64_t off = row_off + (uint64_t)x * 4u;
        if (off + 4u > len) return 0;
        out_bgra[0] = buf[off + 0]; /* B */
        out_bgra[1] = buf[off + 1]; /* G */
        out_bgra[2] = buf[off + 2]; /* R */
        uint8_t A = 255;
        if (bi->have_masks && bi->alpha_mask) {
            uint32_t px = read_le32(buf + off);
            A = extract_mask8(px, bi->alpha_mask);
        } else {
            /* I call this the Worms Armageddon map editor method */
            A = 255;
        }
        out_bgra[3] = A;
        *out_bgra_n = 4;
        *out_index = -1;
        *out_u32 = 0;
        return 1;
    } else if (bpp == 16) {
        uint64_t off = row_off + (uint64_t)x * 2u;
        if (off + 2u > len) return 0;
        uint16_t px = (uint16_t)read_le16(buf + off);
        *out_u32 = (uint32_t)px;
        *out_bgra_n = 0;
        *out_index = -1;
        return 1;
    } else if (bpp == 8) {
        uint64_t off = row_off + (uint64_t)x;
        if (off + 1u > len) return 0;
        *out_index = buf[off];
        *out_bgra_n = 0;
        *out_u32 = 0;
        return 1;
    } else if (bpp == 4) {
        uint64_t off = row_off + (uint64_t)(x / 2);
        if (off + 1u > len) return 0;
        uint8_t byte = buf[off];
        int hi = (x % 2 == 0);
        *out_index = hi ? ((byte >> 4) & 0x0F) : (byte & 0x0F);
        *out_bgra_n = 0;
        *out_u32 = 0;
        return 1;
    } else if (bpp == 1) {
        uint64_t off = row_off + (uint64_t)(x / 8);
        if (off + 1u > len) return 0;
        uint8_t byte = buf[off];
        int bit = 7 - (x % 8);
        *out_index = (byte >> bit) & 1;
        *out_bgra_n = 0;
        *out_u32 = 0;
        return 1;
    }
    return 0;
}

/* 60 fucking lines bruh */
static int bmp_native_to_rgba(const uint8_t *buf, size_t len, const bmp_info *bi,
                              uint32_t in_u32, const uint8_t *in_bgra, int in_bgra_n, int in_index,
                              uint8_t *out_rgba, int *out_has_alpha) {
    if (bi->bpp == 24) {
        out_rgba[0] = in_bgra[2]; /* R */
        out_rgba[1] = in_bgra[1]; /* G */
        out_rgba[2] = in_bgra[0]; /* B */
        out_rgba[3] = 255;
        *out_has_alpha = 0;
        return 1;
    } else if (bi->bpp == 32) {
        out_rgba[0] = in_bgra[2];
        out_rgba[1] = in_bgra[1];
        out_rgba[2] = in_bgra[0];
        if (in_bgra_n == 4) {
            out_rgba[3] = in_bgra[3];
            *out_has_alpha = (in_bgra[3] != 255);
        } else {
            out_rgba[3] = 255;
            *out_has_alpha = 0;
        }
        return 1;
    } else if (bi->bpp == 16) {
        uint32_t px = in_u32;
        if (bi->compression == 3 && bi->have_masks) {
            uint8_t r = extract_mask8(px, bi->red_mask);
            uint8_t g = extract_mask8(px, bi->green_mask);
            uint8_t b = extract_mask8(px, bi->blue_mask);
            uint8_t a = bi->alpha_mask ? extract_mask8(px, bi->alpha_mask) : 255;
            out_rgba[0] = r; out_rgba[1] = g; out_rgba[2] = b; out_rgba[3] = a;
            *out_has_alpha = (a != 255);
            return 1;
        } else {
            uint8_t r5 = (px >> 10) & 0x1F;
            uint8_t g5 = (px >> 5)  & 0x1F;
            uint8_t b5 = (px)       & 0x1F;
            out_rgba[0] = (uint8_t)((r5 * 255 + 15) / 31);
            out_rgba[1] = (uint8_t)((g5 * 255 + 15) / 31);
            out_rgba[2] = (uint8_t)((b5 * 255 + 15) / 31);
            out_rgba[3] = 255;
            *out_has_alpha = 0;
            return 1;
        }
    } else if (bi->bpp == 8 || bi->bpp == 4 || bi->bpp == 1) {
        uint8_t pal[256*4];
        int count = 0;
        if (!bmp_load_palette(buf, len, bi, pal, &count)) return 0;
        if (in_index < 0 || in_index >= count) return 0;
        uint8_t B = pal[4*in_index + 0];
        uint8_t G = pal[4*in_index + 1];
        uint8_t R = pal[4*in_index + 2];
        out_rgba[0] = R; out_rgba[1] = G; out_rgba[2] = B; out_rgba[3] = 255;
        *out_has_alpha = 0;
        return 1;
    }
    return 0;
}

/* Format hex "#RRGGBB" ou "#RRGGBBAA" */
static PyObject* rgba_to_hex_py(const uint8_t *rgba, int include_alpha) {
    char buf[10]; /* "#RRGGBB\0" => 8 ; "#RRGGBBAA\0" => 10 */
    if (include_alpha) {
        snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", rgba[0], rgba[1], rgba[2], rgba[3]);
    } else {
        snprintf(buf, sizeof(buf), "#%02X%02X%02X", rgba[0], rgba[1], rgba[2]);
    }
    return PyUnicode_FromString(buf);
}

/* Header dispatch */

static void detect_from_bytes(const uint8_t *buf, size_t len, image_info *out) {
    info_init(out);
    if (parse_png(buf, len, out)) return;
    if (parse_jpeg(buf, len, out)) {
        if (buf[0]==0xFF && buf[1]==0xD8) return;
        info_init(out);
    }
    if (parse_gif(buf, len, out)) return;

    bmp_info bi;
    if (parse_bmp_header(buf, len, out, &bi)) return;

    strcpy(out->container, "UNK");
    out->notes = "Unknown or unsupported container";
}

/*Python: dict info to not forgor */

static PyObject* info_to_pydict(const image_info *inf) {
    PyObject *d = PyDict_New();
    if (!d) return NULL;

    PyObject *container = PyUnicode_FromString(inf->container);
    PyObject *model     = PyUnicode_FromString(model_to_str(inf->model));
    PyObject *width     = PyLong_FromLong(inf->width);
    PyObject *height    = PyLong_FromLong(inf->height);
    PyObject *bitdepth  = PyLong_FromLong(inf->bit_depth);
    PyObject *channels  = PyLong_FromLong(inf->channels);
    PyObject *has_alpha = PyBool_FromLong(inf->has_alpha);
    PyObject *indexd    = (inf->index_depth >= 0) ? PyLong_FromLong(inf->index_depth) : Py_None;
    if (indexd == Py_None) Py_INCREF(Py_None);
    PyObject *notes     = (inf->notes) ? PyUnicode_FromString(inf->notes) : Py_None;
    if (notes == Py_None) Py_INCREF(Py_None);

    PyDict_SetItemString(d, "container", container);
    PyDict_SetItemString(d, "color_model", model);
    PyDict_SetItemString(d, "width", width);
    PyDict_SetItemString(d, "height", height);
    PyDict_SetItemString(d, "bit_depth", bitdepth);
    PyDict_SetItemString(d, "channels", channels);
    PyDict_SetItemString(d, "has_alpha", has_alpha);
    PyDict_SetItemString(d, "index_depth", indexd);
    PyDict_SetItemString(d, "notes", notes);

    Py_DECREF(container); Py_DECREF(model); Py_DECREF(width); Py_DECREF(height);
    Py_DECREF(bitdepth); Py_DECREF(channels); Py_DECREF(has_alpha);
    Py_DECREF(indexd); Py_DECREF(notes);
    return d;
}

/* Python glue: info and not edible */

static PyObject* py_info_from_bytes(PyObject *self, PyObject *args) {
    const uint8_t *buf = NULL; Py_ssize_t blen = 0;
    if (!PyArg_ParseTuple(args, "y#", &buf, &blen)) return NULL;
    image_info inf; detect_from_bytes(buf, (size_t)blen, &inf);
    return info_to_pydict(&inf);
}

static PyObject* py_info_from_file(PyObject *self, PyObject *args) {
    const char *path = NULL;
    if (!PyArg_ParseTuple(args, "s", &path)) return NULL;

    FILE *f = fopen(path, "rb");
    if (!f) { PyErr_SetFromErrnoWithFilename(PyExc_OSError, path); return NULL; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); PyErr_SetString(PyExc_OSError, "fseek end failed"); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); PyErr_SetString(PyExc_OSError, "ftell failed"); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); PyErr_SetString(PyExc_OSError, "fseek set failed"); return NULL; }

    uint8_t *buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); PyErr_NoMemory(); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) { free(buf); PyErr_SetString(PyExc_OSError, "fread failed"); return NULL; }

    image_info inf; detect_from_bytes(buf, rd, &inf);
    PyObject *ret = info_to_pydict(&inf);
    free(buf);
    return ret;
}

/* Python glue: pixel (for now) */

static int parse_bmp_for_pixel(const uint8_t *buf, size_t len, bmp_info *bi) {
    image_info dummy; info_init(&dummy);
    return parse_bmp_header(buf, len, &dummy, bi);
}

/* fmt: "rgb" (default), "hex", "native" */
static int parse_fmt(PyObject *fmt_obj) {
    if (!fmt_obj) return 0; /* rgb */
    if (!PyUnicode_Check(fmt_obj)) return -1;
    const char *s = PyUnicode_AsUTF8(fmt_obj);
    if (!s) return -1;
    if (strcmp(s, "rgb") == 0)   return 0;
    if (strcmp(s, "hex") == 0)   return 1;
    if (strcmp(s, "native") == 0)return 2;
    return -1;
}

static PyObject* build_native_return(const bmp_info *bi, uint32_t u32, const uint8_t *bgra, int bgra_n, int index) {
    if (bi->bpp == 24) {
        return Py_BuildValue("(BBB)", bgra[0], bgra[1], bgra[2]); /* B,G,R */
    } else if (bi->bpp == 32) {
        if (bgra_n == 4) return Py_BuildValue("(BBBB)", bgra[0], bgra[1], bgra[2], bgra[3]); /* B,G,R,A */
        return Py_BuildValue("(BBB)", bgra[0], bgra[1], bgra[2]);
    } else if (bi->bpp == 16) {
        return PyLong_FromUnsignedLong(u32); /* raw value 16bpp */
    } else if (bi->bpp == 8 || bi->bpp == 4 || bi->bpp == 1) {
        return PyLong_FromLong(index); /* index */
    }
    Py_RETURN_NONE;
}

static PyObject* pixel_from_bytes_common(const uint8_t *buf, size_t blen, int x, int y, int fmt_mode) {
    image_info inf; info_init(&inf);
    bmp_info bi;
    if (parse_bmp_header(buf, blen, &inf, &bi)) {
        /* native reading */
        uint32_t u32 = 0; uint8_t bgra[4]; int bgra_n = 0; int index = -1;
        if (!bmp_read_pixel_native(buf, blen, &bi, x, y, &u32, bgra, &bgra_n, &index)) {
            PyErr_SetString(PyExc_ValueError, "invalid coordinates or truncated data");
            return NULL;
        }
        if (fmt_mode == 2) { /* native */
            return build_native_return(&bi, u32, bgra, bgra_n, index);
        }
        uint8_t rgba[4]; int has_a = 0;
        if (!bmp_native_to_rgba(buf, blen, &bi, u32, bgra, bgra_n, index, rgba, &has_a)) {
            PyErr_SetString(PyExc_ValueError, "failed to decode BMP pixel");
            return NULL;
        }
        if (fmt_mode == 1) { /* hex */
            int inc_a = has_a && (rgba[3] != 255);
            return rgba_to_hex_py(rgba, inc_a);
        }
        if (has_a && rgba[3] != 255) {
            return Py_BuildValue("(BBBB)", rgba[0], rgba[1], rgba[2], rgba[3]);
        }
        return Py_BuildValue("(BBB)", rgba[0], rgba[1], rgba[2]);
    }

    /* Other format : you wished */
    if (parse_png(buf, blen, &inf) || parse_jpeg(buf, blen, &inf) || parse_gif(buf, blen, &inf)) {
        PyErr_SetString(PyExc_NotImplementedError,
            "pixel extraction is currently implemented only for BMP (BI_RGB/BI_BITFIELDS).");
        return NULL;
    }

    PyErr_SetString(PyExc_ValueError, "unsupported or unknown container");
    return NULL;
}

static PyObject* py_pixel_from_bytes(PyObject *self, PyObject *args, PyObject *kw) {
    static char *kwlist[] = {"data", "x", "y", "fmt", NULL};
    const uint8_t *buf = NULL; Py_ssize_t blen = 0;
    int x, y; PyObject *fmt_obj = NULL;
    if (!PyArg_ParseTupleAndKeywords(args, kw, "y#ii|O", kwlist, &buf, &blen, &x, &y, &fmt_obj))
        return NULL;
    int fmt_mode = parse_fmt(fmt_obj);
    if (fmt_mode < 0) { PyErr_SetString(PyExc_ValueError, "fmt must be 'rgb', 'hex' or 'native'"); return NULL; }
    return pixel_from_bytes_common(buf, (size_t)blen, x, y, fmt_mode);
}

static PyObject* py_pixel_from_file(PyObject *self, PyObject *args, PyObject *kw) {
    static char *kwlist[] = {"path", "x", "y", "fmt", NULL};
    const char *path = NULL; int x, y; PyObject *fmt_obj = NULL;
    if (!PyArg_ParseTupleAndKeywords(args, kw, "sii|O", kwlist, &path, &x, &y, &fmt_obj))
        return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) { PyErr_SetFromErrnoWithFilename(PyExc_OSError, path); return NULL; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); PyErr_SetString(PyExc_OSError, "fseek end failed"); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); PyErr_SetString(PyExc_OSError, "ftell failed"); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); PyErr_SetString(PyExc_OSError, "fseek set failed"); return NULL; }

    uint8_t *buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); PyErr_NoMemory(); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) { free(buf); PyErr_SetString(PyExc_OSError, "fread failed"); return NULL; }

    int fmt_mode = parse_fmt(fmt_obj);
    if (fmt_mode < 0) { free(buf); PyErr_SetString(PyExc_ValueError, "fmt must be 'rgb', 'hex' or 'native'"); return NULL; }

    PyObject *ret = pixel_from_bytes_common(buf, (size_t)sz, x, y, fmt_mode);
    free(buf);
    return ret;
}

/* module tbale */

static PyMethodDef ImgColorMethods[] = {
    {"info_from_bytes", (PyCFunction)py_info_from_bytes, METH_VARARGS,
        "Analyse image's bytes and return color info"},
    {"info_from_file",  (PyCFunction)py_info_from_file,  METH_VARARGS,
        "Analyse an image file and return its color infos."},
    {"pixel_from_bytes",(PyCFunction)py_pixel_from_bytes, METH_VARARGS | METH_KEYWORDS,
        "Read a pixel value (x,y) from image bytes. fmt='rgb'|'hex'|'native'."},
    {"pixel_from_file", (PyCFunction)py_pixel_from_file,  METH_VARARGS | METH_KEYWORDS,
        "read a pixel value (x,y) from image file. fmt='rgb'|'hex'|'native'."},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef imgcolor_module = {
    PyModuleDef_HEAD_INIT,
    "imgcolor",
    "Basic detection of color model (PNG/JPEG/GIF/BMP) and pixel reading for BMP.",
    -1,
    ImgColorMethods
};

PyMODINIT_FUNC PyInit_imgcolor(void) {
    return PyModule_Create(&imgcolor_module);
}
