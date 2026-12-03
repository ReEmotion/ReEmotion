#include <SDL.h>
#include <SDL_test_font.h>
#include <sio.h>

#include <cstdio>
#include <memory>

namespace {

constexpr int kScreenWidth = 640;
constexpr int kScreenHeight = 448;
constexpr int kLogicalWidth = kScreenWidth / 2;
constexpr int kLogicalHeight = kScreenHeight / 2;
constexpr char kMessage[] = "Hello ReEmotion!";
constexpr int kTextWidth = (sizeof(kMessage) - 1) * FONT_CHARACTER_SIZE;
constexpr int kTextX = (kLogicalWidth - kTextWidth) / 2;
constexpr int kTextY = (kLogicalHeight - FONT_CHARACTER_SIZE) / 2;

struct SdlCleanup {
  ~SdlCleanup() { SDL_Quit(); }
};

struct FontCleanup {
  ~FontCleanup() { SDLTest_CleanupTextDrawing(); }
};

int fail(const char *operation) {
  std::fprintf(stderr, "hello-reemotion: %s: %s\n", operation, SDL_GetError());
  return 1;
}

} // namespace

int main(int, char **) {
  if (SDL_Init(SDL_INIT_VIDEO) < 0) {
    return fail("SDL_Init");
  }
  SdlCleanup sdl_cleanup;

  std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
      SDL_CreateWindow("Hello ReEmotion!", SDL_WINDOWPOS_UNDEFINED,
                       SDL_WINDOWPOS_UNDEFINED, kScreenWidth, kScreenHeight, 0),
      SDL_DestroyWindow);
  if (!window) {
    return fail("SDL_CreateWindow");
  }

  std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer(
      SDL_CreateRenderer(window.get(), -1,
                         SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC),
      SDL_DestroyRenderer);
  if (!renderer) {
    return fail("SDL_CreateRenderer");
  }
  FontCleanup font_cleanup;

  // A 320x224 logical canvas doubles the embedded 8x8 font on the output.
  if (SDL_RenderSetLogicalSize(renderer.get(), kLogicalWidth, kLogicalHeight) <
      0) {
    return fail("SDL_RenderSetLogicalSize");
  }

  bool running = true;
  bool first_frame = true;
  while (running) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      if (event.type == SDL_QUIT ||
          (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE)) {
        running = false;
      }
    }
    if (!running) {
      break;
    }

    if (SDL_SetRenderDrawColor(renderer.get(), 0, 0, 0, 255) < 0 ||
        SDL_RenderClear(renderer.get()) < 0 ||
        SDL_SetRenderDrawColor(renderer.get(), 255, 255, 255, 255) < 0 ||
        SDLTest_DrawString(renderer.get(), kTextX, kTextY, kMessage) < 0) {
      return fail("draw frame");
    }
    SDL_RenderPresent(renderer.get());

    if (first_frame) {
      // Use the EE serial MMIO console, independent of IOP TTY/FileIO setup.
      sio_putsn("hello-reemotion: first frame presented: ");
      sio_puts(kMessage);
      first_frame = false;
    }
  }

  return 0;
}
