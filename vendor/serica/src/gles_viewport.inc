// SPDX-License-Identifier: GPL-3.0-or-later
void rectangle(PixelRect value) {
    if (value.width < 0 || value.height < 0) throw std::invalid_argument("negative pixel rectangle extent");
}
PixelRect intersect_pixels(PixelRect a, PixelRect b) {
    rectangle(a); rectangle(b);
    using I = std::int64_t;
    const I left = std::max<I>(a.x, b.x), top = std::max<I>(a.y, b.y);
    const I right = std::min<I>(I(a.x)+a.width, I(b.x)+b.width);
    const I bottom = std::min<I>(I(a.y)+a.height, I(b.y)+b.height);
    return {static_cast<int>(left), static_cast<int>(top), static_cast<int>(std::max<I>(0, right-left)),
            static_cast<int>(std::max<I>(0, bottom-top))};
}
