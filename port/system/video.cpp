/* The port's display. See video.h.
 *
 * The VGA screen is 64K at A000h; the SVGA screen of VESA mode 101h is
 * svgaMemory, which view32.cpp draws on flat and whose window position it
 * keeps itself. The modes are the four VESA modes the game knows (111h's
 * 16-bit colours for the hi-colour movies), mode 13h and the text. The palette is 256 colours of 6 bits. The vertical
 * retrace comes at the mode's refresh rate in virtual time.
 *
 * With REGRET_SCREEN set, the screen is written as a PNG there when the
 * program ends, however it ends. */
#include "video.h"
#include "gamememory.h"
#include "pcstate.h"
#include "screen.h"
#include "pc.h"
#include "png.h"
#include "overlayshapes.h"
#include "supervga.h"

#include <iterator>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

/* DOS starts in 80x25 text. */
VideoState video = {3, 16};

namespace {

/* VESA 111h, 640x480 in 65536 colours: the PC's BIOS has it whichever game
 * runs. No Regret's movies set it; No Remorse's supervga.h does not name
 * it. */
const u16 VESA_HICOLOR = 0x111;

u8 vgaMemory[0x10000];
u8 svgaFramebuffer[SVGA_FRAMEBUFFER];

/* The palette: 256 colours of 6 bits. */
u8 colours[256][3];

/* The wide screen (screen.h): its mode, its width, the sides the game drew
 * last (their width, 0 for none) and the picture made of them and the
 * screen. */
std::atomic<u8> wideMode{0};
std::atomic<u16> wideWidth{WIDE_DEFAULT};
std::atomic<u16> wideHeight{SCREEN_HEIGHT};
std::atomic<u8> wideZoom{0};
std::vector<u8> sides;
u16 sidesWidth = 0;
u16 sidesHeight = 0;
/* The screen's boxes shown at the frame's bottom (screenShowFrame). */
std::vector<ScreenBox> movedBoxes;
std::vector<u8> widePicture;
/* The follow camera's margin and the view's shift and speed (256ths of a
 * pixel, a 60th of a second), the game thread's (screen.h). */
std::atomic<u16> viewMargin{0};
std::int32_t shiftX = 0;
std::int32_t shiftY = 0;
std::int32_t speedX = 0;
std::int32_t speedY = 0;

/* The frame shown: the wide screen's, no more than leaves room for the
 * margins within the widest and tallest frame. */
u16 shownWidth()
{
    const int most = static_cast<int>(WIDE_MOST) - (2 * viewMargin);
    return static_cast<u16>(std::max<int>(SCREEN_WIDTH, std::min<int>(wideWidth, most)) & ~1);
}
u16 shownHeight()
{
    const int most = static_cast<int>(TALL_MOST) - (2 * viewMargin);
    return static_cast<u16>(std::max<int>(SCREEN_HEIGHT, std::min<int>(wideHeight, most)) & ~1);
}

void writeScreenAtExit()
{
    if (const char *path = std::getenv("REGRET_SCREEN")) {
        writeScreen(path);
    }
}

/* The PNG at the end. */
[[maybe_unused]] const bool STARTED = [] {
    std::atexit(writeScreenAtExit);
    return true;
}();

/* REGRET_FRAME=<width>x<height>: the wide screen's frame without a window
 * to set it (a script's screens), as a window of that size at a scale of 1
 * sets it. */
[[maybe_unused]] const bool FRAME_GIVEN = [] {
    unsigned width = 0;
    unsigned height = 0;
    if (const char *frame = std::getenv("REGRET_FRAME"); frame != nullptr &&
                                                          std::sscanf(frame, "%ux%u", &width, &height) == 2) {
        wideWidth = static_cast<u16>(std::clamp<unsigned>(width & ~1U, SCREEN_WIDTH, WIDE_MOST));
        wideHeight = static_cast<u16>(std::clamp<unsigned>(height & ~1U, SCREEN_HEIGHT, TALL_MOST));
    }
    return true;
}();

struct ModeSize {
    u16 mode, width, height;
};
const ModeSize VESA_MODES[] = {
    {VESA_640X480, 640, 480}, {VESA_800X600, 800, 600}, {VESA_1024X768, 1024, 768}, {VESA_HICOLOR, 640, 480}};

const ModeSize *findVesaMode(u16 mode)
{
    for (const ModeSize &m : VESA_MODES) {
        if (m.mode == mode) {
            return &m;
        }
    }
    return nullptr;
}

/* A frame of the refresh in timer ticks, and its vertical retrace, two of
 * the lines: 525 lines at 60 Hz in the VESA modes, 449 at 70 Hz in the
 * VGA's. */
void refresh(std::uint64_t &frame, std::uint64_t &retrace)
{
    const bool vga = video.mode < 0x100;
    frame = PIT_HZ / (vga ? 70 : 60);
    retrace = frame * 2 / (vga ? 449 : 525);
}

}

void setTextMode(bool fiftyRows)
{
    video.mode = 3;
    video.fontHeight = fiftyRows ? 8 : 16;
}

u8 *screenVgaMemory()
{
    const SystemSide systemSide;
    return vgaMemory;
}

u8 *screenSvgaMemory()
{
    const SystemSide systemSide;
    return svgaFramebuffer;
}

u16 screenMode()
{
    const SystemSide systemSide;
    return video.mode;
}

u16 screenFontHeight()
{
    const SystemSide systemSide;
    return video.fontHeight;
}

/* The text has the 16-line font after a mode is set; the VESA modes clear
 * their memory whatever keep says, as VESA's BIOS did. */
bool screenSetMode(u16 mode, bool keep)
{
    const SystemSide systemSide;
    if (mode == 3 || mode == 0x13) {
        video.mode = mode;
        if (mode == 3) {
            video.fontHeight = 16;
        }
        if (!keep && mode == 0x13) {
            std::memset(vgaMemory, 0, sizeof(vgaMemory));
        }
        return true;
    }
    if (findVesaMode(mode) == nullptr) {
        return false;
    }
    video.mode = mode;
    std::memset(svgaFramebuffer, 0, sizeof(svgaFramebuffer));
    return true;
}

bool screenModeSize(u16 mode, u16 *width, u16 *height)
{
    const SystemSide systemSide;
    const ModeSize *size = findVesaMode(mode);
    if (size == nullptr) {
        return false;
    }
    *width = size->width;
    *height = size->height;
    return true;
}

void screenSetColors(u8 first, u16 count, const u8 *rgb)
{
    const SystemSide systemSide;
    for (u16 i = 0; i < count; i++) {
        for (int c = 0; c < 3; c++) {
            colours[static_cast<u8>(first + i)][c] = *rgb++ & 0x3f;
        }
    }
}

void screenGetColors(u8 first, u16 count, u8 *rgb)
{
    const SystemSide systemSide;
    for (u16 i = 0; i < count; i++) {
        for (int c = 0; c < 3; c++) {
            *rgb++ = colours[static_cast<u8>(first + i)][c];
        }
    }
}

namespace {

/* Whether the retrace is on at time. */
bool inRetrace(std::uint64_t time)
{
    std::uint64_t frame;
    std::uint64_t retrace;
    refresh(frame, retrace);
    return time % frame < retrace;
}

/* A look at the retrace, a tick of the interval timer later. */
bool lookAtRetrace()
{
    passTime(pcTime() + 1);
    return inRetrace(pcTime());
}

}

void screenWaitRetrace()
{
    const SystemSide systemSide;
    while (lookAtRetrace()) {
        ;
    }
    while (!lookAtRetrace()) {
        ;
    }
}

bool viewScreen(ScreenView &view)
{
    view.bits = 8;
    if (video.mode == 0x13) {
        view.pixels = vgaMemory;
        view.width = 320;
        view.height = 200;
    } else if (video.mode == VESA_640X480) {
        view.pixels = svgaFramebuffer;
        view.width = SCREEN_WIDTH;
        view.height = SCREEN_HEIGHT;
    } else if (video.mode == VESA_HICOLOR) {
        view.pixels = svgaFramebuffer;
        view.width = SCREEN_WIDTH;
        view.height = SCREEN_HEIGHT;
        view.bits = 16;
    } else {
        return false;
    }
    view.pitch = static_cast<u16>(view.width * view.bits / 8);
    for (int i = 0; i < 256; i++) {
        for (int c = 0; c < 3; c++) {
            const u8 level = colours[i][c];
            view.palette[(i * 3) + c] = static_cast<u8>(level << 2 | level >> 4);
        }
    }
    return true;
}

void screenSetWide(u8 mode)
{
    const SystemSide systemSide;
    wideMode = mode <= 2 ? mode : 0;
}

u8 screenWide()
{
    const SystemSide systemSide;
    return wideMode;
}

u16 screenWideWidth()
{
    const SystemSide systemSide;
    return wideMode != 0U ? static_cast<u16>(shownWidth() + (2 * viewMargin)) : static_cast<u16>(SCREEN_WIDTH);
}

u16 screenShownWidth()
{
    const SystemSide systemSide;
    return wideMode != 0U ? shownWidth() : static_cast<u16>(SCREEN_WIDTH);
}

u16 screenShownHeight()
{
    const SystemSide systemSide;
    return wideMode != 0U ? shownHeight() : static_cast<u16>(SCREEN_HEIGHT);
}

void screenSetViewMargin(u16 margin)
{
    const SystemSide systemSide;
    viewMargin = margin;
}

u16 screenViewMargin()
{
    const SystemSide systemSide;
    return wideMode != 0U ? viewMargin.load() : static_cast<u16>(0);
}

void screenSetViewShift(std::int32_t x, std::int32_t y, std::int32_t speedAcross, std::int32_t speedDown)
{
    const SystemSide systemSide;
    shiftX = x;
    shiftY = y;
    speedX = speedAcross;
    speedY = speedDown;
}

u16 wideFrameWidth()
{
    return wideMode != 0U ? wideWidth.load() : static_cast<u16>(SCREEN_WIDTH);
}

u8 wideModeNow()
{
    return wideMode;
}

void setWideWidth(u16 width)
{
    wideWidth = std::clamp<u16>(static_cast<u16>(width & ~1U), SCREEN_WIDTH, WIDE_MOST);
}

void setWideHeight(u16 height)
{
    wideHeight = std::clamp<u16>(static_cast<u16>(height & ~1U), SCREEN_HEIGHT, TALL_MOST);
}

u16 wideFrameHeight()
{
    return wideMode != 0U ? wideHeight.load() : static_cast<u16>(SCREEN_HEIGHT);
}

void screenSetZoom(u8 zoom)
{
    const SystemSide systemSide;
    wideZoom = zoom <= 4 ? zoom : 0;
}

u8 screenZoom()
{
    const SystemSide systemSide;
    return wideZoom;
}

u8 wideZoomNow()
{
    return wideZoom;
}

u16 screenWideHeight()
{
    const SystemSide systemSide;
    return wideMode != 0U ? static_cast<u16>(shownHeight() + (2 * viewMargin)) : static_cast<u16>(SCREEN_HEIGHT);
}

void screenShowSides(const u8 *pixels, u16 width)
{
    screenShowFrame(pixels, width, SCREEN_HEIGHT, nullptr, 0);
}

void screenShowFrame(const u8 *pixels, u16 width, u16 height, const ScreenBox *moved, int count)
{
    const SystemSide systemSide;
    if (pixels == nullptr || (width <= SCREEN_WIDTH && height <= SCREEN_HEIGHT)) {
        sidesWidth = 0;
        sidesHeight = 0;
        return;
    }
    /* All of it: the screen's middle is not read. */
    sides.assign(pixels, pixels + (static_cast<std::size_t>(width) * height));
    movedBoxes.assign(moved, moved + count);
    sidesWidth = width;
    sidesHeight = height;
}

bool viewWideScreen(ScreenView &view, bool withMargin)
{
    if (!viewScreen(view)) {
        return false;
    }
    if (wideMode == 0U) {
        return true;
    }
    const u16 margin = viewMargin;
    const u16 shownW = shownWidth();
    const u16 shownH = shownHeight();
    const u16 width = static_cast<u16>(shownW + (2 * margin));
    const u16 height = static_cast<u16>(shownH + (2 * margin));
    view.frameWidth = shownW;
    view.frameHeight = shownH;
    if (video.mode != VESA_640X480 || sidesWidth != width || sidesHeight != height) {
        return true;
    }
    const std::size_t side = (width - 640U) / 2;
    const std::size_t top = (height - 480U) / 2;
    widePicture = sides;
    for (std::size_t y = 0; y < SCREEN_HEIGHT; y++) {
        std::memcpy(widePicture.data() + ((y + top) * width) + side, svgaFramebuffer + (y * SCREEN_WIDTH),
                    SCREEN_WIDTH);
    }
    /* The boxes moved to the bottom: the frame's pixels where they were,
     * the screen's at the bottom of the frame shown (above the margin).
     * The window's with the margin (which it shifts): the world left there,
     * the boxes in rows of their own below the picture (a band from the
     * highest box's top), which the window shows where they belong, not
     * shifted. */
    const std::size_t down = top + ((shownH - SCREEN_HEIGHT) / 2U);
    const bool band = withMargin && margin != 0U && !movedBoxes.empty();
    int bandTop = SCREEN_HEIGHT;
    int bandBottom = -1;
    for (const ScreenBox &box : movedBoxes) {
        bandTop = std::min<int>(bandTop, std::max<int>(box.top, 0));
        bandBottom = std::max<int>(bandBottom, std::min<int>(box.bottom, SCREEN_HEIGHT - 1));
    }
    const int bandRows = band && bandBottom >= bandTop ? bandBottom - bandTop + 1 : 0;
    if (bandRows != 0) {
        widePicture.resize(static_cast<std::size_t>(width) * (height + bandRows), 0);
    }
    for (const ScreenBox &box : movedBoxes) {
        const int left = std::max<int>(box.left, 0);
        const int right = std::min<int>(box.right, SCREEN_WIDTH - 1);
        for (int y = std::max<int>(box.top, 0); y <= std::min<int>(box.bottom, SCREEN_HEIGHT - 1) && left <= right;
             y++) {
            const std::size_t at = ((y + top) * width) + side + static_cast<std::size_t>(left);
            const auto columns = static_cast<std::size_t>(right - left + 1);
            std::memcpy(widePicture.data() + at, sides.data() + at, columns);
            const std::size_t row = bandRows != 0 ? height + static_cast<std::size_t>(y - bandTop) : y + down;
            std::memcpy(widePicture.data() + (row * width) + side + static_cast<std::size_t>(left),
                        svgaFramebuffer + (static_cast<std::size_t>(y) * SCREEN_WIDTH) + left, columns);
        }
    }
    view.pixels = widePicture.data();
    view.width = width;
    view.height = height;
    view.pitch = width;
    view.sides = static_cast<u16>(side);
    view.top = static_cast<u16>(top);
    view.dimmed = wideMode == 2;
    if (margin == 0U) {
        return true;
    }
    if (!withMargin) {
        /* The frame shown alone, the margins' rows and columns left out. */
        view.pixels = widePicture.data() + (static_cast<std::size_t>(margin) * width) + margin;
        view.width = shownW;
        view.height = shownH;
        view.sides = static_cast<u16>(side - margin);
        view.top = static_cast<u16>(top - margin);
        return true;
    }
    view.margin = margin;
    view.shiftX = static_cast<float>(shiftX) / 256;
    view.shiftY = static_cast<float>(shiftY) / 256;
    view.speedX = static_cast<float>(speedX) / 256;
    view.speedY = static_cast<float>(speedY) / 256;
    view.statusCount = 0;
    view.statusRows = static_cast<u16>(bandRows);
    view.height = static_cast<u16>(height + bandRows);
    for (const ScreenBox &box : movedBoxes) {
        if (view.statusCount == ScreenView::STATUS_BOXES || bandRows == 0) {
            break;
        }
        /* Where each is in the band, and where it is shown on the frame. */
        const auto inBand = static_cast<std::int16_t>(height + std::max<int>(box.top, 0) - bandTop);
        const auto rows = static_cast<std::int16_t>(std::min<int>(box.bottom, SCREEN_HEIGHT - 1) -
                                                    std::max<int>(box.top, 0));
        view.status[view.statusCount] = {static_cast<std::int16_t>(box.left + side), inBand,
                                         static_cast<std::int16_t>(box.right + side),
                                         static_cast<std::int16_t>(inBand + rows)};
        view.statusAt[view.statusCount] = static_cast<std::int16_t>(std::max<int>(box.top, 0) + down);
        view.statusCount++;
    }
    return true;
}

bool writeScreen(const std::string &path)
{
    ScreenView view;
    if (!viewWideScreen(view)) {
        return false;
    }
    /* The overlay over it, when the game draws one (overlayshapes.h). */
    Overlay overlay;
    gatherOverlay(overlay);
    if (view.bits == 8 && overlay.shapes.empty()) {
        return writePng(path, view.pixels, view.width, view.height, view.pitch, view.palette);
    }
    std::vector<u8> rgb;
    rgb.reserve(static_cast<size_t>(view.width) * view.height * 3);
    for (u16 y = 0; y < view.height; y++) {
        for (u16 x = 0; x < view.width; x++) {
            u32 c;
            if (view.bits == 8) {
                const u8 *colour = &view.palette[view.pixels[(static_cast<size_t>(y) * view.pitch) + x] * 3];
                c = static_cast<u32>(colour[0]) << 16 | colour[1] << 8 | colour[2];
            } else {
                c = viewColour(view, x, y);
            }
            rgb.insert(rgb.end(), {static_cast<u8>(c >> 16), static_cast<u8>(c >> 8), static_cast<u8>(c)});
        }
    }
    paintOverlay(overlay, rgb.data(), view.width, view.height, view.sides, view.top);
    return writePngRgb(path, rgb.data(), view.width, view.height);
}

VideoMemory videoMemoryState()
{
    VideoMemory state{video, {}, {}, {}};
    state.vga.assign(std::begin(vgaMemory), std::end(vgaMemory));
    state.svga.assign(std::begin(svgaFramebuffer), std::end(svgaFramebuffer));
    const auto *colour = &colours[0][0];
    state.colours.assign(colour, colour + sizeof colours);
    return state;
}

void putVideoMemoryState(const VideoMemory &state)
{
    video = state.mode;
    std::copy(state.vga.begin(), state.vga.end(), std::begin(vgaMemory));
    std::copy(state.svga.begin(), state.svga.end(), std::begin(svgaFramebuffer));
    std::copy(state.colours.begin(), state.colours.end(), &colours[0][0]);
}

VideoPlaces videoPlaces()
{
    return {vgaMemory, sizeof vgaMemory, svgaFramebuffer, sizeof svgaFramebuffer, &colours[0][0], sizeof colours};
}

VideoState videoState()
{
    return video;
}

void putVideoState(const VideoState &state)
{
    video = state;
}
