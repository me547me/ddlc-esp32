#include "renderer.h"
#include "config.h"
#include "font_tr.h"
#include <FS.h>
#include <JPEGDecoder.h>
#include <LittleFS.h>
#include <PNGdec.h>
#include <SD.h>
#include <esp_heap_caps.h>

static TFT_eSPI s_tft;
#if defined(BOARD_HAS_PSRAM)
static TFT_eSprite s_fb(&s_tft);
static TFT_eSPI   &g_canvas = s_fb;
#else
static TFT_eSPI   &g_canvas = s_tft;
#endif

static bool     s_sdMounted   = false;
static uint8_t  s_brightness  = 90;
static uint8_t  s_glitchLvl   = 0;
static uint8_t  s_shakeFrames = 0;
static int8_t   s_shakeAmp    = 4;
static uint8_t  s_flashFrames = 0;
static uint16_t s_flashColor  = TFT_WHITE;
static bool     s_forceRedraw = true;

#if defined(BOARD_HAS_PSRAM)
static uint16_t *s_bgCache     = nullptr;
static String    s_bgCacheName = "";
static bool      s_bgCacheOk   = false;

struct SprCacheEntry {
    String    key;
    uint16_t  w = 0;
    uint16_t  h = 0;
    uint16_t  keySwapped = 0;
    uint16_t *pixels = nullptr;
    uint32_t  lastUsed = 0;
};
static constexpr int SPR_CACHE_CAP = 6;
static SprCacheEntry s_sprCache[SPR_CACHE_CAP];
#else
// Dirty keys for zero-flicker direct rendering on no-PSRAM boards
static String s_lastScreen;
static String s_lastBgCharKey;
static String s_lastDlgKey;
static String s_lastChoiceKey;
static bool   s_lastHadChoices = false;
static int    s_lastArrowBob   = -1;
static String s_lastKey;
static uint32_t s_lastGlitchMs = 0;
#endif

static inline uint16_t bswap16(uint16_t v) {
    return static_cast<uint16_t>((v >> 8) | (v << 8));
}

static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline uint16_t blend565(uint16_t bg, uint16_t fg, uint8_t alpha) {
    uint32_t inv = 255 - alpha;
    uint32_t r = (((bg >> 11) & 0x1F) * inv + ((fg >> 11) & 0x1F) * alpha) / 255;
    uint32_t g = (((bg >> 5)  & 0x3F) * inv + ((fg >> 5)  & 0x3F) * alpha) / 255;
    uint32_t b = ((bg         & 0x1F) * inv + (fg         & 0x1F) * alpha) / 255;
    return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

static void alphaBlendRect(int x, int y, int w, int h, uint16_t color565, uint8_t alpha) {
#if defined(BOARD_HAS_PSRAM)
    uint16_t *buf = static_cast<uint16_t *>(s_fb.getPointer());
    if (!buf) {
        g_canvas.fillRect(x, y, w, h, color565);
        return;
    }
    int x0 = max(0, x);
    int y0 = max(0, y);
    int x1 = min(SCREEN_W, x + w);
    int y1 = min(SCREEN_H, y + h);
    for (int py = y0; py < y1; py++) {
        uint16_t *row = buf + py * SCREEN_W;
        for (int px = x0; px < x1; px++) {
            uint16_t bg = bswap16(row[px]);
            uint16_t bl = blend565(bg, color565, alpha);
            row[px] = bswap16(bl);
        }
    }
#else
    (void)alpha;
    g_canvas.fillRect(x, y, w, h, color565);
#endif
}

static void parseExprSplit(const String &expr, String &outExact, String &outMood) {
    int col = expr.indexOf(':');
    if (col > 0) {
        outExact = expr.substring(0, col);
        outMood  = expr.substring(col + 1);
    } else {
        outExact = expr;
        outMood  = expr;
    }
}

static bool findCustomModFile(
    const String &name, const String &exact, const String &mood, const char *ext, String &outPath
) {
    if (!s_sdMounted) return false;
    static const char *MOD_DIRS[2] = {"/charecterspng", "/characterspng"};
    String stems[3] = {
        name + "_" + exact,
        (mood != exact) ? (name + "_" + mood) : "",
        name
    };
    for (int d = 0; d < 2; d++) {
        for (int s = 0; s < 3; s++) {
            if (stems[s].isEmpty()) continue;
            String p = String(MOD_DIRS[d]) + "/" + stems[s] + ext;
            if (SD.exists(p)) {
                outPath = p;
                return true;
            }
        }
    }
    return false;
}

static FS *findSprAssetFile(const String &name, const String &exact, const String &mood, File &outFile) {
    String cands[4] = {
        String("/ddlc/chr/") + name + "_" + exact + ".spr",
        String("/ddlc/chr/") + name + "_" + mood + ".spr",
        String("/ddlc/chr/") + name + "_happy.spr",
        String("/ddlc/chr/") + name + ".spr"
    };
    if (s_sdMounted) {
        for (int i = 0; i < 4; i++) {
            if (cands[i].isEmpty()) continue;
            if (SD.exists(cands[i])) {
                outFile = SD.open(cands[i], FILE_READ);
                if (outFile) return &SD;
            }
        }
    }
    for (int i = 0; i < 4; i++) {
        if (cands[i].isEmpty()) continue;
        if (LittleFS.exists(cands[i])) {
            outFile = LittleFS.open(cands[i], FILE_READ);
            if (outFile) return &LittleFS;
        }
    }
    return nullptr;
}

static void *pngSdOpen(const char *filename, int32_t *size) {
    File *pf = new File(SD.open(filename, FILE_READ));
    if (!pf || !(*pf)) {
        delete pf;
        return nullptr;
    }
    *size = static_cast<int32_t>(pf->size());
    return pf;
}
static void pngSdClose(void *handle) {
    File *pf = static_cast<File *>(handle);
    if (pf) {
        pf->close();
        delete pf;
    }
}
static int32_t pngSdRead(PNGFILE *pFile, uint8_t *pBuf, int32_t iLen) {
    File *pf = static_cast<File *>(pFile->fHandle);
    return pf ? static_cast<int32_t>(pf->read(pBuf, iLen)) : 0;
}
static int32_t pngSdSeek(PNGFILE *pFile, int32_t iPosition) {
    File *pf = static_cast<File *>(pFile->fHandle);
    if (!pf) return -1;
    return pf->seek(iPosition) ? iPosition : -1;
}

struct PngScaleCtx {
    PNG      *png;
    int       srcW;
    int       srcH;
    int       dstW;
    int       dstH;
    int       nextDstY;
    uint16_t *line565;
    uint8_t  *alphaMask;
    uint16_t *dstPixels;   // Non-null for PSRAM sprite decode
    uint16_t *tftRow;      // Non-null for direct TFT stream
    int       x0;
    int       y0;
    uint16_t  keySwapped;
    bool      aborted;
};

static int pngDrawCallback(PNGDRAW *pDraw) {
    PngScaleCtx *ctx = static_cast<PngScaleCtx *>(pDraw->pUser);
    if (!ctx || ctx->aborted || ctx->nextDstY >= ctx->dstH) return 0;

    bool decodedLine = false;
    while (ctx->nextDstY < ctx->dstH && ((ctx->nextDstY * ctx->srcH) / ctx->dstH) == pDraw->y) {
        if (!decodedLine) {
            ctx->png->getLineAsRGB565(pDraw, ctx->line565, PNG_RGB565_LITTLE_ENDIAN, 0xFFFFFFFF);
            ctx->png->getAlphaMask(pDraw, ctx->alphaMask, 110);
            decodedLine = true;
        }
        int dy = ctx->nextDstY;
        if (ctx->dstPixels) {
            uint16_t *outRow = ctx->dstPixels + dy * ctx->dstW;
            for (int dx = 0; dx < ctx->dstW; dx++) {
                int sx = (dx * ctx->srcW) / ctx->dstW;
                bool opaque = (ctx->alphaMask[sx >> 3] & (0x80 >> (sx & 7))) != 0;
                if (!opaque) {
                    outRow[dx] = ctx->keySwapped;
                } else {
                    uint16_t px = ctx->line565[sx];
                    if (px == SPRITE_KEY565) px ^= 0x0020;
                    outRow[dx] = bswap16(px);
                }
            }
        } else if (ctx->tftRow) {
            int scrY = ctx->y0 + dy;
            if (scrY >= 0 && scrY < SCREEN_H) {
                int runStart = -1;
                auto flushRun = [&](int rStart, int rEnd) {
                    int cStart = max(rStart, -ctx->x0);
                    int cEnd   = min(rEnd, SCREEN_W - ctx->x0);
                    if (cEnd > cStart) {
                        s_tft.pushImage(ctx->x0 + cStart, scrY, cEnd - cStart, 1, ctx->tftRow + cStart);
                    }
                };
                for (int dx = 0; dx < ctx->dstW; dx++) {
                    int sx = (dx * ctx->srcW) / ctx->dstW;
                    bool opaque = (ctx->alphaMask[sx >> 3] & (0x80 >> (sx & 7))) != 0;
                    if (opaque) {
                        ctx->tftRow[dx] = ctx->line565[sx];
                        if (runStart < 0) runStart = dx;
                    } else if (runStart >= 0) {
                        flushRun(runStart, dx);
                        runStart = -1;
                    }
                }
                if (runStart >= 0) flushRun(runStart, ctx->dstW);
            }
        }
        ctx->nextDstY++;
    }
    return 1;
}

static FS *findAssetFile(const String &relPath, File &outFile) {
    if (s_sdMounted && SD.exists(relPath)) {
        outFile = SD.open(relPath, FILE_READ);
        if (outFile) return &SD;
    }
    if (LittleFS.exists(relPath)) {
        outFile = LittleFS.open(relPath, FILE_READ);
        if (outFile) return &LittleFS;
    }
    return nullptr;
}

#if defined(BOARD_HAS_PSRAM)
static bool loadBgJpgToCache(const String &bgName) {
    if (s_bgCacheName == bgName) return s_bgCacheOk;
    s_bgCacheName = bgName;
    s_bgCacheOk = false;
    if (!s_bgCache) return false;

    String paths[2] = {
        String("/ddlc/bg/") + bgName + ".jpg",
        String("/bg/") + bgName + ".jpg"
    };
    File f;
    FS *fs = nullptr;
    for (int i = 0; i < 2; i++) {
        fs = findAssetFile(paths[i], f);
        if (fs) break;
    }
    if (!fs) return false;

    size_t sz = f.size();
    uint8_t *jpgBuf = static_cast<uint8_t *>(ps_malloc(sz));
    if (!jpgBuf) jpgBuf = static_cast<uint8_t *>(malloc(sz));
    if (!jpgBuf) {
        f.close();
        return false;
    }
    size_t rd = f.read(jpgBuf, sz);
    f.close();
    if (rd != sz) {
        free(jpgBuf);
        return false;
    }

    bool ok = (JpegDec.decodeArray(jpgBuf, sz) == 1);
    if (ok) {
        int imgW = JpegDec.width;
        int imgH = JpegDec.height;
        int offX = (SCREEN_W - imgW) / 2;
        int offY = (SCREEN_H - imgH) / 2;
        memset(s_bgCache, 0, SCREEN_W * SCREEN_H * sizeof(uint16_t));

        uint16_t mcuW = JpegDec.MCUWidth;
        uint16_t mcuH = JpegDec.MCUHeight;
        while (JpegDec.read()) {
            uint16_t *pImg = JpegDec.pImage;
            int mx = JpegDec.MCUx * mcuW + offX;
            int my = JpegDec.MCUy * mcuH + offY;
            for (int row = 0; row < mcuH; row++) {
                int dy = my + row;
                if (dy < 0 || dy >= SCREEN_H) continue;
                for (int col = 0; col < mcuW; col++) {
                    int dx = mx + col;
                    if (dx < 0 || dx >= SCREEN_W) continue;
                    uint16_t c = pImg[row * mcuW + col];
                    s_bgCache[dy * SCREEN_W + dx] = bswap16(c);
                }
            }
        }
        s_bgCacheOk = true;
    }
    JpegDec.abort();
    free(jpgBuf);
    return s_bgCacheOk;
}

static SprCacheEntry *allocSprCacheSlot(
    const String &key, uint16_t w, uint16_t h, uint16_t keySwapped, uint16_t *pix
) {
    int slot = 0;
    uint32_t oldest = UINT32_MAX;
    for (int i = 0; i < SPR_CACHE_CAP; i++) {
        if (!s_sprCache[i].pixels) { slot = i; break; }
        if (s_sprCache[i].lastUsed < oldest) { oldest = s_sprCache[i].lastUsed; slot = i; }
    }
    if (s_sprCache[slot].pixels) free(s_sprCache[slot].pixels);
    s_sprCache[slot].key        = key;
    s_sprCache[slot].w          = w;
    s_sprCache[slot].h          = h;
    s_sprCache[slot].keySwapped = keySwapped;
    s_sprCache[slot].pixels     = pix;
    s_sprCache[slot].lastUsed   = millis();
    return &s_sprCache[slot];
}

static SprCacheEntry *loadCustomPngToSprCache(const String &path, const String &key) {
    PNG *png = new PNG();
    if (!png) return nullptr;
    if (png->open(path.c_str(), pngSdOpen, pngSdClose, pngSdRead, pngSdSeek, pngDrawCallback) != PNG_SUCCESS) {
        delete png;
        return nullptr;
    }
    int srcW = png->getWidth(), srcH = png->getHeight();
    if (srcW <= 0 || srcH <= 0) {
        png->close();
        delete png;
        return nullptr;
    }
    int dstW = srcW, dstH = srcH;
    if (dstH > 216) { dstW = max(1, (srcW * 216) / srcH); dstH = 216; }
    if (dstW > 190) { dstH = max(1, (dstH * 190) / dstW); dstW = 190; }

    uint16_t *pix = static_cast<uint16_t *>(ps_malloc(static_cast<size_t>(dstW) * dstH * sizeof(uint16_t)));
    uint16_t *line565 = static_cast<uint16_t *>(malloc(srcW * sizeof(uint16_t)));
    uint8_t *alphaMask = static_cast<uint8_t *>(malloc((srcW + 7) / 8 + 1));
    if (!pix || !line565 || !alphaMask) {
        free(pix); free(line565); free(alphaMask);
        png->close();
        delete png;
        return nullptr;
    }
    uint16_t keySw = bswap16(SPRITE_KEY565);
    for (int i = 0; i < dstW * dstH; i++) pix[i] = keySw;

    PngScaleCtx ctx{png, srcW, srcH, dstW, dstH, 0, line565, alphaMask, pix, nullptr, 0, 0, keySw, false};
    int rc = png->decode(&ctx, 0);
    png->close();
    free(line565);
    free(alphaMask);
    delete png;

    if (rc != PNG_SUCCESS && rc != PNG_QUIT_EARLY) {
        free(pix);
        return nullptr;
    }
    return allocSprCacheSlot(key, dstW, dstH, keySw, pix);
}

static SprCacheEntry *loadCustomJpgToSprCache(const String &path, const String &key) {
    File f = SD.open(path, FILE_READ);
    if (!f) return nullptr;
    if (JpegDec.decodeSdFile(f) != 1 || JpegDec.width <= 0 || JpegDec.height <= 0) {
        JpegDec.abort();
        if (f) f.close();
        return nullptr;
    }
    int imgW = JpegDec.width, imgH = JpegDec.height;
    int step = max(1, max((imgW + 189) / 190, (imgH + 215) / 216));
    int dstW = max(1, imgW / step), dstH = max(1, imgH / step);

    uint16_t *pix = static_cast<uint16_t *>(ps_malloc(static_cast<size_t>(dstW) * dstH * sizeof(uint16_t)));
    if (!pix) {
        JpegDec.abort();
        f.close();
        return nullptr;
    }
    uint16_t keySw = bswap16(SPRITE_KEY565);
    for (int i = 0; i < dstW * dstH; i++) pix[i] = keySw;

    uint16_t mcuW = JpegDec.MCUWidth, mcuH = JpegDec.MCUHeight;
    while (JpegDec.read()) {
        uint16_t *pImg = JpegDec.pImage;
        int mx = JpegDec.MCUx * mcuW;
        int my = JpegDec.MCUy * mcuH;
        for (int row = 0; row < mcuH; row++) {
            int sy = my + row;
            if (sy >= imgH || (sy % step) != 0) continue;
            int dy = sy / step;
            if (dy < 0 || dy >= dstH) continue;
            for (int col = 0; col < mcuW; col++) {
                int sx = mx + col;
                if (sx >= imgW || (sx % step) != 0) continue;
                int dx = sx / step;
                if (dx < 0 || dx >= dstW) continue;
                uint16_t c = pImg[row * mcuW + col];
                if (c == SPRITE_KEY565) c ^= 0x0020;
                pix[dy * dstW + dx] = bswap16(c);
            }
        }
    }
    JpegDec.abort();
    f.close();
    return allocSprCacheSlot(key, dstW, dstH, keySw, pix);
}

static SprCacheEntry *loadChrSpr(const String &name, const String &expr) {
    String key = name + "_" + expr;
    for (int i = 0; i < SPR_CACHE_CAP; i++) {
        if (s_sprCache[i].pixels && s_sprCache[i].key == key) {
            s_sprCache[i].lastUsed = millis();
            return &s_sprCache[i];
        }
    }

    String exact, mood;
    parseExprSplit(expr, exact, mood);

    // Tier 1: SD custom /charecterspng/ or /characterspng/ (.png / .jpg)
    String customPath;
    if (findCustomModFile(name, exact, mood, ".png", customPath)) {
        SprCacheEntry *e = loadCustomPngToSprCache(customPath, key);
        if (e) return e;
    }
    if (findCustomModFile(name, exact, mood, ".jpg", customPath)) {
        SprCacheEntry *e = loadCustomJpgToSprCache(customPath, key);
        if (e) return e;
    }

    // Tier 2 & 3: SD /ddlc/chr/ then LittleFS /ddlc/chr/
    File f;
    FS *fs = nullptr;
    if (findCustomModFile(name, exact, mood, ".spr", customPath)) {
        f = SD.open(customPath, FILE_READ);
        if (f) fs = &SD;
    }
    if (!fs) fs = findSprAssetFile(name, exact, mood, f);
    if (!fs) return nullptr;

    uint16_t hdr[3] = {0, 0, 0};
    if (f.read(reinterpret_cast<uint8_t *>(hdr), sizeof(hdr)) != sizeof(hdr)) {
        f.close();
        return nullptr;
    }
    uint16_t w = hdr[0], h = hdr[1], key565 = hdr[2];
    if (w == 0 || h == 0 || w > SCREEN_W || h > SCREEN_H) {
        f.close();
        return nullptr;
    }

    size_t pxCount = static_cast<size_t>(w) * h;
    uint16_t *pix = static_cast<uint16_t *>(ps_malloc(pxCount * sizeof(uint16_t)));
    if (!pix) {
        f.close();
        return nullptr;
    }
    if (f.read(reinterpret_cast<uint8_t *>(pix), pxCount * sizeof(uint16_t)) != pxCount * sizeof(uint16_t)) {
        free(pix);
        f.close();
        return nullptr;
    }
    f.close();

    for (size_t i = 0; i < pxCount; i++) pix[i] = bswap16(pix[i]);
    return allocSprCacheSlot(key, w, h, bswap16(key565), pix);
}
#else
static bool streamBgJpgDirect(const String &bgName) {
    String paths[2] = {
        String("/ddlc/bg/") + bgName + ".jpg",
        String("/bg/") + bgName + ".jpg"
    };
    File f;
    FS *fs = nullptr;
    for (int i = 0; i < 2; i++) {
        fs = findAssetFile(paths[i], f);
        if (fs) break;
    }
    if (!fs) return false;

    if (JpegDec.decodeSdFile(f) != 1) {
        JpegDec.abort();
        if (f) f.close();
        return false;
    }

    int offX = (SCREEN_W - JpegDec.width) / 2;
    int offY = (SCREEN_H - JpegDec.height) / 2;
    uint16_t mcuW = JpegDec.MCUWidth;
    uint16_t mcuH = JpegDec.MCUHeight;
    uint32_t maxX = JpegDec.width + offX;
    uint32_t maxY = JpegDec.height + offY;
    uint32_t minW = jpg_min(mcuW, JpegDec.width % mcuW);
    uint32_t minH = jpg_min(mcuH, JpegDec.height % mcuH);

    bool swapOld = s_tft.getSwapBytes();
    s_tft.setSwapBytes(true);
    while (JpegDec.read()) {
        uint16_t *pImg = JpegDec.pImage;
        int mcuX = JpegDec.MCUx * mcuW + offX;
        int mcuY = JpegDec.MCUy * mcuH + offY;
        uint32_t winW = (mcuX + mcuW <= (int)maxX) ? mcuW : minW;
        uint32_t winH = (mcuY + mcuH <= (int)maxY) ? mcuH : minH;
        if (winW != mcuW) {
            uint16_t *cImg = pImg + winW;
            int p = 0;
            for (uint32_t h = 1; h < winH; h++) {
                p += mcuW;
                for (uint32_t w = 0; w < winW; w++) {
                    *cImg++ = *(pImg + w + p);
                }
            }
        }
        if (mcuX >= 0 && mcuY >= 0 && (mcuX + (int)winW) <= SCREEN_W && (mcuY + (int)winH) <= SCREEN_H) {
            s_tft.pushImage(mcuX, mcuY, winW, winH, pImg);
        }
    }
    s_tft.setSwapBytes(swapOld);
    JpegDec.abort();
    if (f) f.close();
    return true;
}

static bool streamCustomPngDirect(const String &path, int cx) {
    PNG *png = new PNG();
    if (!png) return false;
    if (png->open(path.c_str(), pngSdOpen, pngSdClose, pngSdRead, pngSdSeek, pngDrawCallback) != PNG_SUCCESS) {
        delete png;
        return false;
    }
    int srcW = png->getWidth(), srcH = png->getHeight();
    if (srcW <= 0 || srcH <= 0) {
        png->close();
        delete png;
        return false;
    }
    int dstW = srcW, dstH = srcH;
    if (dstH > 216) { dstW = max(1, (srcW * 216) / srcH); dstH = 216; }
    if (dstW > 190) { dstH = max(1, (dstH * 190) / dstW); dstW = 190; }

    uint16_t *line565 = static_cast<uint16_t *>(malloc(srcW * sizeof(uint16_t)));
    uint8_t *alphaMask = static_cast<uint8_t *>(malloc((srcW + 7) / 8 + 1));
    uint16_t *tftRow = static_cast<uint16_t *>(malloc(dstW * sizeof(uint16_t)));
    if (!line565 || !alphaMask || !tftRow) {
        free(line565); free(alphaMask); free(tftRow);
        png->close();
        delete png;
        return false;
    }

    int x0 = cx - dstW / 2;
    int y0 = SCREEN_H - dstH;
    PngScaleCtx ctx{png, srcW, srcH, dstW, dstH, 0, line565, alphaMask, nullptr, tftRow, x0, y0, 0, false};

    bool swapOld = s_tft.getSwapBytes();
    s_tft.setSwapBytes(true);
    s_tft.startWrite();
    int rc = png->decode(&ctx, 0);
    s_tft.endWrite();
    s_tft.setSwapBytes(swapOld);

    png->close();
    free(line565);
    free(alphaMask);
    free(tftRow);
    delete png;
    return (rc == PNG_SUCCESS || rc == PNG_QUIT_EARLY);
}

static bool streamCustomJpgDirect(const String &path, int cx) {
    File f = SD.open(path, FILE_READ);
    if (!f) return false;
    if (JpegDec.decodeSdFile(f) != 1 || JpegDec.width <= 0 || JpegDec.height <= 0) {
        JpegDec.abort();
        if (f) f.close();
        return false;
    }
    int imgW = JpegDec.width, imgH = JpegDec.height;
    int step = max(1, max((imgW + 189) / 190, (imgH + 215) / 216));
    int dstW = max(1, imgW / step), dstH = max(1, imgH / step);
    int x0 = cx - dstW / 2;
    int y0 = SCREEN_H - dstH;

    uint16_t mcuW = JpegDec.MCUWidth, mcuH = JpegDec.MCUHeight;
    uint16_t subRow[32];
    bool swapOld = s_tft.getSwapBytes();
    s_tft.setSwapBytes(true);
    s_tft.startWrite();
    while (JpegDec.read()) {
        uint16_t *pImg = JpegDec.pImage;
        int mx = JpegDec.MCUx * mcuW;
        int my = JpegDec.MCUy * mcuH;
        for (int row = 0; row < mcuH; row++) {
            int sy = my + row;
            if (sy >= imgH || (sy % step) != 0) continue;
            int scrY = y0 + sy / step;
            if (scrY < 0 || scrY >= SCREEN_H) continue;
            int cnt = 0;
            int firstDx = -1;
            for (int col = 0; col < mcuW && cnt < 32; col++) {
                int sx = mx + col;
                if (sx >= imgW || (sx % step) != 0) continue;
                int dx = sx / step;
                if (dx < 0 || dx >= dstW) continue;
                int scrX = x0 + dx;
                if (scrX < 0 || scrX >= SCREEN_W) continue;
                if (firstDx < 0) firstDx = scrX;
                subRow[cnt++] = pImg[row * mcuW + col];
            }
            if (cnt > 0) s_tft.pushImage(firstDx, scrY, cnt, 1, subRow);
        }
    }
    s_tft.endWrite();
    s_tft.setSwapBytes(swapOld);
    JpegDec.abort();
    f.close();
    return true;
}

static bool streamChrSprDirect(const String &name, const String &expr, int cx) {
    String exact, mood;
    parseExprSplit(expr, exact, mood);

    // Tier 1: SD custom /charecterspng/ or /characterspng/
    String customPath;
    if (findCustomModFile(name, exact, mood, ".png", customPath)) {
        if (streamCustomPngDirect(customPath, cx)) return true;
    }
    if (findCustomModFile(name, exact, mood, ".jpg", customPath)) {
        if (streamCustomJpgDirect(customPath, cx)) return true;
    }

    // Tier 2 & 3: SD /ddlc/chr/ then LittleFS /ddlc/chr/
    File f;
    FS *fs = nullptr;
    if (findCustomModFile(name, exact, mood, ".spr", customPath)) {
        f = SD.open(customPath, FILE_READ);
        if (f) fs = &SD;
    }
    if (!fs) fs = findSprAssetFile(name, exact, mood, f);
    if (!fs) return false;

    uint16_t hdr[3] = {0, 0, 0};
    if (f.read(reinterpret_cast<uint8_t *>(hdr), sizeof(hdr)) != sizeof(hdr)) {
        f.close();
        return false;
    }
    uint16_t w = hdr[0], h = hdr[1], key565 = hdr[2];
    if (w == 0 || h == 0 || w > SCREEN_W || h > SCREEN_H) {
        f.close();
        return false;
    }

    uint16_t rowBuf[SCREEN_W];
    int x0 = cx - w / 2;
    int y0 = SCREEN_H - h;
    bool swapOld = s_tft.getSwapBytes();
    s_tft.setSwapBytes(true);
    s_tft.startWrite();
    for (int sy = 0; sy < h; sy++) {
        if (f.read(reinterpret_cast<uint8_t *>(rowBuf), w * sizeof(uint16_t)) != w * sizeof(uint16_t)) break;
        int dy = y0 + sy;
        if (dy < 0 || dy >= SCREEN_H) continue;
        auto flushRun = [&](int rStart, int rEnd) {
            int cStart = max(rStart, -x0);
            int cEnd   = min(rEnd, SCREEN_W - x0);
            if (cEnd > cStart) {
                s_tft.pushImage(x0 + cStart, dy, cEnd - cStart, 1, rowBuf + cStart);
            }
        };
        int runStart = -1;
        for (int sx = 0; sx < w; sx++) {
            if (rowBuf[sx] != key565) {
                if (runStart < 0) runStart = sx;
            } else if (runStart >= 0) {
                flushRun(runStart, sx);
                runStart = -1;
            }
        }
        if (runStart >= 0) flushRun(runStart, w);
    }
    s_tft.endWrite();
    s_tft.setSwapBytes(swapOld);
    f.close();
    return true;
}
#endif

// =========================================================================
// Procedural Anime Fallback Art
// =========================================================================

static void drawStylizedBg(const String &bgName, uint8_t act) {
    if (bgName == "black") {
        g_canvas.fillRect(0, 0, SCREEN_W, SCREEN_H, TFT_BLACK);
        return;
    }
    if (bgName == "white") {
        g_canvas.fillRect(0, 0, SCREEN_W, SCREEN_H, TFT_WHITE);
        return;
    }
    if (bgName == "space") {
        for (int y = 0; y < SCREEN_H; y++) {
            uint8_t t = (y * 255) / SCREEN_H;
            g_canvas.drawFastHLine(0, y, SCREEN_W, blend565(rgb565(18, 12, 48), rgb565(45, 20, 75), t));
        }
        uint32_t phase = millis() / 90;
        for (int i = 0; i < 38; i++) {
            int sx = (i * 73 + (int)phase * ((i % 3) + 1)) % SCREEN_W;
            int sy = (i * 41) % 150;
            uint16_t starCol = (i % 4 == 0) ? rgb565(140, 255, 220) : rgb565(255, 190, 240);
            g_canvas.fillCircle(sx, sy, (i % 5 == 0) ? 2 : 1, starCol);
        }
        g_canvas.fillRect(28, 22, 82, 118, rgb565(35, 24, 64));
        g_canvas.drawRect(28, 22, 82, 118, rgb565(120, 90, 160));
        g_canvas.drawLine(69, 22, 69, 140, rgb565(120, 90, 160));
        g_canvas.fillRect(210, 22, 82, 118, rgb565(35, 24, 64));
        g_canvas.drawRect(210, 22, 82, 118, rgb565(120, 90, 160));
        g_canvas.drawLine(251, 22, 251, 140, rgb565(120, 90, 160));
        g_canvas.fillRect(0, 178, SCREEN_W, 62, rgb565(62, 34, 42));
        g_canvas.drawFastHLine(0, 178, SCREEN_W, rgb565(135, 82, 95));
        return;
    }
    if (bgName == "street") {
        for (int y = 0; y < 145; y++) {
            uint8_t t = (y * 255) / 145;
            uint16_t top = (act == 2) ? rgb565(75, 45, 95) : rgb565(120, 190, 255);
            uint16_t bot = (act == 2) ? rgb565(190, 110, 140) : rgb565(255, 230, 210);
            g_canvas.drawFastHLine(0, y, SCREEN_W, blend565(top, bot, t));
        }
        g_canvas.fillCircle(42, 108, 36, rgb565(255, 165, 200));
        g_canvas.fillCircle(280, 104, 40, rgb565(255, 150, 190));
        g_canvas.fillRect(36, 130, 10, 35, rgb565(105, 70, 55));
        g_canvas.fillRect(275, 128, 12, 38, rgb565(105, 70, 55));
        g_canvas.fillRect(92, 106, 62, 54, rgb565(235, 222, 210));
        g_canvas.fillTriangle(86, 106, 123, 82, 160, 106, rgb565(175, 80, 95));
        g_canvas.fillRect(172, 114, 58, 46, rgb565(220, 232, 240));
        g_canvas.fillTriangle(166, 114, 201, 90, 236, 114, rgb565(110, 130, 170));
        g_canvas.fillRect(0, 160, SCREEN_W, 80, rgb565(145, 142, 155));
        g_canvas.fillRect(0, 158, SCREEN_W, 6, rgb565(215, 210, 205));
        return;
    }
    if (bgName == "bedroom") {
        g_canvas.fillRect(0, 0, SCREEN_W, 185, rgb565(245, 224, 210));
        g_canvas.fillRect(0, 185, SCREEN_W, 55, rgb565(185, 140, 102));
        g_canvas.fillRect(195, 25, 95, 105, rgb565(170, 225, 255));
        g_canvas.drawRect(195, 25, 95, 105, TFT_WHITE);
        g_canvas.drawLine(242, 25, 242, 130, TFT_WHITE);
        g_canvas.drawLine(195, 77, 290, 77, TFT_WHITE);
        g_canvas.fillRoundRect(16, 118, 125, 72, 8, rgb565(150, 95, 120));
        g_canvas.fillRoundRect(22, 105, 45, 22, 6, TFT_WHITE);
        return;
    }
    if (bgName == "corridor") {
        g_canvas.fillRect(0, 0, SCREEN_W, 175, rgb565(235, 228, 214));
        g_canvas.fillRect(0, 175, SCREEN_W, 65, rgb565(175, 155, 135));
        for (int x = 18; x < 300; x += 68) {
            g_canvas.fillRect(x, 30, 48, 142, rgb565(198, 165, 125));
            g_canvas.drawRect(x, 30, 48, 142, rgb565(120, 90, 65));
            g_canvas.fillRect(x + 8, 42, 32, 42, rgb565(195, 232, 250));
        }
        return;
    }
    bool evening = (bgName == "club_evening");
    uint16_t wallCol = evening ? rgb565(215, 158, 138) : rgb565(245, 230, 206);
    uint16_t skyCol  = evening ? rgb565(255, 145, 105) : rgb565(160, 218, 255);
    uint16_t woodCol = evening ? rgb565(145, 92, 68)   : rgb565(192, 138, 92);
    if (act == 2) wallCol = rgb565(212, 194, 198);

    g_canvas.fillRect(0, 0, SCREEN_W, 178, wallCol);
    for (int wx : {18, 118, 218}) {
        g_canvas.fillRect(wx, 20, 82, 102, skyCol);
        g_canvas.drawRect(wx, 20, 82, 102, rgb565(125, 86, 62));
        g_canvas.drawLine(wx + 41, 20, wx + 41, 122, rgb565(125, 86, 62));
        g_canvas.drawLine(wx, 71, wx + 82, 71, rgb565(125, 86, 62));
    }
    g_canvas.fillRect(96, 36, 128, 76, rgb565(42, 82, 58));
    g_canvas.drawRect(96, 36, 128, 76, woodCol);
    g_canvas.fillRect(0, 178, SCREEN_W, 62, rgb565(188, 148, 108));
    g_canvas.fillRect(26, 160, 74, 22, woodCol);
    g_canvas.fillRect(220, 160, 74, 22, woodCol);
}

static void drawStylizedGirl(const String &name, const String &exprIn, int cx, int baseY, float scale) {
    if (name.isEmpty()) return;
    String exact, expr;
    parseExprSplit(exprIn, exact, expr);

    uint16_t hairCol, hairDark, eyeCol, ribbonCol;
    int style = 0;
    if (name == "sayori") {
        style = 0; hairCol = rgb565(228, 158, 146); hairDark = rgb565(185, 112, 102);
        eyeCol = rgb565(75, 165, 245); ribbonCol = rgb565(245, 58, 72);
    } else if (name == "natsuki") {
        style = 1; hairCol = rgb565(255, 178, 212); hairDark = rgb565(218, 120, 168);
        eyeCol = rgb565(245, 90, 160); ribbonCol = rgb565(255, 65, 115);
    } else if (name == "yuri") {
        style = 2; hairCol = rgb565(112, 74, 165); hairDark = rgb565(68, 40, 112);
        eyeCol = rgb565(165, 95, 240); ribbonCol = rgb565(205, 180, 245);
    } else {
        style = 3; hairCol = rgb565(185, 122, 90); hairDark = rgb565(132, 78, 56);
        eyeCol = rgb565(55, 205, 125); ribbonCol = rgb565(250, 248, 245);
    }

    bool horror = (expr == "creepy" || expr == "glitch" || expr == "shocked");
    uint16_t skin     = horror ? rgb565(235, 215, 210) : rgb565(255, 224, 204);
    uint16_t skinShad = rgb565(228, 184, 166);
    uint16_t blazer   = rgb565(182, 150, 124);
    uint16_t blazerDk = rgb565(142, 110, 88);
    uint16_t vest     = rgb565(224, 184, 126);
    uint16_t tieRed   = rgb565(215, 55, 72);

    auto S = [&](int v) -> int { return static_cast<int>(v * scale); };

    int headY = baseY - S(112);
    int headR = S(27);

    if (style == 2) {
        g_canvas.fillRoundRect(cx - S(34), headY - S(16), S(68), S(128), S(18), hairDark);
        g_canvas.fillRoundRect(cx - S(30), headY - S(14), S(60), S(120), S(16), hairCol);
    } else if (style == 3) {
        g_canvas.fillTriangle(cx + S(8), headY - S(26), cx + S(42), headY + S(65), cx + S(14), headY + S(75), hairDark);
        g_canvas.fillTriangle(cx + S(10), headY - S(24), cx + S(36), headY + S(58), cx + S(12), headY + S(68), hairCol);
        g_canvas.fillTriangle(cx - S(2), headY - S(30), cx - S(20), headY - S(42), cx - S(18), headY - S(22), ribbonCol);
        g_canvas.fillTriangle(cx + S(2), headY - S(30), cx + S(20), headY - S(42), cx + S(18), headY - S(22), ribbonCol);
    } else if (style == 1) {
        g_canvas.fillRoundRect(cx - S(42), headY - S(10), S(18), S(56), S(8), hairDark);
        g_canvas.fillRoundRect(cx + S(24), headY - S(10), S(18), S(56), S(8), hairDark);
        g_canvas.fillCircle(cx - S(26), headY - S(14), S(6), ribbonCol);
        g_canvas.fillCircle(cx + S(26), headY - S(14), S(6), ribbonCol);
    } else {
        g_canvas.fillRoundRect(cx - S(31), headY - S(14), S(62), S(58), S(16), hairDark);
    }

    int shY = headY + headR + S(8);
    g_canvas.fillRoundRect(cx - S(36), shY, S(72), S(95), S(16), blazer);
    g_canvas.drawRoundRect(cx - S(36), shY, S(72), S(95), S(16), blazerDk);
    g_canvas.fillTriangle(cx - S(14), shY, cx + S(14), shY, cx, shY + S(42), TFT_WHITE);
    g_canvas.fillTriangle(cx - S(10), shY + S(8), cx + S(10), shY + S(8), cx, shY + S(46), vest);
    g_canvas.fillTriangle(cx - S(7), shY + S(10), cx + S(7), shY + S(10), cx, shY + S(22), tieRed);
    g_canvas.fillTriangle(cx - S(5), shY + S(22), cx + S(5), shY + S(22), cx, shY + S(38), tieRed);
    g_canvas.fillRect(cx - S(7), headY + headR - S(4), S(14), S(16), skinShad);

    g_canvas.fillCircle(cx, headY, headR, skin);
    g_canvas.fillRoundRect(cx - S(29), headY - S(30), S(58), S(28), S(14), hairCol);
    g_canvas.fillTriangle(cx - S(28), headY - S(14), cx - S(12), headY - S(4), cx - S(22), headY + S(18), hairCol);
    g_canvas.fillTriangle(cx + S(28), headY - S(14), cx + S(12), headY - S(4), cx + S(22), headY + S(18), hairCol);
    g_canvas.fillTriangle(cx - S(14), headY - S(20), cx + S(14), headY - S(20), cx, headY - S(2), hairCol);

    if (style == 0) {
        g_canvas.fillTriangle(cx - S(20), headY - S(22), cx - S(34), headY - S(30), cx - S(30), headY - S(14), ribbonCol);
        g_canvas.fillTriangle(cx - S(20), headY - S(22), cx - S(10), headY - S(34), cx - S(8), headY - S(18), ribbonCol);
    } else if (style == 1) {
        g_canvas.drawWideLine(cx - S(16), headY - S(14), cx - S(6), headY - S(11), 2, ribbonCol, hairCol);
    }

    int eyeY = headY + S(2);
    int eyeOff = S(11);
    int er = S(5);
    if (expr == "shy") {
        g_canvas.fillRoundRect(cx - S(20), eyeY + S(8), S(10), S(4), 2, rgb565(255, 145, 165));
        g_canvas.fillRoundRect(cx + S(10), eyeY + S(8), S(10), S(4), 2, rgb565(255, 145, 165));
    }
    if (expr == "sad") {
        g_canvas.drawLine(cx - eyeOff - er, eyeY + 1, cx - eyeOff + er, eyeY - 1, hairDark);
        g_canvas.drawLine(cx + eyeOff - er, eyeY - 1, cx + eyeOff + er, eyeY + 1, hairDark);
        g_canvas.fillCircle(cx - eyeOff, eyeY + S(7), 2, rgb565(120, 200, 255));
    } else if (expr == "creepy" || expr == "glitch") {
        g_canvas.fillCircle(cx - eyeOff, eyeY, er + 1, TFT_WHITE);
        g_canvas.fillCircle(cx + eyeOff, eyeY, er + 1, TFT_WHITE);
        g_canvas.fillCircle(cx - eyeOff, eyeY, 2, (expr == "glitch") ? TFT_RED : TFT_BLACK);
        g_canvas.fillCircle(cx + eyeOff, eyeY, 2, (expr == "glitch") ? TFT_RED : TFT_BLACK);
        if (expr == "glitch") {
            g_canvas.fillRect(cx - S(18), eyeY - S(4), S(36), S(8), TFT_BLACK);
            g_canvas.fillCircle(cx - eyeOff, eyeY, 2, TFT_RED);
            g_canvas.fillCircle(cx + eyeOff, eyeY, 2, TFT_RED);
        }
    } else {
        g_canvas.fillCircle(cx - eyeOff, eyeY, er, TFT_WHITE);
        g_canvas.fillCircle(cx + eyeOff, eyeY, er, TFT_WHITE);
        g_canvas.fillCircle(cx - eyeOff, eyeY, er - 1, eyeCol);
        g_canvas.fillCircle(cx + eyeOff, eyeY, er - 1, eyeCol);
        g_canvas.fillCircle(cx - eyeOff, eyeY + 1, 2, TFT_BLACK);
        g_canvas.fillCircle(cx + eyeOff, eyeY + 1, 2, TFT_BLACK);
        g_canvas.drawPixel(cx - eyeOff - 1, eyeY - 2, TFT_WHITE);
        g_canvas.drawPixel(cx + eyeOff - 1, eyeY - 2, TFT_WHITE);
    }

    int mY = headY + S(16);
    if (expr == "happy") {
        g_canvas.fillCircle(cx, mY, S(3), rgb565(225, 110, 125));
    } else if (expr == "shocked" || expr == "creepy") {
        g_canvas.fillCircle(cx, mY + 1, S(4), TFT_BLACK);
    } else if (expr == "sad" || expr == "shy") {
        g_canvas.drawLine(cx - S(4), mY + 1, cx + S(4), mY, rgb565(175, 95, 95));
    } else {
        g_canvas.drawLine(cx - S(4), mY, cx, mY + 1, rgb565(175, 95, 95));
        g_canvas.drawLine(cx, mY + 1, cx + S(4), mY, rgb565(175, 95, 95));
    }
}

static void drawChibiHead(int cx, int cy, int who, bool hopping) {
    int y = hopping ? cy - 10 : cy;
    uint16_t hair = (who == 0) ? rgb565(228, 158, 146)
                  : (who == 1) ? rgb565(255, 178, 212)
                               : rgb565(112, 74, 165);
    uint16_t bow  = (who == 0) ? rgb565(245, 58, 72)
                  : (who == 1) ? rgb565(255, 65, 115)
                               : rgb565(205, 180, 245);
    uint16_t eye  = (who == 0) ? rgb565(75, 165, 245)
                  : (who == 1) ? rgb565(245, 90, 160)
                               : rgb565(165, 95, 240);

    g_canvas.fillRoundRect(cx - 8, y + 6, 16, 14, 4, rgb565(182, 150, 124));
    if (who == 2) g_canvas.fillRoundRect(cx - 12, y - 10, 24, 24, 6, hair);
    g_canvas.fillCircle(cx, y, 10, rgb565(255, 224, 204));
    g_canvas.fillRoundRect(cx - 11, y - 11, 22, 10, 5, hair);
    g_canvas.fillCircle(cx - 4, y + 1, 2, eye);
    g_canvas.fillCircle(cx + 4, y + 1, 2, eye);
    g_canvas.fillCircle(cx - 8, y - 9, 3, bow);
    if (hopping) {
        FontTR::drawText(g_canvas, "!", cx + 12, y - 14, rgb565(255, 70, 135), 1, true);
    }
}

#if defined(TARGET_CYD)
static void drawCornerPills() {
    g_canvas.fillRoundRect(4, 4, 48, 16, 4, rgb565(255, 232, 242));
    g_canvas.drawRoundRect(4, 4, 48, 16, 4, rgb565(225, 65, 135));
    FontTR::drawCentered(g_canvas, "Saat", 28, 8, rgb565(175, 45, 110), 1);

    g_canvas.fillRoundRect(SCREEN_W - 52, 4, 48, 16, 4, rgb565(255, 232, 242));
    g_canvas.drawRoundRect(SCREEN_W - 52, 4, 48, 16, 4, rgb565(225, 65, 135));
    FontTR::drawCentered(g_canvas, "Menu", SCREEN_W - 28, 8, rgb565(175, 45, 110), 1);
}
#endif

static void applyGlitchAndPresent() {
#if defined(BOARD_HAS_PSRAM)
    uint16_t *buf = static_cast<uint16_t *>(s_fb.getPointer());
    if (buf && s_glitchLvl > 0) {
        int slices = 2 + (s_glitchLvl / 25);
        for (int s = 0; s < slices; s++) {
            int sy = random(0, SCREEN_H - 12);
            int sh = random(3, 14);
            int shift = random(-18, 19) * max(1, s_glitchLvl / 60);
            for (int row = sy; row < min(SCREEN_H, sy + sh); row++) {
                uint16_t *rPtr = buf + row * SCREEN_W;
                if (shift > 0 && shift < SCREEN_W) {
                    memmove(rPtr + shift, rPtr, (SCREEN_W - shift) * sizeof(uint16_t));
                } else if (shift < 0 && -shift < SCREEN_W) {
                    int k = -shift;
                    memmove(rPtr, rPtr + k, (SCREEN_W - k) * sizeof(uint16_t));
                }
                if (random(0, 100) < s_glitchLvl / 2) {
                    uint16_t xorMask = random(0, 2) ? 0x07E0 : 0xF800;
                    for (int x = 0; x < SCREEN_W; x++) rPtr[x] ^= xorMask;
                }
            }
        }
    }
    if (s_flashFrames > 0) {
        alphaBlendRect(0, 0, SCREEN_W, SCREEN_H, s_flashColor, 140);
        s_flashFrames--;
    }
    int ox = 0, oy = 0;
    if (s_shakeFrames > 0) {
        ox = random(-s_shakeAmp, s_shakeAmp + 1);
        oy = random(-s_shakeAmp, s_shakeAmp + 1);
        s_shakeFrames--;
    }
    s_fb.pushSprite(ox, oy);
#else
    if (s_flashFrames > 0) {
        s_tft.fillRect(0, 0, SCREEN_W, SCREEN_H, s_flashColor);
        s_flashFrames--;
        s_forceRedraw = true;
    }
    if (s_glitchLvl > 0 && (millis() - s_lastGlitchMs >= 160)) {
        s_lastGlitchMs = millis();
        int bars = 1 + (s_glitchLvl / 35);
        for (int i = 0; i < bars; i++) {
            int gy = random(24, 152);
            int gx = random(0, 220);
            int gw = random(24, 90);
            uint16_t col = (random(0, 2)) ? TFT_RED : rgb565(0, 255, 190);
            s_tft.fillRect(gx, gy, gw, 3, col);
        }
    }
#endif
}

void rendererInit(bool sdMounted) {
    s_sdMounted = sdMounted;
    s_tft.init();
    s_tft.setRotation(LCD_ROTATION);
    s_tft.invertDisplay(LCD_INVERT);
    s_tft.fillScreen(TFT_BLACK);

    ledcAttach(LCD_BL_PIN, 5000, 8);
    rendererSetBrightness(90);

#if defined(BOARD_HAS_PSRAM)
    s_fb.setColorDepth(16);
    if (!s_fb.createSprite(SCREEN_W, SCREEN_H)) {
        Serial.println("[RENDER] PSRAM framebuffer alloc FAILED!");
    } else {
        Serial.println("[RENDER] PSRAM 320x240 framebuffer OK!");
    }
    s_bgCache = static_cast<uint16_t *>(ps_malloc(SCREEN_W * SCREEN_H * sizeof(uint16_t)));
#else
    Serial.println("[RENDER] Direct no-PSRAM CYD renderer ready!");
#endif
    s_forceRedraw = true;
}

void rendererSetSdMounted(bool sdMounted) { s_sdMounted = sdMounted; }

void rendererSetBrightness(uint8_t pct) {
    if (pct < 15) pct = 15;
    if (pct > 100) pct = 100;
    s_brightness = pct;
    ledcWrite(LCD_BL_PIN, (static_cast<uint32_t>(pct) * 255) / 100);
}

uint8_t rendererGetBrightness() { return s_brightness; }

void rendererForceRedraw() { s_forceRedraw = true; }

void rendererTriggerShake(uint8_t frames, int8_t amp) { s_shakeFrames = frames; s_shakeAmp = amp; }
void rendererTriggerFlash(uint16_t color, uint8_t frames) { s_flashColor = color; s_flashFrames = frames; }
void rendererSetGlitch(uint8_t intensity) { s_glitchLvl = intensity; }

static void drawTitleChar(const String &name, const String &expr, int cx, float fallbackScale) {
#if defined(BOARD_HAS_PSRAM)
    uint16_t *fbPtr = static_cast<uint16_t *>(s_fb.getPointer());
    SprCacheEntry *spr = loadChrSpr(name, expr);
    if (spr && spr->pixels && fbPtr) {
        int x0 = cx - spr->w / 2;
        int y0 = SCREEN_H - spr->h;
        for (int sy = 0; sy < spr->h; sy++) {
            int dy = y0 + sy;
            if (dy < 0 || dy >= SCREEN_H) continue;
            uint16_t *dRow = fbPtr + dy * SCREEN_W;
            const uint16_t *sRow = spr->pixels + sy * spr->w;
            for (int sx = 0; sx < spr->w; sx++) {
                int dx = x0 + sx;
                if (dx < 0 || dx >= SCREEN_W) continue;
                uint16_t px = sRow[sx];
                if (px != spr->keySwapped) dRow[dx] = px;
            }
        }
        return;
    }
#else
    if (streamChrSprDirect(name, expr, cx)) return;
#endif
    drawStylizedGirl(name, expr, cx, SCREEN_H, fallbackScale);
}

void rendererDrawTitleScreen(int cursor, bool hasSave, uint8_t act, bool glitchMode) {
#if !defined(BOARD_HAS_PSRAM)
    String key = String(cursor) + "|" + hasSave + "|" + act + "|" + glitchMode;
    if (!s_forceRedraw && s_lastScreen == "TITLE" && s_lastKey == key) return;
    bool fullBg = s_forceRedraw || (s_lastScreen != "TITLE");
    s_lastScreen = "TITLE";
    s_lastKey    = key;
    s_forceRedraw = false;
    int scroll = 0;
#else
    bool fullBg = true;
    int scroll = (millis() / 40) % 24;
#endif

    uint16_t bgCol      = glitchMode ? rgb565(35, 18, 28)   : rgb565(255, 240, 246);
    uint16_t dotCol     = glitchMode ? rgb565(105, 30, 55)  : rgb565(255, 210, 230);
    uint16_t sideCol    = glitchMode ? rgb565(22, 12, 20)   : rgb565(255, 250, 252);
    uint16_t borderPink = rgb565(255, 118, 178);

    if (fullBg) {
        g_canvas.fillRect(0, 0, SCREEN_W, SCREEN_H, bgCol);
        for (int y = -24 + scroll; y < SCREEN_H + 24; y += 24) {
            for (int x = 144 - 24 + scroll; x < SCREEN_W + 24; x += 24) {
                g_canvas.fillCircle(x, y, 5, dotCol);
            }
        }

        if (act == 2) {
            drawTitleChar("monika", "creepy", 232, 1.15f);
        } else {
            drawTitleChar("sayori", "happy", 198, 0.72f);
            drawTitleChar("monika", "happy", 268, 0.78f);
        }

        g_canvas.fillRect(0, 0, 146, SCREEN_H, sideCol);
        g_canvas.fillRect(144, 0, 4, SCREEN_H, borderPink);

        int logoX = 72, logoY = 58;
        g_canvas.fillCircle(logoX, logoY, 44, TFT_WHITE);
        g_canvas.drawCircle(logoX, logoY, 44, borderPink);
        g_canvas.drawCircle(logoX, logoY, 43, borderPink);
        FontTR::drawCentered(g_canvas, "Doki Doki", logoX, 34, rgb565(255, 95, 165), 1, false);
        FontTR::drawCentered(g_canvas, glitchMode ? "MONIKA" : "Edebiyat", logoX, 50, rgb565(180, 50, 120), 1, false);
        FontTR::drawCentered(g_canvas, glitchMode ? "KULUBU!" : "Kulübü!", logoX, 64, rgb565(180, 50, 120), 1, false);
        FontTR::drawCentered(g_canvas,
#if defined(TARGET_CYD)
            "CYD Dokunmatik",
#else
            "ESP32-S3 TR",
#endif
            logoX, 82, rgb565(145, 145, 165), 1, false);

#if defined(TARGET_CYD)
        FontTR::drawText(g_canvas, "Dokun:Sec | BOOT:Saat", 10, 224, rgb565(145, 105, 125), 1);
#else
        FontTR::drawText(g_canvas, "Pot:Sec | BOOT:Ac", 12, 224, rgb565(145, 105, 125), 1);
#endif
    } else {
        g_canvas.fillRect(8, 118, 132, 98, sideCol);
    }

    const char *items[4] = {
        "Yeni Oyun",
        hasSave ? "Devam Et" : "Devam (Yok)",
        "Dosyalar (chr)",
        "Ayarlar"
    };
    for (int i = 0; i < 4; i++) {
        int iy = 122 + i * 24;
        bool sel = (i == cursor);
        if (sel) {
            g_canvas.fillRoundRect(10, iy - 3, 126, 19, 4, rgb565(255, 150, 200));
            g_canvas.drawRoundRect(10, iy - 3, 126, 19, 4, rgb565(195, 45, 115));
        }
        uint16_t txtCol = sel ? TFT_WHITE : (glitchMode ? rgb565(255, 180, 210) : rgb565(90, 45, 65));
        if (i == 1 && !hasSave) txtCol = rgb565(165, 145, 155);
        FontTR::drawText(g_canvas, sel ? ">" : " ", 14, iy + 2, txtCol, 1, sel, rgb565(140, 20, 70));
        FontTR::drawText(g_canvas, items[i], 24, iy + 2, txtCol, 1, sel, rgb565(140, 20, 70));
    }

    applyGlitchAndPresent();
}

void rendererDrawScene(
    const String &bgName,
    const CharSlot slots[MAX_CHAR_SLOTS],
    const String &speaker,
    const String &visibleText,
    bool textComplete,
    uint8_t act,
    const String choices[],
    int choiceCount,
    int choiceCursor
) {
    static const int SLOT_X[3] = {74, 160, 246};
    const int boxX = 8, boxY = 162, boxW = SCREEN_W - 16, boxH = 72;
    uint16_t boxTint   = (bgName == "space") ? rgb565(32, 18, 42)   : rgb565(255, 232, 242);
    uint16_t boxBorder = (bgName == "space") ? rgb565(80, 210, 165) : rgb565(255, 150, 198);
    uint16_t txtColor  = (bgName == "space") ? rgb565(235, 250, 245) : TFT_WHITE;

#if !defined(BOARD_HAS_PSRAM)
    String bgCharKey = bgName + "|" + act;
    for (int i = 0; i < MAX_CHAR_SLOTS; i++) {
        bgCharKey += "|";
        bgCharKey += slots[i].active ? (slots[i].name + ":" + slots[i].expr + ":" + slots[i].pos) : "-";
    }
    String choiceKey = String(choiceCount) + "|" + choiceCursor;
    for (int i = 0; i < choiceCount; i++) choiceKey += "|" + choices[i];
    String dlgKey = speaker + "|" + visibleText + "|" + textComplete;

    bool redrawBg = s_forceRedraw || (s_lastScreen != "PLAY") || (bgCharKey != s_lastBgCharKey) ||
                    (s_lastHadChoices && choiceCount == 0);
    bool redrawChoices = redrawBg || (choiceCount > 0 && choiceKey != s_lastChoiceKey);
    bool redrawDlg = redrawBg || (dlgKey != s_lastDlgKey);
    int bob = (textComplete && choiceCount == 0) ? (((millis() / 220) % 2) ? 2 : 0) : -1;

    s_lastScreen     = "PLAY";
    s_lastBgCharKey  = bgCharKey;
    s_lastChoiceKey  = choiceKey;
    s_lastHadChoices = (choiceCount > 0);
    s_lastDlgKey     = dlgKey;
    s_forceRedraw    = false;

    if (redrawBg) {
        if (!streamBgJpgDirect(bgName)) drawStylizedBg(bgName, act);
        for (int i = 0; i < MAX_CHAR_SLOTS; i++) {
            if (!slots[i].active) continue;
            int cx = SLOT_X[constrain(slots[i].pos, 0, 2)];
            if (!streamChrSprDirect(slots[i].name, slots[i].expr, cx)) {
                drawStylizedGirl(slots[i].name, slots[i].expr, cx, SCREEN_H - 12, 1.0f);
            }
        }
#if defined(TARGET_CYD)
        drawCornerPills();
#endif
    }
#else
    bool redrawChoices = true;
    bool redrawDlg = true;
    int bob = (textComplete && choiceCount == 0) ? (((millis() / 220) % 2) ? 2 : 0) : -1;

    if (loadBgJpgToCache(bgName) && s_bgCache) {
        uint16_t *dst = static_cast<uint16_t *>(s_fb.getPointer());
        if (dst) memcpy(dst, s_bgCache, SCREEN_W * SCREEN_H * sizeof(uint16_t));
    } else {
        drawStylizedBg(bgName, act);
    }
    uint16_t *fbPtr = static_cast<uint16_t *>(s_fb.getPointer());
    for (int i = 0; i < MAX_CHAR_SLOTS; i++) {
        if (!slots[i].active) continue;
        int cx = SLOT_X[constrain(slots[i].pos, 0, 2)];
        SprCacheEntry *spr = loadChrSpr(slots[i].name, slots[i].expr);
        if (spr && spr->pixels && fbPtr) {
            int x0 = cx - spr->w / 2;
            int y0 = SCREEN_H - spr->h;
            for (int sy = 0; sy < spr->h; sy++) {
                int dy = y0 + sy;
                if (dy < 0 || dy >= SCREEN_H) continue;
                uint16_t *dRow = fbPtr + dy * SCREEN_W;
                const uint16_t *sRow = spr->pixels + sy * spr->w;
                for (int sx = 0; sx < spr->w; sx++) {
                    int dx = x0 + sx;
                    if (dx < 0 || dx >= SCREEN_W) continue;
                    uint16_t px = sRow[sx];
                    if (px != spr->keySwapped) dRow[dx] = px;
                }
            }
        } else {
            drawStylizedGirl(slots[i].name, slots[i].expr, cx, SCREEN_H - 12, 1.0f);
        }
    }
#if defined(TARGET_CYD)
    drawCornerPills();
#endif
#endif

    if (redrawChoices && choiceCount > 0) {
        int startY = (choiceCount >= 4) ? 32 : 46;
        for (int i = 0; i < choiceCount; i++) {
            int cy = startY + i * 28;
            bool sel = (i == choiceCursor);
            alphaBlendRect(32, cy, SCREEN_W - 64, 22, sel ? rgb565(255, 195, 224) : rgb565(255, 238, 246), 232);
            g_canvas.drawRect(32, cy, SCREEN_W - 64, 22, sel ? rgb565(225, 40, 120) : rgb565(255, 145, 195));
            g_canvas.drawRect(33, cy + 1, SCREEN_W - 66, 20, sel ? rgb565(225, 40, 120) : rgb565(255, 145, 195));
            FontTR::drawCentered(g_canvas, choices[i].c_str(), SCREEN_W / 2, cy + 7, rgb565(75, 25, 48), 1);
        }
    }

    if (redrawDlg) {
        alphaBlendRect(boxX, boxY, boxW, boxH, boxTint, 212);
        g_canvas.drawRoundRect(boxX, boxY, boxW, boxH, 5, boxBorder);
        g_canvas.drawRoundRect(boxX + 1, boxY + 1, boxW - 2, boxH - 2, 4, boxBorder);

        if (speaker.length() > 0 && speaker != "-") {
            int tabW = max(68, FontTR::measureText(speaker.c_str(), 1) + 20);
            g_canvas.fillRoundRect(boxX + 10, boxY - 15, tabW, 17, 4, TFT_WHITE);
            g_canvas.drawRoundRect(boxX + 10, boxY - 15, tabW, 17, 4, boxBorder);
            FontTR::drawCentered(g_canvas, speaker.c_str(), boxX + 10 + tabW / 2, boxY - 10, rgb565(215, 55, 130), 1);
        }

        FontTR::drawWrapped(
            g_canvas, visibleText.c_str(), boxX + 10, boxY + 9, boxW - 20, 12, txtColor, 1, true, rgb565(92, 34, 58)
        );
    }

#if !defined(BOARD_HAS_PSRAM)
    if (bob >= 0 && (redrawDlg || bob != s_lastArrowBob)) {
        int ax = boxX + boxW - 14;
        g_canvas.fillRect(ax - 5, boxY + boxH - 16, 11, 12, boxTint);
        int ay = boxY + boxH - 12 + bob;
        g_canvas.fillTriangle(ax - 4, ay - 3, ax + 4, ay - 3, ax, ay + 3, rgb565(255, 85, 160));
    }
    s_lastArrowBob = bob;
#else
    if (bob >= 0) {
        int ax = boxX + boxW - 14;
        int ay = boxY + boxH - 12 + bob;
        g_canvas.fillTriangle(ax - 4, ay - 3, ax + 4, ay - 3, ax, ay + 3, rgb565(255, 85, 160));
    }
#endif

    applyGlitchAndPresent();
}

void rendererDrawPoemScreen(
    const PoemWordView words[10],
    int cursor,
    int roundNum,
    int totalRounds,
    int hopGirl,
    uint32_t hopUntilMs
) {
    bool hoppingNow = (millis() < hopUntilMs);
#if !defined(BOARD_HAS_PSRAM)
    String key = String(roundNum) + "|" + cursor + "|" + hopGirl + "|" + hoppingNow;
    if (!s_forceRedraw && s_lastScreen == "POEM" && s_lastKey == key) return;
    s_lastScreen  = "POEM";
    s_lastKey     = key;
    s_forceRedraw = false;
#endif

    g_canvas.fillRect(0, 0, SCREEN_W, SCREEN_H, rgb565(252, 246, 228));
    for (int y = 26; y < SCREEN_H - 42; y += 16) {
        g_canvas.drawFastHLine(0, y, SCREEN_W, rgb565(205, 222, 242));
    }
    g_canvas.drawFastVLine(28, 0, SCREEN_H, rgb565(245, 155, 165));

    char hdr[48];
    snprintf(hdr, sizeof(hdr), "Siir! (%d/%d)", roundNum, totalRounds);
    FontTR::drawText(g_canvas, hdr, 38, 8, rgb565(175, 45, 110), 1);

#if defined(TARGET_CYD)
    drawCornerPills();
    FontTR::drawText(g_canvas, "Kelimeye Dokun", 142, 8, rgb565(120, 100, 95), 1);
#else
    FontTR::drawText(g_canvas, "Kelime Sec (Pot+BOOT)", 170, 8, rgb565(120, 100, 95), 1);
#endif

    for (int i = 0; i < 10; i++) {
        int col = i / 5;
        int row = i % 5;
        int wx = (col == 0) ? 42 : 182;
        int wy = 36 + row * 28;
        bool sel = (i == cursor);
        if (sel) {
            g_canvas.fillRoundRect(wx - 6, wy - 5, 126, 20, 4, rgb565(255, 200, 225));
            g_canvas.drawRoundRect(wx - 6, wy - 5, 126, 20, 4, rgb565(225, 55, 130));
            FontTR::drawText(g_canvas, ">", wx - 2, wy + 1, rgb565(215, 35, 115), 1);
        }
        FontTR::drawText(g_canvas, words[i].word, wx + 8, wy + 1, rgb565(45, 30, 38), 1);
    }

    g_canvas.fillRect(0, 186, SCREEN_W, 54, rgb565(255, 228, 240));
    g_canvas.drawFastHLine(0, 186, SCREEN_W, rgb565(255, 135, 188));
    drawChibiHead(70,  218, 0, hoppingNow && hopGirl == 0);
    drawChibiHead(160, 218, 1, hoppingNow && hopGirl == 1);
    drawChibiHead(250, 218, 2, hoppingNow && hopGirl == 2);

    applyGlitchAndPresent();
}

void rendererDrawPauseMenu(int cursor, uint8_t act) {
#if !defined(BOARD_HAS_PSRAM)
    String key = String(cursor) + "|" + act;
    if (!s_forceRedraw && s_lastScreen == "PAUSE" && s_lastKey == key) return;
    s_lastScreen  = "PAUSE";
    s_lastKey     = key;
    s_forceRedraw = false;
#endif
    alphaBlendRect(48, 34, SCREEN_W - 96, 170, rgb565(255, 242, 248), 240);
    g_canvas.drawRoundRect(48, 34, SCREEN_W - 96, 170, 6, rgb565(255, 95, 165));
    g_canvas.drawRoundRect(49, 35, SCREEN_W - 98, 168, 5, rgb565(255, 95, 165));

    FontTR::drawCentered(g_canvas, "Oyun Menusu", SCREEN_W / 2, 46, rgb565(205, 45, 120), 1);
    const char *opts[5] = {
        "Devam Et",
        "Kaydet",
        "Dosyalar (characters/)",
        "Ayarlar",
        "Ana Menuye Don"
    };
    for (int i = 0; i < 5; i++) {
        int y = 70 + i * 24;
        bool sel = (i == cursor);
        if (sel) g_canvas.fillRoundRect(62, y - 3, SCREEN_W - 124, 18, 4, rgb565(255, 165, 208));
        FontTR::drawCentered(g_canvas, opts[i], SCREEN_W / 2, y + 2, sel ? TFT_WHITE : rgb565(80, 35, 58), 1, sel);
    }
    (void)act;
    applyGlitchAndPresent();
}

void rendererDrawCharsMenu(
    const String names[4],
    const bool exists[4],
    const uint32_t sizes[4],
    int cursor,
    const String &statusMsg
) {
#if !defined(BOARD_HAS_PSRAM)
    String key = String(cursor) + "|" + statusMsg;
    for (int i = 0; i < 4; i++) key += "|" + String(exists[i]);
    if (!s_forceRedraw && s_lastScreen == "CHARS" && s_lastKey == key) return;
    s_lastScreen  = "CHARS";
    s_lastKey     = key;
    s_forceRedraw = false;
#endif
    g_canvas.fillRect(0, 0, SCREEN_W, SCREEN_H, rgb565(24, 24, 34));
    g_canvas.fillRect(0, 0, SCREEN_W, 28, rgb565(45, 32, 62));
    FontTR::drawText(g_canvas, "/characters/  (Dosya Yoneticisi)", 10, 10, TFT_WHITE, 1);

    for (int i = 0; i < 5; i++) {
        int y = 40 + i * 28;
        bool sel = (i == cursor);
        if (sel) {
            g_canvas.fillRoundRect(12, y - 3, SCREEN_W - 24, 22, 4, rgb565(75, 48, 105));
            g_canvas.drawRoundRect(12, y - 3, SCREEN_W - 24, 22, 4, rgb565(255, 115, 185));
        }
        if (i < 4) {
            char line[64];
            if (exists[i]) {
                snprintf(line, sizeof(line), "%s.chr  (%lu B)  [SIL]", names[i].c_str(), (unsigned long)sizes[i]);
            } else {
                snprintf(line, sizeof(line), "%s.chr  [SILINDI]", names[i].c_str());
            }
            FontTR::drawText(
                g_canvas, line, 22, y + 4, exists[i] ? rgb565(175, 255, 205) : rgb565(255, 105, 120), 1
            );
        } else {
            FontTR::drawText(g_canvas, "< Geri Don", 22, y + 4, rgb565(255, 210, 235), 1);
        }
    }

    if (statusMsg.length() > 0) {
        FontTR::drawCentered(g_canvas, statusMsg.c_str(), SCREEN_W / 2, 192, rgb565(255, 220, 120), 1);
    }
    FontTR::drawCentered(g_canvas, "Sec/Dokun: Dosyayi Sil / Geri", SCREEN_W / 2, 218, rgb565(165, 165, 190), 1);
    applyGlitchAndPresent();
}

void rendererDrawSettingsMenu(int cursor, uint8_t vol, uint8_t bright, bool rgbOn) {
#if !defined(BOARD_HAS_PSRAM)
    String key = String(cursor) + "|" + vol + "|" + bright + "|" + rgbOn;
    if (!s_forceRedraw && s_lastScreen == "SET" && s_lastKey == key) return;
    s_lastScreen  = "SET";
    s_lastKey     = key;
    s_forceRedraw = false;
#endif
    g_canvas.fillRect(0, 0, SCREEN_W, SCREEN_H, rgb565(255, 240, 246));
    g_canvas.drawRoundRect(16, 16, SCREEN_W - 32, SCREEN_H - 32, 8, rgb565(255, 118, 178));
    FontTR::drawCentered(g_canvas, "Ayarlar", SCREEN_W / 2, 28, rgb565(205, 45, 120), 1);

    char vBuf[32], bBuf[32], rBuf[32];
    snprintf(vBuf, sizeof(vBuf), "Ses (Buzzer): %%%u", vol);
    snprintf(bBuf, sizeof(bBuf), "Ekran Parlaklik: %%%u", bright);
    snprintf(rBuf, sizeof(rBuf), "RGB LED: %s", rgbOn ? "Acik" : "Kapali");
    const char *items[4] = {vBuf, bBuf, rBuf, "< Geri Don"};

    for (int i = 0; i < 4; i++) {
        int y = 62 + i * 34;
        bool sel = (i == cursor);
        if (sel) g_canvas.fillRoundRect(42, y - 6, SCREEN_W - 84, 24, 5, rgb565(255, 155, 202));
        FontTR::drawCentered(g_canvas, items[i], SCREEN_W / 2, y + 2, sel ? TFT_WHITE : rgb565(90, 40, 62), 1, sel);
    }
    FontTR::drawCentered(g_canvas, "Degistirmek icin Sec / Dokun", SCREEN_W / 2, 206, rgb565(150, 95, 120), 1);
    applyGlitchAndPresent();
}

void rendererDrawEndingScreen(const String &title, const String &sub, bool resetSelected) {
#if !defined(BOARD_HAS_PSRAM)
    String key = title + "|" + sub + "|" + resetSelected;
    if (!s_forceRedraw && s_lastScreen == "END" && s_lastKey == key) return;
    s_lastScreen  = "END";
    s_lastKey     = key;
    s_forceRedraw = false;
#endif
    g_canvas.fillRect(0, 0, SCREEN_W, SCREEN_H, rgb565(22, 12, 28));
    FontTR::drawCentered(g_canvas, title.c_str(), SCREEN_W / 2, 56, rgb565(255, 150, 205), 2, true);
    FontTR::drawWrapped(g_canvas, sub.c_str(), 28, 102, SCREEN_W - 56, 13, TFT_WHITE, 1);

    if (resetSelected) {
        g_canvas.fillRoundRect(82, 176, 156, 26, 6, rgb565(255, 105, 175));
    } else {
        g_canvas.drawRoundRect(82, 176, 156, 26, 6, rgb565(255, 105, 175));
    }
    FontTR::drawCentered(g_canvas, "Oyunu Sifirla (Yeni)", SCREEN_W / 2, 185, TFT_WHITE, 1);
    applyGlitchAndPresent();
}

void rendererDrawBossScreen() {
    uint32_t sec = millis() / 1000;
#if !defined(BOARD_HAS_PSRAM)
    String key = String(sec);
    if (!s_forceRedraw && s_lastScreen == "BOSS" && s_lastKey == key) return;
    s_lastScreen  = "BOSS";
    s_lastKey     = key;
    s_forceRedraw = false;
#endif
    // Stealth Scientific Calculator UI
    g_canvas.fillRect(0, 0, SCREEN_W, SCREEN_H, rgb565(20, 24, 30));
    g_canvas.fillRect(0, 0, SCREEN_W, 24, rgb565(32, 38, 48));
    char clk[32];
    snprintf(clk, sizeof(clk), "Hesap Makinesi    %02lu:%02lu", (unsigned long)((sec / 60) % 100), (unsigned long)(sec % 60));
    FontTR::drawText(g_canvas, clk, 10, 8, rgb565(180, 210, 235), 1);

    g_canvas.fillRoundRect(12, 32, SCREEN_W - 24, 44, 6, rgb565(12, 16, 20));
    g_canvas.drawRoundRect(12, 32, SCREEN_W - 24, 44, 6, rgb565(65, 80, 100));
    FontTR::drawText(g_canvas, "sin(45) + sqrt(16) =", 22, 40, rgb565(125, 150, 175), 1);
    FontTR::drawText(g_canvas, "4.70710678", 180, 56, rgb565(140, 240, 185), 1);

    const char *keys[4][4] = {
        {"7", "8", "9", "/"},
        {"4", "5", "6", "*"},
        {"1", "2", "3", "-"},
        {"0", ".", "=", "+"}
    };
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            int bx = 14 + c * 74;
            int by = 86 + r * 36;
            bool op = (c == 3 || (r == 3 && c == 2));
            g_canvas.fillRoundRect(bx, by, 68, 30, 5, op ? rgb565(45, 92, 145) : rgb565(42, 48, 58));
            FontTR::drawCentered(g_canvas, keys[r][c], bx + 34, by + 11, TFT_WHITE, 1);
        }
    }
    applyGlitchAndPresent();
}
