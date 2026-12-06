#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>   // on iPhone, SDL starts the app and then calls this main()
#include <iostream>
#include <string>
#include "Library.hpp"
#include "NowPlaying.hpp"
#include "Platform.hpp"
#include "Playback.hpp"
#include "Player.hpp"
#include "Stats.hpp"
#include "Recommend.hpp"
#include "UI.hpp"

int main(int argc, char* argv[]) {
    // Desktop test build: `crimmusic ~/Music` uses that folder instead.
    if (argc > 1) platform::setMusicFolder(argv[1]);

    Player player;
    if (!player.init()) return 1;

    UI ui;
    if (!ui.init()) return 1;

    Library library;
    library.scan(platform::musicFolder());
    std::cout << "Found " << library.size() << " songs in " << platform::musicFolder() << "\n";

    NowPlaying nowPlaying;

    // Listening stats, kept in the app's private folder (not in Documents,
    // so they don't show up in the Files app).
    Stats stats;
    {
        char* pref = SDL_GetPrefPath("tgs0180", "crimmusic");
        std::filesystem::path folder = pref ? std::filesystem::path(pref) / "stats" : std::filesystem::path("stats");
        SDL_free(pref);
#ifdef SDL_PLATFORM_IOS
        stats.open(folder, "iPhone", "iphone");
#else
        stats.open(folder, "Phone app (PC test)", "phonetest");
#endif
    }
    ui.setStats(stats);
    bool wasInBackground = false;

    while (ui.processEvents()) {
        nowPlaying.poll(player, library);

        // Count listening time for the song that's loaded.
        const Track* track = nullptr;
        if (!library.empty() && player.loaded() && library.currentSong() == player.file()) track = &library.song(library.currentIndex());
        // (previews from "For you" aren't counted)
        if (Recommender::isPreview(player.file())) stats.update(false, {}, 0.0f, nullptr);
        else stats.update(player.isPlaying(), player.file(), player.length(), track);

        if (player.isFinished()) {
            stats.songEnded();
            playback::songFinished(player, library);
        }

        int imported = platform::takeImportedCount();
        if (imported > 0 || ui.takeRescanRequest()) {
            library.rescan();
            if (imported > 0) ui.showToast(imported == 1 ? "Added 1 song" : "Added " + std::to_string(imported) + " songs");
        }

        // iOS may close the app any time while it's in the background, so save the stats now.
        if (ui.inBackground() && !wasInBackground) stats.save();
        wasInBackground = ui.inBackground();

        if (ui.inBackground()) {
            // Hidden (screen locked / other app): don't draw, just keep the music going.
            SDL_Delay(100);
            continue;
        }
        ui.draw(player, library);
    }
    return 0;
}
