#include "output/audio_system.h"

#include <SDL3/SDL.h>

#include "core/log.h"
#include "mediaplayer/version.h"

namespace mp {

AudioSystem::AudioSystem() {
    SDL_SetAppMetadata(kProjectName, kVersion, "local.mediaplayer");
    available_ = SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (!available_) {
        log_warn("初始化音频失败，将静音播放：{}", SDL_GetError());
    }
}

AudioSystem::~AudioSystem() {
    if (available_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    SDL_Quit();
}

}  // namespace mp
