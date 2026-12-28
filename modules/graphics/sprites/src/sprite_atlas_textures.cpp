#include <ludus/graphics/sprites/sprite_atlas_textures.hpp>

namespace ludus::graphics::sprites
{
using foundation::uint32;
using foundation::usize;
using Status = rhi::RasterStatus;

SpriteAtlasTextures::~SpriteAtlasTextures()
{
    Reset();
}

Status SpriteAtlasTextures::Initialize(rhi::DeviceHandle device,
                                       const content::sprite_atlas::SpriteAtlasView& atlas) noexcept
{
    if (mPageCount != 0)
    {
        return Status::InvalidState;
    }
    if (atlas.IsValid() == false)
    {
        return Status::InvalidDescription;
    }
    mDevice = device;
    for (uint32 i = 0; i < atlas.GetInfo().PageCount; ++i)
    {
        const content::sprite_atlas::SpritePage page = atlas.GetPage(i);
        // The sRGB view decodes before filtering, so premultiplied texels blend in linear light.
        const Status status =
            rhi::CreateTexture(device,
                               {
                                   .Width = page.Width,
                                   .Height = page.Height,
                                   .Format = rhi::RasterFormat::Rgba8Srgb,
                               },
                               {
                                   .Bytes = page.Texels,
                                   .RowPitch = usize{page.Width} * content::sprite_format::TEXEL_BYTES,
                               },
                               mPages[i].Texture);
        if (status != Status::Ready && status != Status::Pending)
        {
            Reset();
            return status;
        }
        mPages[i].Filter = atlas.GetInfo().IsLinear == true ? rhi::RasterFilter::Linear : rhi::RasterFilter::Nearest;
        ++mPageCount;
    }
    return GetStatus();
}

Status SpriteAtlasTextures::GetStatus() const noexcept
{
    if (mPageCount == 0)
    {
        return Status::NotReady;
    }
    for (usize i = 0; i < mPageCount; ++i)
    {
        const Status status = rhi::GetStatus(mDevice, mPages[i].Texture);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    return Status::Ready;
}

foundation::BorrowedView<const renderer::OverlayPage> SpriteAtlasTextures::GetPages() const noexcept
{
    return {mPages.GetData(), mPageCount};
}

void SpriteAtlasTextures::Reset() noexcept
{
    for (usize i = 0; i < mPageCount; ++i)
    {
        static_cast<void>(rhi::Destroy(mDevice, mPages[i].Texture));
        mPages[i] = {};
    }
    mPageCount = 0;
    mDevice = {};
}
} // namespace ludus::graphics::sprites
