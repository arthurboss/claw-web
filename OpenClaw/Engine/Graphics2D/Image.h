#ifndef IMAGE_H_
#define IMAGE_H_

#include <libwap.h>
#include <SDL2/SDL.h>
#include <stdint.h>
#include "../Graphics/Backend/RenderBackend.h"

class Image
{
public:
    Image();
    Image(RenderBackend* pBackend, RBTexture pTexture);
    ~Image();

    static RBTexture GetTextureFromPid(WapPid* pid, RenderBackend* renderer);
    static Image* CreateImage(WapPid* pid, RenderBackend* renderer);
    static Image* CreatePcxImage(char* rawBuffer, uint32_t size, RenderBackend* renderer, bool useColorKey = false, SDL_Color colorKey = { 0, 0, 0, 0 });
    static Image* CreatePngImage(char* rawBuffer, uint32_t size, RenderBackend* renderer);
    static Image* CreateImageFromColor(SDL_Color color, int w, int h, RenderBackend* pRenderer);

    inline RBTexture GetTexture() { return m_pTexture; }
    inline int GetWidth() { return m_Width; }
    inline int GetHeight() { return m_Height; }
    inline int GetOffsetX() { return m_OffsetX; }
    inline int GetOffsetY() { return m_OffsetY; }

    void SetOffset(int x, int y) { m_OffsetX = x; m_OffsetY = y; }

    SDL_Rect GetPositonRect(int32_t x, int32_t y);

private:
    bool Initialize(WapPid* pid, RenderBackend* renderer);
    bool Initialize(RenderBackend* backend, RBTexture pTexture);

    RenderBackend* m_pBackend;
    RBTexture m_pTexture;
    int m_Width;
    int m_Height;
    int m_OffsetX;
    int m_OffsetY;
};

#endif
