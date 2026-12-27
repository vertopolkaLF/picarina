# Replace the inline 384 KiB GlyphEntry hash table in text_win.c with a compact
# uint16_t[GLYPH_CAP] index and lazily committed dense GlyphEntry storage.
# Replace-HostFragment is supplied by the caller (tools/Build.ps1) and rejects
# missing or ambiguous anchors.
param([Parameter(Mandatory)][string]$TextHost)
$ErrorActionPreference = 'Stop'

$TextHost = Replace-HostFragment $TextHost '    GlyphEntry             glyphs[GLYPH_CAP];' @'
    uint16_t              *pp_glyph_ix;
    GlyphEntry            *pp_glyph_entries;
    size_t                 pp_glyph_entry_bytes;
    uint32_t               pp_glyph_count;
    bool                   pp_glyph_ix_ready;
'@

$TextHost = Replace-HostFragment $TextHost '#include "text_storage.h"' @'
#define PP_GLYPH_STORAGE 1
#include "text_storage.h"
'@

$TextHost = Replace-HostFragment $TextHost '    memset(t->glyphs, 0, sizeof(t->glyphs));' '    pp_reset_glyphs(t);'

$TextHost = Replace-HostFragment $TextHost @'
    uint32_t home = (uint32_t)((key * 0x9E3779B97F4A7C15uLL) >> (64u - GLYPH_BITS));
    uint32_t ix = GLYPH_CAP;
    for (uint32_t probe = 0u; probe < 64u; probe++) {
        uint32_t i = (home + probe) & (GLYPH_CAP - 1u);
        if (!t->glyphs[i].used) { ix = i; break; }
        if (t->glyphs[i].key == key) return &t->glyphs[i];
    }
    if (ix == GLYPH_CAP) {
        t->atlas_full = true;
        return NULL;
    }
    GlyphEntry *e = &t->glyphs[ix];
'@ @'
    uint32_t ix = GLYPH_CAP;
    const GlyphEntry *hit = pp_glyph_find(t, key, &ix);
    if (hit) return hit;
    if (ix == GLYPH_CAP) {
        t->atlas_full = true;
        return NULL;
    }
    GlyphEntry *e = pp_glyph_prepare(t);
    if (!e) return NULL;
'@

# Only publish complete entries. This includes the three empty-glyph paths.
# A failed allocation or full atlas returns NULL without reserving the slot.
$start = $TextHost.IndexOf('static const GlyphEntry *raster_glyph(')
$end = $TextHost.IndexOf('static uint32_t quantize_em_q4(')
if ($start -lt 0 -or $end -le $start) { throw 'Blood glyph rasterizer moved' }
$raster = $TextHost.Substring($start, $end - $start)
if ([regex]::Matches($raster, 'return e;').Count -ne 4) {
    throw 'Blood glyph cache insertion paths changed'
}
Replace-HostFragment $TextHost $raster ($raster.Replace('return e;', 'return pp_glyph_commit(t, ix, e);'))
