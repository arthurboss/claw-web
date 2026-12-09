#include <assert.h>
#include <SDL2/SDL_image.h>
#include "Image.h"
#include "../SharedDefines.h"

Image::Image()
    :
    m_Width(0),
    m_Height(0),
    m_OffsetX(0),
    m_OffsetY(0),
    m_pBackend(NULL),
    m_pTexture(0)
{

}

Image::Image(RenderBackend* pBackend, RBTexture pTexture)
    :
    m_pBackend(pBackend),
    m_pTexture(pTexture),
    m_OffsetX(0),
    m_OffsetY(0)
{
    assert(pTexture != 0);
    m_pBackend->QuerySize(pTexture, m_Width, m_Height);
}

Image::~Image()
{
    if (m_pTexture) {
        m_pBackend->DestroyTexture(m_pTexture);
        m_pTexture = 0;
    }
}

SDL_Rect Image::GetPositonRect(int32_t x, int32_t y)
{
    int positionX = x - m_Width / 2 + m_OffsetX;
    int positionY = y - m_Height / 2 + m_OffsetY;

    SDL_Rect rect = { positionX, positionY, m_Width, m_Height };

    return rect;
}

static void PutPixel(SDL_Surface *surface, int x, int y, Uint32 pixel)
{
    int bpp = surface->format->BytesPerPixel;
    /* Here p is the address to the pixel we want to set */
    Uint8 *p = (Uint8 *)surface->pixels + y * surface->pitch + x * bpp;

    switch (bpp) {
    case 1:
        *p = pixel;
        break;

    case 2:
        *(Uint16 *)p = pixel;
        break;

    case 3:
        if (SDL_BYTEORDER == SDL_BIG_ENDIAN) {
            p[0] = (pixel >> 16) & 0xff;
            p[1] = (pixel >> 8) & 0xff;
            p[2] = pixel & 0xff;
        }
        else {
            p[0] = pixel & 0xff;
            p[1] = (pixel >> 8) & 0xff;
            p[2] = (pixel >> 16) & 0xff;
        }
        break;

    case 4:
        *(Uint32 *)p = pixel;
        break;
    }
}

RBTexture Image::GetTextureFromPid(WapPid* pid, RenderBackend* renderer)
{
    assert(pid != NULL);
    assert(renderer != NULL);
    
    uint32_t width = pid->width;
    uint32_t height = pid->height;

    SDL_Surface* surface = Util::CreateRGBSurface(0, width, height, 32);
    assert(surface != NULL);

    uint32_t colorIdx;
    uint32_t colorsCount = pid->colorsCount;
    for (colorIdx = 0; colorIdx < colorsCount; colorIdx++)
    {
        WAP_ColorRGBA color = pid->colors[colorIdx];
        uint32_t x = colorIdx % width;
        uint32_t y = colorIdx / width;

        PutPixel(surface, x, y, SDL_MapRGBA(surface->format, color.r, color.g, color.b, color.a));
    }

    RBTexture texture = RBCreateTextureFromSurface(renderer, surface);
    assert(texture != 0);

    SDL_FreeSurface(surface);

    return texture;
}

Image* Image::CreateImage(WapPid* pid, RenderBackend* renderer)
{
    Image* image = new Image();
    if (!image->Initialize(pid, renderer))
    {
        delete image;
        return NULL;
    }

    return image;
}

Image* Image::CreatePcxImage(char* rawBuffer, uint32_t size, RenderBackend* renderer, bool useColorKey, SDL_Color colorKey)
{
    Image* pImage = new Image();
    SDL_RWops* pRWops = SDL_RWFromMem((void*)rawBuffer, size);
    SDL_Surface* pSurface = IMG_LoadPCX_RW(pRWops);
    if (pSurface == NULL)
    {
        LOG_ERROR(IMG_GetError());
        delete pImage;
        return NULL;
    }

    if (useColorKey)
    {
        SDL_SetColorKey(pSurface, SDL_TRUE, SDL_MapRGB(pSurface->format, colorKey.r, colorKey.g, colorKey.b));
    }

    RBTexture pTexture = RBCreateTextureFromSurface(renderer, pSurface);
    SDL_FreeSurface(pSurface);

    if (pTexture == 0)
    {
        LOG_ERROR(IMG_GetError());
        delete pImage;
        return NULL;
    }

    if (!pImage->Initialize(renderer, pTexture))
    {
        LOG_ERROR(IMG_GetError());
        delete pImage;
        renderer->DestroyTexture(pTexture);
        return NULL;
    }

    return pImage;
}

Image* Image::CreatePngImage(char* rawBuffer, uint32_t size, RenderBackend* renderer)
{
    Image* pImage = new Image();
    SDL_RWops* pRWops = SDL_RWFromMem((void*)rawBuffer, size);
    SDL_Surface* pSurface = IMG_LoadPNG_RW(pRWops);
    if (pSurface == NULL)
    {
        LOG_ERROR(IMG_GetError());
        delete pImage;
        return NULL;
    }

    RBTexture pTexture = RBCreateTextureFromSurface(renderer, pSurface);
    SDL_FreeSurface(pSurface);

    if (pTexture == 0)
    {
        LOG_ERROR(IMG_GetError());
        delete pImage;
        return NULL;
    }

    if (!pImage->Initialize(renderer, pTexture))
    {
        LOG_ERROR(IMG_GetError());
        delete pImage;
        renderer->DestroyTexture(pTexture);
        return NULL;
    }

    return pImage;
}

Image* Image::CreateImageFromColor(SDL_Color color, int w, int h, RenderBackend* pRenderer)
{
    Image* pImage = new Image();

    SDL_Surface* pSurface = SDL_CreateRGBSurface(0, w, h, 32, 0, 0, 0, 0);
    SDL_FillRect(pSurface, NULL, SDL_MapRGB(pSurface->format, color.r, color.g, color.b));
    RBTexture pTextureRect = RBCreateTextureFromSurface(pRenderer, pSurface);

    SDL_FreeSurface(pSurface);

    if (pTextureRect == 0)
    {
        LOG_ERROR(IMG_GetError());
        delete pImage;
        return NULL;
    }

    if (!pImage->Initialize(pRenderer, pTextureRect))
    {
        LOG_ERROR(IMG_GetError());
        delete pImage;
        pRenderer->DestroyTexture(pTextureRect);
        return NULL;
    }

    return pImage;
}

bool Image::Initialize(WapPid* pid, RenderBackend* renderer)
{
    if (pid == NULL || renderer == NULL)
    {
        return false;
    }

    m_Width = pid->width;
    m_Height = pid->height;
    m_OffsetX = pid->offsetX;
    m_OffsetY = pid->offsetY;

    m_pBackend = renderer;
    m_pTexture = GetTextureFromPid(pid, renderer);
    if (m_pTexture == 0)
    {
        return false;
    }

    return true;
}

bool Image::Initialize(RenderBackend* backend, RBTexture pTexture)
{
    if (pTexture == 0)
    {
        return false;
    }

    backend->QuerySize(pTexture, m_Width, m_Height);
    m_OffsetX = m_OffsetY = 0;
    m_pBackend = backend;
    m_pTexture = pTexture;

    return true;
}