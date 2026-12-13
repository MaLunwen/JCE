/* HEVC still-image import. The bounded HEIF reader selects the primary item
 * and supplies its hvcC configuration and coded samples to JCE's libhevc port. */
#include "resource/codec_ports/heic/jce_heic.h"
#if defined(JCE_ENABLE_PATENTED_CODECS) && JCE_ENABLE_PATENTED_CODECS
#include "os/core/jce_memory.h"
#include "jce_h265_decode.h"

#define TAG(a,b,c,d) (((uint32_t)(a)<<24)|((uint32_t)(b)<<16)|((uint32_t)(c)<<8)|(d))
enum { MAX_ITEMS = 1024, MAX_PROPS = 512, MAX_ASSOC = 32, MAX_EXTENTS = 64,
       MAX_FILE = 256*1024*1024, MAX_SAMPLE = 64*1024*1024 };

typedef struct { const uint8_t *p; size_t n; } Span;
typedef struct { Span s; bool failed; } Reader;
typedef struct { uint32_t type; Span data; } Box;
typedef struct {
    uint32_t id, type;
    bool protected_item, located;
    uint16_t method, data_reference, extent_count;
    uint64_t base;
    Span extents, dimg, auxl;
    unsigned prop_count;
    uint16_t assoc[MAX_ASSOC]; /* high bit denotes an essential property */
} Item;
typedef struct {
    Span file, idat;
    Item items[MAX_ITEMS];
    Box props[MAX_PROPS];
    unsigned count, prop_count, index_size, offset_size, length_size, ref_size;
    uint32_t primary;
    size_t coded_bytes;
} Container;
typedef struct { uint8_t *data; unsigned w, h; } Image;
typedef struct {
    unsigned w, h;
    Span hvcc;
    bool have_color;
    JceYuvColor color;
} Properties;

static Span take(Reader *r, uint64_t n)
{
    Span result = {NULL, 0};
    if (r->failed || n > r->s.n || !r->s.p) {
        r->failed = true;
        return result;
    }
    result.p = r->s.p;
    result.n = (size_t)n;
    r->s.p += result.n;
    r->s.n -= result.n;
    return result;
}

static uint64_t number(Reader *r, unsigned bytes)
{
    Span s = take(r, bytes);
    uint64_t n = 0;
    for (size_t i = 0; i < s.n; ++i)
        n = (n << 8) | s.p[i];
    return n;
}

static bool next_box(Reader *r, Box *box)
{
    if (!r->s.n || r->failed)
        return false;
    uint64_t size = number(r, 4);
    box->type = (uint32_t)number(r, 4);
    unsigned header = 8;
    if (size == 1) {
        size = number(r, 8);
        header = 16;
    } else if (!size) {
        size = header + r->s.n;
    }
    if (size < header)
        r->failed = true;
    box->data = take(r, size - header);
    return !r->failed;
}

static Item *item_by_id(Container *c, uint32_t id)
{
    for (unsigned i = 0; i < c->count; ++i)
        if (c->items[i].id == id)
            return &c->items[i];
    return NULL;
}

/* Encrypted and non-image items may coexist with the primary image. Their
 * payloads are never opened. ISO BMFF item IDs are 16 or 32 bits. */
static bool read_info(Container *c, Span data)
{
    Reader r = {data, false};
    uint64_t version = number(&r, 4);
    if (version != 0 && version != 0x01000000)
        return false;
    uint64_t count = number(&r, version ? 4 : 2);
    if (!count || count > MAX_ITEMS)
        return false;
    Box b;
    while (next_box(&r, &b)) {
        if (b.type != TAG('i','n','f','e') || c->count >= count)
            return false;
        Reader entry = {b.data, false};
        unsigned v = (unsigned)(number(&entry, 4) >> 24);
        if (v != 2 && v != 3)
            return false;
        uint32_t id = (uint32_t)number(&entry, v == 2 ? 2 : 4);
        if (!id || item_by_id(c, id))
            return false;
        Item *it = &c->items[c->count++];
        it->id = id;
        it->protected_item = number(&entry, 2) != 0;
        it->type = (uint32_t)number(&entry, 4);
        if (entry.failed)
            return false;
    }
    return !r.failed && c->count == count;
}

static bool read_locations(Container *c, Span data)
{
    Reader r = {data, false};
    uint64_t full = number(&r, 4);
    unsigned ver = (unsigned)(full >> 24);
    if (ver > 2 || (full & 0xffffff))
        return false;
    unsigned a = (unsigned)number(&r, 1), b = (unsigned)number(&r, 1);
    c->offset_size = a >> 4;
    c->length_size = a & 15;
    unsigned base_size = b >> 4;
    c->index_size = ver ? (b & 15) : 0;
    if (c->offset_size > 8 || c->length_size > 8 || base_size > 8 || c->index_size > 8)
        return false;
    unsigned width = ver == 2 ? 4 : 2;
    uint64_t count = number(&r, width);
    if (count > c->count)
        return false;
    for (unsigned i = 0; i < count; ++i) {
        Item *it = item_by_id(c, (uint32_t)number(&r, width));
        if (!it || it->located)
            return false;
        it->located = true;
        it->method = ver ? (uint16_t)number(&r, 2) : 0;
        it->data_reference = (uint16_t)number(&r, 2);
        it->base = number(&r, base_size);
        it->extent_count = (uint16_t)number(&r, 2);
        it->extents = take(&r, (uint64_t)it->extent_count *
                                (c->offset_size + c->length_size + c->index_size));
    }
    return !r.failed && !r.s.n;
}

static bool read_props(Container *c, Span iprp)
{
    Reader r = {iprp, false};
    Box b;
    while (next_box(&r, &b)) {
        if (b.type != TAG('i','p','c','o'))
            continue;
        if (c->prop_count)
            return false;
        Reader props = {b.data, false};
        Box prop;
        while (next_box(&props, &prop)) {
            if (c->prop_count == MAX_PROPS)
                return false;
            c->props[c->prop_count++] = prop;
        }
        if (props.failed)
            return false;
    }
    if (r.failed || !c->prop_count)
        return false;
    r.s = iprp;
    while (next_box(&r, &b)) {
        if (b.type != TAG('i','p','m','a'))
            continue;
        Reader assoc = {b.data, false};
        uint64_t full = number(&assoc, 4);
        if (full & ~UINT64_C(0x01000001))
            return false;
        unsigned width = (full >> 24) ? 4 : 2;
        bool wide = (full & 1) != 0;
        uint64_t entries = number(&assoc, 4);
        if (entries > c->count)
            return false;
        for (unsigned i = 0; i < entries; ++i) {
            Item *it = item_by_id(c, (uint32_t)number(&assoc, width));
            unsigned count = (unsigned)number(&assoc, 1);
            if (!it || count > MAX_ASSOC - it->prop_count)
                return false;
            for (unsigned j = 0; j < count; ++j) {
                unsigned raw = (unsigned)number(&assoc, wide ? 2 : 1);
                unsigned index = raw & (wide ? 32767 : 127);
                if (index > c->prop_count)
                    return false;
                if (index)
                    it->assoc[it->prop_count++] = (uint16_t)(index | (index == raw ? 0 : 32768));
            }
        }
        if (assoc.failed || assoc.s.n)
            return false;
    }
    return !r.failed;
}

static bool read_refs(Container *c, Span data)
{
    if (!data.p)
        return true;
    Reader r = {data, false};
    uint64_t full = number(&r, 4);
    if (full != 0 && full != 0x01000000)
        return false;
    c->ref_size = full ? 4 : 2;
    Box b;
    while (next_box(&r, &b)) {
        if (b.type != TAG('d','i','m','g') && b.type != TAG('a','u','x','l'))
            continue;
        Reader refs = {b.data, false};
        Item *it = item_by_id(c, (uint32_t)number(&refs, c->ref_size));
        unsigned count = (unsigned)number(&refs, 2);
        if (!it || !count || count > MAX_ITEMS)
            return false;
        Span *slot = b.type == TAG('d','i','m','g') ? &it->dimg : &it->auxl;
        if (slot->p)
            return false;
        *slot = take(&refs, count * c->ref_size);
        if (refs.failed || refs.s.n)
            return false;
    }
    return !r.failed;
}

static bool read_container(Container *c)
{
    Reader r = {c->file, false};
    Span meta = {0}, info = {0}, loc = {0}, props = {0}, refs = {0}, pitm = {0};
    Box b;
    while (next_box(&r, &b)) {
        if (b.type == TAG('m','e','t','a')) {
            if (meta.p)
                return false;
            meta = b.data;
        }
    }
    if (r.failed)
        return false;
    r.s = meta;
    if (number(&r, 4) != 0)
        return false;
    while (next_box(&r, &b)) {
        Span *s = NULL;
        switch (b.type) {
        case TAG('i','i','n','f'): s = &info; break;
        case TAG('i','l','o','c'): s = &loc; break;
        case TAG('i','p','r','p'): s = &props; break;
        case TAG('i','r','e','f'): s = &refs; break;
        case TAG('i','d','a','t'): s = &c->idat; break;
        case TAG('p','i','t','m'): s = &pitm; break;
        default: continue;
        }
        if (s->p)
            return false;
        *s = b.data;
    }
    if (r.failed || !read_info(c, info) || !read_locations(c, loc) ||
        !read_props(c, props) || !read_refs(c, refs))
        return false;
    Reader primary = {pitm, false};
    uint64_t full = number(&primary, 4);
    if (full != 0 && full != 0x01000000)
        return false;
    c->primary = (uint32_t)number(&primary, full ? 4 : 2);
    return !primary.failed && !primary.s.n && item_by_id(c, c->primary);
}

/* iloc construction methods 0 (file) and 1 (idat). Ordinary single extents
 * are borrowed. Fragmented items get a bounded temporary contiguous copy. */
static Span payload(const Container *c, const Item *it, uint8_t **owned)
{
    Span none = {NULL, 0}, parts[MAX_EXTENTS];
    *owned = NULL;
    if (!it->located || it->protected_item || it->data_reference ||
        it->method > 1 || !it->extent_count || it->extent_count > MAX_EXTENTS)
        return none;
    Span src = it->method ? c->idat : c->file;
    if (!src.p || it->base > src.n)
        return none;
    Reader r = {it->extents, false};
    size_t total = 0;
    for (unsigned i = 0; i < it->extent_count; ++i) {
        (void)number(&r, c->index_size);
        uint64_t offset = number(&r, c->offset_size);
        uint64_t n = number(&r, c->length_size);
        if (r.failed || offset > src.n - it->base)
            return none;
        offset += it->base;
        if (!n)
            n = src.n - offset;
        if (!n || n > src.n - offset || n > MAX_SAMPLE - total)
            return none;
        parts[i].p = src.p + (size_t)offset;
        parts[i].n = (size_t)n;
        total += (size_t)n;
    }
    if (it->extent_count == 1)
        return parts[0];
    *owned = (uint8_t *)JCE_MALLOC(total);
    if (!*owned)
        return none;
    size_t pos = 0;
    for (unsigned i = 0; i < it->extent_count; ++i) {
        memcpy(*owned + pos, parts[i].p, parts[i].n);
        pos += parts[i].n;
    }
    Span result = {*owned, total};
    return result;
}

static Box property(const Container *c, const Item *it, unsigned i)
{
    return c->props[(it->assoc[i] & 32767) - 1];
}

static bool get_properties(const Container *c, const Item *it, Properties *p)
{
    for (unsigned i = 0; i < it->prop_count; ++i) {
        Box b = property(c, it, i);
        Reader r = {b.data, false};
        switch (b.type) {
        case TAG('i','s','p','e'):
            if (p->w || number(&r, 4) != 0)
                return false;
            p->w = (unsigned)number(&r, 4);
            p->h = (unsigned)number(&r, 4);
            if (r.failed || r.s.n || !jce_heic_rgba_bytes(p->w, p->h))
                return false;
            break;
        case TAG('h','v','c','C'):
            if (p->hvcc.p)
                return false;
            p->hvcc = b.data;
            break;
        case TAG('c','o','l','r'):
            if (b.data.n < 4)
                return false;
            if (number(&r, 4) == TAG('n','c','l','x')) {
                (void)number(&r, 2); /* primaries; JCE has no ICC transform */
                unsigned transfer = (unsigned)number(&r, 2);
                int matrix = (int)number(&r, 2);
                bool full = (number(&r, 1) & 128) != 0;
                if (r.failed || r.s.n || transfer == 16 || transfer == 18 ||
                    (matrix != 1 && matrix != 2 && matrix != 5 && matrix != 6 && matrix != 9))
                    return false;
                p->have_color = true;
                p->color = jce_yuv_color_from_cicp(matrix, full);
            }
            break;
        case TAG('p','i','x','i'):
        case TAG('c','l','a','p'):
        case TAG('i','r','o','t'):
        case TAG('i','m','i','r'):
            break;
        default:
            if (it->assoc[i] & 32768)
                return false;
        }
    }
    return p->w && p->h;
}

/* Do not silently turn transparent artwork opaque. Gain maps and depth maps
 * can be ignored when selecting the ordinary base SDR image. */
static bool has_alpha(const Container *c, uint32_t id)
{
    for (unsigned i = 0; i < c->count; ++i) {
        const Item *it = &c->items[i];
        if (!it->auxl.p)
            continue;
        Reader refs = {it->auxl, false};
        bool linked = false;
        while (refs.s.n)
            if (number(&refs, c->ref_size) == id)
                linked = true;
        if (!linked)
            continue;
        for (unsigned j = 0; j < it->prop_count; ++j) {
            Box b = property(c, it, j);
            if (b.type == TAG('a','u','x','C') && b.data.n >= 5) {
                const char *name = (const char *)b.data.p + 4;
                if (!memchr(name, 0, b.data.n - 4) ||
                    strcmp(name, "urn:mpeg:hevc:2015:auxid:1") == 0 ||
                    strcmp(name, "urn:mpeg:mpegB:cicp:systems:auxiliary:alpha") == 0)
                    return true;
            }
        }
    }
    return false;
}

static bool valid_sample(Span s, unsigned length_size)
{
    Reader r = {s, false};
    bool picture = false;
    while (r.s.n && !r.failed) {
        uint64_t n = number(&r, length_size);
        Span nal = take(&r, n);
        if (r.failed || nal.n < 2)
            return false;
        unsigned type = (nal.p[0] >> 1) & 63;
        /* hvc1 carries parameter sets in hvcC. Replacing the SPS in the
         * picture would invalidate the size checked before decoding. */
        if ((nal.p[0] & 128) || !(nal.p[1] & 7) || (type >= 32 && type <= 34))
            return false;
        if (type < 32)
            picture = true;
    }
    return picture;
}

static bool decode_coded(Container *c, const Item *it, const Properties *p, Image *image)
{
    Span config = p->hvcc;
    if (p->w > 4096 || p->h > 4096 || config.n < 23 || config.n > 1024*1024 ||
        config.p[0] != 1 || (config.p[16] & 3) != 1 ||
        (config.p[17] & 7) || (config.p[18] & 7))
        return false;
    unsigned length_size = (config.p[21] & 3) + 1;
    uint8_t *owned;
    Span s = payload(c, it, &owned);
    JceH265Decoder *dec = NULL;
    if (length_size != 3 && s.n <= MAX_FILE - c->coded_bytes && valid_sample(s, length_size)) {
        c->coded_bytes += s.n;
        dec = jce_h265_decoder_open_still(config.p, (uint32_t)config.n, p->w, p->h);
    }
    if (dec) {
        jce_h265_decoder_set_yuv_output(dec, true);
        JceYuv420Frame frame;
        bool output = jce_h265_decode_frame(dec, s.p, (uint32_t)s.n, (uint8_t)length_size, NULL, NULL, NULL);
        if (!output)
            output = jce_h265_decoder_drain(dec);
        if (output && jce_h265_decoder_get_yuv(dec, &frame) &&
            frame.width == (int)p->w && frame.height == (int)p->h) {
            image->data = (uint8_t *)JCE_MALLOC(jce_heic_rgba_bytes(p->w, p->h));
            if (image->data) {
                image->w = p->w;
                image->h = p->h;
                jce_yuv420_to_rgba_color(frame.y, frame.y_stride, frame.u, frame.uv_stride,
                    frame.v, frame.uv_stride, image->data, p->w, p->h,
                    p->have_color ? p->color : frame.color);
            }
        }
        jce_h265_decoder_close(dec);
    }
    JCE_FREE(owned);
    return image->data != NULL;
}

static bool aperture_axis(unsigned size, const uint8_t *fraction, const uint8_t *offset,
                          unsigned *start, unsigned *length)
{
    uint32_t n = jce_heic_u32(fraction), d = jce_heic_u32(fraction + 4);
    uint32_t raw = jce_heic_u32(offset), od = jce_heic_u32(offset + 4);
    int64_t off = raw <= INT32_MAX ? (int64_t)raw : (int64_t)raw - INT64_C(4294967296);
    if (!d || !od || !n || n % d || n / d > size)
        return false;
    *length = n / d;
    int64_t twice = (int64_t)(size - *length) * od + 2 * off;
    int64_t denom = 2 * (int64_t)od;
    if (twice < 0 || twice % denom || twice / denom > size - *length)
        return false;
    *start = (unsigned)(twice / denom);
    return true;
}

static bool transform(const Container *c, const Item *it, Image *im)
{
    unsigned seen = 0;
    for (unsigned i = 0; i < it->prop_count; ++i) {
        Box b = property(c, it, i);
        unsigned bit;
        if (b.type == TAG('c','l','a','p')) bit = 1;
        else if (b.type == TAG('i','r','o','t')) bit = 2;
        else if (b.type == TAG('i','m','i','r')) bit = 4;
        else continue;
        if (seen & bit)
            return false;
        seen |= bit;
        if (bit == 1) {
            unsigned x, y, w, h;
            const uint8_t *p = b.data.p;
            if (b.data.n != 32 || !aperture_axis(im->w, p, p+16, &x, &w) ||
                !aperture_axis(im->h, p+8, p+24, &y, &h))
                return false;
            for (unsigned row = 0; row < h; ++row)
                memmove(im->data + (size_t)row*w*4,
                        im->data + ((size_t)(row+y)*im->w + x)*4, w*4);
            im->w = w;
            im->h = h;
            continue;
        }
        if (b.data.n != 1 || b.data.p[0] > (bit == 2 ? 3 : 1))
            return false;
        unsigned angle = bit == 2 ? b.data.p[0] : 0;
        if (bit == 2 && !angle)
            continue;
        Image out = {NULL, (angle & 1) ? im->h : im->w, (angle & 1) ? im->w : im->h};
        out.data = (uint8_t *)JCE_MALLOC(jce_heic_rgba_bytes(out.w, out.h));
        if (!out.data)
            return false;
        for (unsigned y = 0; y < im->h; ++y) {
            for (unsigned x = 0; x < im->w; ++x) {
                unsigned dx = x, dy = y;
                if (bit == 4) {
                    /* ISO/IEC 23008-12:2022: axis 0 exchanges top and bottom. */
                    if (b.data.p[0]) dx = im->w-1-x;
                    else dy = im->h-1-y;
                } else {
                    switch (angle) {
                    case 1: dx = y; dy = im->w-1-x; break;
                    case 2: dx = im->w-1-x; dy = im->h-1-y; break;
                    case 3: dx = im->h-1-y; dy = x; break;
                    }
                }
                memcpy(out.data + ((size_t)dy*out.w+dx)*4, im->data + ((size_t)y*im->w+x)*4, 4);
            }
        }
        JCE_FREE(im->data);
        *im = out;
    }
    return true;
}

static bool decode_grid(Container *c, const Item *it, const Properties *p, Image *image)
{
    uint8_t *owned;
    Reader grid = {payload(c, it, &owned), false};
    unsigned version = (unsigned)number(&grid, 1), flags = (unsigned)number(&grid, 1);
    unsigned rows = (unsigned)number(&grid, 1) + 1, cols = (unsigned)number(&grid, 1) + 1;
    unsigned w = (unsigned)number(&grid, (flags & 1) ? 4 : 2);
    unsigned h = (unsigned)number(&grid, (flags & 1) ? 4 : 2);
    JCE_FREE(owned);
    if (version || flags > 1 || grid.failed || grid.s.n || w != p->w || h != p->h ||
        rows*cols > MAX_ITEMS || !c->ref_size || it->dimg.n != rows*cols*c->ref_size)
        return false;
    Reader refs = {it->dimg, false};
    unsigned tile_w = 0, tile_h = 0;
    uint64_t coded_pixels = 0;
    for (unsigned i = 0; i < rows*cols; ++i) {
        Item *tile = item_by_id(c, (uint32_t)number(&refs, c->ref_size));
        Properties tp = {0};
        if (!tile || tile->type != TAG('h','v','c','1') || !get_properties(c, tile, &tp))
            return false;
        coded_pixels += (uint64_t)tp.w*tp.h;
        if (coded_pixels > UINT64_C(128)*1024*1024)
            return false;
        if (p->have_color) {
            tp.have_color = true;
            tp.color = p->color;
        }
        Image part = {0};
        if (!decode_coded(c, tile, &tp, &part))
            return false;
        bool ok = transform(c, tile, &part);
        if (ok && !i) {
            tile_w = part.w;
            tile_h = part.h;
            ok = (cols-1)*tile_w < w && w <= cols*tile_w &&
                 (rows-1)*tile_h < h && h <= rows*tile_h;
            if (ok) {
                image->data = (uint8_t *)JCE_MALLOC(jce_heic_rgba_bytes(w,h));
                image->w = w;
                image->h = h;
                ok = image->data != NULL;
            }
        }
        if (ok && tile_w == part.w && tile_h == part.h) {
            unsigned x = (i%cols)*tile_w, y = (i/cols)*tile_h;
            unsigned copy_w = tile_w < w-x ? tile_w : w-x;
            unsigned copy_h = tile_h < h-y ? tile_h : h-y;
            for (unsigned j = 0; j < copy_h; ++j)
                memcpy(image->data + ((size_t)(y+j)*w+x)*4, part.data + (size_t)j*tile_w*4, copy_w*4);
        } else {
            ok = false;
        }
        JCE_FREE(part.data);
        if (!ok)
            return false;
    }
    return true;
}

uint8_t *jce_heic_rgba8(const void *data, size_t size, int *out_w, int *out_h,
                        const char **reason)
{
    const char *ignored_reason;
    if (!reason)
        reason = &ignored_reason;
    *reason = "malformed or unsupported HEVC still-image container";
    if (size > MAX_FILE || !jce_heic_has_brand(data, size))
        return NULL;
    Container *c = JCE_NEW(Container);
    if (!c) {
        *reason = "out of memory for HEIF item tables";
        return NULL;
    }
    c->file.p = (const uint8_t *)data;
    c->file.n = size;
    Image image = {0};
    bool ok = read_container(c);
    if (ok) {
        Item *primary = item_by_id(c, c->primary);
        Properties p = {0};
        ok = get_properties(c, primary, &p);
        if (ok && has_alpha(c, c->primary)) {
            *reason = "HEIC auxiliary alpha is unsupported";
            ok = false;
        }
        if (ok) {
            *reason = "HEIC requires an 8-bit SDR 4:2:0 primary image or grid with supported dimensions and transforms";
            if (primary->type == TAG('h','v','c','1'))
                ok = decode_coded(c, primary, &p, &image);
            else if (primary->type == TAG('g','r','i','d'))
                ok = decode_grid(c, primary, &p, &image);
            else
                ok = false;
            if (ok)
                ok = transform(c, primary, &image);
        }
    }
    JCE_FREE(c);
    if (!ok) {
        JCE_FREE(image.data);
        return NULL;
    }
    if (out_w) *out_w = (int)image.w;
    if (out_h) *out_h = (int)image.h;
    *reason = NULL;
    return image.data;
}

#endif /* JCE_ENABLE_PATENTED_CODECS */
